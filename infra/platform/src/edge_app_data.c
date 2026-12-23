#define _GNU_SOURCE

#include "edge_app_data.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int valid_app_id(const char *id) {
    if (!id || id[0] == '\0') return 0;
    size_t len = strlen(id);
    if (len >= 64 || strcmp(id, ".") == 0 || strstr(id, "..")) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = id[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || c == '.') {
            continue;
        }
        return 0;
    }
    return 1;
}

#define APP_DATA_MAX_DEPTH 32u

static int valid_data_root(const char *root) {
    if (!root || root[0] != '/' || root[1] == '\0') return 0;
    const char *p = root + 1;
    for (;;) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0) return 0;
        if (len == 1 && p[0] == '.') return 0;
        if (len == 2 && p[0] == '.' && p[1] == '.') return 0;
        if (!slash) break;
        p = slash + 1;
    }
    return 1;
}

/* Remove one directory tree already opened with O_NOFOLLOW. Closes dir_fd. */
static int remove_tree_fd(int dir_fd, unsigned depth) {
    if (depth > APP_DATA_MAX_DEPTH) {
        close(dir_fd);
        return -1;
    }
    DIR *dir = fdopendir(dir_fd);
    if (!dir) {
        close(dir_fd);
        return -1;
    }
    int dfd = dirfd(dir);
    int rc = 0;
    for (;;) {
        int removed = 0;
        for (;;) {
            errno = 0;
            struct dirent *ent = readdir(dir);
            if (!ent) {
                if (errno != 0) rc = -1;
                break;
            }
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            struct stat st;
            if (fstatat(dfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
                rc = -1;
                break;
            }
            if (S_ISDIR(st.st_mode)) {
                if (depth >= APP_DATA_MAX_DEPTH) {
                    rc = -1;
                    break;
                }
                int child = openat(dfd, ent->d_name,
                                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                if (child < 0) {
                    rc = -1;
                    break;
                }
                if (remove_tree_fd(child, depth + 1) != 0) {
                    rc = -1;
                    break;
                }
                if (unlinkat(dfd, ent->d_name, AT_REMOVEDIR) != 0) {
                    rc = -1;
                    break;
                }
            } else if (unlinkat(dfd, ent->d_name, 0) != 0) {
                rc = -1;
                break;
            }
            removed = 1;
        }
        if (rc != 0 || !removed) break;
        rewinddir(dir);
    }
    closedir(dir);
    return rc;
}

int edge_app_data_purge(const char *data_root, const char *app_id) {
    if (!valid_data_root(data_root) || !valid_app_id(app_id)) return -1;
    int root_fd = open(data_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root_fd < 0) return errno == ENOENT ? 0 : -1;
    int app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (app_fd < 0) {
        int saved = errno;
        close(root_fd);
        return saved == ENOENT ? 0 : -1;
    }
    int rc = remove_tree_fd(app_fd, 0);
    if (rc == 0 && unlinkat(root_fd, app_id, AT_REMOVEDIR) != 0) rc = -1;
    close(root_fd);
    return rc;
}

int edge_app_data_prepare(const char *data_root, const char *app_id, uint32_t uid,
                          uint32_t gid) {
    if (!valid_data_root(data_root) || !valid_app_id(app_id)) return -1;
    if (mkdir(data_root, 0755) != 0 && errno != EEXIST) return -1;
    int root_fd = open(data_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root_fd < 0) return -1;
    if (mkdirat(root_fd, app_id, 0700) != 0 && errno != EEXIST) {
        close(root_fd);
        return -1;
    }
    int app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(root_fd);
    if (app_fd < 0) return -1;
    int rc = 0;
    if (fchown(app_fd, (uid_t)uid, (gid_t)gid) != 0 || fchmod(app_fd, 0700) != 0) rc = -1;
    close(app_fd);
    return rc;
}

static int usage_fd(int dir_fd, unsigned depth, uint64_t *total) {
    if (depth > APP_DATA_MAX_DEPTH) {
        close(dir_fd);
        return -1;
    }
    DIR *dir = fdopendir(dir_fd);
    if (!dir) {
        close(dir_fd);
        return -1;
    }
    int dfd = dirfd(dir);
    int rc = 0;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) {
            if (errno != 0) rc = -1;
            break;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        struct stat st;
        if (fstatat(dfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            rc = -1;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            int child = openat(dfd, ent->d_name,
                               O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child < 0) {
                rc = -1;
                break;
            }
            if (usage_fd(child, depth + 1, total) != 0) {
                rc = -1;
                break;
            }
        } else if (S_ISREG(st.st_mode)) {
            if (*total > UINT64_MAX - (uint64_t)st.st_size) {
                rc = -1;
                break;
            }
            *total += (uint64_t)st.st_size;
        }
    }
    closedir(dir);
    return rc;
}

int edge_app_data_usage(const char *data_root, const char *app_id, uint64_t *out_bytes) {
    if (!valid_data_root(data_root) || !valid_app_id(app_id) || !out_bytes) return -1;
    *out_bytes = 0;
    int root_fd = open(data_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root_fd < 0) return errno == ENOENT ? 0 : -1;
    int app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (app_fd < 0) {
        int saved = errno;
        close(root_fd);
        return saved == ENOENT ? 0 : -1;
    }
    close(root_fd);
    uint64_t total = 0;
    int rc = usage_fd(app_fd, 0, &total);
    if (rc == 0) *out_bytes = total;
    return rc;
}
