/**
 * @file edge_fs_sync.c
 * @brief POSIX implementation of the edge_mgmt durability port.
 */

#include "edge_fs_sync.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int edge_fs_write_file_sync(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t written = fwrite(data, 1, len, f);
    int rc = fflush(f);
    if (rc == 0) rc = fsync(fileno(f));
    if (fclose(f) != 0) rc = -1;
    return (written == len && rc == 0) ? 0 : -1;
}

void edge_fs_fsync_parent(const char *path) {
    char dir[512];
    int n = snprintf(dir, sizeof(dir), "%s", path);
    if (n < 0 || (size_t)n >= sizeof(dir)) return;
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
    } else {
        snprintf(dir, sizeof(dir), ".");
    }
    int fd = open(dir, O_RDONLY | O_DIRECTORY);
    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
    }
}

int edge_fs_reopen_readonly(int fd) {
    char path[64];
    int n = snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;
    return open(path, O_RDONLY | O_CLOEXEC);
}

int edge_fs_mkdir_p(const char *path) {
    if (!path || path[0] == '\0') return -1;
    char dir[512];
    int n = snprintf(dir, sizeof(dir), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(dir)) return -1;
    size_t len = (size_t)n;
    while (len > 1 && dir[len - 1] == '/') dir[--len] = '\0';
    for (char *p = dir + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
    struct stat st;
    return (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : -1;
}
