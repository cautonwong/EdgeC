#define _GNU_SOURCE

#include "edge_launcher_port.h"
#include "edge_sd_notify.h"
#include "eapp_verify.h"
#include "egress_broker.h"
#include "sandbox.h"
#include "wire.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <linux/seccomp.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "config_load.h"

#define WIRE_BUFFER (EDGEC_LAUNCH_WIRE_MAX + 1u)
#define MAX_APPS 32
#define MAX_ALLOWED_UIDS 16
#define KILL_GRACE_MS 2000
#define SPAWN_TIMEOUT_MS 5000
#define WATCHDOG_INTERVAL_MS 5000
#define QUOTA_INTERVAL_MS 250

typedef struct {
    uint32_t magic;
    int32_t error_code;
    uint32_t degraded;
    uint32_t reserved;
    int32_t pid;
    int32_t reserved2;
} launch_report_t;

_Static_assert(sizeof(launch_report_t) == 24, "launch report is wire-stable");

typedef struct {
    int used;
    pid_t pid;
    pid_t peer_pid;
    char app_id[EDGEC_LAUNCH_APP_ID_MAX];
    int conn_fd;
    pid_t broker_pid;
    pid_t listener_pid;
    char data_dir[EDGEC_LAUNCH_PATH_MAX];
    uint32_t storage_kb;
    int quota_faulted;
    uint64_t kill_deadline_ms;
    char cgroup_leaf[EDGEC_LAUNCH_PATH_MAX];
} app_slot_t;

static uint8_t g_wire[WIRE_BUFFER];
static int g_listen_fd = -1;
static int g_signal_fd = -1;
static app_slot_t g_apps[MAX_APPS];
static uid_t g_allowed[MAX_ALLOWED_UIDS];
static size_t g_allowed_count;
static const char *g_apps_root = "/var/edgeos/apps";
static const char *g_cgroup_root = "/sys/fs/cgroup";
static const char *g_pubkey = EDGEC_LAUNCHER_PUBKEY_DEFAULT;
static int g_allow_sidecar_experimental;
static int g_allow_egress_loopback;
static char g_egress_allow[1024];
static uint64_t g_last_quota_ms;
static volatile sig_atomic_t g_terminate;

static uint64_t mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void log_msg(const char *text, const char *detail) {
    fprintf(stderr, "edgeos-launcher: %s%s%s\n", text, detail ? ": " : "", detail ? detail : "");
}

static int egress_policy_allows_entry(const char *entry) {
    if (!entry) return 0;
    size_t host_len = 0;
    uint16_t port = 0;
    if (!app_manifest_egress_entry_split_n(entry, strlen(entry), &host_len, &port)) return 0;
    const char *p = g_egress_allow;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        size_t policy_host_len = 0;
        uint16_t policy_port = 0;
        if (app_manifest_egress_entry_split_n(p, len, &policy_host_len, &policy_port) &&
            policy_host_len == host_len && policy_port == port &&
            memcmp(p, entry, host_len) == 0) {
            return 1;
        }
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int egress_manifest_permitted(const eapp_manifest_info_t *info) {
    for (size_t i = 0; i < info->egress_host_count; i++) {
        if (!egress_policy_allows_entry(info->egress_hosts[i])) return 0;
    }
    return 1;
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

static int dir_usage_depth(const char *path, unsigned depth, uint64_t *out) {
    if (depth > 16) return -1;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    return dir_usage_fd(fd, depth, out);
}

/* 0 = within quota or unlimited, 1 = exceeded, -1 = fail closed (accounting error). */
static int data_dir_quota_state(const char *data_dir, uint32_t storage_kb, uint64_t *usage_out) {
    if (!data_dir || data_dir[0] == '\0') return 0;
    if (storage_kb == 0) return 0;
    uint64_t usage = 0;
    if (dir_usage_depth(data_dir, 0, &usage) != 0) return -1;
    if (usage_out) *usage_out = usage;
    return usage > (uint64_t)storage_kb * 1024ULL ? 1 : 0;
}

static void stop_broker(app_slot_t *slot) {
    if (slot && slot->broker_pid > 0) (void)kill(slot->broker_pid, SIGKILL);
}

static void stop_listener(app_slot_t *slot) {
    if (!slot || slot->listener_pid <= 0) return;
    pid_t pid = slot->listener_pid;
    slot->listener_pid = 0;
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static void clear_slot(app_slot_t *slot) {
    stop_broker(slot);
    stop_listener(slot);
    memset(slot, 0, sizeof(*slot));
    slot->conn_fd = -1;
    slot->broker_pid = 0;
    slot->listener_pid = 0;
}

static int report(int fd, int error_code, uint32_t degraded, pid_t pid) {
    launch_report_t rep = {EDGEC_LAUNCH_REPORT_MAGIC, error_code, degraded, 0, (int32_t)pid, 0};
    return send(fd, &rep, sizeof(rep), MSG_NOSIGNAL) == (ssize_t)sizeof(rep) ? 0 : -1;
}

static int uid_allowed(uid_t uid) {
    for (size_t i = 0; i < g_allowed_count; i++) {
        if (g_allowed[i] == uid) return 1;
    }
    return 0;
}

static int add_allowed_uid(uid_t uid) {
    if (g_allowed_count >= MAX_ALLOWED_UIDS) return -1;
    g_allowed[g_allowed_count++] = uid;
    return 0;
}
static int load_peers_file(const char *path) {
    FILE *file = fopen(path, "r");
    if (!file) {
        if (errno == ENOENT) return 0;
        log_msg("cannot read peers file", path);
        return -1;
    }
    char line[256];
    int lineno = 0;
    while (fgets(line, sizeof(line), file)) {
        lineno++;
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        char *end = p + strlen(p);
        while (end > p && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) {
            *--end = '\0';
        }
        if (!*p) continue;
        errno = 0;
        char *stop = NULL;
        unsigned long value = strtoul(p, &stop, 10);
        if (errno != 0 || !stop || *stop != '\0' || value > UINT32_MAX || add_allowed_uid((uid_t)value) != 0) {
            fprintf(stderr, "edgeos-launcher: bad peers file entry at line %d\n", lineno);
            fclose(file);
            return -1;
        }
    }
    fclose(file);
    return 0;
}

static app_slot_t *slot_for_pid(pid_t pid) {
    for (int i = 0; i < MAX_APPS; i++) {
        if (g_apps[i].used && g_apps[i].pid == pid) return &g_apps[i];
    }
    return NULL;
}

static app_slot_t *free_slot(void) {
    for (int i = 0; i < MAX_APPS; i++) {
        if (!g_apps[i].used) return &g_apps[i];
    }
    return NULL;
}

static int any_apps(void) {
    for (int i = 0; i < MAX_APPS; i++) {
        if (g_apps[i].used) return 1;
    }
    return 0;
}

static void send_exit_notice(app_slot_t *slot, int status) {
    if (slot->conn_fd >= 0) {
        launch_exit_t notice;
        memset(&notice, 0, sizeof(notice));
        notice.magic = EDGEC_LAUNCH_EXIT_MAGIC;
        notice.pid = (int32_t)slot->pid;
        notice.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        notice.term_signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
        (void)send(slot->conn_fd, &notice, sizeof(notice), MSG_NOSIGNAL);
        close(slot->conn_fd);
        slot->conn_fd = -1;
    }
    if (slot->peer_pid > 0) (void)kill(slot->peer_pid, SIGCHLD);
}

static void reap_children(void) {
    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) break;
        app_slot_t *slot = slot_for_pid(pid);
        if (slot) {
            send_exit_notice(slot, status);
            clear_slot(slot);
            continue;
        }
        for (int i = 0; i < MAX_APPS; i++) {
            if (!g_apps[i].used) continue;
            if (g_apps[i].broker_pid == pid) g_apps[i].broker_pid = 0;
            if (g_apps[i].listener_pid == pid) g_apps[i].listener_pid = 0;
        }
    }
}

static void force_kill_slot(app_slot_t *slot) {
    if (slot->pid <= 0) return;
    if (slot->cgroup_leaf[0]) {
        char path[PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s/cgroup.kill", g_cgroup_root,
                         slot->cgroup_leaf);
        if (n > 0 && (size_t)n < sizeof(path)) {
            int fd = open(path, O_WRONLY | O_CLOEXEC);
            if (fd >= 0) {
                ssize_t wrote = write(fd, "1\n", 2);
                (void)wrote;
                close(fd);
            }
        }
    }
    (void)kill(-slot->pid, SIGKILL);
    (void)kill(slot->pid, SIGKILL);
    (void)waitpid(slot->pid, NULL, 0);
    slot->pid = 0;
}

static void terminate_slot(app_slot_t *slot) {
    if (!slot->used) return;
    if (slot->pid > 0) {
        (void)kill(-slot->pid, SIGTERM);
        (void)kill(slot->pid, SIGTERM);
    }
    slot->kill_deadline_ms = mono_ms() + KILL_GRACE_MS;
    if (slot->conn_fd >= 0) {
        close(slot->conn_fd);
        slot->conn_fd = -1;
    }
    stop_broker(slot);
    stop_listener(slot);
}

static void enforce_deadlines(void) {
    uint64_t now = mono_ms();
    for (int i = 0; i < MAX_APPS; i++) {
        app_slot_t *slot = &g_apps[i];
        if (!slot->used || slot->kill_deadline_ms == 0 || now < slot->kill_deadline_ms) continue;
        if (slot->pid > 0) {
            force_kill_slot(slot);
            if (slot->peer_pid > 0) (void)kill(slot->peer_pid, SIGCHLD);
        }
        clear_slot(slot);
    }
}

static void enforce_quotas(void) {
    uint64_t now = mono_ms();
    if (g_last_quota_ms != 0 && now - g_last_quota_ms < QUOTA_INTERVAL_MS) return;
    g_last_quota_ms = now;
    for (int i = 0; i < MAX_APPS; i++) {
        app_slot_t *slot = &g_apps[i];
        if (!slot->used || slot->quota_faulted || slot->data_dir[0] == '\0' ||
            slot->storage_kb == 0) {
            continue;
        }
        uint64_t usage = 0;
        int state = data_dir_quota_state(slot->data_dir, slot->storage_kb, &usage);
        if (state == 0) continue;
        fprintf(stderr, "edgeos-launcher: audit %s: data_dir quota enforced (%llu bytes > %llu)\n",
                slot->app_id, (unsigned long long)usage,
                (unsigned long long)slot->storage_kb * 1024ULL);
        slot->quota_faulted = 1;
        terminate_slot(slot);
    }
}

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
                       const char *args[], const char *env[], int egress_proxy_fd,
                       const int point_shm_fds[EDGEC_LAUNCH_POINT_SHM_FD_COUNT], int exclude_fd,
                       int native_no_exec, const int received[], int *out_pid,
                       pid_t *out_listener_pid, uint32_t *out_degraded) {
    if (out_listener_pid) *out_listener_pid = 0;
    int result_sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, result_sv) != 0) {
        for (uint32_t i = 0; i < spec->fd_count; i++) close(received[i]);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int high_result = fcntl(result_sv[1], F_DUPFD_CLOEXEC, 256);
    if (high_result < 0) {
        close(result_sv[0]);
        close(result_sv[1]);
        for (uint32_t i = 0; i < spec->fd_count; i++) close(received[i]);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    close(result_sv[1]);
    result_sv[1] = high_result;
    pid_t pid = fork();
    if (pid < 0) {
        close(result_sv[0]);
        close(result_sv[1]);
        for (uint32_t i = 0; i < spec->fd_count; i++) close(received[i]);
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
                                              received, result_sv[1], result_sv[1],
                                              egress_proxy_fd, point_shm_fds, exclude_fd,
                                              native_no_exec, &degraded);
        result.degraded = degraded;
        ssize_t wrote = write(result_sv[1], &result, sizeof(result));
        (void)wrote;
        _exit(127);
    }

    close(result_sv[1]);
    for (uint32_t i = 0; i < spec->fd_count; i++) close(received[i]);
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
        (void)waitpid(pid, NULL, 0);
        return EDGEC_LAUNCH_ERR_TIMEOUT;
    }
    if (n != (ssize_t)sizeof(result)) {
        close(result_sv[0]);
        if (listener_fd >= 0) close(listener_fd);
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, NULL, 0);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (result.error == EDGEC_LAUNCH_OK && native_no_exec) {
        if (listener_fd < 0 || allow_initial_native_exec(listener_fd, pid) != 0) {
            if (listener_fd >= 0) close(listener_fd);
            close(result_sv[0]);
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, NULL, 0);
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
    } else if (listener_fd >= 0) {
        close(listener_fd);
        listener_fd = -1;
    }
    /* The child writes OK before fexecve so the ack cannot block on exec. A
     * failed exec immediately writes a second record; absorb it so the caller
     * sees EDGEC_LAUNCH_ERR_EXEC instead of a phantom successful pid. */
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
                (void)waitpid(pid, NULL, 0);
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
        listener_pid = launcher_seccomp_listener_spawn(listener_fd, spec->app_id, spec->uid,
                                                      spec->gid);
        close(listener_fd);
        listener_fd = -1;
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

static int receive_fds(int fd, struct msghdr *msg, int fds[], size_t cap, size_t *count) {
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(EDGEC_LAUNCH_FD_MAX * sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    msg->msg_control = control.buf;
    msg->msg_controllen = sizeof(control.buf);
    struct iovec iov = {.iov_base = g_wire, .iov_len = EDGEC_LAUNCH_WIRE_MAX};
    msg->msg_iov = &iov;
    msg->msg_iovlen = 1;
    ssize_t n = recvmsg(fd, msg, MSG_CMSG_CLOEXEC);
    if (n < 0) return -1;
    *count = 0;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(msg); cmsg; cmsg = CMSG_NXTHDR(msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
        size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
        size_t got = bytes / sizeof(int);
        for (size_t i = 0; i < got && *count < cap; i++) {
            int received_fd = 0;
            memcpy(&received_fd, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
            fds[(*count)++] = received_fd;
        }
    }
    /* Truncated data or rights fail closed; the caller closes received fds. */
    if (msg->msg_flags & (MSG_CTRUNC | MSG_TRUNC)) return -1;
    return (int)n;
}

static int setup_egress_broker(launch_spec_t *spec, int received[], size_t *total_fds,
                               const eapp_manifest_info_t *info, pid_t *out_broker,
                               int *proxy_child_fd) {
    if (spec->fd_count >= EDGEC_LAUNCH_DEVICE_FD_MAX + 1u) return EDGEC_LAUNCH_ERR_ARG;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) {
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (*total_fds == 0) {
        /* Keep fd 3 as the reserved transport slot; the broker lands at fd 4+. */
        int placeholder = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (placeholder < 0) {
            close(pair[0]);
            close(pair[1]);
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
        received[(*total_fds)++] = placeholder;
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
    received[(*total_fds)++] = pair[1];
    spec->fd_count = (uint32_t)*total_fds;
    return EDGEC_LAUNCH_OK;
}

static int prepare_data_dir_owner(const launch_spec_t *spec) {
    if (!spec || spec->data_dir[0] == '\0') return 0;
    int fd = open(spec->data_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        close(fd);
        return -1;
    }
    int chown_err = 0;
    int chmod_err = 0;
    if (fchown(fd, (uid_t)spec->uid, (gid_t)spec->gid) != 0) chown_err = errno;
    if (fchmod(fd, 0700) != 0) chmod_err = errno;
    int rc = 0;
    if (chown_err != 0 || chmod_err != 0) {
        struct stat after;
        int ok = fstat(fd, &after) == 0 && S_ISDIR(after.st_mode) &&
                 after.st_uid == (uid_t)spec->uid && after.st_gid == (gid_t)spec->gid &&
                 (after.st_mode & 0777) == 0700;
        int tolerated = geteuid() != 0 && ok &&
                        (chown_err == 0 || chown_err == EPERM) &&
                        (chmod_err == 0 || chmod_err == EPERM);
        rc = tolerated ? 0 : -1;
    }
    close(fd);
    return rc;
}

static int validate_launch_policy(const launch_spec_t *spec, const eapp_manifest_info_t *info) {
    if (!egress_manifest_permitted(info)) {
        fprintf(stderr, "edgeos-launcher: refused %s: egress host not operator-allowlisted\n",
                spec->app_id);
        return EDGEC_LAUNCH_ERR_PRIVILEGE;
    }
    if (spec->data_dir[0] != '\0') {
        uint64_t usage = 0;
        uint32_t limit_kb = info->has_storage_kb ? info->storage_kb : 0;
        if (data_dir_quota_state(spec->data_dir, limit_kb, &usage) != 0) {
            fprintf(stderr,
                    "edgeos-launcher: audit %s: data_dir quota rejected (%llu bytes, limit %u kB)\n",
                    spec->app_id, (unsigned long long)usage, limit_kb);
            return EDGEC_LAUNCH_ERR_PRIVILEGE;
        }
        if (prepare_data_dir_owner(spec) != 0) {
            fprintf(stderr, "edgeos-launcher: refused %s: cannot prepare data_dir\n",
                    spec->app_id);
            return EDGEC_LAUNCH_ERR_PRIVILEGE;
        }
    }
    return EDGEC_LAUNCH_OK;
}

static int prepare_launch_target(launch_spec_t *spec, const eapp_manifest_info_t *minfo,
                                 const uint8_t *payload, size_t payload_len, char *target,
                                 size_t target_size, int *out_target_fd, int *out_script_fd,
                                 int *out_native, int *out_script, char *reason,
                                 size_t reason_size) {
    int native = strcmp(minfo->execution_profile, "native") == 0;
    int script = strcmp(minfo->execution_profile, "script") == 0;
    int target_fd = -1;
    int script_fd = -1;
    int rc;
    if (native) {
        rc = launcher_materialize_native(g_apps_root, spec->app_id, payload, payload_len,
                                         minfo->entry_sha256, target, target_size, &target_fd,
                                         reason, reason_size);
    } else if (strcmp(minfo->execution_profile, "sidecar") == 0) {
        rc = launcher_materialize_sidecar(g_apps_root, spec->app_id, payload, payload_len, target,
                                          target_size, &target_fd, reason, reason_size);
    } else if (script) {
        rc = launcher_resolve_target(g_apps_root, spec, target, target_size, &target_fd);
        if (rc == EDGEC_LAUNCH_OK) {
            char memfd_name[32];
            rc = launcher_materialize_script(g_apps_root, spec->app_id, payload, payload_len,
                                             minfo->entry_sha256, memfd_name, sizeof(memfd_name),
                                             &script_fd, reason, reason_size);
            if (rc != EDGEC_LAUNCH_OK) {
                close(target_fd);
                target_fd = -1;
            }
        }
    } else {
        rc = launcher_resolve_target(g_apps_root, spec, target, target_size, &target_fd);
    }
    *out_target_fd = target_fd;
    *out_script_fd = script_fd;
    *out_native = native;
    *out_script = script;
    return rc;
}

typedef struct {
    /* Script launch argv points into these buffers, so the struct must stay
     * alive for spawn_child(). */
    char script_fd_text[16];
    char heap_text[16];
    char timeout_text[16];
    char *grants;
    int child_fd;
} script_spawn_argv_t;

static int prepare_script_spawn(launch_spec_t *spec, const eapp_manifest_info_t *minfo,
                                char *args[], char *env[], int received[], size_t *total_fds,
                                int *script_fd, script_spawn_argv_t *out, char *reason,
                                size_t reason_size) {
    if (*total_fds >= (size_t)(EDGEC_LAUNCH_DEVICE_FD_MAX + 1u)) {
        fprintf(stderr, "edgeos-launcher: refused %s: no fd slot for script payload\n",
                spec->app_id);
        return EDGEC_LAUNCH_ERR_ARG;
    }
    if (launcher_build_script_grants(minfo, &out->grants, reason, reason_size) != 0) {
        fprintf(stderr, "edgeos-launcher: refused %s: %s\n", spec->app_id, reason);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    /* Measured QuickJS floor is 128 KiB for the sample script + grants
     * (112 KiB hits the memory limit); clamp to 256 KiB for headroom and
     * keep in sync with APP_HOST_SCRIPT_HEAP_MIN_KB in app-host. */
    uint32_t heap_kb = minfo->has_heap_kb ? minfo->heap_kb : 1024u;
    if (heap_kb < 256u) heap_kb = 256u;
    if (heap_kb > 16384u) heap_kb = 16384u;
    uint32_t timeout_ms = minfo->has_cpu_ms_per_sec ? minfo->cpu_ms_per_sec : 100u;
    if (timeout_ms < 10u) timeout_ms = 10u;
    if (timeout_ms > 5000u) timeout_ms = 5000u;
    snprintf(out->script_fd_text, sizeof(out->script_fd_text), "%d",
             EDGEC_LAUNCH_FD_BASE + (int)*total_fds);
    snprintf(out->heap_text, sizeof(out->heap_text), "%u", heap_kb);
    snprintf(out->timeout_text, sizeof(out->timeout_text), "%u", timeout_ms);
    out->child_fd = EDGEC_LAUNCH_FD_BASE + (int)*total_fds;
    /* Client args/env are discarded: grants and limits come only from the
     * signed manifest. The sealed payload fd is appended before any egress
     * proxy so both child fd numbers are deterministic. */
    args[0] = (char *)"--fd";
    args[1] = (char *)"3";
    args[2] = (char *)"--script-fd";
    args[3] = out->script_fd_text;
    args[4] = (char *)"--script-grants";
    args[5] = out->grants;
    args[6] = (char *)"--heap-kb";
    args[7] = out->heap_text;
    args[8] = (char *)"--timeout-ms";
    args[9] = out->timeout_text;
    args[10] = NULL;
    spec->argv_count = 10;
#if defined(__SANITIZE_ADDRESS__)
    /* LSan cannot run under the launcher's seccomp/ptrace sandbox, so an
     * ASan-built child aborts unless leak detection is disabled. Client env
     * is discarded above (env_count must stay launcher-derived); when the
     * launcher itself is an ASan build, inject the fixed sanitizer option
     * used by the test probe_env() so script children behave the same. */
    spec->env_count = 1;
    env[0] = (char *)"ASAN_OPTIONS=detect_leaks=0:halt_on_error=1";
    env[1] = NULL;
#else
    spec->env_count = 0;
    env[0] = NULL;
#endif
    received[(*total_fds)++] = *script_fd;
    *script_fd = -1;
    spec->fd_count = (uint32_t)*total_fds;
    return EDGEC_LAUNCH_OK;
}

static void commit_slot(app_slot_t *slot, const launch_spec_t *spec,
                        const eapp_manifest_info_t *minfo, pid_t pid, pid_t peer_pid, int fd,
                        pid_t broker_pid, pid_t listener_pid) {
    slot->used = 1;
    slot->pid = pid;
    slot->peer_pid = peer_pid;
    snprintf(slot->app_id, sizeof(slot->app_id), "%s", spec->app_id);
    slot->conn_fd = fd;
    slot->broker_pid = broker_pid;
    slot->listener_pid = listener_pid;
    snprintf(slot->data_dir, sizeof(slot->data_dir), "%s", spec->data_dir);
    slot->storage_kb = minfo->has_storage_kb ? minfo->storage_kb : 0;
    slot->kill_deadline_ms = 0;
    if (spec->cgroup_path[0]) {
        snprintf(slot->cgroup_leaf, sizeof(slot->cgroup_leaf), "%s", spec->cgroup_path);
    } else {
        snprintf(slot->cgroup_leaf, sizeof(slot->cgroup_leaf), "edgeos/%s", spec->app_id);
    }
}

static void handle_client(int fd) {
    struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    struct ucred cred;
    socklen_t cred_len = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0) {
        close(fd);
        return;
    }
    if (!uid_allowed(cred.uid)) {
        fprintf(stderr, "edgeos-launcher: denied spawn request from uid %u pid %d\n",
                (unsigned)cred.uid, (int)cred.pid);
        (void)report(fd, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0);
        /* Drain the queued request before close: an unread SEQPACKET makes the
         * peer see ECONNRESET and lose the denial report. */
        (void)recv(fd, g_wire, sizeof(g_wire), MSG_DONTWAIT);
        close(fd);
        return;
    }

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    int received[EDGEC_LAUNCH_FD_MAX];
    size_t received_count = 0;
    int n = receive_fds(fd, &msg, received, EDGEC_LAUNCH_FD_MAX, &received_count);
    if (n <= 0 || (size_t)n > EDGEC_LAUNCH_WIRE_MAX) {
        for (size_t i = 0; i < received_count; i++) close(received[i]);
        (void)report(fd, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0);
        close(fd);
        return;
    }

    launch_spec_t spec;
    char *args[EDGEC_LAUNCH_ARG_MAX];
    char *env[EDGEC_LAUNCH_ARG_MAX];
    memset(args, 0, sizeof(args));
    memset(env, 0, sizeof(env));
    int rc = launcher_parse_wire(g_wire, (size_t)n, &spec, args, env);
    if (rc == EDGEC_LAUNCH_OK && received_count != spec.fd_count) rc = EDGEC_LAUNCH_ERR_PROTOCOL;
    if (rc != EDGEC_LAUNCH_OK) {
        for (size_t i = 0; i < received_count; i++) close(received[i]);
        (void)report(fd, rc, 0, 0);
        close(fd);
        return;
    }

    char reason[200];
    eapp_manifest_info_t *minfo = calloc(1, sizeof(*minfo));
    if (!minfo) {
        for (size_t i = 0; i < received_count; i++) close(received[i]);
        (void)report(fd, EDGEC_LAUNCH_ERR_SYSTEM, 0, 0);
        close(fd);
        return;
    }
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    if (launcher_read_eapp(g_apps_root, spec.app_id, g_pubkey, minfo, &payload, &payload_len,
                           reason, sizeof(reason)) != 0) {
        fprintf(stderr, "edgeos-launcher: refused %s: %s\n", spec.app_id, reason);
        free(minfo);
        for (size_t i = 0; i < received_count; i++) close(received[i]);
        (void)report(fd, EDGEC_LAUNCH_ERR_SIGNATURE, 0, 0);
        close(fd);
        return;
    }
    if (validate_launch_policy(&spec, minfo) != EDGEC_LAUNCH_OK) {
        free(payload);
        free(minfo);
        for (size_t i = 0; i < received_count; i++) close(received[i]);
        (void)report(fd, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0);
        close(fd);
        return;
    }

    int sidecar = strcmp(minfo->execution_profile, "sidecar") == 0;
    int native = 0;
    int script = 0;
    if (sidecar && !g_allow_sidecar_experimental) {
        /* Tier B stays unchartered: no-exec after the launcher exec is not
         * enforceable with the current seccomp filter, so fail closed unless
         * an operator explicitly starts the launcher in experimental mode. */
        log_msg("refusing sidecar profile without --allow-sidecar-experimental", spec.app_id);
        free(payload);
        free(minfo);
        for (size_t i = 0; i < received_count; i++) close(received[i]);
        (void)report(fd, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0);
        close(fd);
        return;
    }
    if (!sidecar) {
        /* Native/wasm/script always keep the seccomp minimal filter: socket()
         * is denied and allowlisted egress only leaves through the proxy fd. */
        spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    }
    char target[PATH_MAX];
    int target_fd = -1;
    int script_fd = -1;
    rc = prepare_launch_target(&spec, minfo, payload, payload_len, target, sizeof(target),
                               &target_fd, &script_fd, &native, &script, reason, sizeof(reason));
    free(payload);
    app_slot_t *slot = rc == EDGEC_LAUNCH_OK ? free_slot() : NULL;
    if (rc != EDGEC_LAUNCH_OK || !slot) {
        if (rc != EDGEC_LAUNCH_OK) {
            fprintf(stderr, "edgeos-launcher: refused %s: %s\n", spec.app_id, reason);
        }
        if (target_fd >= 0) close(target_fd);
        if (script_fd >= 0) close(script_fd);
        free(minfo);
        for (size_t i = 0; i < received_count; i++) close(received[i]);
        (void)report(fd, rc != EDGEC_LAUNCH_OK ? rc : EDGEC_LAUNCH_ERR_SYSTEM, 0, 0);
        close(fd);
        return;
    }

    size_t total_fds = received_count;
    /* Point-shm trio: the last three client fds. Resolve their mapped
     * child numbers before the egress broker appends its proxy fd, so
     * the sandbox can exclude the trio from EDGEC_DEVICE_FDS. */
    int point_shm_fds[EDGEC_LAUNCH_POINT_SHM_FD_COUNT];
    const int *point_shm_arg = NULL;
    if ((spec.flags & EDGEC_LAUNCH_FLAG_POINT_SHM) != 0) {
        for (uint32_t i = 0; i < EDGEC_LAUNCH_POINT_SHM_FD_COUNT; i++) {
            point_shm_fds[i] = EDGEC_LAUNCH_FD_BASE + (int)received_count -
                               (int)EDGEC_LAUNCH_POINT_SHM_FD_COUNT + (int)i;
        }
        point_shm_arg = point_shm_fds;
    }
    script_spawn_argv_t script_argv;
    memset(&script_argv, 0, sizeof(script_argv));
    script_argv.child_fd = -1;
    if (script) {
        int prep_rc = prepare_script_spawn(&spec, minfo, args, env, received, &total_fds,
                                           &script_fd, &script_argv, reason, sizeof(reason));
        if (prep_rc != EDGEC_LAUNCH_OK) {
            close(target_fd);
            close(script_fd);
            free(minfo);
            for (size_t i = 0; i < total_fds; i++) close(received[i]);
            (void)report(fd, prep_rc, 0, 0);
            close(fd);
            return;
        }
    }
    pid_t broker_pid = 0;
    int proxy_child_fd = -1;
    if (minfo->egress_host_count > 0) {
        int broker_rc = setup_egress_broker(&spec, received, &total_fds, minfo, &broker_pid,
                                            &proxy_child_fd);
        if (broker_rc != EDGEC_LAUNCH_OK) {
            close(target_fd);
            free(script_argv.grants);
            free(minfo);
            for (size_t i = 0; i < total_fds; i++) close(received[i]);
            (void)report(fd, broker_rc, 0, 0);
            close(fd);
            return;
        }
    }
    if (sidecar || native || script) {
        fprintf(stderr, "edgeos-launcher: %s %s target %s\n",
                native ? "native" : (sidecar ? "sidecar" : "script"), spec.app_id, target);
    }

    pid_t pid = 0;
    pid_t listener_pid = 0;
    uint32_t degraded = 0;
    const char *argv0 = (sidecar || native) ? spec.app_id : "app-host";
    rc = spawn_child(&spec, target_fd, argv0, (const char **)args, (const char **)env,
                     proxy_child_fd, point_shm_arg, script_argv.child_fd, native, received, &pid,
                     &listener_pid, &degraded);
    free(script_argv.grants);
    close(target_fd);
    if (rc != EDGEC_LAUNCH_OK) {
        if (listener_pid > 0) {
            (void)kill(listener_pid, SIGKILL);
            while (waitpid(listener_pid, NULL, 0) < 0 && errno == EINTR) {}
        }
        if (broker_pid > 0) {
            (void)kill(broker_pid, SIGKILL);
            (void)waitpid(broker_pid, NULL, 0);
        }
        free(minfo);
        (void)report(fd, rc, degraded, 0);
        close(fd);
        return;
    }
    commit_slot(slot, &spec, minfo, pid, cred.pid, fd, broker_pid, listener_pid);
    free(minfo);
    (void)report(fd, EDGEC_LAUNCH_OK, degraded, pid);
}
static int open_listen_socket(const char *path) {
    char dir[PATH_MAX];
    int n = snprintf(dir, sizeof(dir), "%s", path);
    if (n < 0 || (size_t)n >= sizeof(dir)) return -1;
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (launcher_mkdir_p(dir) != 0) {
            log_msg("cannot create socket directory", dir);
            return -1;
        }
    }
    struct stat st;
    if (lstat(path, &st) == 0 && !S_ISSOCK(st.st_mode)) {
        log_msg("refusing to replace non-socket path", path);
        return -1;
    }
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
    /* Bind to a private temporary name with a restrictive umask, then rename
     * over the public path. The socket is never briefly world-accessible and
     * there is no lstat->unlink->bind race on the public name. */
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
    /* The temp socket is still 0600 from umask(0177). Only widen it when the
     * edge-launcher group exists and we can hand the socket to that group.
     * Test/sudo environments without the group keep 0600 and must not fail. */
    struct group *group = getgrnam("edge-launcher");
    if (group && geteuid() == 0) {
        if (chown(tmp, 0, group->gr_gid) != 0 || chmod(tmp, 0660) != 0) {
            int saved = errno;
            close(fd);
            unlink(tmp);
            errno = saved;
            return -1;
        }
    }
    /* Listen before publishing the path; a client must never see a socket
     * that is bound but not accepting. */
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
static void usage(const char *argv0) {
    fprintf(stderr,
            "usage: %s [--socket PATH] [--peers-file PATH] [--allowed-uid UID]... "
            "[--pubkey PATH] [--apps-root PATH] [--cgroup-root PATH] "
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

int main(int argc, char **argv) {
    launcher_config_load();
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *socket_path = launcher_config_get("EDGEC_LAUNCHER_SOCKET");
    if (!socket_path || !socket_path[0]) socket_path = EDGEC_LAUNCHER_SOCKET_DEFAULT;
    const char *peers_file = launcher_config_get("EDGEC_LAUNCHER_PEERS");
    if (!peers_file || !peers_file[0]) peers_file = EDGEC_LAUNCHER_PEERS_DEFAULT;
    const char *apps_root = launcher_config_get("EDGEC_APPS_ROOT");
    if (apps_root && apps_root[0]) g_apps_root = apps_root;
    const char *cgroup_root = launcher_config_get("EDGEC_CGROUP_ROOT");
    if (cgroup_root && cgroup_root[0]) g_cgroup_root = cgroup_root;
    const char *pubkey = launcher_config_get("EDGEC_LAUNCHER_PUBKEY");
    if (pubkey && pubkey[0]) g_pubkey = pubkey;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(arg, "--socket") == 0 && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (strcmp(arg, "--peers-file") == 0 && i + 1 < argc) {
            peers_file = argv[++i];
        } else if (strcmp(arg, "--pubkey") == 0 && i + 1 < argc) {
            g_pubkey = argv[++i];
        } else if (strcmp(arg, "--apps-root") == 0 && i + 1 < argc) {
            g_apps_root = argv[++i];
        } else if (strcmp(arg, "--cgroup-root") == 0 && i + 1 < argc) {
            g_cgroup_root = argv[++i];
        } else if (strcmp(arg, "--allowed-uid") == 0 && i + 1 < argc) {
            char *stop = NULL;
            unsigned long value = strtoul(argv[++i], &stop, 10);
            if (!stop || *stop != '\0' || value > UINT32_MAX || add_allowed_uid((uid_t)value) != 0) {
                log_msg("bad --allowed-uid value", argv[i]);
                return 2;
            }
        } else if (strcmp(arg, "--allow-egress") == 0 && i + 1 < argc) {
            const char *list = argv[++i];
            if (validate_egress_csv(list) != 0) {
                log_msg("bad --allow-egress value", list);
                return 2;
            }
            size_t used = strlen(g_egress_allow);
            int n = snprintf(g_egress_allow + used, sizeof(g_egress_allow) - used, "%s%s",
                             used && list[0] ? "," : "", list);
            if (n < 0 || (size_t)n >= sizeof(g_egress_allow) - used) {
                log_msg("--allow-egress list too long", list);
                return 2;
            }
        } else if (strcmp(arg, "--allow-egress-loopback") == 0) {
            g_allow_egress_loopback = 1;
        } else if (strcmp(arg, "--allow-sidecar-experimental") == 0) {
            g_allow_sidecar_experimental = 1;
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (load_peers_file(peers_file) != 0) return 2;
    if (g_allowed_count == 0) {
        log_msg("allowlist is empty; every spawn request will be denied", NULL);
    }
    if (launcher_cgroup_delegate(g_cgroup_root) != 0) {
        log_msg("cgroup delegation setup failed", g_cgroup_root);
    }
    if (launcher_mkdir_p(g_apps_root) != 0) {
        log_msg("cannot create apps root", g_apps_root);
        return 2;
    }

    g_signal_fd = setup_signals();
    if (g_signal_fd < 0) {
        log_msg("signalfd unavailable", strerror(errno));
        return 2;
    }
    g_listen_fd = open_listen_socket(socket_path);
    if (g_listen_fd < 0) {
        log_msg("cannot listen", strerror(errno));
        return 2;
    }
    for (int i = 0; i < MAX_APPS; i++) {
        g_apps[i].conn_fd = -1;
        g_apps[i].broker_pid = 0;
        g_apps[i].listener_pid = 0;
    }
    (void)edge_sd_notify_ready();
    log_msg("listening", socket_path);

    uint64_t last_watchdog = mono_ms();
    while (!g_terminate || any_apps()) {
        if (g_terminate && !any_apps()) break;

        struct pollfd pfds[2 + MAX_APPS];
        int slot_index[2 + MAX_APPS];
        uint8_t roles[2 + MAX_APPS];
        int count = 0;
        pfds[count] = (struct pollfd){.fd = g_listen_fd, .events = POLLIN};
        slot_index[count] = -1;
        roles[count++] = 0;
        pfds[count] = (struct pollfd){.fd = g_signal_fd, .events = POLLIN};
        slot_index[count] = -1;
        roles[count++] = 0;
        for (int i = 0; i < MAX_APPS; i++) {
            app_slot_t *slot = &g_apps[i];
            if (!slot->used) continue;
            if (slot->conn_fd >= 0) {
                pfds[count] = (struct pollfd){.fd = slot->conn_fd,
                                              .events = POLLIN | POLLRDHUP};
                slot_index[count] = i;
                roles[count++] = 1;
            }
        }
        int pr = poll(pfds, (nfds_t)count, 500);
        if (pr < 0 && errno != EINTR) break;

        if (pr > 0) {
            if (pfds[0].revents & POLLIN) {
                for (;;) {
                    int client = accept4(g_listen_fd, NULL, NULL, SOCK_CLOEXEC);
                    if (client < 0) break;
                    handle_client(client);
                }
            }
            if (pfds[1].revents & POLLIN) {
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
                        for (int i = 0; i < MAX_APPS; i++) {
                            if (g_apps[i].used) terminate_slot(&g_apps[i]);
                        }
                    }
                }
            }
            for (int i = 2; i < count; i++) {
                int slot_idx = slot_index[i];
                uint8_t role = roles[i];
                if (slot_idx < 0) continue;
                app_slot_t *slot = &g_apps[slot_idx];
                if (role == 1 &&
                    (pfds[i].revents & (POLLIN | POLLHUP | POLLERR | POLLRDHUP))) {
                    terminate_slot(slot);
                }
            }
        }
        reap_children();
        enforce_deadlines();
        enforce_quotas();
        uint64_t now = mono_ms();
        if (now - last_watchdog >= WATCHDOG_INTERVAL_MS) {
            (void)edge_sd_notify_watchdog();
            last_watchdog = now;
        }
    }

    for (int i = 0; i < MAX_APPS; i++) {
        if (!g_apps[i].used) continue;
        if (g_apps[i].pid > 0) force_kill_slot(&g_apps[i]);
        stop_broker(&g_apps[i]);
        stop_listener(&g_apps[i]);
    }
    if (g_listen_fd >= 0) close(g_listen_fd);
    if (g_signal_fd >= 0) close(g_signal_fd);
    return 0;
}
