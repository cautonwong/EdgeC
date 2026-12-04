#define _GNU_SOURCE

#include "edge_atomic_write.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int write_all(int fd, const void *data, size_t len) {
    const unsigned char *p = data;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int sync_parent_dir(const char *path) {
    size_t len = strlen(path);
    char *dir = malloc(len + 1);
    if (!dir) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(dir, path, len + 1);
    char *slash = strrchr(dir, '/');
    if (!slash) {
        dir[0] = '.';
        dir[1] = '\0';
    } else if (slash == dir) {
        dir[1] = '\0';
    } else {
        *slash = '\0';
    }
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(dir);
    if (fd < 0) return -1;
    int rc = fsync(fd);
    int saved = errno;
    close(fd);
    errno = saved;
    return rc;
}

int edge_atomic_write_file(const char *path, const void *data, size_t len, unsigned mode) {
    if (!path || !path[0] || (!data && len > 0) || len > (size_t)1 << 30) {
        errno = EINVAL;
        return -1;
    }
    size_t path_len = strlen(path);
    char *tmp = malloc(path_len + 32);
    if (!tmp) {
        errno = ENOMEM;
        return -1;
    }
    int n = snprintf(tmp, path_len + 32, "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= path_len + 32) {
        free(tmp);
        errno = ENAMETOOLONG;
        return -1;
    }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        int saved = errno;
        free(tmp);
        errno = saved;
        return -1;
    }

    int rc = -1;
    if (write_all(fd, data, len) == 0 && fchmod(fd, (mode_t)mode) == 0 && fsync(fd) == 0) {
        rc = 0;
    }
    int saved = errno;
    close(fd);
    if (rc == 0) {
        if (rename(tmp, path) != 0) {
            rc = -1;
        } else if (sync_parent_dir(path) != 0) {
            rc = -1;
        }
    }
    if (rc != 0) {
        saved = errno;
        unlink(tmp);
        errno = saved;
    }
    free(tmp);
    return rc;
}
