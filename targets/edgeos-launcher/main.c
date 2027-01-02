#define _GNU_SOURCE

#include "edge_launcher_port.h"
#include "edge_sd_notify.h"
#include "cgroup_delegate.h"
#include "eapp_verify.h"
#include "helper_client.h"
#include "helper_request.h"
#include "wire.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

#define MAX_PENDING_EVENTS 8
#define MAX_DATA_ROOTS 8

typedef struct {
    int used;
    pid_t pid;
    pid_t peer_pid;
    char app_id[EDGEC_LAUNCH_APP_ID_MAX];
    int conn_fd;
    int helper_fd;
    uint32_t uid;
    uint32_t gid;
    char data_dir[EDGEC_LAUNCH_PATH_MAX];
    uint32_t storage_kb;
    int quota_faulted;
    uint64_t kill_deadline_ms;
    char cgroup_leaf[EDGEC_LAUNCH_PATH_MAX];
    helper_event_t pending[MAX_PENDING_EVENTS];
    size_t pending_count;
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
static const char *g_cli_socket_path;
static const char *g_cli_peers_file;
static const char *g_helper_socket;
static const char *g_helper_bin;
static const char *g_active_helper_socket;
static const char *g_data_roots[MAX_DATA_ROOTS];
static size_t g_data_root_count;
static int g_forbid_root;
static int g_allow_sidecar_experimental;
static int g_allow_egress_loopback;
static char g_egress_allow[1024];
static char g_auto_helper_socket[PATH_MAX];
static pid_t g_helper_child_pid;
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

static void clear_slot(app_slot_t *slot) {
    if (slot->helper_fd >= 0) close(slot->helper_fd);
    if (slot->conn_fd >= 0) close(slot->conn_fd);
    memset(slot, 0, sizeof(*slot));
    slot->conn_fd = -1;
    slot->helper_fd = -1;
    slot->pending_count = 0;
}

static void send_exit_notice(app_slot_t *slot, int exit_status, int term_signal) {
    if (slot->conn_fd >= 0) {
        launch_exit_t notice;
        memset(&notice, 0, sizeof(notice));
        notice.magic = EDGEC_LAUNCH_EXIT_MAGIC;
        notice.pid = (int32_t)slot->pid;
        notice.exit_status = exit_status;
        notice.term_signal = term_signal;
        (void)send(slot->conn_fd, &notice, sizeof(notice), MSG_NOSIGNAL);
        close(slot->conn_fd);
        slot->conn_fd = -1;
    }
    if (slot->peer_pid > 0) (void)kill(slot->peer_pid, SIGCHLD);
}

static void stash_pending_events(app_slot_t *slot, const helper_event_t stash[], size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (slot->pending_count < MAX_PENDING_EVENTS) {
            slot->pending[slot->pending_count++] = stash[i];
        }
    }
}

static int process_pending_events(app_slot_t *slot) {
    if (!slot->used || slot->pending_count == 0) return 0;
    helper_event_t ev = slot->pending[0];
    send_exit_notice(slot, ev.exit_status, ev.term_signal);
    clear_slot(slot);
    return 1;
}

static void reap_children(void) {
    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) break;
        if (pid == g_helper_child_pid) {
            g_helper_child_pid = 0;
            log_msg("helper child exited", NULL);
        }
    }
}

static void terminate_slot(app_slot_t *slot) {
    if (!slot->used) return;
    if (slot->conn_fd >= 0) {
        close(slot->conn_fd);
        slot->conn_fd = -1;
    }
    if (slot->helper_fd >= 0 && slot->pid > 0) {
        helper_event_t stash[MAX_PENDING_EVENTS];
        size_t sc = 0;
        int trc = helper_client_terminate(slot->helper_fd, slot->app_id, slot->uid, slot->gid,
                                          stash, &sc, MAX_PENDING_EVENTS);
        if (trc != EDGEC_LAUNCH_OK) {
            char detail[160];
            snprintf(detail, sizeof(detail), "%s (code %d)", slot->app_id, trc);
            log_msg("helper terminate failed", detail);
        }
        stash_pending_events(slot, stash, sc);
        if (process_pending_events(slot)) return;
    }
    slot->kill_deadline_ms = mono_ms() + KILL_GRACE_MS;
}

static void enforce_deadlines(void) {
    uint64_t now = mono_ms();
    for (int i = 0; i < MAX_APPS; i++) {
        app_slot_t *slot = &g_apps[i];
        if (!slot->used || slot->kill_deadline_ms == 0 || now < slot->kill_deadline_ms) continue;
        int exit_status = -1;
        int term_signal = SIGKILL;
        if (slot->helper_fd >= 0 && slot->pid > 0) {
            helper_event_t stash[MAX_PENDING_EVENTS];
            size_t sc = 0;
            (void)helper_client_kill(slot->helper_fd, slot->app_id, slot->uid, slot->gid, stash,
                                     &sc, MAX_PENDING_EVENTS);
            stash_pending_events(slot, stash, sc);
            if (slot->pending_count > 0) {
                exit_status = slot->pending[0].exit_status;
                term_signal = slot->pending[0].term_signal;
            }
        }
        send_exit_notice(slot, exit_status, term_signal);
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
            slot->storage_kb == 0 || slot->helper_fd < 0) {
            continue;
        }
        uint64_t usage = 0;
        helper_event_t stash[MAX_PENDING_EVENTS];
        size_t sc = 0;
        slot->pending_count = 0;
        int rc = helper_client_query_usage(slot->helper_fd, slot->app_id, slot->uid, slot->gid,
                                           slot->data_dir, &usage, stash, &sc,
                                           MAX_PENDING_EVENTS);
        stash_pending_events(slot, stash, sc);
        if (process_pending_events(slot)) continue;
        int state = rc != 0 ? -1 : (usage > (uint64_t)slot->storage_kb * 1024ULL ? 1 : 0);
        if (state == 0) continue;
        fprintf(stderr, "edgeos-launcher: audit %s: data_dir quota enforced (%llu bytes > %llu)\n",
                slot->app_id, (unsigned long long)usage,
                (unsigned long long)slot->storage_kb * 1024ULL);
        slot->quota_faulted = 1;
        terminate_slot(slot);
    }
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

static int validate_launch_policy(const launch_spec_t *spec, const eapp_manifest_info_t *info) {
    if (!egress_manifest_permitted(info)) {
        fprintf(stderr, "edgeos-launcher: refused %s: egress host not operator-allowlisted\n",
                spec->app_id);
        return EDGEC_LAUNCH_ERR_PRIVILEGE;
    }
    if (spec->data_dir[0] != '\0') {
        if (!helper_data_dir_text_valid(spec->data_dir) ||
            !helper_data_dir_under_any(spec->data_dir, g_data_roots, g_data_root_count, NULL)) {
            fprintf(stderr, "edgeos-launcher: refused %s: data_dir outside data roots\n",
                    spec->app_id);
            return EDGEC_LAUNCH_ERR_PRIVILEGE;
        }
    }
    return EDGEC_LAUNCH_OK;
}

static void close_received(int received[], size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (received[i] >= 0) {
            close(received[i]);
            received[i] = -1;
        }
    }
}

static int hex_to_digest(const char *hex, uint8_t digest[32]) {
    if (!app_manifest_sha256_hex_valid(hex)) return -1;
    for (size_t i = 0; i < 32; i++) {
        char hi_c = hex[i * 2];
        char lo_c = hex[i * 2 + 1];
        int hi = hi_c <= '9' ? hi_c - '0' : (hi_c | 32) - 'a' + 10;
        int lo = lo_c <= '9' ? lo_c - '0' : (lo_c | 32) - 'a' + 10;
        digest[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static int prepare_data_dir_via_helper(int hfd, const launch_spec_t *spec,
                                       const eapp_manifest_info_t *minfo) {
    if (spec->data_dir[0] == '\0') return EDGEC_LAUNCH_OK;
    uint32_t limit_kb = minfo->has_storage_kb ? minfo->storage_kb : 0;
    if (limit_kb != 0) {
        uint64_t usage = 0;
        int qrc = helper_client_query_usage(hfd, spec->app_id, spec->uid, spec->gid,
                                            spec->data_dir, &usage, NULL, NULL, 0);
        if (qrc != 0 || usage > (uint64_t)limit_kb * 1024ULL) {
            fprintf(stderr,
                    "edgeos-launcher: audit %s: data_dir quota rejected (%llu bytes, limit "
                    "%u kB)\n",
                    spec->app_id, (unsigned long long)usage, limit_kb);
            return EDGEC_LAUNCH_ERR_PRIVILEGE;
        }
    }
    int prc = helper_client_prepare_data_dir(hfd, spec->app_id, spec->uid, spec->gid,
                                             spec->data_dir, NULL, NULL, 0);
    if (prc != 0) {
        fprintf(stderr, "edgeos-launcher: refused %s: cannot prepare data_dir\n", spec->app_id);
        return EDGEC_LAUNCH_ERR_PRIVILEGE;
    }
    return EDGEC_LAUNCH_OK;
}

typedef struct {
    /* Script launch argv points into these buffers, so the struct must stay
     * alive for helper_client_spawn(). */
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

static int handle_client_read_request(int fd, launch_spec_t *spec, char *args[], char *env[],
                                      int received[], size_t *received_count, pid_t *peer_pid) {
    struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    struct ucred cred;
    socklen_t cred_len = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0) {
        close(fd);
        return -1;
    }
    if (!uid_allowed(cred.uid)) {
        fprintf(stderr, "edgeos-launcher: denied spawn request from uid %u pid %d\n",
                (unsigned)cred.uid, (int)cred.pid);
        (void)report(fd, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0);
        /* Drain the queued request before close: an unread SEQPACKET makes the
         * peer see ECONNRESET and lose the denial report. */
        (void)recv(fd, g_wire, sizeof(g_wire), MSG_DONTWAIT);
        close(fd);
        return -1;
    }

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    memset(args, 0, EDGEC_LAUNCH_ARG_MAX * sizeof(args[0]));
    memset(env, 0, EDGEC_LAUNCH_ARG_MAX * sizeof(env[0]));
    int n = receive_fds(fd, &msg, received, EDGEC_LAUNCH_FD_MAX, received_count);
    if (n <= 0 || (size_t)n > EDGEC_LAUNCH_WIRE_MAX) {
        close_received(received, *received_count);
        (void)report(fd, EDGEC_LAUNCH_ERR_PROTOCOL, 0, 0);
        close(fd);
        return -1;
    }

    int rc = launcher_parse_wire(g_wire, (size_t)n, spec, args, env);
    if (rc == EDGEC_LAUNCH_OK && *received_count != spec->fd_count) rc = EDGEC_LAUNCH_ERR_PROTOCOL;
    if (rc != EDGEC_LAUNCH_OK) {
        close_received(received, *received_count);
        (void)report(fd, rc, 0, 0);
        close(fd);
        return -1;
    }
    *peer_pid = cred.pid;
    return 0;
}

static int handle_client_load_manifest(int fd, launch_spec_t *spec,
                                       eapp_manifest_info_t **minfo_out, uint8_t **payload_out,
                                       size_t *payload_len_out, char reason[], size_t reason_size,
                                       int received[], size_t received_count) {
    eapp_manifest_info_t *minfo = calloc(1, sizeof(*minfo));
    if (!minfo) {
        close_received(received, received_count);
        (void)report(fd, EDGEC_LAUNCH_ERR_SYSTEM, 0, 0);
        close(fd);
        return -1;
    }
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    if (launcher_read_eapp(g_apps_root, spec->app_id, g_pubkey, minfo, &payload, &payload_len,
                           reason, reason_size) != 0) {
        fprintf(stderr, "edgeos-launcher: refused %s: %s\n", spec->app_id, reason);
        free(minfo);
        close_received(received, received_count);
        (void)report(fd, EDGEC_LAUNCH_ERR_SIGNATURE, 0, 0);
        close(fd);
        return -1;
    }
    if (validate_launch_policy(spec, minfo) != EDGEC_LAUNCH_OK) {
        free(payload);
        free(minfo);
        close_received(received, received_count);
        (void)report(fd, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0);
        close(fd);
        return -1;
    }

    int sidecar = strcmp(minfo->execution_profile, "sidecar") == 0;
    if (sidecar && !g_allow_sidecar_experimental) {
        /* Tier B stays unchartered: no-exec after the launcher exec is not
         * enforceable with the current seccomp filter, so fail closed unless
         * an operator explicitly starts the launcher in experimental mode. */
        log_msg("refusing sidecar profile without --allow-sidecar-experimental", spec->app_id);
        free(payload);
        free(minfo);
        close_received(received, received_count);
        (void)report(fd, EDGEC_LAUNCH_ERR_PRIVILEGE, 0, 0);
        close(fd);
        return -1;
    }
    if (!sidecar) {
        /* Native/wasm/script always keep the seccomp minimal filter: socket()
         * is denied and allowlisted egress only leaves through the proxy fd. */
        spec->seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    }
    *minfo_out = minfo;
    *payload_out = payload;
    *payload_len_out = payload_len;
    return 0;
}

static int handle_client_materialize_target(const launch_spec_t *spec,
                                            const eapp_manifest_info_t *minfo, uint8_t *payload,
                                            size_t payload_len, uint32_t *target_kind,
                                            uint8_t sha256[32], char target[], size_t target_size,
                                            int *target_fd, int *script_fd, char reason[],
                                            size_t reason_size) {
    int sidecar = strcmp(minfo->execution_profile, "sidecar") == 0;
    int native = strcmp(minfo->execution_profile, "native") == 0;
    int script = strcmp(minfo->execution_profile, "script") == 0;
    int rc = EDGEC_LAUNCH_OK;
    *target_kind = HELPER_TARGET_APP_HOST;
    snprintf(target, target_size, "app-host");
    if (native) {
        rc = launcher_materialize_native(g_apps_root, spec->app_id, payload, payload_len,
                                         minfo->entry_sha256, target, target_size, target_fd,
                                         reason, reason_size);
        if (rc == EDGEC_LAUNCH_OK && hex_to_digest(minfo->entry_sha256, sha256) != 0) {
            if (*target_fd >= 0) close(*target_fd);
            *target_fd = -1;
            rc = EDGEC_LAUNCH_ERR_SIGNATURE;
        }
        *target_kind = HELPER_TARGET_NATIVE_MEMFD;
    } else if (sidecar) {
        rc = launcher_materialize_sidecar_memfd(payload, payload_len, target, target_size,
                                                target_fd, sha256, reason, reason_size);
        *target_kind = HELPER_TARGET_SIDECAR_PAYLOAD;
    } else if (script) {
        rc = launcher_materialize_script(g_apps_root, spec->app_id, payload, payload_len,
                                         minfo->entry_sha256, target, target_size, script_fd,
                                         reason, reason_size);
        if (rc == EDGEC_LAUNCH_OK && hex_to_digest(minfo->entry_sha256, sha256) != 0) {
            if (*script_fd >= 0) close(*script_fd);
            *script_fd = -1;
            rc = EDGEC_LAUNCH_ERR_SIGNATURE;
        }
        *target_kind = HELPER_TARGET_APP_HOST_SCRIPT;
    }
    if (rc == EDGEC_LAUNCH_OK && (sidecar || native || script)) {
        fprintf(stderr, "edgeos-launcher: %s %s target %s\n",
                native ? "native" : (sidecar ? "sidecar" : "script"), spec->app_id, target);
    }
    return rc;
}

static void handle_client(int fd) {
    launch_spec_t spec;
    char *args[EDGEC_LAUNCH_ARG_MAX];
    char *env[EDGEC_LAUNCH_ARG_MAX];
    int received[EDGEC_LAUNCH_FD_MAX];
    for (size_t i = 0; i < EDGEC_LAUNCH_FD_MAX; i++) received[i] = -1;
    size_t received_count = 0;
    pid_t peer_pid = 0;
    if (handle_client_read_request(fd, &spec, args, env, received, &received_count, &peer_pid) !=
        0) {
        return;
    }

    char reason[200];
    eapp_manifest_info_t *minfo = NULL;
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    if (handle_client_load_manifest(fd, &spec, &minfo, &payload, &payload_len, reason,
                                    sizeof(reason), received, received_count) != 0) {
        return;
    }

    uint32_t target_kind = HELPER_TARGET_APP_HOST;
    uint8_t sha256[32];
    memset(sha256, 0, sizeof(sha256));
    char target[PATH_MAX];
    int target_fd = -1;
    int script_fd = -1;
    int rc = handle_client_materialize_target(&spec, minfo, payload, payload_len, &target_kind,
                                              sha256, target, sizeof(target), &target_fd,
                                              &script_fd, reason, sizeof(reason));
    free(payload);
    if (rc != EDGEC_LAUNCH_OK) {
        if (target_fd >= 0) close(target_fd);
        if (script_fd >= 0) close(script_fd);
        fprintf(stderr, "edgeos-launcher: refused %s: %s\n", spec.app_id, reason);
        free(minfo);
        close_received(received, received_count);
        (void)report(fd, rc, 0, 0);
        close(fd);
        return;
    }

    app_slot_t *slot = free_slot();
    if (!slot) {
        if (target_fd >= 0) close(target_fd);
        if (script_fd >= 0) close(script_fd);
        free(minfo);
        close_received(received, received_count);
        (void)report(fd, EDGEC_LAUNCH_ERR_SYSTEM, 0, 0);
        close(fd);
        return;
    }
    int hfd = helper_client_connect(g_active_helper_socket);
    if (hfd < 0) {
        if (target_fd >= 0) close(target_fd);
        if (script_fd >= 0) close(script_fd);
        free(minfo);
        close_received(received, received_count);
        (void)report(fd, EDGEC_LAUNCH_ERR_SYSTEM, 0, 0);
        close(fd);
        return;
    }
    rc = prepare_data_dir_via_helper(hfd, &spec, minfo);
    if (rc != EDGEC_LAUNCH_OK) {
        char detail[160];
        snprintf(detail, sizeof(detail), "%s (code %d)", spec.app_id, rc);
        log_msg("data_dir preparation rejected", detail);
        close(hfd);
        if (target_fd >= 0) close(target_fd);
        if (script_fd >= 0) close(script_fd);
        free(minfo);
        close_received(received, received_count);
        (void)report(fd, rc, 0, 0);
        close(fd);
        return;
    }
    size_t total_fds = received_count;
    script_spawn_argv_t script_argv;
    memset(&script_argv, 0, sizeof(script_argv));
    script_argv.child_fd = -1;
    if (strcmp(minfo->execution_profile, "script") == 0) {
        int prep_rc = prepare_script_spawn(&spec, minfo, args, env, received, &total_fds,
                                           &script_fd, &script_argv, reason, sizeof(reason));
        if (prep_rc != EDGEC_LAUNCH_OK) {
            close(hfd);
            if (target_fd >= 0) close(target_fd);
            if (script_fd >= 0) close(script_fd);
            free(script_argv.grants);
            free(minfo);
            close_received(received, received_count);
            (void)report(fd, prep_rc, 0, 0);
            close(fd);
            return;
        }
    }
    const char *egress_list[APP_SPEC_MAX_EGRESS_HOSTS];
    for (size_t i = 0; i < minfo->egress_host_count; i++) {
        egress_list[i] = minfo->egress_hosts[i];
    }
    pid_t pid = 0;
    uint32_t degraded = 0;
    rc = helper_client_spawn(hfd, &spec, target_kind, sha256, (const char *const *)args,
                             (const char *const *)env, egress_list, minfo->egress_host_count,
                             received, target_fd, script_argv.child_fd, &pid, &degraded, NULL,
                             NULL, 0);
    if (target_fd >= 0) close(target_fd);
    free(script_argv.grants);
    close_received(received, total_fds);
    if (rc != EDGEC_LAUNCH_OK) {
        char detail[160];
        snprintf(detail, sizeof(detail), "%s (code %d)", spec.app_id, rc);
        log_msg("helper spawn rejected", detail);
        close(hfd);
        free(minfo);
        (void)report(fd, rc, degraded, 0);
        close(fd);
        return;
    }
    slot->used = 1;
    slot->pid = pid;
    slot->peer_pid = peer_pid;
    slot->conn_fd = fd;
    slot->helper_fd = hfd;
    slot->uid = spec.uid;
    slot->gid = spec.gid;
    snprintf(slot->app_id, sizeof(slot->app_id), "%s", spec.app_id);
    snprintf(slot->data_dir, sizeof(slot->data_dir), "%s", spec.data_dir);
    slot->storage_kb = minfo->has_storage_kb ? minfo->storage_kb : 0;
    slot->kill_deadline_ms = 0;
    slot->pending_count = 0;
    if (spec.cgroup_path[0]) {
        snprintf(slot->cgroup_leaf, sizeof(slot->cgroup_leaf), "%s", spec.cgroup_path);
    } else {
        snprintf(slot->cgroup_leaf, sizeof(slot->cgroup_leaf), "edgeos/%s", spec.app_id);
    }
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
     * Non-root launcher owns the socket and chowns it to its own group + 0660;
     * a failure is fail-closed. Environments without the group keep 0600. */
    struct group *group = getgrnam("edge-launcher");
    if (group) {
        uid_t owner = geteuid() == 0 ? 0 : geteuid();
        if (chown(tmp, owner, group->gr_gid) != 0 || chmod(tmp, 0660) != 0) {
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
            "[--pubkey PATH] [--apps-root PATH] [--cgroup-root PATH] [--helper-socket PATH] "
            "[--helper-bin PATH] [--data-root PATH]... [--forbid-root] "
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

static int start_helper_child(const char *socket_path) {
    char bin[PATH_MAX];
    if (g_helper_bin && g_helper_bin[0]) {
        snprintf(bin, sizeof(bin), "%s", g_helper_bin);
    } else {
        char exe[PATH_MAX];
        ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (len <= 0) {
            log_msg("cannot resolve launcher executable", NULL);
            return -1;
        }
        exe[len] = '\0';
        char *slash = strrchr(exe, '/');
        if (!slash) return -1;
        *slash = '\0';
        int n = snprintf(bin, sizeof(bin), "%s/edgeos-launcher-helper", exe);
        if (n < 0 || (size_t)n >= sizeof(bin)) return -1;
    }
    if (access(bin, X_OK) != 0) {
        log_msg("helper binary unavailable", bin);
        return -1;
    }
    int n = snprintf(g_auto_helper_socket, sizeof(g_auto_helper_socket), "%s.helper", socket_path);
    if (n < 0 || (size_t)n >= sizeof(g_auto_helper_socket) ||
        strlen(g_auto_helper_socket) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
        log_msg("helper socket path too long", socket_path);
        return -1;
    }
    char uid_text[32];
    snprintf(uid_text, sizeof(uid_text), "%u", (unsigned)geteuid());
    const char *hargv[48];
    int argc = 0;
    hargv[argc++] = bin;
    hargv[argc++] = "--socket";
    hargv[argc++] = g_auto_helper_socket;
    hargv[argc++] = "--allowed-uid";
    hargv[argc++] = uid_text;
    hargv[argc++] = "--apps-root";
    hargv[argc++] = g_apps_root;
    hargv[argc++] = "--cgroup-root";
    hargv[argc++] = g_cgroup_root;
    for (size_t i = 0; i < g_data_root_count; i++) {
        hargv[argc++] = "--data-root";
        hargv[argc++] = g_data_roots[i];
    }
    if (g_egress_allow[0]) {
        hargv[argc++] = "--allow-egress";
        hargv[argc++] = g_egress_allow;
    }
    if (g_allow_egress_loopback) hargv[argc++] = "--allow-egress-loopback";
    if (g_allow_sidecar_experimental) hargv[argc++] = "--allow-sidecar-experimental";
    hargv[argc] = NULL;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
        execv(bin, (char *const *)(uintptr_t)hargv);
        _exit(127);
    }
    g_helper_child_pid = pid;
    g_active_helper_socket = g_auto_helper_socket;
    if (helper_client_wait_ready(g_active_helper_socket, 5000) != 0) {
        log_msg("helper did not answer PING", g_active_helper_socket);
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        g_helper_child_pid = 0;
        return -1;
    }
    return 0;
}

static int connect_external_helper(const char *path) {
    g_active_helper_socket = path;
    if (helper_client_wait_ready(path, 5000) != 0) {
        log_msg("external helper did not answer PING", path);
        return -1;
    }
    return 0;
}

static int init_data_roots(void) {
    if (g_data_root_count == 0) {
        g_data_roots[0] = "/var/edgeos/data/apps";
        g_data_root_count = 1;
    }
    return 0;
}

static void accept_clients(void) {
    for (;;) {
        int client = accept4(g_listen_fd, NULL, NULL, SOCK_CLOEXEC);
        if (client < 0) break;
        handle_client(client);
    }
}

static void handle_signal_events(void) {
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
            for (int s = 0; s < MAX_APPS; s++) {
                if (g_apps[s].used) terminate_slot(&g_apps[s]);
            }
        }
    }
}

static void handle_helper_revents(app_slot_t *slot, short revents) {
    helper_event_t ev;
    memset(&ev, 0, sizeof(ev));
    int erc = -1;
    if (revents & POLLIN) {
        erc = helper_client_recv_event(slot->helper_fd, &ev);
    } else if (revents & (POLLHUP | POLLERR)) {
        erc = 1;
    } else {
        return;
    }
    if (erc == 0) {
        send_exit_notice(slot, ev.exit_status, ev.term_signal);
        clear_slot(slot);
    } else if (erc == 1 || erc == -1) {
        send_exit_notice(slot, -1, 0);
        clear_slot(slot);
    }
}

static void stop_helper_child(void) {
    if (g_helper_child_pid <= 0) return;
    (void)kill(g_helper_child_pid, SIGTERM);
    int status = 0;
    int reaped = 0;
    for (int i = 0; i < 200; i++) {
        if (waitpid(g_helper_child_pid, &status, WNOHANG) == g_helper_child_pid) {
            reaped = 1;
            break;
        }
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 10000000L};
        nanosleep(&pause, NULL);
    }
    if (!reaped) {
        (void)kill(g_helper_child_pid, SIGKILL);
        while (waitpid(g_helper_child_pid, &status, 0) < 0 && errno == EINTR) {}
    }
    g_helper_child_pid = 0;
}

typedef struct {
    const char *name;
    int has_value;
    const char **target;
    int (*handler)(const char *value);
} launcher_option_t;

static int opt_set_data_root(const char *value) {
    if (g_data_root_count >= MAX_DATA_ROOTS || !helper_data_dir_text_valid(value)) {
        log_msg("bad --data-root value", value ? value : "");
        return -1;
    }
    g_data_roots[g_data_root_count++] = value;
    return 0;
}

static int opt_add_allowed_uid(const char *value) {
    char *stop = NULL;
    unsigned long uid_value = strtoul(value, &stop, 10);
    if (!stop || *stop != '\0' || uid_value > UINT32_MAX ||
        add_allowed_uid((uid_t)uid_value) != 0) {
        log_msg("bad --allowed-uid value", value ? value : "");
        return -1;
    }
    return 0;
}

static int opt_add_egress(const char *value) {
    if (validate_egress_csv(value) != 0) {
        log_msg("bad --allow-egress value", value ? value : "");
        return -1;
    }
    size_t used = strlen(g_egress_allow);
    int n = snprintf(g_egress_allow + used, sizeof(g_egress_allow) - used, "%s%s",
                     used && value[0] ? "," : "", value);
    if (n < 0 || (size_t)n >= sizeof(g_egress_allow) - used) {
        log_msg("--allow-egress list too long", value ? value : "");
        return -1;
    }
    return 0;
}

static int opt_set_allow_loopback(const char *value) {
    (void)value;
    g_allow_egress_loopback = 1;
    return 0;
}

static int opt_set_allow_sidecar(const char *value) {
    (void)value;
    g_allow_sidecar_experimental = 1;
    return 0;
}

static int opt_set_forbid_root(const char *value) {
    (void)value;
    g_forbid_root = 1;
    return 0;
}

static const launcher_option_t k_launcher_options[] = {
    {"--socket", 1, &g_cli_socket_path, NULL},
    {"--peers-file", 1, &g_cli_peers_file, NULL},
    {"--pubkey", 1, &g_pubkey, NULL},
    {"--apps-root", 1, &g_apps_root, NULL},
    {"--cgroup-root", 1, &g_cgroup_root, NULL},
    {"--helper-socket", 1, &g_helper_socket, NULL},
    {"--helper-bin", 1, &g_helper_bin, NULL},
    {"--data-root", 1, NULL, opt_set_data_root},
    {"--allowed-uid", 1, NULL, opt_add_allowed_uid},
    {"--allow-egress", 1, NULL, opt_add_egress},
    {"--allow-egress-loopback", 0, NULL, opt_set_allow_loopback},
    {"--allow-sidecar-experimental", 0, NULL, opt_set_allow_sidecar},
    {"--forbid-root", 0, NULL, opt_set_forbid_root},
};

int main(int argc, char **argv) {
    launcher_config_load();
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_cli_socket_path = launcher_config_get("EDGEC_LAUNCHER_SOCKET");
    if (!g_cli_socket_path || !g_cli_socket_path[0]) {
        g_cli_socket_path = EDGEC_LAUNCHER_SOCKET_DEFAULT;
    }
    g_cli_peers_file = launcher_config_get("EDGEC_LAUNCHER_PEERS");
    if (!g_cli_peers_file || !g_cli_peers_file[0]) g_cli_peers_file = EDGEC_LAUNCHER_PEERS_DEFAULT;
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
        }
        const launcher_option_t *found = NULL;
        for (size_t k = 0; k < sizeof(k_launcher_options) / sizeof(k_launcher_options[0]); k++) {
            if (strcmp(arg, k_launcher_options[k].name) == 0) {
                found = &k_launcher_options[k];
                break;
            }
        }
        if (!found) {
            usage(argv[0]);
            return 2;
        }
        const char *value = NULL;
        if (found->has_value) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 2;
            }
            value = argv[++i];
        }
        if (found->target) *found->target = value;
        if (found->handler && found->handler(value) != 0) return 2;
    }
    (void)init_data_roots();
    if (g_forbid_root && geteuid() == 0) {
        log_msg("refusing to run as root with --forbid-root", NULL);
        return 2;
    }
    if (load_peers_file(g_cli_peers_file) != 0) return 2;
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
    if (g_helper_socket) {
        if (connect_external_helper(g_helper_socket) != 0) return 2;
    } else if (start_helper_child(g_cli_socket_path) != 0) {
        return 2;
    }
    g_listen_fd = open_listen_socket(g_cli_socket_path);
    if (g_listen_fd < 0) {
        log_msg("cannot listen", strerror(errno));
        stop_helper_child();
        if (g_active_helper_socket == g_auto_helper_socket) unlink(g_auto_helper_socket);
        if (g_signal_fd >= 0) close(g_signal_fd);
        return 2;
    }
    for (int i = 0; i < MAX_APPS; i++) {
        g_apps[i].conn_fd = -1;
        g_apps[i].helper_fd = -1;
        g_apps[i].pending_count = 0;
    }
    (void)edge_sd_notify_ready();
    log_msg("listening", g_cli_socket_path);

    uint64_t last_watchdog = mono_ms();
    while (!g_terminate || any_apps()) {
        if (g_terminate && !any_apps()) break;

        struct pollfd pfds[2 + 2 * MAX_APPS];
        int slot_index[2 + 2 * MAX_APPS];
        uint8_t roles[2 + 2 * MAX_APPS];
        int count = 0;
        int listen_fd = g_listen_fd;
        if (listen_fd >= 0) {
            pfds[count] = (struct pollfd){.fd = listen_fd, .events = POLLIN};
            slot_index[count] = -1;
            roles[count++] = 0;
        }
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
            if (slot->helper_fd >= 0) {
                pfds[count] = (struct pollfd){.fd = slot->helper_fd, .events = POLLIN};
                slot_index[count] = i;
                roles[count++] = 2;
            }
        }
        int pr = poll(pfds, (nfds_t)count, 500);
        if (pr < 0 && errno != EINTR) break;

        if (pr > 0) {
            /* Drain existing slots before accepting new launch requests: a
             * stop->start on the same app_id closes the old control fd before
             * the new connect, so the terminate must reach the helper first. */
            int first_non_listen = listen_fd >= 0 ? 1 : 0;
            int listen_ready = listen_fd >= 0 && (pfds[0].revents & POLLIN);
            for (int i = first_non_listen; i < count; i++) {
                if (!pfds[i].revents) continue;
                if (roles[i] == 0) {
                    handle_signal_events();
                } else {
                    app_slot_t *slot = &g_apps[slot_index[i]];
                    if (!slot->used) continue;
                    if (roles[i] == 1) {
                        if (slot->conn_fd == pfds[i].fd) terminate_slot(slot);
                    } else if (slot->helper_fd == pfds[i].fd) {
                        handle_helper_revents(slot, pfds[i].revents);
                    }
                }
            }
            if (listen_ready && g_listen_fd == listen_fd) accept_clients();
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
        if (g_apps[i].helper_fd >= 0 && g_apps[i].pid > 0) {
            (void)helper_client_kill(g_apps[i].helper_fd, g_apps[i].app_id, g_apps[i].uid,
                                     g_apps[i].gid, NULL, NULL, 0);
        }
        clear_slot(&g_apps[i]);
    }
    stop_helper_child();
    if (g_listen_fd >= 0) close(g_listen_fd);
    if (g_signal_fd >= 0) close(g_signal_fd);
    return 0;
}
