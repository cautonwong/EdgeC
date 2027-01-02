#define _GNU_SOURCE

#include "cgroup_delegate.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "edge_fs_sync.h"

static int write_text(const char *dir, const char *file, const char *text) {
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, file);
    if (n < 0 || (size_t)n >= sizeof(path)) return -1;
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    size_t len = strlen(text);
    ssize_t wrote = write(fd, text, len);
    int saved = errno;
    close(fd);
    errno = saved;
    return wrote == (ssize_t)len ? 0 : -1;
}

int launcher_mkdir_p(const char *path) {
    return edge_fs_mkdir_p(path);
}

/* systemd Delegate=yes places the launcher in the unit cgroup, where enabling a
 * child controller hits the no-internal-process rule (EBUSY). Move the launcher
 * into <root>/daemon, then enable controllers top-down. */
int launcher_cgroup_delegate(const char *cgroup_root) {
    if (!cgroup_root || cgroup_root[0] == '\0') return 0;
    char path[PATH_MAX];
    struct stat st;
    int n = snprintf(path, sizeof(path), "%s/cgroup.procs", cgroup_root);
    if (n < 0 || (size_t)n >= sizeof(path) || stat(path, &st) != 0) return 0;
    n = snprintf(path, sizeof(path), "%s/cgroup.subtree_control", cgroup_root);
    if (n < 0 || (size_t)n >= sizeof(path) || stat(path, &st) != 0) return 0;

    char daemon[PATH_MAX];
    n = snprintf(daemon, sizeof(daemon), "%s/daemon", cgroup_root);
    if (n < 0 || (size_t)n >= sizeof(daemon)) {
        errno = ENAMETOOLONG;
        fprintf(stderr, "edgeos-launcher: degraded cgroup daemon path: %s\n", strerror(errno));
        return -1;
    }
    if (mkdir(daemon, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "edgeos-launcher: degraded cgroup daemon mkdir: %s\n", strerror(errno));
        return -1;
    }
    char pid_text[32];
    snprintf(pid_text, sizeof(pid_text), "%d\n", (int)getpid());
    if (write_text(daemon, "cgroup.procs", pid_text) != 0) {
        fprintf(stderr, "edgeos-launcher: degraded daemon cgroup.procs: %s\n", strerror(errno));
        return -1;
    }
    if (write_text(cgroup_root, "cgroup.subtree_control", "+memory +pids +cpu\n") != 0) {
        fprintf(stderr, "edgeos-launcher: degraded root cgroup.subtree_control: %s\n",
                strerror(errno));
        return -1;
    }
    n = snprintf(path, sizeof(path), "%s/edgeos", cgroup_root);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        errno = ENAMETOOLONG;
        fprintf(stderr, "edgeos-launcher: degraded edgeos cgroup path: %s\n", strerror(errno));
        return -1;
    }
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "edgeos-launcher: degraded edgeos cgroup mkdir: %s\n", strerror(errno));
        return -1;
    }
    if (write_text(path, "cgroup.subtree_control", "+memory +pids +cpu\n") != 0) {
        fprintf(stderr, "edgeos-launcher: degraded edgeos cgroup.subtree_control: %s\n",
                strerror(errno));
        return -1;
    }
    return 0;
}
