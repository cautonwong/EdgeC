#define _GNU_SOURCE

#include "helper_request.h"
#include "helper_payload.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "cgroup_delegate.h"
#include "eapp_verify.h"
#include "edge_sd_notify.h"
#include "edgeos/app_manifest.h"
#include "egress_broker.h"
#include "sandbox.h"

#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#endif
#ifndef F_GET_SEALS
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE 0x0008
#endif
#ifndef F_SEAL_FULL
#define F_SEAL_FULL (F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE)
#endif

#define HELPER_CONN_MAX 64
#define HELPER_DATA_ROOT_MAX 8
#define HELPER_MAX_PAYLOAD (16u * 1024u * 1024u)
#define KILL_GRACE_MS 2000
#define SPAWN_TIMEOUT_MS 5000
#define WATCHDOG_INTERVAL_MS 5000

typedef struct {
    int fd;
    int bound_slot;
    int spawned;
} helper_conn_t;

typedef struct {
    int used;
    int conn_idx;
    pid_t pid;
    pid_t broker_pid;
    pid_t listener_pid;
    char app_id[HELPER_APP_ID_MAX];
    char data_dir[HELPER_PATH_MAX];
    char cgroup_leaf[HELPER_PATH_MAX];
    uint32_t uid;
    uint32_t gid;
    uint64_t kill_deadline_ms;
} helper_slot_t;

static const char *g_socket_path = "/run/edgeos-helper/helper.sock";
static int g_socket_created;
static uid_t g_allowed_uid;
static int g_have_allowed_uid;
static int g_require_root;
static const char *g_apps_root = "/var/edgeos/apps";
static const char *g_data_roots[HELPER_DATA_ROOT_MAX];
static size_t g_data_root_count;
static const char *g_cgroup_root = "/sys/fs/cgroup";
static char g_egress_allow[1024];
static int g_allow_egress_loopback;
static int g_allow_sidecar_experimental;
static int g_listen_fd = -1;
static int g_signal_fd = -1;
static volatile sig_atomic_t g_terminate;
static helper_conn_t g_conns[HELPER_CONN_MAX];
static helper_slot_t g_slots[HELPER_MAX_APPS];
static uint8_t g_rx[HELPER_WIRE_MAX] __attribute__((aligned(16)));
static eapp_manifest_info_t g_spawn_manifest;

static uint64_t mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void log_msg(const char *text, const char *detail) {
    fprintf(stderr, "edgeos-launcher-helper: %s%s%s\n", text, detail ? ": " : "",
            detail ? detail : "");
}

static void close_fds(int fds[], size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (fds[i] >= 0) {
            close(fds[i]);
            fds[i] = -1;
        }
    }
}

/* ---- helper socket ------------------------------------------------------ */

static int open_listen_socket(const char *path) {
    char dir[PATH_MAX];
    int n = snprintf(dir, sizeof(dir), "%s", path);
    if (n < 0 || (size_t)n >= sizeof(dir)) return -1;
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (launcher_mkdir_p(dir) != 0) return -1;
    }
    struct stat st;
    if (lstat(path, &st) == 0 && !S_ISSOCK(st.st_mode)) return -1;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    char tmp[PATH_MAX];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (tn < 0 || (size_t)tn >= sizeof(tmp)) {
        close(fd);
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t len = strlen(tmp);
    if (len >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    memcpy(addr.sun_path, tmp, len + 1);
    unlink(tmp);
    mode_t old_umask = umask(0177);
    int bind_rc = bind(fd, (struct sockaddr *)&addr,
                       (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len + 1));
    umask(old_umask);
    if (bind_rc != 0) {
        int saved = errno;
        close(fd);
        unlink(tmp);
        errno = saved;
        return -1;
    }
    struct group *group = getgrnam("edge-launcher");
    if (geteuid() == 0 && group) {
        if (chown(tmp, 0, group->gr_gid) != 0 || chmod(tmp, 0660) != 0) {
            int saved = errno;
            close(fd);
            unlink(tmp);
            errno = saved;
            return -1;
        }
    } else if (geteuid() == 0 && g_have_allowed_uid) {
        if (chown(tmp, g_allowed_uid, (gid_t)-1) != 0 || chmod(tmp, 0600) != 0) {
            int saved = errno;
            close(fd);
            unlink(tmp);
            errno = saved;
            return -1;
        }
    }
    if (listen(fd, 16) != 0) {
        int saved = errno;
        close(fd);
        unlink(tmp);
        errno = saved;
        return -1;
    }
    if (rename(tmp, path) != 0) {
        int saved = errno;
        close(fd);
        unlink(tmp);
        errno = saved;
        return -1;
    }
    g_socket_created = 1;
    return fd;
}

static int setup_signals(void) {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) return -1;
    return signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
}

/* ---- data_dir anchoring and usage --------------------------------------- */

static int open_data_dir_anchored(const char *data_dir, const char *app_id) {
    if (!app_id || !app_id[0] || !helper_data_dir_text_valid(data_dir)) return -1;
    const char *leaf = NULL;
    if (!helper_data_dir_under_any(data_dir, g_data_roots, g_data_root_count, &leaf)) return -1;
    if (!leaf || strcmp(leaf, app_id) != 0) return -1;
    for (size_t i = 0; i < g_data_root_count; i++) {
        const char *candidate = NULL;
        if (!helper_data_dir_match_root(data_dir, g_data_roots[i], &candidate)) continue;
        int root_fd = open(g_data_roots[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (root_fd < 0) return -1;
        int fd = openat(root_fd, candidate, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int saved = errno;
        close(root_fd);
        errno = saved;
        if (fd < 0) return -1;
        struct stat st;
        if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
            close(fd);
            return -1;
        }
        return fd;
    }
    return -1;
}

static int helper_prepare_data_dir(const char *data_dir, const char *app_id, uint32_t uid,
                                   uint32_t gid) {
    if (!data_dir || !data_dir[0]) return EDGEC_LAUNCH_OK;
    int fd = open_data_dir_anchored(data_dir, app_id);
    if (fd < 0) return EDGEC_LAUNCH_ERR_PRIVILEGE;
    if (fchmod(fd, 0700) != 0 || fchown(fd, (uid_t)uid, (gid_t)gid) != 0) {
        close(fd);
        return EDGEC_LAUNCH_ERR_PRIVILEGE;
    }
    struct stat after;
    int ok = fstat(fd, &after) == 0 && S_ISDIR(after.st_mode) && after.st_uid == (uid_t)uid &&
             after.st_gid == (gid_t)gid && (after.st_mode & 0777) == 0700;
    close(fd);
    return ok ? EDGEC_LAUNCH_OK : EDGEC_LAUNCH_ERR_PRIVILEGE;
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

static uint64_t sat_add_bytes(uint64_t a, uint64_t b) {
    return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

/* Fail closed: any symlink, readdir, fstatat, or openat error aborts the account. */
static int dir_usage_fd(int dir_fd, unsigned depth, uint64_t *out) {
    if (depth > 16) {
        close(dir_fd);
        return -1;
    }
    struct stat root_st;
    if (fstat(dir_fd, &root_st) != 0) {
        close(dir_fd);
        return -1;
    }
    DIR *dir = fdopendir(dir_fd);
    if (!dir) {
        close(dir_fd);
        return -1;
    }
    int dfd = dirfd(dir);
    uint64_t total = stat_entry_bytes(&root_st);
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
            if (errno == ENOENT) continue;
            rc = -1;
            break;
        }
        if (S_ISLNK(st.st_mode)) {
            rc = -1;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth >= 16) {
                rc = -1;
                break;
            }
            int child = openat(dfd, ent->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child < 0) {
                if (errno == ENOENT) continue;
                rc = -1;
                break;
            }
            uint64_t sub = 0;
            if (dir_usage_fd(child, depth + 1, &sub) != 0) {
                rc = -1;
                break;
            }
            total = sat_add_bytes(total, sub);
        } else {
            total = sat_add_bytes(total, stat_entry_bytes(&st));
        }
    }
    closedir(dir);
    if (rc != 0) return -1;
    *out = total;
    return 0;
}

static int helper_dir_usage(const char *data_dir, const char *app_id, uint64_t *out) {
    if (!data_dir || !data_dir[0]) {
        *out = 0;
        return 0;
    }
    int fd = open_data_dir_anchored(data_dir, app_id);
    if (fd < 0) return -1;
    return dir_usage_fd(fd, 0, out);
}

/* ---- high-level spawn from the helper side ------------------------------- */

static int receive_child_message(int fd, launcher_child_result_t *out, int *out_fd) {
    *out_fd = -1;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    struct iovec iov = {.iov_base = out, .iov_len = sizeof(*out)};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    ssize_t n;
    do {
        n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return -1;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
        size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
        size_t got = bytes / sizeof(int);
        for (size_t i = 0; i < got; i++) {
            int passed = 0;
            memcpy(&passed, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
            if (*out_fd < 0) *out_fd = passed;
            else close(passed);
        }
    }
    if (msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) {
        if (*out_fd >= 0) close(*out_fd);
        *out_fd = -1;
        return -1;
    }
    return (int)n;
}

static int allow_initial_native_exec(int listener_fd, pid_t pid) {
    struct pollfd pfd = {.fd = listener_fd, .events = POLLIN};
    int pr;
    do {
        pr = poll(&pfd, 1, SPAWN_TIMEOUT_MS);
    } while (pr < 0 && errno == EINTR);
    if (pr <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) ||
        !(pfd.revents & POLLIN)) {
        return -1;
    }
    struct seccomp_notif req;
    memset(&req, 0, sizeof(req));
    if (ioctl(listener_fd, SECCOMP_IOCTL_NOTIF_RECV, &req) != 0) return -1;
    struct seccomp_notif_resp resp;
    memset(&resp, 0, sizeof(resp));
    resp.id = req.id;
    if ((pid_t)req.pid != pid ||
        (req.data.nr != (int)__NR_execve && req.data.nr != (int)__NR_execveat)) {
        resp.error = -EPERM;
        (void)ioctl(listener_fd, SECCOMP_IOCTL_NOTIF_SEND, &resp);
        return -1;
    }
    resp.flags = SECCOMP_USER_NOTIF_FLAG_CONTINUE;
    if (ioctl(listener_fd, SECCOMP_IOCTL_NOTIF_SEND, &resp) != 0) return -1;
    return 0;
}

static int spawn_child(const launch_spec_t *spec, int target_fd, const char *argv0,
                       const char *const args[], const char *const env[], int egress_proxy_fd,
                       const int point_shm_fds[EDGEC_LAUNCH_POINT_SHM_FD_COUNT], int exclude_fd,
                       int native_no_exec, int work_fds[], size_t work_fd_count, int *out_pid,
                       pid_t *out_listener_pid, uint32_t *out_degraded) {
    if (out_listener_pid) *out_listener_pid = 0;
    int result_sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, result_sv) != 0) {
        close_fds(work_fds, work_fd_count);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int high_result = fcntl(result_sv[1], F_DUPFD_CLOEXEC, 256);
    if (high_result < 0) {
        close(result_sv[0]);
        close(result_sv[1]);
        close_fds(work_fds, work_fd_count);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    close(result_sv[1]);
    result_sv[1] = high_result;
    pid_t pid = fork();
    if (pid < 0) {
        close(result_sv[0]);
        close(result_sv[1]);
        close_fds(work_fds, work_fd_count);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (pid == 0) {
        close(result_sv[0]);
        (void)prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (setsid() < 0) {
            launcher_child_result_t result = {EDGEC_LAUNCH_ERR_SYSTEM, 0};
            ssize_t wrote = write(result_sv[1], &result, sizeof(result));
            (void)wrote;
            _exit(127);
        }
        sigset_t empty;
        sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        struct sigaction dfl;
        memset(&dfl, 0, sizeof(dfl));
        dfl.sa_handler = SIG_DFL;
        (void)sigaction(SIGCHLD, &dfl, NULL);
        (void)sigaction(SIGTERM, &dfl, NULL);
        (void)sigaction(SIGINT, &dfl, NULL);
        uint32_t degraded = 0;
        launcher_child_result_t result;
        result.error = launcher_child_sandbox(spec, g_cgroup_root, target_fd, argv0, args, env,
                                              work_fds, result_sv[1], result_sv[1],
                                              egress_proxy_fd, point_shm_fds, exclude_fd,
                                              native_no_exec, &degraded);
        result.degraded = degraded;
        ssize_t wrote = write(result_sv[1], &result, sizeof(result));
        (void)wrote;
        _exit(127);
    }
    close(result_sv[1]);
    close_fds(work_fds, work_fd_count);
    struct pollfd pfd = {.fd = result_sv[0], .events = POLLIN};
    int pr = poll(&pfd, 1, SPAWN_TIMEOUT_MS);
    launcher_child_result_t result = {EDGEC_LAUNCH_ERR_SYSTEM, 0};
    int listener_fd = -1;
    ssize_t n = -1;
    if (pr > 0) n = receive_child_message(result_sv[0], &result, &listener_fd);
    if (pr == 0) {
        close(result_sv[0]);
        if (listener_fd >= 0) close(listener_fd);
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        return EDGEC_LAUNCH_ERR_TIMEOUT;
    }
    if (n != (ssize_t)sizeof(result)) {
        close(result_sv[0]);
        if (listener_fd >= 0) close(listener_fd);
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (result.error == EDGEC_LAUNCH_OK && native_no_exec) {
        if (listener_fd < 0 || allow_initial_native_exec(listener_fd, pid) != 0) {
            if (listener_fd >= 0) close(listener_fd);
            close(result_sv[0]);
            (void)kill(pid, SIGKILL);
            while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
    } else if (listener_fd >= 0) {
        close(listener_fd);
        listener_fd = -1;
    }
    if (result.error == EDGEC_LAUNCH_OK) {
        struct pollfd pfd2 = {.fd = result_sv[0], .events = POLLIN};
        if (poll(&pfd2, 1, 50) > 0) {
            launcher_child_result_t second = {EDGEC_LAUNCH_ERR_SYSTEM, 0};
            int extra = -1;
            ssize_t n2 = receive_child_message(result_sv[0], &second, &extra);
            if (extra >= 0) close(extra);
            if (n2 == (ssize_t)sizeof(second) && second.error != EDGEC_LAUNCH_OK) {
                close(result_sv[0]);
                if (listener_fd >= 0) close(listener_fd);
                (void)kill(pid, SIGKILL);
                while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
                return second.error;
            }
        }
    }
    close(result_sv[0]);
    *out_degraded = result.degraded;
    if (result.error != EDGEC_LAUNCH_OK) {
        if (listener_fd >= 0) close(listener_fd);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        return result.error;
    }
    pid_t listener_pid = 0;
    if (listener_fd >= 0) {
        listener_pid =
            launcher_seccomp_listener_spawn(listener_fd, spec->app_id, spec->uid, spec->gid);
        close(listener_fd);
        if (listener_pid < 0) {
            (void)kill(pid, SIGKILL);
            while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
    }
    *out_pid = pid;
    if (out_listener_pid) {
        *out_listener_pid = listener_pid;
    } else if (listener_pid > 0) {
        (void)kill(listener_pid, SIGKILL);
        while (waitpid(listener_pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    return EDGEC_LAUNCH_OK;
}

static int setup_egress_broker(launch_spec_t *spec, int work_fds[], size_t *total_fds,
                               const eapp_manifest_info_t *info, pid_t *out_broker,
                               int *proxy_child_fd) {
    if (spec->fd_count >= EDGEC_LAUNCH_DEVICE_FD_MAX + 1u) return EDGEC_LAUNCH_ERR_ARG;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) {
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (*total_fds == 0) {
        int placeholder = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (placeholder < 0) {
            close(pair[0]);
            close(pair[1]);
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
        work_fds[(*total_fds)++] = placeholder;
        spec->fd_count = (uint32_t)*total_fds;
    }
    pid_t broker = launcher_egress_broker_spawn(info, spec->app_id, g_egress_allow, spec->uid,
                                                spec->gid, pair[0], g_allow_egress_loopback);
    close(pair[0]);
    if (broker < 0) {
        close(pair[1]);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    *out_broker = broker;
    *proxy_child_fd = EDGEC_LAUNCH_FD_BASE + (int)*total_fds;
    work_fds[(*total_fds)++] = pair[1];
    spec->fd_count = (uint32_t)*total_fds;
    return EDGEC_LAUNCH_OK;
}

/* ---- slots and connections ----------------------------------------------- */

static void stop_broker(helper_slot_t *slot) {
    if (!slot || slot->broker_pid <= 0) return;
    pid_t pid = slot->broker_pid;
    slot->broker_pid = 0;
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static void stop_listener(helper_slot_t *slot) {
    if (!slot || slot->listener_pid <= 0) return;
    pid_t pid = slot->listener_pid;
    slot->listener_pid = 0;
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static void slot_free(helper_slot_t *slot) {
    int ci = slot->conn_idx;
    if (ci >= 0 && ci < HELPER_CONN_MAX && g_conns[ci].bound_slot >= 0) {
        g_conns[ci].bound_slot = -1;
    }
    memset(slot, 0, sizeof(*slot));
    slot->conn_idx = -1;
}

static int slot_force_kill(helper_slot_t *slot, int *status_out) {
    if (slot->cgroup_leaf[0]) {
        char path[PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s/cgroup.kill", g_cgroup_root, slot->cgroup_leaf);
        if (n > 0 && (size_t)n < sizeof(path)) {
            int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
            if (fd >= 0) {
                ssize_t wrote = write(fd, "1\n", 2);
                (void)wrote;
                close(fd);
            }
        }
    }
    int reaped = 0;
    if (slot->pid > 0) {
        (void)kill(-slot->pid, SIGKILL);
        (void)kill(slot->pid, SIGKILL);
        int status = 0;
        pid_t got;
        do {
            got = waitpid(slot->pid, &status, 0);
        } while (got < 0 && errno == EINTR);
        if (got == slot->pid) {
            reaped = 1;
            if (status_out) *status_out = status;
        }
    }
    stop_broker(slot);
    stop_listener(slot);
    return reaped;
}

static void slot_send_exit_event(helper_slot_t *slot, int reaped, int status) {
    if (slot->conn_idx < 0 || slot->conn_idx >= HELPER_CONN_MAX) return;
    helper_conn_t *conn = &g_conns[slot->conn_idx];
    if (conn->fd < 0) return;
    helper_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.magic = HELPER_EVENT_MAGIC;
    ev.version = HELPER_VERSION;
    ev.pid = (int32_t)slot->pid;
    if (reaped) {
        ev.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        ev.term_signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    } else {
        ev.exit_status = -1;
        ev.term_signal = 0;
    }
    (void)send(conn->fd, &ev, sizeof(ev), MSG_NOSIGNAL);
    conn->bound_slot = -1;
}

static void slot_terminate(helper_slot_t *slot) {
    if (!slot || !slot->used) return;
    if (slot->pid > 0) {
        (void)kill(-slot->pid, SIGTERM);
        (void)kill(slot->pid, SIGTERM);
    }
    stop_broker(slot);
    stop_listener(slot);
    slot->kill_deadline_ms = mono_ms() + KILL_GRACE_MS;
}

static int any_slots(void) {
    for (int i = 0; i < HELPER_MAX_APPS; i++) {
        if (g_slots[i].used) return 1;
    }
    return 0;
}

static int any_conns(void) {
    for (int i = 0; i < HELPER_CONN_MAX; i++) {
        if (g_conns[i].fd >= 0) return 1;
    }
    return 0;
}

static int free_slot_index(void) {
    for (int i = 0; i < HELPER_MAX_APPS; i++) {
        if (!g_slots[i].used) return i;
    }
    return -1;
}

static void reap_children(void) {
    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) break;
        int matched = 0;
        for (int i = 0; i < HELPER_MAX_APPS; i++) {
            helper_slot_t *slot = &g_slots[i];
            if (slot->used && slot->pid == pid) {
                slot_send_exit_event(slot, 1, status);
                stop_broker(slot);
                stop_listener(slot);
                slot_free(slot);
                matched = 1;
                break;
            }
        }
        if (matched) continue;
        for (int i = 0; i < HELPER_MAX_APPS; i++) {
            helper_slot_t *slot = &g_slots[i];
            if (!slot->used) continue;
            if (slot->broker_pid == pid) slot->broker_pid = 0;
            if (slot->listener_pid == pid) slot->listener_pid = 0;
        }
    }
}

static void apply_deadlines(void) {
    uint64_t now = mono_ms();
    for (int i = 0; i < HELPER_MAX_APPS; i++) {
        helper_slot_t *slot = &g_slots[i];
        if (!slot->used || slot->kill_deadline_ms == 0 || now < slot->kill_deadline_ms) continue;
        int status = 0;
        int reaped = slot_force_kill(slot, &status);
        slot_send_exit_event(slot, reaped, status);
        slot_free(slot);
    }
}

static void conn_close(int ci) {
    helper_conn_t *conn = &g_conns[ci];
    if (conn->fd < 0) return;
    int fd = conn->fd;
    int si = conn->bound_slot;
    conn->fd = -1;
    conn->bound_slot = -1;
    conn->spawned = 0;
    close(fd);
    if (si >= 0 && si < HELPER_MAX_APPS) {
        helper_slot_t *slot = &g_slots[si];
        if (slot->used && slot->conn_idx == ci) {
            slot->conn_idx = -1;
            slot_terminate(slot);
        }
    }
}

/* ---- request handling ---------------------------------------------------- */

static void send_response(int fd, const helper_request_t *req, int error_code, pid_t pid,
                          uint32_t degraded, uint64_t usage) {
    helper_response_t resp;
    memset(&resp, 0, sizeof(resp));
    resp.magic = HELPER_MAGIC;
    resp.version = HELPER_VERSION;
    resp.op = req->op;
    resp.request_id = req->request_id;
    resp.error_code = error_code;
    resp.pid = (int32_t)pid;
    resp.degraded = degraded;
    resp.usage_bytes = usage;
    (void)send(fd, &resp, sizeof(resp), MSG_NOSIGNAL);
}

static int map_validate_error(int rc) {
    if (rc == -EPERM) return EDGEC_LAUNCH_ERR_UID;
    if (rc == -EINVAL) return EDGEC_LAUNCH_ERR_ARG;
    if (rc == -EMSGSIZE) return EDGEC_LAUNCH_ERR_PROTOCOL;
    if (rc == -EPROTONOSUPPORT) return EDGEC_LAUNCH_ERR_PROTOCOL;
    return EDGEC_LAUNCH_ERR_PROTOCOL;
}

static int send_response_checked(int fd, const helper_request_t *req, int error_code, pid_t pid,
                                 uint32_t degraded, uint64_t usage) {
    send_response(fd, req, error_code, pid, degraded, usage);
    return error_code == EDGEC_LAUNCH_OK ? 1 : 0;
}

/* Serialize spawns per app_id. A live instance that has not been asked to
 * stop is a concurrent duplicate and is rejected. A slot whose child already
 * exited (SIGCHLD not processed yet) or that is already terminating is
 * drained and released first: stop->start on the same app_id (upgrade,
 * crash restart) must not be refused by the old instance's teardown window. */
static int spawn_resolve_same_app(int ci, const helper_request_t *req) {
    for (int i = 0; i < HELPER_MAX_APPS; i++) {
        helper_slot_t *slot = &g_slots[i];
        if (!slot->used || strcmp(slot->app_id, req->app_id) != 0) continue;
        int status = 0;
        int reaped = 0;
        int gone = slot->pid <= 0;
        if (!gone) {
            pid_t got;
            do {
                got = waitpid(slot->pid, &status, WNOHANG);
            } while (got < 0 && errno == EINTR);
            if (got == slot->pid) {
                reaped = 1;
                gone = 1;
            } else if (got < 0 && errno == ECHILD) {
                gone = 1;
            }
        }
        if (!gone && slot->kill_deadline_ms == 0) {
            log_msg("rejected duplicate active app spawn", req->app_id);
            send_response(g_conns[ci].fd, req, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0, 0);
            return 0;
        }
        log_msg(gone ? "reaping stale app slot for" : "reclaiming terminating app slot",
                req->app_id);
        if (!gone) {
            reaped = slot_force_kill(slot, &status);
        } else {
            stop_broker(slot);
            stop_listener(slot);
        }
        slot_send_exit_event(slot, reaped, status);
        slot_free(slot);
    }
    return 1;
}

static int handle_spawn(int ci, const helper_request_t *req, const helper_tail_strings_t *ts,
                        int fds[], size_t fd_count) {
    helper_conn_t *conn = &g_conns[ci];
    if (conn->spawned || conn->bound_slot >= 0) {
        send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
        return 0;
    }
    if (!spawn_resolve_same_app(ci, req)) return 0;
    size_t extra_target = (req->target_kind == HELPER_TARGET_APP_HOST ||
                           req->target_kind == HELPER_TARGET_APP_HOST_SCRIPT)
                              ? 0u
                              : 1u;
    if (fd_count != (size_t)req->fd_count + extra_target) {
        send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
        return 0;
    }
    for (uint32_t i = 0; i < req->fd_count; i++) {
        if (fds[i] < 0 || !helper_inherited_fd_allowed(fds[i])) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_ARG, 0, 0, 0);
            return 0;
        }
    }
    int si = free_slot_index();
    if (si < 0) {
        send_response(conn->fd, req, EDGEC_LAUNCH_ERR_SYSTEM, 0, 0, 0);
        return 0;
    }
    launch_spec_t spec = req->spec;
    char derived_cgroup[EDGEC_LAUNCH_PATH_MAX];
    int derived_len = snprintf(derived_cgroup, sizeof(derived_cgroup), "edgeos/%s", req->app_id);
    if (derived_len <= 0 || (size_t)derived_len >= sizeof(derived_cgroup) ||
        (spec.cgroup_path[0] != '\0' && strcmp(spec.cgroup_path, derived_cgroup) != 0)) {
        send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0, 0);
        return 0;
    }
    snprintf(spec.cgroup_path, sizeof(spec.cgroup_path), "%s", derived_cgroup);
    int rc = helper_prepare_data_dir(req->data_dir, req->app_id, req->uid, req->gid);
    if (rc != EDGEC_LAUNCH_OK) {
        send_response(conn->fd, req, rc, 0, 0, 0);
        return 0;
    }
    for (uint32_t i = 0; i < req->egress_count; i++) {
        if (!helper_egress_entry_allowed(ts->egress[i], g_egress_allow)) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0, 0);
            return 0;
        }
    }

    char target[PATH_MAX]; // stack-ok: helper is single-threaded, one spawn at a time
    int target_fd = -1;
    if (req->target_kind == HELPER_TARGET_APP_HOST ||
        req->target_kind == HELPER_TARGET_APP_HOST_SCRIPT) {
        rc = launcher_resolve_target(g_apps_root, &spec, target, sizeof(target), &target_fd);
        if (rc == EDGEC_LAUNCH_OK && req->target_kind == HELPER_TARGET_APP_HOST_SCRIPT) {
            uint32_t idx = req->exclude_fd - (uint32_t)EDGEC_LAUNCH_FD_BASE;
            if (idx == 0 || idx >= req->fd_count || fds[idx] < 0) {
                rc = EDGEC_LAUNCH_ERR_ARG;
            } else {
                rc = helper_validate_sealed_script_memfd(fds[idx], req->sha256);
            }
        }
    } else {
        int passed = fds[req->fd_count];
        rc = helper_validate_sealed_memfd(passed, req->sha256);
        if (rc == EDGEC_LAUNCH_OK) {
            if (req->target_kind == HELPER_TARGET_SIDECAR_PAYLOAD) {
                if (!g_allow_sidecar_experimental) {
                    rc = EDGEC_LAUNCH_ERR_PRIVILEGE;
                } else {
                    rc = helper_materialize_sidecar(g_apps_root, req->app_id, passed, req->sha256,
                                                    target, sizeof(target), &target_fd);
                }
            } else {
                int high = fcntl(passed, F_DUPFD_CLOEXEC, 256);
                if (high < 0) {
                    rc = EDGEC_LAUNCH_ERR_SYSTEM;
                } else {
                    target_fd = high;
                    snprintf(target, sizeof(target), "memfd:edgeos-native");
                }
            }
        }
        close(passed);
        fds[req->fd_count] = -1;
    }
    if (rc != EDGEC_LAUNCH_OK) {
        send_response(conn->fd, req, rc, 0, 0, 0);
        return 0;
    }

    int work_fds[HELPER_FD_MAX + 2];
    for (size_t i = 0; i < sizeof(work_fds) / sizeof(work_fds[0]); i++) work_fds[i] = -1;
    size_t total_fds = req->fd_count;
    for (uint32_t i = 0; i < req->fd_count; i++) {
        work_fds[i] = fds[i];
        fds[i] = -1;
    }
    pid_t broker_pid = 0;
    int proxy_child_fd = -1;
    if (req->egress_count > 0) {
        memset(&g_spawn_manifest, 0, sizeof(g_spawn_manifest));
        for (uint32_t i = 0; i < req->egress_count; i++) {
            snprintf(g_spawn_manifest.egress_hosts[i], APP_SPEC_EGRESS_HOST_SIZE, "%s",
                     ts->egress[i]);
        }
        g_spawn_manifest.egress_host_count = req->egress_count;
        rc = setup_egress_broker(&spec, work_fds, &total_fds, &g_spawn_manifest, &broker_pid,
                                 &proxy_child_fd);
        if (rc != EDGEC_LAUNCH_OK) {
            close_fds(work_fds, sizeof(work_fds) / sizeof(work_fds[0]));
            close(target_fd);
            send_response(conn->fd, req, rc, 0, 0, 0);
            return 0;
        }
    }
    int point_shm_fds[EDGEC_LAUNCH_POINT_SHM_FD_COUNT];
    const int *point_shm_arg = NULL;
    uint32_t client_fd_count = req->fd_count;
    if (req->target_kind == HELPER_TARGET_APP_HOST_SCRIPT && req->exclude_fd != 0 &&
        req->exclude_fd == (uint32_t)EDGEC_LAUNCH_FD_BASE + req->fd_count - 1u) {
        client_fd_count = req->fd_count - 1u;
    }
    if ((spec.flags & EDGEC_LAUNCH_FLAG_POINT_SHM) != 0) {
        for (uint32_t i = 0; i < EDGEC_LAUNCH_POINT_SHM_FD_COUNT; i++) {
            point_shm_fds[i] = EDGEC_LAUNCH_FD_BASE + (int)client_fd_count -
                               (int)EDGEC_LAUNCH_POINT_SHM_FD_COUNT + (int)i;
        }
        point_shm_arg = point_shm_fds;
    }
    int native_no_exec = req->target_kind == HELPER_TARGET_NATIVE_MEMFD;
    int exclude_fd = req->exclude_fd != 0 ? (int)req->exclude_fd : -1;
    const char *argv0 = (req->target_kind == HELPER_TARGET_APP_HOST ||
                         req->target_kind == HELPER_TARGET_APP_HOST_SCRIPT)
                            ? "app-host"
                            : spec.app_id;
    pid_t pid = 0;
    pid_t listener_pid = 0;
    uint32_t degraded = 0;
    rc = spawn_child(&spec, target_fd, argv0, ts->argv, ts->env, proxy_child_fd, point_shm_arg,
                     exclude_fd, native_no_exec, work_fds, total_fds, &pid, &listener_pid,
                     &degraded);
    close(target_fd);
    if (rc != EDGEC_LAUNCH_OK) {
        if (listener_pid > 0) {
            (void)kill(listener_pid, SIGKILL);
            while (waitpid(listener_pid, NULL, 0) < 0 && errno == EINTR) {}
        }
        if (broker_pid > 0) {
            (void)kill(broker_pid, SIGKILL);
            while (waitpid(broker_pid, NULL, 0) < 0 && errno == EINTR) {}
        }
        send_response(conn->fd, req, rc, 0, degraded, 0);
        return 0;
    }
    helper_slot_t *slot = &g_slots[si];
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    slot->conn_idx = ci;
    slot->pid = pid;
    slot->broker_pid = broker_pid;
    slot->listener_pid = listener_pid;
    slot->uid = spec.uid;
    slot->gid = spec.gid;
    snprintf(slot->app_id, sizeof(slot->app_id), "%s", spec.app_id);
    snprintf(slot->data_dir, sizeof(slot->data_dir), "%s", spec.data_dir);
    snprintf(slot->cgroup_leaf, sizeof(slot->cgroup_leaf), "edgeos/%s", req->app_id);
    conn->spawned = 1;
    conn->bound_slot = si;
    send_response(conn->fd, req, EDGEC_LAUNCH_OK, pid, degraded, 0);
    return 1;
}

static int handle_request(int ci, const helper_request_t *req, const helper_tail_strings_t *ts,
                          int fds[], size_t fd_count) {
    helper_conn_t *conn = &g_conns[ci];
    if (req->op != HELPER_OP_SPAWN) {
        if (fd_count != 0) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
            return 0;
        }
    }
    switch (req->op) {
    case HELPER_OP_PING:
        send_response(conn->fd, req, EDGEC_LAUNCH_OK, (pid_t)getpid(), 0, 0);
        return 1;
    case HELPER_OP_PREPARE_DATA_DIR: {
        if (conn->spawned) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
            return 0;
        }
        int rc = helper_prepare_data_dir(req->data_dir, req->app_id, req->uid, req->gid);
        return send_response_checked(conn->fd, req, rc, 0, 0, 0);
    }
    case HELPER_OP_QUERY_USAGE: {
        const char *data_dir = req->data_dir;
        const char *usage_app_id = req->app_id;
        if (conn->bound_slot >= 0) {
            helper_slot_t *slot = &g_slots[conn->bound_slot];
            if (!slot->used || strcmp(slot->app_id, req->app_id) != 0) {
                send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
                return 0;
            }
            data_dir = slot->data_dir;
            usage_app_id = slot->app_id;
        }
        uint64_t usage = 0;
        if (data_dir[0] != '\0') {
            if (!helper_data_dir_text_valid(data_dir) ||
                !helper_data_dir_under_root_for_app(data_dir, g_data_roots, g_data_root_count,
                                                    usage_app_id) ||
                helper_dir_usage(data_dir, usage_app_id, &usage) != 0) {
                send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0, 0);
                return 0;
            }
        }
        send_response(conn->fd, req, EDGEC_LAUNCH_OK, 0, 0, usage);
        return 1;
    }
    case HELPER_OP_SPAWN:
        return handle_spawn(ci, req, ts, fds, fd_count);
    case HELPER_OP_TERMINATE: {
        if (conn->bound_slot < 0) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
            return 0;
        }
        helper_slot_t *slot = &g_slots[conn->bound_slot];
        if (!slot->used || strcmp(slot->app_id, req->app_id) != 0) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
            return 0;
        }
        slot_terminate(slot);
        send_response(conn->fd, req, EDGEC_LAUNCH_OK, 0, 0, 0);
        return 1;
    }
    case HELPER_OP_KILL: {
        if (conn->bound_slot < 0) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
            return 0;
        }
        int si = conn->bound_slot;
        helper_slot_t *slot = &g_slots[si];
        if (!slot->used || strcmp(slot->app_id, req->app_id) != 0) {
            send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
            return 0;
        }
        int status = 0;
        int reaped = slot_force_kill(slot, &status);
        send_response(conn->fd, req, EDGEC_LAUNCH_OK, 0, 0, 0);
        slot_send_exit_event(slot, reaped, status);
        slot_free(slot);
        return 1;
    }
    default:
        send_response(conn->fd, req, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0, 0);
        return 0;
    }
}

static int recv_datagram(int fd, int fds[], size_t *fd_count) {
    *fd_count = 0;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    struct iovec iov = {.iov_base = g_rx, .iov_len = sizeof(g_rx)};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(HELPER_FD_MAX * sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    ssize_t n;
    do {
        n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN ? -2 : -1;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
        size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
        size_t got = bytes / sizeof(int);
        for (size_t i = 0; i < got; i++) {
            int passed = 0;
            memcpy(&passed, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
            if (*fd_count < HELPER_FD_MAX) {
                fds[(*fd_count)++] = passed;
            } else {
                close(passed);
            }
        }
    }
    if (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) {
        close_fds(fds, *fd_count);
        *fd_count = 0;
        return -1;
    }
    return (int)n;
}

static int handle_conn_data(int ci) {
    helper_conn_t *conn = &g_conns[ci];
    int fds[HELPER_FD_MAX];
    for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) fds[i] = -1;
    size_t fd_count = 0;
    int n = recv_datagram(conn->fd, fds, &fd_count);
    if (n == -2) return 1;
    if (n <= 0) {
        close_fds(fds, fd_count);
        return 0;
    }
    if ((size_t)n < sizeof(helper_request_t)) {
        log_msg("rejected truncated request", NULL);
        close_fds(fds, fd_count);
        return 0;
    }
    helper_request_t req;
    memcpy(&req, g_rx, sizeof(req));
    const uint8_t *tail = g_rx + sizeof(req);
    size_t tail_len = (size_t)n - sizeof(req);
    int vrc = helper_request_validate(&req);
    if (vrc != 0) {
        log_msg("rejected invalid request", NULL);
        send_response(conn->fd, &req, map_validate_error(vrc), 0, 0, 0);
        close_fds(fds, fd_count);
        return 0;
    }
    helper_tail_strings_t ts;
    int trc = helper_tail_parse(&req, tail, tail_len, &ts);
    if (trc != 0) {
        log_msg("rejected invalid request tail", NULL);
        send_response(conn->fd, &req, map_validate_error(trc), 0, 0, 0);
        close_fds(fds, fd_count);
        return 0;
    }
    int keep = handle_request(ci, &req, &ts, fds, fd_count);
    close_fds(fds, fd_count);
    return keep;
}

/* ---- startup ------------------------------------------------------------- */

static void usage(const char *argv0) {
    fprintf(stderr,
            "usage: %s [--socket PATH] [--allowed-uid UID] [--require-root] "
            "[--apps-root PATH] [--data-root PATH]... [--cgroup-root PATH] "
            "[--allow-egress HOST[:PORT][,HOST[:PORT]...]] [--allow-egress-loopback] "
            "[--allow-sidecar-experimental]\n",
            argv0);
}

static int validate_egress_csv(const char *list) {
    const char *p = list;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == 0 || len >= APP_SPEC_EGRESS_HOST_SIZE) return -1;
        char host[APP_SPEC_EGRESS_HOST_SIZE];
        memcpy(host, p, len);
        host[len] = '\0';
        if (!app_manifest_egress_entry_valid(host)) return -1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int parse_uid(const char *text, uid_t *out) {
    if (!text || !text[0]) return -1;
    errno = 0;
    char *stop = NULL;
    unsigned long value = strtoul(text, &stop, 10);
    if (errno != 0 || !stop || *stop != '\0' || value > UINT32_MAX) return -1;
    *out = (uid_t)value;
    return 0;
}

static int parse_args(int argc, char **argv) {
    int explicit_data_root = 0;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0) {
            usage(argv[0]);
            exit(0);
        } else if (strcmp(arg, "--socket") == 0 && i + 1 < argc) {
            g_socket_path = argv[++i];
        } else if (strcmp(arg, "--allowed-uid") == 0 && i + 1 < argc) {
            uid_t uid = 0;
            if (parse_uid(argv[++i], &uid) != 0) {
                log_msg("bad --allowed-uid value", argv[i]);
                return -1;
            }
            if (g_have_allowed_uid && g_allowed_uid != uid) {
                log_msg("--allowed-uid accepts exactly one uid", NULL);
                return -1;
            }
            g_allowed_uid = uid;
            g_have_allowed_uid = 1;
        } else if (strcmp(arg, "--require-root") == 0) {
            g_require_root = 1;
        } else if (strcmp(arg, "--apps-root") == 0 && i + 1 < argc) {
            g_apps_root = argv[++i];
        } else if (strcmp(arg, "--data-root") == 0 && i + 1 < argc) {
            if (g_data_root_count >= HELPER_DATA_ROOT_MAX) {
                log_msg("too many --data-root entries", NULL);
                return -1;
            }
            const char *root = argv[++i];
            if (!helper_data_dir_text_valid(root)) {
                log_msg("bad --data-root value", root);
                return -1;
            }
            g_data_roots[g_data_root_count++] = root;
            explicit_data_root = 1;
        } else if (strcmp(arg, "--cgroup-root") == 0 && i + 1 < argc) {
            g_cgroup_root = argv[++i];
        } else if (strcmp(arg, "--allow-egress") == 0 && i + 1 < argc) {
            const char *list = argv[++i];
            if (validate_egress_csv(list) != 0) {
                log_msg("bad --allow-egress value", list);
                return -1;
            }
            size_t used = strlen(g_egress_allow);
            int n = snprintf(g_egress_allow + used, sizeof(g_egress_allow) - used, "%s%s",
                             used && list[0] ? "," : "", list);
            if (n < 0 || (size_t)n >= sizeof(g_egress_allow) - used) {
                log_msg("--allow-egress list too long", list);
                return -1;
            }
        } else if (strcmp(arg, "--allow-egress-loopback") == 0) {
            g_allow_egress_loopback = 1;
        } else if (strcmp(arg, "--allow-sidecar-experimental") == 0) {
            g_allow_sidecar_experimental = 1;
        } else {
            usage(argv[0]);
            return -1;
        }
    }
    if (!explicit_data_root) {
        g_data_roots[0] = "/var/edgeos/data/apps";
        g_data_root_count = 1;
    }
    if (!g_have_allowed_uid) {
        struct passwd *pw = getpwnam("edge-launcher");
        if (!pw) {
            log_msg("no --allowed-uid and edge-launcher account is missing; refusing to start",
                    NULL);
            return -1;
        }
        g_allowed_uid = pw->pw_uid;
        g_have_allowed_uid = 1;
    }
    if (!helper_data_dir_text_valid(g_apps_root)) {
        log_msg("bad --apps-root value", g_apps_root);
        return -1;
    }
    if (!helper_data_dir_text_valid(g_cgroup_root)) {
        log_msg("bad --cgroup-root value", g_cgroup_root);
        return -1;
    }
    if (g_require_root && geteuid() != 0) {
        log_msg("--require-root but euid is not 0", NULL);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (parse_args(argc, argv) != 0) return 2;
    (void)signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < HELPER_CONN_MAX; i++) {
        g_conns[i].fd = -1;
        g_conns[i].bound_slot = -1;
        g_conns[i].spawned = 0;
    }
    for (int i = 0; i < HELPER_MAX_APPS; i++) {
        g_slots[i].used = 0;
        g_slots[i].conn_idx = -1;
    }
    g_signal_fd = setup_signals();
    if (g_signal_fd < 0) {
        log_msg("signalfd unavailable", strerror(errno));
        return 2;
    }
    g_listen_fd = open_listen_socket(g_socket_path);
    if (g_listen_fd < 0) {
        log_msg("cannot listen", strerror(errno));
        return 2;
    }
    (void)edge_sd_notify_ready();
    log_msg("listening", g_socket_path);
    uint64_t last_watchdog = mono_ms();
    while (!g_terminate || any_slots() || any_conns()) {
        if (g_terminate && !any_slots() && !any_conns()) break;
        struct pollfd pfds[2 + HELPER_CONN_MAX];
        int conn_idx[2 + HELPER_CONN_MAX];
        int count = 0;
        if (g_listen_fd >= 0) {
            pfds[count] = (struct pollfd){.fd = g_listen_fd, .events = POLLIN};
            conn_idx[count++] = -1;
        }
        pfds[count] = (struct pollfd){.fd = g_signal_fd, .events = POLLIN};
        conn_idx[count++] = -2;
        for (int i = 0; i < HELPER_CONN_MAX; i++) {
            if (g_conns[i].fd < 0) continue;
            pfds[count] = (struct pollfd){.fd = g_conns[i].fd, .events = POLLIN};
            conn_idx[count++] = i;
        }
        int pr = poll(pfds, (nfds_t)count, 250);
        if (pr < 0 && errno != EINTR) break;
        if (pr > 0) {
            for (int p = 0; p < count; p++) {
                if (!pfds[p].revents) continue;
                if (conn_idx[p] == -2) {
                    struct signalfd_siginfo info;
                    while (read(g_signal_fd, &info, sizeof(info)) == (ssize_t)sizeof(info)) {
                        if (info.ssi_signo == SIGCHLD) {
                            reap_children();
                        } else if (info.ssi_signo == SIGTERM || info.ssi_signo == SIGINT) {
                            g_terminate = 1;
                            if (g_listen_fd >= 0) {
                                close(g_listen_fd);
                                g_listen_fd = -1;
                            }
                            for (int i = 0; i < HELPER_CONN_MAX; i++) {
                                if (g_conns[i].fd >= 0) conn_close(i);
                            }
                        }
                    }
                } else if (conn_idx[p] == -1) {
                    if (!(pfds[p].revents & POLLIN)) continue;
                    for (;;) {
                        int cfd = accept4(g_listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
                        if (cfd < 0) break;
                        struct ucred cred;
                        socklen_t cred_len = sizeof(cred);
                        if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0 ||
                            cred.uid != g_allowed_uid) {
                            log_msg("denied helper connection from unauthorized uid", NULL);
                            close(cfd);
                            continue;
                        }
                        int slot = -1;
                        for (int i = 0; i < HELPER_CONN_MAX; i++) {
                            if (g_conns[i].fd < 0) {
                                slot = i;
                                break;
                            }
                        }
                        if (slot < 0) {
                            close(cfd);
                            continue;
                        }
                        g_conns[slot].fd = cfd;
                        g_conns[slot].bound_slot = -1;
                        g_conns[slot].spawned = 0;
                    }
                } else {
                    int ci = conn_idx[p];
                    if (g_conns[ci].fd < 0) continue;
                    if (pfds[p].revents & (POLLIN | POLLHUP | POLLERR)) {
                        int keep = (pfds[p].revents & POLLIN) ? handle_conn_data(ci) : 0;
                        if (!keep) conn_close(ci);
                    }
                }
            }
        }
        reap_children();
        apply_deadlines();
        uint64_t now = mono_ms();
        if (now - last_watchdog >= WATCHDOG_INTERVAL_MS) {
            (void)edge_sd_notify_watchdog();
            last_watchdog = now;
        }
    }
    for (int i = 0; i < HELPER_CONN_MAX; i++) {
        if (g_conns[i].fd >= 0) conn_close(i);
    }
    for (int i = 0; i < HELPER_MAX_APPS; i++) {
        if (!g_slots[i].used) continue;
        (void)slot_force_kill(&g_slots[i], NULL);
        slot_free(&g_slots[i]);
    }
    if (g_listen_fd >= 0) close(g_listen_fd);
    if (g_signal_fd >= 0) close(g_signal_fd);
    if (g_socket_created) unlink(g_socket_path);
    return 0;
}
