#define _GNU_SOURCE

#include "helper_client.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define HELPER_IO_TIMEOUT_MS 5000

static uint32_t g_request_counter;

static uint64_t mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int connect_socket(const char *path) {
    if (!path || !path[0]) return -1;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t len = strlen(path);
    if (len >= sizeof(addr.sun_path)) {
        close(fd);
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(addr.sun_path, path, len + 1);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len + 1);
    int rc;
    do {
        rc = connect(fd, (struct sockaddr *)&addr, addr_len);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int helper_client_connect(const char *socket_path) {
    return connect_socket(socket_path);
}

static int send_request(int fd, const helper_request_t *req, const uint8_t *tail, size_t tail_len,
                        const int fds[], size_t fd_count) {
    struct iovec iov[2];
    iov[0].iov_base = (void *)(uintptr_t)req;
    iov[0].iov_len = sizeof(*req);
    iov[1].iov_base = (void *)(uintptr_t)tail;
    iov[1].iov_len = tail_len;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = iov;
    msg.msg_iovlen = tail_len > 0 ? 2u : 1u;
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(HELPER_FD_MAX * sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    if (fd_count > 0) {
        if (fd_count > HELPER_FD_MAX || !fds) return -1;
        msg.msg_control = control.buf;
        msg.msg_controllen = CMSG_SPACE(fd_count * sizeof(int));
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        if (!cmsg) return -1;
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(fd_count * sizeof(int));
        memcpy(CMSG_DATA(cmsg), fds, fd_count * sizeof(int));
    }
    size_t total = sizeof(*req) + tail_len;
    ssize_t sent;
    do {
        sent = sendmsg(fd, &msg, MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    return sent == (ssize_t)total ? 0 : -1;
}

static int stash_event(helper_event_t *stash, size_t *stash_count, size_t stash_cap,
                       const helper_event_t *ev) {
    if (!stash || !stash_count) return -1;
    if (*stash_count >= stash_cap) return -1;
    stash[*stash_count] = *ev;
    (*stash_count)++;
    return 0;
}

static int recv_response(int fd, uint32_t request_id, helper_response_t *resp,
                         helper_event_t *stash, size_t *stash_count, size_t stash_cap) {
    uint64_t deadline = mono_ms() + HELPER_IO_TIMEOUT_MS;
    for (;;) {
        uint64_t now = mono_ms();
        int remaining = now >= deadline ? 0 : (int)(deadline - now);
        if (remaining <= 0) return EDGEC_LAUNCH_ERR_TIMEOUT;
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int pr;
        do {
            pr = poll(&pfd, 1, remaining);
        } while (pr < 0 && errno == EINTR);
        if (pr == 0) return EDGEC_LAUNCH_ERR_TIMEOUT;
        if (pr < 0) return EDGEC_LAUNCH_ERR_SYSTEM;
        union {
            helper_response_t resp;
            helper_event_t ev;
            uint8_t raw[sizeof(helper_response_t) > sizeof(helper_event_t)
                              ? sizeof(helper_response_t)
                              : sizeof(helper_event_t)];
        } buf;
        memset(&buf, 0, sizeof(buf));
        ssize_t n;
        do {
            n = recv(fd, &buf, sizeof(buf), 0);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) return EDGEC_LAUNCH_ERR_SYSTEM;
        if (n == (ssize_t)sizeof(helper_event_t) &&
            buf.ev.magic == HELPER_EVENT_MAGIC) {
            if (buf.ev.version != HELPER_VERSION) return EDGEC_LAUNCH_ERR_PROTOCOL;
            if (stash_event(stash, stash_count, stash_cap, &buf.ev) != 0) {
                return EDGEC_LAUNCH_ERR_SYSTEM;
            }
            continue;
        }
        if (n != (ssize_t)sizeof(helper_response_t) || buf.resp.magic != HELPER_MAGIC ||
            buf.resp.version != HELPER_VERSION || buf.resp.request_id != request_id) {
            return EDGEC_LAUNCH_ERR_PROTOCOL;
        }
        *resp = buf.resp;
        return 0;
    }
}

static uint32_t next_request_id(void) {
    g_request_counter++;
    if (g_request_counter == 0) g_request_counter = 1;
    return g_request_counter;
}

static void init_request(helper_request_t *req, uint32_t op, const char *app_id, uint32_t uid,
                         uint32_t gid, const char *data_dir) {
    memset(req, 0, sizeof(*req));
    req->magic = HELPER_MAGIC;
    req->version = HELPER_VERSION;
    req->op = op;
    req->request_id = next_request_id();
    req->uid = uid;
    req->gid = gid;
    if (app_id) snprintf(req->app_id, sizeof(req->app_id), "%s", app_id);
    if (data_dir) snprintf(req->data_dir, sizeof(req->data_dir), "%s", data_dir);
}

static int call_simple(int fd, helper_request_t *req, uint64_t *usage, helper_event_t *stash,
                       size_t *stash_count, size_t stash_cap) {
    if (helper_request_validate(req) != 0) return EDGEC_LAUNCH_ERR_ARG;
    if (send_request(fd, req, NULL, 0, NULL, 0) != 0) return EDGEC_LAUNCH_ERR_SYSTEM;
    helper_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int rc = recv_response(fd, req->request_id, &resp, stash, stash_count, stash_cap);
    if (rc != 0) return rc;
    if (resp.op != req->op) return EDGEC_LAUNCH_ERR_PROTOCOL;
    if (resp.error_code != 0) return resp.error_code;
    if (usage) *usage = resp.usage_bytes;
    return 0;
}

int helper_client_ping(int fd) {
    helper_request_t req;
    init_request(&req, HELPER_OP_PING, "ping", HELPER_UID_MIN, HELPER_UID_MIN, "");
    return call_simple(fd, &req, NULL, NULL, NULL, 0);
}

int helper_client_wait_ready(const char *socket_path, int timeout_ms) {
    uint64_t deadline = mono_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        int fd = connect_socket(socket_path);
        if (fd >= 0) {
            int rc = helper_client_ping(fd);
            close(fd);
            if (rc == 0) return 0;
        }
        uint64_t now = mono_ms();
        if (now >= deadline) return -1;
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 50000000L};
        nanosleep(&pause, NULL);
    }
}

int helper_client_prepare_data_dir(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                                   const char *data_dir, helper_event_t *stash, size_t *stash_count,
                                   size_t stash_cap) {
    helper_request_t req;
    init_request(&req, HELPER_OP_PREPARE_DATA_DIR, app_id, uid, gid, data_dir);
    return call_simple(fd, &req, NULL, stash, stash_count, stash_cap);
}

int helper_client_query_usage(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                              const char *data_dir, uint64_t *usage, helper_event_t *stash,
                              size_t *stash_count, size_t stash_cap) {
    if (!usage) return EDGEC_LAUNCH_ERR_ARG;
    helper_request_t req;
    init_request(&req, HELPER_OP_QUERY_USAGE, app_id, uid, gid, data_dir);
    return call_simple(fd, &req, usage, stash, stash_count, stash_cap);
}

int helper_client_spawn(int fd, const launch_spec_t *spec, uint32_t target_kind,
                        const uint8_t sha256[32], const char *const args[],
                        const char *const env[], const char *const egress[], size_t egress_count,
                        const int inherit_fds[], int target_fd, int exclude_fd, pid_t *pid,
                        uint32_t *degraded, helper_event_t *stash, size_t *stash_count,
                        size_t stash_cap) {
    if (!spec || !pid) return EDGEC_LAUNCH_ERR_ARG;
    helper_request_t req;
    init_request(&req, HELPER_OP_SPAWN, spec->app_id, spec->uid, spec->gid, spec->data_dir);
    req.spec = *spec;
    req.target_kind = target_kind;
    req.fd_count = spec->fd_count;
    req.exclude_fd = exclude_fd > 0 ? (uint32_t)exclude_fd : 0u;
    req.argv_count = spec->argv_count;
    req.env_count = spec->env_count;
    req.egress_count = (uint32_t)egress_count;
    if (sha256) memcpy(req.sha256, sha256, sizeof(req.sha256));
    req.flags = HELPER_FLAG_RO_ROOT;
    if (target_kind == HELPER_TARGET_NATIVE_MEMFD) {
        req.flags |= HELPER_FLAG_SECCOMP_NATIVE;
    } else if (spec->seccomp_profile == EDGEC_LAUNCH_SECCOMP_MINIMAL) {
        req.flags |= HELPER_FLAG_SECCOMP_MINIMAL;
    }
    if ((spec->argv_count > 0 && !args) || (spec->env_count > 0 && !env) ||
        (egress_count > 0 && !egress) || (spec->fd_count > 0 && !inherit_fds)) {
        return EDGEC_LAUNCH_ERR_ARG;
    }
    if (egress_count > HELPER_EGRESS_MAX) return EDGEC_LAUNCH_ERR_ARG;

    static uint8_t tail[HELPER_WIRE_MAX - sizeof(helper_request_t)];
    size_t tail_len = 0;
    for (uint32_t i = 0; i < spec->argv_count; i++) {
        if (!args[i]) return EDGEC_LAUNCH_ERR_ARG;
        size_t len = strnlen(args[i], HELPER_ARG_BYTES_MAX + 1u);
        if (len > HELPER_ARG_BYTES_MAX || tail_len + len + 1 > sizeof(tail)) {
            return EDGEC_LAUNCH_ERR_ARG;
        }
        memcpy(tail + tail_len, args[i], len + 1);
        tail_len += len + 1;
    }
    for (uint32_t i = 0; i < spec->env_count; i++) {
        if (!env[i]) return EDGEC_LAUNCH_ERR_ARG;
        size_t len = strnlen(env[i], HELPER_ARG_BYTES_MAX + 1u);
        if (len > HELPER_ARG_BYTES_MAX || tail_len + len + 1 > sizeof(tail)) {
            return EDGEC_LAUNCH_ERR_ARG;
        }
        memcpy(tail + tail_len, env[i], len + 1);
        tail_len += len + 1;
    }
    for (size_t i = 0; i < egress_count; i++) {
        if (!egress[i]) return EDGEC_LAUNCH_ERR_ARG;
        size_t len = strnlen(egress[i], 256u);
        if (len >= 256u || tail_len + len + 1 > sizeof(tail)) {
            return EDGEC_LAUNCH_ERR_ARG;
        }
        memcpy(tail + tail_len, egress[i], len + 1);
        tail_len += len + 1;
    }
    req.payload_len = (uint32_t)tail_len;
    if (helper_request_validate(&req) != 0) return EDGEC_LAUNCH_ERR_ARG;
    helper_tail_strings_t parsed;
    if (helper_tail_parse(&req, tail, tail_len, &parsed) != 0) return EDGEC_LAUNCH_ERR_ARG;

    int fds[HELPER_FD_MAX];
    size_t fd_count = spec->fd_count;
    for (uint32_t i = 0; i < spec->fd_count; i++) fds[i] = inherit_fds[i];
    if (target_kind != HELPER_TARGET_APP_HOST && target_kind != HELPER_TARGET_APP_HOST_SCRIPT) {
        if (target_fd < 0 || fd_count >= HELPER_FD_MAX) return EDGEC_LAUNCH_ERR_ARG;
        fds[fd_count++] = target_fd;
    }
    if (send_request(fd, &req, tail, tail_len, fds, fd_count) != 0) {
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    helper_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int rc = recv_response(fd, req.request_id, &resp, stash, stash_count, stash_cap);
    if (rc != 0) return rc;
    if (resp.op != HELPER_OP_SPAWN) return EDGEC_LAUNCH_ERR_PROTOCOL;
    if (resp.error_code != 0) {
        if (degraded) *degraded = resp.degraded;
        return resp.error_code;
    }
    if (resp.pid <= 0) return EDGEC_LAUNCH_ERR_PROTOCOL;
    *pid = (pid_t)resp.pid;
    if (degraded) *degraded = resp.degraded;
    return EDGEC_LAUNCH_OK;
}

int helper_client_terminate(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                            helper_event_t *stash, size_t *stash_count, size_t stash_cap) {
    helper_request_t req;
    init_request(&req, HELPER_OP_TERMINATE, app_id, uid, gid, "");
    return call_simple(fd, &req, NULL, stash, stash_count, stash_cap);
}

int helper_client_kill(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                       helper_event_t *stash, size_t *stash_count, size_t stash_cap) {
    helper_request_t req;
    init_request(&req, HELPER_OP_KILL, app_id, uid, gid, "");
    return call_simple(fd, &req, NULL, stash, stash_count, stash_cap);
}

int helper_client_recv_event(int fd, helper_event_t *ev) {
    uint8_t buf[sizeof(helper_response_t) > sizeof(helper_event_t) ? sizeof(helper_response_t)
                                                                   : sizeof(helper_event_t)];
    ssize_t n;
    do {
        n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
    } while (n < 0 && errno == EINTR);
    if (n == 0) return 1;
    if (n < 0) return errno == EAGAIN ? -2 : 1;
    if (n != (ssize_t)sizeof(helper_event_t)) return -1;
    helper_event_t event;
    memcpy(&event, buf, sizeof(event));
    if (event.magic != HELPER_EVENT_MAGIC || event.version != HELPER_VERSION) return -1;
    if (ev) *ev = event;
    return 0;
}
