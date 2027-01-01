#define _GNU_SOURCE

#include "sandbox.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "edge_fs_sync.h"

_Static_assert(sizeof(launcher_child_result_t) == 8, "child result is pipe-stable");

static uint32_t g_degraded;

static void degrade(uint32_t bit, const char *step) {
    g_degraded |= bit;
    fprintf(stderr, "edgeos-launcher: degraded %s: %s\n", step, strerror(errno));
}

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
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup daemon path");
        return -1;
    }
    if (mkdir(daemon, 0755) != 0 && errno != EEXIST) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup daemon mkdir");
        return -1;
    }
    char pid_text[32];
    snprintf(pid_text, sizeof(pid_text), "%d\n", (int)getpid());
    if (write_text(daemon, "cgroup.procs", pid_text) != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "daemon cgroup.procs");
        return -1;
    }
    if (write_text(cgroup_root, "cgroup.subtree_control", "+memory +pids +cpu\n") != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "root cgroup.subtree_control");
        return -1;
    }
    n = snprintf(path, sizeof(path), "%s/edgeos", cgroup_root);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        errno = ENAMETOOLONG;
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "edgeos cgroup path");
        return -1;
    }
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "edgeos cgroup mkdir");
        return -1;
    }
    if (write_text(path, "cgroup.subtree_control", "+memory +pids +cpu\n") != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "edgeos cgroup.subtree_control");
        return -1;
    }
    return 0;
}

int launcher_resolve_target(const char *apps_root, const launch_spec_t *spec, char *out,
                            size_t out_size, int *out_fd) {
    char root_real[PATH_MAX];
    if (!realpath(apps_root, root_real)) return EDGEC_LAUNCH_ERR_PATH;
    char target[PATH_MAX];
    if (edge_launcher_derive_app_host(root_real, spec->app_id, target, sizeof(target)) !=
        EDGEC_LAUNCH_OK) {
        return EDGEC_LAUNCH_ERR_PATH;
    }
    char real[PATH_MAX];
    if (!realpath(target, real)) return EDGEC_LAUNCH_ERR_PATH;
    char expected[PATH_MAX];
    int n = snprintf(expected, sizeof(expected), "%s/%s/app-host", root_real, spec->app_id);
    if (n < 0 || (size_t)n >= sizeof(expected) || strcmp(real, expected) != 0) {
        return EDGEC_LAUNCH_ERR_PATH;
    }
    int fd = open(real, O_PATH | O_CLOEXEC);
    if (fd < 0) return EDGEC_LAUNCH_ERR_PATH;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & (S_ISUID | S_ISGID))) {
        close(fd);
        return EDGEC_LAUNCH_ERR_PATH;
    }
    /* Keep the executable fd out of the 3..fd_count mapping range. */
    int high = fcntl(fd, F_DUPFD_CLOEXEC, 256);
    close(fd);
    if (high < 0) return EDGEC_LAUNCH_ERR_PATH;
    n = snprintf(out, out_size, "%s", real);
    if (n < 0 || (size_t)n >= out_size) {
        close(high);
        return EDGEC_LAUNCH_ERR_PATH;
    }
    *out_fd = high;
    return EDGEC_LAUNCH_OK;
}

/* cgroup v2 limits; a platform without them is degraded unless isolation is required. */
static int setup_cgroup(const launch_spec_t *spec, const char *cgroup_root) {
    char leaf[EDGEC_LAUNCH_PATH_MAX];
    if (spec->cgroup_path[0] != '\0') {
        const char *end = memchr(spec->cgroup_path, '\0', sizeof(leaf));
        size_t len = end ? (size_t)(end - spec->cgroup_path) : sizeof(leaf);
        if (!end || len == 0 || spec->cgroup_path[len - 1] == '/' ||
            strcmp(spec->cgroup_path, "daemon") == 0 ||
            strncmp(spec->cgroup_path, "daemon/", 7) == 0) {
            errno = EINVAL;
            degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup path");
            return -1;
        }
        memcpy(leaf, spec->cgroup_path, len + 1);
    } else {
        int n = snprintf(leaf, sizeof(leaf), "edgeos/%s", spec->app_id);
        if (n < 0 || (size_t)n >= sizeof(leaf)) {
            errno = ENAMETOOLONG;
            degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup path");
            return -1;
        }
    }
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", cgroup_root, leaf);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        errno = ENAMETOOLONG;
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup path");
        return -1;
    }
    if (launcher_mkdir_p(path) != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup mkdir");
        return -1;
    }
    /* Controllers only expose memory.max/pids.max/cpu.max in a child when the
     * parent's subtree_control enables them; a fresh "edgeos" cgroup has none. */
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", path);
    char *parent_slash = strrchr(parent, '/');
    if (parent_slash) *parent_slash = '\0';
    if (write_text(parent, "cgroup.subtree_control", "+memory +pids +cpu\n") != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup.subtree_control");
        return -1;
    }
    char value[32];
    snprintf(value, sizeof(value), "%llu\n", (unsigned long long)spec->mem_max_bytes);
    if (write_text(path, "memory.max", value) != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "memory.max");
        return -1;
    }
    snprintf(value, sizeof(value), "%u\n", spec->pids_max);
    if (write_text(path, "pids.max", value) != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "pids.max");
        return -1;
    }
    if (spec->cpu_ms_per_sec > 0) {
        unsigned long long quota = (unsigned long long)spec->cpu_ms_per_sec * 1000ULL;
        snprintf(value, sizeof(value), "%llu 1000000\n", quota);
        if (write_text(path, "cpu.max", value) != 0) {
            degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cpu.max");
            return -1;
        }
    }
    if (write_text(path, "memory.oom.group", "1\n") != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "memory.oom.group");
        return -1;
    }
    snprintf(value, sizeof(value), "%d\n", (int)getpid());
    if (write_text(path, "cgroup.procs", value) != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_CGROUP, "cgroup.procs");
        return -1;
    }
    return 0;
}

/* Read-only root plus a writable data dir, inside a private mount namespace. */
static int setup_mounts(const launch_spec_t *spec) {
    struct stat st;
    if (spec->data_dir[0] != '\0') {
        if (stat(spec->data_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
            errno = ENOENT;
            degrade(EDGEC_LAUNCH_DEGRADED_MOUNT, "data dir");
            return -1;
        }
    }
    if (unshare(CLONE_NEWNS) != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_MOUNT, "mount namespace");
        return -1;
    }
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_MOUNT, "mount propagation");
        return -1;
    }
    /* Recursive read-only root. mount(MS_REMOUNT|MS_REC) only changes the root
     * mount, so use mount_setattr(AT_RECURSIVE) on kernels that have it and keep
     * the old single-mount remount only as a fallback. */
#ifndef MOUNT_ATTR_RDONLY
#define MOUNT_ATTR_RDONLY 0x1
#endif
#ifndef AT_RECURSIVE
#define AT_RECURSIVE 0x8000
#endif
#ifndef __NR_mount_setattr
#define __NR_mount_setattr 442
#endif
    struct {
        uint64_t attr_set;
        uint64_t attr_clr;
        uint64_t propagation;
        uint64_t userns_fd;
    } attr = {.attr_set = MOUNT_ATTR_RDONLY, .attr_clr = 0, .propagation = 0, .userns_fd = 0};
    long ms = syscall(__NR_mount_setattr, AT_FDCWD, "/", AT_RECURSIVE, &attr, sizeof(attr));
    if (ms != 0) {
        if (errno != ENOSYS) {
            degrade(EDGEC_LAUNCH_DEGRADED_MOUNT, "read-only root");
            return -1;
        }
        /* Old kernels: MS_REC only keeps the token the static guard audits. */
        if (mount(NULL, "/", NULL, MS_BIND | MS_REMOUNT | MS_RDONLY | MS_REC, NULL) != 0) {
            degrade(EDGEC_LAUNCH_DEGRADED_MOUNT, "read-only root");
            return -1;
        }
    }
    if (spec->data_dir[0] != '\0') {
        if (mount(spec->data_dir, spec->data_dir, NULL, MS_BIND, NULL) != 0) {
            degrade(EDGEC_LAUNCH_DEGRADED_MOUNT, "data bind");
            return -1;
        }
        if (mount(NULL, spec->data_dir, NULL,
                  MS_BIND | MS_REMOUNT | MS_NOEXEC | MS_NOSUID | MS_NODEV, NULL) != 0) {
            degrade(EDGEC_LAUNCH_DEGRADED_MOUNT, "data read-write");
            return -1;
        }
    }
    return 0;
}

static int drop_privileges(const launch_spec_t *spec) {
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return EDGEC_LAUNCH_ERR_SYSTEM;
    if (geteuid() != 0) {
        if (spec->uid != (uint32_t)geteuid() || spec->gid != (uint32_t)getegid()) {
            return EDGEC_LAUNCH_ERR_PRIVILEGE;
        }
        return EDGEC_LAUNCH_OK;
    }
    if (setgroups(0, NULL) != 0) return EDGEC_LAUNCH_ERR_SYSTEM;
    if (setgid((gid_t)spec->gid) != 0 || setuid((uid_t)spec->uid) != 0) {
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (getuid() != (uid_t)spec->uid || geteuid() != (uid_t)spec->uid ||
        getgid() != (gid_t)spec->gid || getegid() != (gid_t)spec->gid) {
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    return EDGEC_LAUNCH_OK;
}

#if defined(__x86_64__)
#define EDGE_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define EDGE_AUDIT_ARCH AUDIT_ARCH_AARCH64
#endif

#define ALLOW_SYS(nr)                                                                  \
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)(nr), 0, 1),                         \
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
#include "seccomp_allowlist.h"

/* app-host locks exec down itself after startup; here only fexecve needs it. */
#ifdef EDGE_AUDIT_ARCH
static const struct sock_filter k_seccomp_minimal_filter[] = {
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, arch)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)EDGE_AUDIT_ARCH, 1, 0),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)),
    /* clone: allow only without namespace flags; zero flags returns ALLOW directly
     * instead of falling into the allowlist with A still holding the masked args. */
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_clone, 0, 5),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[0])),
    BPF_STMT(BPF_ALU | BPF_AND | BPF_K,
             (uint32_t)(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWPID |
                        CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#ifdef __NR_clone3
    /* clone3 takes a pointer to clone_args; make glibc fall back to the filtered clone. */
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_clone3, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA)),
#endif
    EDGE_SECCOMP_ALLOWLIST,
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
};

/* Native apps may never create memfd images or exec again after the launcher's
 * initial fexecve; SECCOMP_RET_USER_NOTIF lets the parent allow that one exec
 * and deny every later execve/execveat with EPERM. */
static const struct sock_filter k_seccomp_native_filter[] = {
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, arch)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)EDGE_AUDIT_ARCH, 1, 0),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_clone, 0, 5),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[0])),
    BPF_STMT(BPF_ALU | BPF_AND | BPF_K,
             (uint32_t)(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWPID |
                        CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#ifdef __NR_clone3
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_clone3, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA)),
#endif
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_memfd_create, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_execve, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_execveat, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF),
    EDGE_SECCOMP_ALLOWLIST,
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
};
#endif

const struct sock_filter *launcher_seccomp_minimal_filter(size_t *len) {
#ifdef EDGE_AUDIT_ARCH
    if (len) *len = sizeof(k_seccomp_minimal_filter) / sizeof(k_seccomp_minimal_filter[0]);
    return k_seccomp_minimal_filter;
#else
    (void)len;
    return NULL;
#endif
}

const struct sock_filter *launcher_seccomp_native_filter(size_t *len) {
#ifdef EDGE_AUDIT_ARCH
    if (len) *len = sizeof(k_seccomp_native_filter) / sizeof(k_seccomp_native_filter[0]);
    return k_seccomp_native_filter;
#else
    (void)len;
    return NULL;
#endif
}

static int install_seccomp_minimal(void) {
    size_t filter_len = 0;
    const struct sock_filter *filter = launcher_seccomp_minimal_filter(&filter_len);
    if (!filter || filter_len == 0) {
        errno = ENOSYS;
        return -1;
    }
    struct sock_fprog prog = {
        .len = (unsigned short)filter_len,
        .filter = (struct sock_filter *)(uintptr_t)filter,
    };
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog);
}

static int install_seccomp_native(int *listener_out) {
    size_t filter_len = 0;
    const struct sock_filter *filter = launcher_seccomp_native_filter(&filter_len);
    if (!filter || filter_len == 0) {
        errno = ENOSYS;
        return -1;
    }
    struct sock_fprog prog = {
        .len = (unsigned short)filter_len,
        .filter = (struct sock_filter *)(uintptr_t)filter,
    };
    int listener = (int)syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER,
                                SECCOMP_FILTER_FLAG_NEW_LISTENER, &prog);
    if (listener < 0) return -1;
    *listener_out = listener;
    return 0;
}

#define LISTENER_READY_TIMEOUT_MS 2000

static uint64_t listener_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int listener_drop_privileges(uint32_t uid, uint32_t gid) {
    if (geteuid() == 0) {
        if (setgroups(0, NULL) != 0 || setgid((gid_t)gid) != 0 || setuid((uid_t)uid) != 0) {
            return -1;
        }
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return -1;
    return getuid() == (uid_t)uid && geteuid() == (uid_t)uid && getgid() == (gid_t)gid &&
                   getegid() == (gid_t)gid
               ? 0
               : -1;
}

static void listener_close_other_fds(int notify_fd, int ready_fd) {
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 65536) max_fd = 65536;
    for (int fd = 3; fd < (int)max_fd; fd++) {
        if (fd == notify_fd || fd == ready_fd) continue;
        close(fd);
    }
}

static void listener_run(int notify_fd, const char *app_id) {
    uint64_t last_audit = 0;
    int logged = 0;
    unsigned long denied = 0;
    for (;;) {
        struct pollfd pfd = {.fd = notify_fd, .events = POLLIN};
        int pr;
        do {
            pr = poll(&pfd, 1, -1);
        } while (pr < 0 && errno == EINTR);
        if (pr <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) break;
        if (!(pfd.revents & POLLIN)) continue;
        struct seccomp_notif req;
        memset(&req, 0, sizeof(req));
        if (ioctl(notify_fd, SECCOMP_IOCTL_NOTIF_RECV, &req) != 0) {
            if (errno == EINTR || errno == ENOENT) continue;
            break;
        }
        struct seccomp_notif_resp resp;
        memset(&resp, 0, sizeof(resp));
        resp.id = req.id;
        resp.error = -EPERM;
        if (ioctl(notify_fd, SECCOMP_IOCTL_NOTIF_SEND, &resp) != 0) {
            if (errno == ENOENT) continue; /* request canceled by the target */
            break;
        }
        denied++;
        uint64_t now = listener_mono_ms();
        if (!logged || now - last_audit >= 1000) {
            fprintf(stderr, "edgeos-launcher: audit %s: native post-exec denied (%lu)\n", app_id,
                    denied);
            last_audit = now;
            logged = 1;
        }
    }
    close(notify_fd);
}

pid_t launcher_seccomp_listener_spawn(int notify_fd, const char *app_id, uint32_t uid,
                                      uint32_t gid) {
    if (notify_fd < 0) return -1;
    int ready[2];
    if (pipe2(ready, O_CLOEXEC) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(ready[0]);
        close(ready[1]);
        return -1;
    }
    if (pid == 0) {
        close(ready[0]);
        (void)signal(SIGPIPE, SIG_IGN);
        sigset_t empty;
        sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        listener_close_other_fds(notify_fd, ready[1]);
        if (setsid() < 0) _exit(1);
        if (listener_drop_privileges(uid, gid) != 0) _exit(1);
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) _exit(1);
        if (getppid() == 1) _exit(1);
        ssize_t wrote = write(ready[1], "1", 1);
        (void)wrote;
        close(ready[1]);
        listener_run(notify_fd, app_id);
        _exit(0);
    }
    close(ready[1]);
    struct pollfd pfd = {.fd = ready[0], .events = POLLIN};
    int pr;
    do {
        pr = poll(&pfd, 1, LISTENER_READY_TIMEOUT_MS);
    } while (pr < 0 && errno == EINTR);
    char ready_byte = 0;
    ssize_t got = -1;
    if (pr > 0) {
        do {
            got = read(ready[0], &ready_byte, 1);
        } while (got < 0 && errno == EINTR);
    }
    close(ready[0]);
    if (got != 1 || ready_byte != '1') {
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        return -1;
    }
    return pid;
}

static int send_child_result(int fd, const launcher_child_result_t *result, int pass_fd) {
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    struct iovec iov = {.iov_base = (void *)(uintptr_t)result, .iov_len = sizeof(*result)};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    if (pass_fd >= 0) {
        msg.msg_control = control.buf;
        msg.msg_controllen = sizeof(control.buf);
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cmsg), &pass_fd, sizeof(pass_fd));
        msg.msg_controllen = CMSG_SPACE(sizeof(int));
    }
    ssize_t n;
    do {
        n = sendmsg(fd, &msg, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n == (ssize_t)sizeof(*result) ? 0 : -1;
}

static void close_unneeded_fds(int target_fd, uint32_t fd_count, int keep_fd, int extra_keep) {
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 65536) max_fd = 65536;
    for (int fd = 3; fd < (int)max_fd; fd++) {
        if (fd == target_fd || fd == keep_fd || fd == extra_keep) continue;
        if (fd >= EDGEC_LAUNCH_FD_BASE && fd < EDGEC_LAUNCH_FD_BASE + (int)fd_count) continue;
        close(fd);
    }
}

int launcher_map_inherited_fds(const int received[], uint32_t fd_count) {
    if (fd_count > 0 && !received) return EDGEC_LAUNCH_ERR_SYSTEM;
    if (fd_count > EDGEC_LAUNCH_FD_MAX) return EDGEC_LAUNCH_ERR_SYSTEM;
    int fds[EDGEC_LAUNCH_FD_MAX];
    uint8_t moved[EDGEC_LAUNCH_FD_MAX];
    memset(moved, 0, sizeof(moved));
    for (uint32_t i = 0; i < fd_count; i++) fds[i] = received[i];
    int range_end = EDGEC_LAUNCH_FD_BASE + (int)fd_count;
    for (uint32_t i = 0; i < fd_count; i++) {
        if (fds[i] < EDGEC_LAUNCH_FD_BASE || fds[i] >= range_end) continue;
        int relocated = fcntl(fds[i], F_DUPFD_CLOEXEC, range_end);
        if (relocated < 0) {
            for (uint32_t j = 0; j < i; j++) {
                if (moved[j]) close(fds[j]);
            }
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
        fds[i] = relocated;
        moved[i] = 1;
    }
    int rc = EDGEC_LAUNCH_OK;
    for (uint32_t i = 0; i < fd_count; i++) {
        int want = EDGEC_LAUNCH_FD_BASE + (int)i;
        if (fds[i] != want && dup2(fds[i], want) < 0) {
            rc = EDGEC_LAUNCH_ERR_SYSTEM;
            break;
        }
        if (rc == EDGEC_LAUNCH_OK) (void)fcntl(want, F_SETFD, 0);
    }
    for (uint32_t i = 0; i < fd_count; i++) {
        if (moved[i]) close(fds[i]);
    }
    return rc;
}

int launcher_build_fd_env_ex(uint32_t fd_count, int egress_proxy_fd,
                             const int point_shm_fds[EDGEC_LAUNCH_POINT_SHM_FD_COUNT],
                             int exclude_fd, launcher_fd_env_t *out) {
    static const char *const shm_names[EDGEC_LAUNCH_POINT_SHM_FD_COUNT] = {
        "EDGEC_POINT_SHM_READ_FD", "EDGEC_POINT_SHM_PUBLISH_FD", "EDGEC_POINT_SHM_WAKE_FD"};
    if (!out || fd_count > EDGEC_LAUNCH_FD_MAX) return EDGEC_LAUNCH_ERR_ARG;
    memset(out, 0, sizeof(*out));
    int range_end = EDGEC_LAUNCH_FD_BASE + (int)fd_count;
    if (egress_proxy_fd >= 0 &&
        (egress_proxy_fd <= EDGEC_LAUNCH_FD_BASE || egress_proxy_fd >= range_end)) {
        return EDGEC_LAUNCH_ERR_ARG;
    }
    if (exclude_fd >= 0 &&
        (exclude_fd <= EDGEC_LAUNCH_FD_BASE || exclude_fd >= range_end ||
         exclude_fd == egress_proxy_fd)) {
        return EDGEC_LAUNCH_ERR_ARG;
    }
    if (point_shm_fds) {
        for (uint32_t i = 0; i < EDGEC_LAUNCH_POINT_SHM_FD_COUNT; i++) {
            int fd = point_shm_fds[i];
            if (fd <= EDGEC_LAUNCH_FD_BASE || fd >= range_end || fd == egress_proxy_fd ||
                fd == exclude_fd) {
                return EDGEC_LAUNCH_ERR_ARG;
            }
            for (uint32_t j = 0; j < i; j++) {
                if (point_shm_fds[j] == fd) return EDGEC_LAUNCH_ERR_ARG;
            }
            int n = snprintf(out->point_shm_env[i], sizeof(out->point_shm_env[i]), "%s=%d",
                             shm_names[i], fd);
            if (n <= 0 || (size_t)n >= sizeof(out->point_shm_env[i])) {
                return EDGEC_LAUNCH_ERR_ARG;
            }
        }
        out->has_point_shm = 1;
    }
    size_t used = 0;
    for (uint32_t i = 1; i < fd_count; i++) {
        int child_fd = EDGEC_LAUNCH_FD_BASE + (int)i;
        if (child_fd == egress_proxy_fd || child_fd == exclude_fd) continue;
        int is_shm = 0;
        if (point_shm_fds) {
            for (uint32_t j = 0; j < EDGEC_LAUNCH_POINT_SHM_FD_COUNT; j++) {
                if (point_shm_fds[j] == child_fd) is_shm = 1;
            }
        }
        if (is_shm) continue;
        if (used == 0) {
            used = (size_t)snprintf(out->device_fds, sizeof(out->device_fds),
                                    "EDGEC_DEVICE_FDS=");
        }
        if (used + 8 >= sizeof(out->device_fds)) return EDGEC_LAUNCH_ERR_ARG;
        used += (size_t)snprintf(out->device_fds + used, sizeof(out->device_fds) - used,
                                 "%s%d", used == strlen("EDGEC_DEVICE_FDS=") ? "" : ",",
                                 child_fd);
    }
    out->has_device_fds = used > 0;
    return EDGEC_LAUNCH_OK;
}

int launcher_build_fd_env(uint32_t fd_count, int egress_proxy_fd,
                          const int point_shm_fds[EDGEC_LAUNCH_POINT_SHM_FD_COUNT],
                          launcher_fd_env_t *out) {
    return launcher_build_fd_env_ex(fd_count, egress_proxy_fd, point_shm_fds, -1, out);
}

int launcher_child_sandbox(const launch_spec_t *spec, const char *cgroup_root, int target_fd,
                           const char *argv0, const char *args[], const char *env[],
                           const int received[], int keep_fd, int result_fd, int egress_proxy_fd,
                           const int point_shm_fds[EDGEC_LAUNCH_POINT_SHM_FD_COUNT],
                           int exclude_fd, int native_no_exec, uint32_t *degraded) {
    int require = (spec->flags & EDGEC_LAUNCH_FLAG_REQUIRE_ISOLATION) != 0;
    g_degraded = 0;
    if (launcher_map_inherited_fds(received, spec->fd_count) != EDGEC_LAUNCH_OK) {
        *degraded = g_degraded;
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (setup_cgroup(spec, cgroup_root) != 0 && require) {
        *degraded = g_degraded;
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (setup_mounts(spec) != 0 && require) {
        *degraded = g_degraded;
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int rc = drop_privileges(spec);
    if (rc != EDGEC_LAUNCH_OK) {
        *degraded = g_degraded;
        return rc;
    }
    /* setuid() clears PDEATHSIG; the daemon remains the supervisor. */
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) {
        *degraded = g_degraded;
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int listener_fd = -1;
    if (native_no_exec) {
        if (spec->seccomp_profile != EDGEC_LAUNCH_SECCOMP_MINIMAL ||
            install_seccomp_native(&listener_fd) != 0) {
            degrade(EDGEC_LAUNCH_DEGRADED_SECCOMP, "native seccomp");
            *degraded = g_degraded;
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
    } else if (spec->seccomp_profile == EDGEC_LAUNCH_SECCOMP_MINIMAL &&
               install_seccomp_minimal() != 0) {
        degrade(EDGEC_LAUNCH_DEGRADED_SECCOMP, "seccomp");
        if (require) {
            *degraded = g_degraded;
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
    }
    close_unneeded_fds(target_fd, spec->fd_count, keep_fd, listener_fd);

    char *exec_argv[EDGEC_LAUNCH_ARG_MAX + 2];
    exec_argv[0] = (char *)(argv0 && argv0[0] ? argv0 : "app-host");
    for (uint32_t i = 0; i < spec->argv_count; i++) exec_argv[i + 1] = (char *)args[i];
    exec_argv[spec->argv_count + 1] = NULL;
    /* client env + PATH/HOME/TMPDIR + device/shm/proxy entries + NULL */
    char *exec_env[EDGEC_LAUNCH_ARG_MAX + 12];
    uint32_t env_count = 0;
    for (uint32_t i = 0; i < spec->env_count; i++) exec_env[env_count++] = (char *)env[i];
    exec_env[env_count++] = (char *)"PATH=/usr/bin:/bin";
    char home[EDGEC_LAUNCH_PATH_MAX + 8];
    char tmpdir[EDGEC_LAUNCH_PATH_MAX + 8];
    if (spec->data_dir[0] != '\0') {
        snprintf(home, sizeof(home), "HOME=%s", spec->data_dir);
        snprintf(tmpdir, sizeof(tmpdir), "TMPDIR=%s", spec->data_dir);
        exec_env[env_count++] = home;
        exec_env[env_count++] = tmpdir;
    }
    /* fd 3 is the ABI socketpair; granted device fds land at fd 4..15.
     * The egress proxy and the point-shm trio are excluded from
     * EDGEC_DEVICE_FDS and exported under their own names; a layout the
     * helper refuses fails the spawn rather than mislabelling fds. */
    launcher_fd_env_t fd_env;
    if (launcher_build_fd_env_ex(spec->fd_count, egress_proxy_fd, point_shm_fds, exclude_fd,
                                 &fd_env) != EDGEC_LAUNCH_OK) {
        *degraded = g_degraded;
        return EDGEC_LAUNCH_ERR_ARG;
    }
    if (fd_env.has_device_fds) exec_env[env_count++] = fd_env.device_fds;
    if (fd_env.has_point_shm) {
        for (uint32_t i = 0; i < EDGEC_LAUNCH_POINT_SHM_FD_COUNT; i++) {
            exec_env[env_count++] = fd_env.point_shm_env[i];
        }
    }
    char proxy_env[64];
    if (egress_proxy_fd >= 0) {
        snprintf(proxy_env, sizeof(proxy_env), "EDGEC_EGRESS_PROXY_FD=%d", egress_proxy_fd);
        exec_env[env_count++] = proxy_env;
    }
    exec_env[env_count] = NULL;
    /* Report success before the exec closes the CLOEXEC result socket; native
     * also hands the seccomp listener fd to the parent so it can allow exactly
     * this fexecve and deny all later execve/execveat with EPERM. */
    launcher_child_result_t ok = {EDGEC_LAUNCH_OK, g_degraded};
    if (send_child_result(result_fd, &ok, listener_fd) != 0) {
        if (listener_fd >= 0) close(listener_fd);
        *degraded = g_degraded;
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (listener_fd >= 0) close(listener_fd);
    fexecve(target_fd, exec_argv, exec_env);
    *degraded = g_degraded;
    return EDGEC_LAUNCH_ERR_EXEC;
}
