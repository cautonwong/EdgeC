#define _GNU_SOURCE

#include "edge_app_package_store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "edge_atomic_write.h"

#define PKG_STORE_PATH_MAX 512

static int valid_app_id(const char *id) {
    if (!id || !id[0]) return 0;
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

static int app_dir_path(const char *apps_root, const char *app_id, char *out, size_t cap) {
    if (!apps_root || !apps_root[0] || !valid_app_id(app_id)) return -1;
    int n = snprintf(out, cap, "%s/%s", apps_root, app_id);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static int file_path(const char *dir, const char *name, char *out, size_t cap) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static int create_absent_marker(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    int rc = fsync(fd);
    int saved = errno;
    close(fd);
    errno = saved;
    return rc;
}

static int reject_symlink(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT ? 0 : -1;
    return S_ISLNK(st.st_mode) ? -1 : 0;
}

/* Recursively create root without following symlinks; returns an open dir fd. */
static int mkdir_p_safe(const char *root) {
    if (!root || !root[0] || strlen(root) >= PKG_STORE_PATH_MAX) return -1;
    int fd = open(root[0] == '/' ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    const char *p = root[0] == '/' ? root + 1 : root;
    if (!p[0]) {
        close(fd);
        return -1;
    }
    for (;;) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0 || len >= 256 || (len == 1 && p[0] == '.') ||
            (len == 2 && p[0] == '.' && p[1] == '.')) {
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

static int ensure_app_dir(const char *apps_root, const char *app_id, char *dir, size_t cap) {
    if (app_dir_path(apps_root, app_id, dir, cap) != 0) return -1;
    int root_fd = mkdir_p_safe(apps_root);
    if (root_fd < 0) return -1;
    if (mkdirat(root_fd, app_id, 0755) != 0 && errno != EEXIST) {
        close(root_fd);
        return -1;
    }
    struct stat st;
    if (fstatat(root_fd, app_id, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode)) {
        close(root_fd);
        return -1;
    }
    int app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(root_fd);
    if (app_fd < 0) return -1;
    close(app_fd);
    return 0;
}

static void clear_backup(const char *dir, const char *name) {
    char prev[PKG_STORE_PATH_MAX];
    char noprev[PKG_STORE_PATH_MAX];
    char name_prev[128];
    char name_noprev[128];
    snprintf(name_prev, sizeof(name_prev), "%s.prev", name);
    snprintf(name_noprev, sizeof(name_noprev), "%s.noprev", name);
    if (file_path(dir, name_prev, prev, sizeof(prev)) == 0) unlink(prev);
    if (file_path(dir, name_noprev, noprev, sizeof(noprev)) == 0) unlink(noprev);
}

/* Preserve target as target.prev, or record that target did not exist. */
static int backup_one(const char *dir, const char *name) {
    char target[PKG_STORE_PATH_MAX];
    char prev[PKG_STORE_PATH_MAX];
    char noprev[PKG_STORE_PATH_MAX];
    char name_prev[128];
    char name_noprev[128];
    snprintf(name_prev, sizeof(name_prev), "%s.prev", name);
    snprintf(name_noprev, sizeof(name_noprev), "%s.noprev", name);
    if (file_path(dir, name, target, sizeof(target)) != 0 ||
        file_path(dir, name_prev, prev, sizeof(prev)) != 0 ||
        file_path(dir, name_noprev, noprev, sizeof(noprev)) != 0) {
        return -1;
    }
    if (reject_symlink(target) != 0 || reject_symlink(prev) != 0 ||
        reject_symlink(noprev) != 0) {
        return -1;
    }
    (void)unlink(prev);
    (void)unlink(noprev);
    if (link(target, prev) == 0) return 0;
    if (errno != ENOENT) return -1;
    if (create_absent_marker(noprev) != 0) {
        (void)unlink(noprev);
        return -1;
    }
    return 0;
}

/* Restore target from .prev; a .noprev marker means target should be absent. */
static int restore_one(const char *dir, const char *name) {
    char target[PKG_STORE_PATH_MAX];
    char prev[PKG_STORE_PATH_MAX];
    char noprev[PKG_STORE_PATH_MAX];
    char name_prev[128];
    char name_noprev[128];
    snprintf(name_prev, sizeof(name_prev), "%s.prev", name);
    snprintf(name_noprev, sizeof(name_noprev), "%s.noprev", name);
    if (file_path(dir, name, target, sizeof(target)) != 0 ||
        file_path(dir, name_prev, prev, sizeof(prev)) != 0 ||
        file_path(dir, name_noprev, noprev, sizeof(noprev)) != 0) {
        return -1;
    }
    if (reject_symlink(target) != 0 || reject_symlink(prev) != 0 ||
        reject_symlink(noprev) != 0) {
        return -1;
    }
    /* No access()-then-act window: attempt the rename directly and use
     * ENOENT to distinguish "no backup" from a real failure. Symlinks were
     * already rejected above; dir is app-private. */
    if (rename(prev, target) == 0) {
        (void)unlink(noprev);
        return 0;
    }
    if (errno != ENOENT) return -1;
    if (unlink(noprev) == 0) {
        if (unlink(target) != 0 && errno != ENOENT) return -1;
    } else if (errno != ENOENT) {
        return -1;
    }
    return 0;
}

int edge_app_package_store_stage(const char *apps_root, const char *app_id,
                                 const void *package_data, size_t package_len,
                                 int backup_manifest) {
    if ((package_len > 0 && !package_data)) return -1;
    char dir[PKG_STORE_PATH_MAX];
    if (ensure_app_dir(apps_root, app_id, dir, sizeof(dir)) != 0) return -1;
    if (package_data && package_len > 0) {
        char pkg[PKG_STORE_PATH_MAX];
        if (file_path(dir, "package.eapp", pkg, sizeof(pkg)) != 0 ||
            backup_one(dir, "package.eapp") != 0) {
            return -1;
        }
        if (edge_atomic_write_file(pkg, package_data, package_len, 0644) != 0) {
            clear_backup(dir, "package.eapp");
            return -1;
        }
    }
    if (backup_manifest) {
        if (backup_one(dir, "manifest.json") != 0) {
            (void)edge_app_package_store_abort(apps_root, app_id);
            return -1;
        }
    }
    return 0;
}

int edge_app_package_store_commit(const char *apps_root, const char *app_id, int keep_previous) {
    char dir[PKG_STORE_PATH_MAX];
    if (app_dir_path(apps_root, app_id, dir, sizeof(dir)) != 0) return -1;
    if (keep_previous) return 0;
    clear_backup(dir, "package.eapp");
    clear_backup(dir, "manifest.json");
    return 0;
}

int edge_app_package_store_abort(const char *apps_root, const char *app_id) {
    char dir[PKG_STORE_PATH_MAX];
    if (app_dir_path(apps_root, app_id, dir, sizeof(dir)) != 0) return -1;
    int rc = 0;
    if (restore_one(dir, "package.eapp") != 0) rc = -1;
    if (restore_one(dir, "manifest.json") != 0) rc = -1;
    return rc;
}

int edge_app_package_store_restore(const char *apps_root, const char *app_id) {
    return edge_app_package_store_abort(apps_root, app_id);
}

int edge_app_package_store_purge(const char *apps_root, const char *app_id) {
    if (!apps_root || !apps_root[0] || !valid_app_id(app_id)) return -1;
    int root_fd = open(apps_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root_fd < 0) return errno == ENOENT ? 0 : -1;
    int app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (app_fd < 0) {
        int saved = errno;
        close(root_fd);
        return saved == ENOENT ? 0 : -1;
    }
    static const char *const names[] = {
        "package.eapp", "package.eapp.prev", "package.eapp.noprev",
        "manifest.json", "manifest.json.prev", "manifest.json.noprev",
    };
    int rc = 0;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (unlinkat(app_fd, names[i], 0) != 0 && errno != ENOENT) rc = -1;
    }
    close(app_fd);
    close(root_fd);
    return rc;
}
