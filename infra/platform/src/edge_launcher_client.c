#define _GNU_SOURCE

#include "edge_launcher_port.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct {
    uint32_t magic;
    int32_t error_code;
    uint32_t degraded;
    uint32_t reserved;
    int32_t pid;
    int32_t reserved2;
} launch_report_t;

_Static_assert(sizeof(launch_report_t) == 24, "launch report is wire-stable");
_Static_assert(sizeof(launch_exit_t) == 16, "launch exit is wire-stable");

static const char *socket_path(const char *configured) {
    return (configured && configured[0]) ? configured : EDGEC_LAUNCHER_SOCKET_DEFAULT;
}

static int build_wire(const launch_spec_t *spec, const char *const args[],
                      const char *const env[], uint8_t *buf, size_t cap, size_t *out_len) {
    if (sizeof(*spec) > cap) return EDGEC_LAUNCH_ERR_ARG;
    if ((spec->argv_count > 0 && !args) || (spec->env_count > 0 && !env)) {
        return EDGEC_LAUNCH_ERR_ARG;
    }
    memcpy(buf, spec, sizeof(*spec));
    size_t off = sizeof(*spec);
    for (uint32_t i = 0; i < spec->argv_count; i++) {
        if (!args[i]) return EDGEC_LAUNCH_ERR_ARG;
        size_t len = strnlen(args[i], EDGEC_LAUNCH_ARG_BYTES_MAX + 1u);
        if (len > EDGEC_LAUNCH_ARG_BYTES_MAX || off + len + 1 > cap) return EDGEC_LAUNCH_ERR_ARG;
        memcpy(buf + off, args[i], len + 1);
        off += len + 1;
    }
    for (uint32_t i = 0; i < spec->env_count; i++) {
        if (edge_launcher_env_entry_valid(env[i]) != EDGEC_LAUNCH_OK) return EDGEC_LAUNCH_ERR_ARG;
        size_t len = strnlen(env[i], EDGEC_LAUNCH_ARG_BYTES_MAX + 1u);
        if (len > EDGEC_LAUNCH_ARG_BYTES_MAX || off + len + 1 > cap) return EDGEC_LAUNCH_ERR_ARG;
        memcpy(buf + off, env[i], len + 1);
        off += len + 1;
    }
    *out_len = off;
    return EDGEC_LAUNCH_OK;
}

static int connect_service(const char *configured) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    const char *path = socket_path(configured);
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
    struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    return fd;
}

int edge_launcher_spawn(const char *socket_path_config, const launch_spec_t *spec,
                        const char *const args[], const char *const env[],
                        const int inherit_fds[], launch_result_t *result) {
    if (!result) return EDGEC_LAUNCH_ERR_ARG;
    memset(result, 0, sizeof(*result));
    result->control_fd = -1;
    int rc = edge_launcher_validate_spec(spec);
    if (rc != EDGEC_LAUNCH_OK) {
        result->error_code = rc;
        return rc;
    }
    if (spec->fd_count > 0 && !inherit_fds) {
        result->error_code = EDGEC_LAUNCH_ERR_ARG;
        return EDGEC_LAUNCH_ERR_ARG;
    }
    for (uint32_t i = 0; i < spec->fd_count; i++) {
        if (inherit_fds[i] < 3 || fcntl(inherit_fds[i], F_GETFD) < 0) {
            result->error_code = EDGEC_LAUNCH_ERR_ARG;
            return EDGEC_LAUNCH_ERR_ARG;
        }
    }

    uint8_t wire[EDGEC_LAUNCH_WIRE_MAX];
    size_t wire_len = 0;
    rc = build_wire(spec, args, env, wire, sizeof(wire), &wire_len);
    if (rc != EDGEC_LAUNCH_OK) {
        result->error_code = rc;
        return rc;
    }

    int fd = connect_service(socket_path_config);
    if (fd < 0) {
        result->error_code = EDGEC_LAUNCH_ERR_SYSTEM;
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }

    struct iovec iov = {.iov_base = wire, .iov_len = wire_len};
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(EDGEC_LAUNCH_FD_MAX * sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (spec->fd_count > 0) {
        msg.msg_control = control.buf;
        msg.msg_controllen = CMSG_SPACE(spec->fd_count * sizeof(int));
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(spec->fd_count * sizeof(int));
        memcpy(CMSG_DATA(cmsg), inherit_fds, spec->fd_count * sizeof(int));
    }
    ssize_t sent;
    do {
        sent = sendmsg(fd, &msg, MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    int early_close = 0;
    if (sent != (ssize_t)wire_len) {
        if (sent < 0 && (errno == EPIPE || errno == ECONNRESET)) {
            /* The launcher may deny immediately on accept and close before
             * reading the request; its error report is still readable. */
            early_close = 1;
        } else {
            close(fd);
            result->error_code = EDGEC_LAUNCH_ERR_SYSTEM;
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
    }

    launch_report_t rep;
    ssize_t n;
    do {
        n = recv(fd, &rep, sizeof(rep), 0);
    } while (n < 0 && errno == EINTR);
    if (n != (ssize_t)sizeof(rep) || rep.magic != EDGEC_LAUNCH_REPORT_MAGIC) {
        close(fd);
        int report_rc = early_close ? EDGEC_LAUNCH_ERR_SYSTEM : EDGEC_LAUNCH_ERR_PROTOCOL;
        result->error_code = report_rc;
        return report_rc;
    }
    result->degraded = rep.degraded;
    result->error_code = rep.error_code;
    if (rep.error_code != 0) {
        close(fd);
        result->pid = 0;
        return rep.error_code;
    }
    result->pid = (pid_t)rep.pid;
    result->control_fd = fd;
    return EDGEC_LAUNCH_OK;
}

int edge_launcher_wait(launch_result_t *result, int timeout_ms, launch_exit_t *out) {
    if (!result || result->control_fd < 0) return EDGEC_LAUNCH_ERR_ARG;
    for (;;) {
        struct pollfd pfd = {.fd = result->control_fd, .events = POLLIN};
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return EDGEC_LAUNCH_ERR_SYSTEM;
        }
        if (pr == 0) return 1;
        launch_exit_t notice;
        ssize_t n = recv(result->control_fd, &notice, sizeof(notice), 0);
        if (n == 0) {
            /* Launcher closed without a notice: treat as exited, unknown status. */
            if (out) memset(out, 0, sizeof(*out));
            if (out) {
                out->magic = EDGEC_LAUNCH_EXIT_MAGIC;
                out->pid = result->pid;
                out->exit_status = -1;
            }
            result->pid = 0;
            return 0;
        }
        if (n != (ssize_t)sizeof(notice) || notice.magic != EDGEC_LAUNCH_EXIT_MAGIC) {
            return EDGEC_LAUNCH_ERR_PROTOCOL;
        }
        if (out) *out = notice;
        result->pid = 0;
        return 0;
    }
}

void edge_launcher_release(launch_result_t *result) {
    if (!result) return;
    if (result->control_fd >= 0) close(result->control_fd);
    result->control_fd = -1;
    result->pid = 0;
}

const edge_launcher_client_ops_t edge_launcher_client_ops = {
    .spawn = edge_launcher_spawn,
    .wait = edge_launcher_wait,
    .release = edge_launcher_release,
};
