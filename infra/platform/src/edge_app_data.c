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

static int mkdir_p_safe(const char *root) {
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    const char *p = root + 1;
    for (;;) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0 || len >= 256) {
            close(fd);
            return -1;
        }
        char component[256];
        memcpy(component, p, len);
        component[len] = '\0';
        if (mkdirat(fd, component, 0755) != 0 && errno != EEXIST) {
            close(fd);
            return -1;
        }
        int next = openat(fd, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd);
        if (next < 0) return -1;
        fd = next;
        if (!slash) break;
        p = slash + 1;
    }
    return fd;
}

int edge_app_data_prepare(const char *data_root, const char *app_id, uint32_t uid,
                          uint32_t gid) {
    if (!valid_data_root(data_root) || !valid_app_id(app_id)) return -1;
    int root_fd = mkdir_p_safe(data_root);
    if (root_fd < 0) return -1;
    if (mkdirat(root_fd, app_id, 0700) != 0 && errno != EEXIST) {
        close(root_fd);
        return -1;
    }
    int app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (app_fd < 0 && errno == EACCES && geteuid() != 0) {
        /* The launcher chowns the dir to the sandbox UID after launch #1, so a
         * non-root product cannot open it read-only on later launches. Inspect
         * the metadata via O_PATH and accept only the exact sandbox directory. */
        int path_fd = openat(root_fd, app_id, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(root_fd);
        if (path_fd < 0) return -1;
        struct stat st;
        int ok = fstat(path_fd, &st) == 0 && S_ISDIR(st.st_mode) &&
                 (st.st_mode & 0777) == 0700 && st.st_uid == (uid_t)uid &&
                 st.st_gid == (gid_t)gid;
        close(path_fd);
        return ok ? 0 : -1;
    }
    close(root_fd);
    if (app_fd < 0) return -1;
    int chown_err = 0;
    int chmod_err = 0;
    if (fchown(app_fd, (uid_t)uid, (gid_t)gid) != 0) chown_err = errno;
    if (fchmod(app_fd, 0700) != 0) chmod_err = errno;
    int rc = 0;
    if (chown_err != 0 || chmod_err != 0) {
        struct stat st;
        int owned_ok = 0;
        if (fstat(app_fd, &st) == 0 && S_ISDIR(st.st_mode)) {
            mode_t mode = st.st_mode & 0777;
            int same_req = st.st_uid == (uid_t)uid && st.st_gid == (gid_t)gid;
            int same_caller = st.st_uid == geteuid();
            owned_ok = mode == 0700 && (same_req || same_caller);
        }
        /* A non-root product cannot chown to the sandbox UID; the directory is
         * already safely created/owned for the service and edgeos-launcher
         * performs the privileged chown before spawning the app. */
        int tolerated = geteuid() != 0 && owned_ok &&
                        (chown_err == 0 || chown_err == EPERM) &&
                        (chmod_err == 0 || chmod_err == EPERM);
        rc = tolerated ? 0 : -1;
    }
    close(app_fd);
    return rc;
}

static uint64_t stat_entry_bytes(const struct stat *st) {
    uint64_t blocks = 0;
    if (st->st_blocks > 0) {
        if ((uint64_t)st->st_blocks > UINT64_MAX / 512ULL) {
            blocks = UINT64_MAX;
        } else {
            blocks = (uint64_t)st->st_blocks * 512ULL;
        }
    }
    uint64_t size = st->st_size > 0 ? (uint64_t)st->st_size : 0;
    return blocks > size ? blocks : size;
}

static int add_bytes(uint64_t *total, uint64_t add) {
    if (*total > UINT64_MAX - add) return -1;
    *total += add;
    return 0;
}

static int usage_fd(int dir_fd, unsigned depth, uint64_t *total) {
    if (depth > APP_DATA_MAX_DEPTH) {
        close(dir_fd);
        return -1;
    }
    struct stat root_st;
    if (fstat(dir_fd, &root_st) != 0 || !S_ISDIR(root_st.st_mode)) {
        close(dir_fd);
        return -1;
    }
    DIR *dir = fdopendir(dir_fd);
    if (!dir) {
        close(dir_fd);
        return -1;
    }
    int dfd = dirfd(dir);
    int rc = add_bytes(total, stat_entry_bytes(&root_st));
    for (;;) {
        if (rc != 0) break;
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
        if (S_ISLNK(st.st_mode)) {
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
        } else {
            if (add_bytes(total, stat_entry_bytes(&st)) != 0) {
                rc = -1;
                break;
            }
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
