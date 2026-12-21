#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "edge_fd_ipc.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "edge_log.h"

typedef union {
    char buf[CMSG_SPACE(sizeof(int))];
    struct cmsghdr align;
} edge_fd_control_t;

int edge_fd_send(int sock_fd, int fd_to_send) {
    if (sock_fd < 0 || fd_to_send < 0) return -1;
    struct msghdr msg = {0};
    edge_fd_control_t ctrl;
    memset(&ctrl, 0, sizeof(ctrl));

    struct iovec io = {.iov_base = (void *)"FD", .iov_len = 2};

    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl.buf;
    msg.msg_controllen = sizeof(ctrl.buf);

    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));

    memcpy(CMSG_DATA(cmsg), &fd_to_send, sizeof(int));

    ssize_t sent = sendmsg(sock_fd, &msg, 0);
    if (sent != (ssize_t)io.iov_len) {
        LOG_ERROR(LOG_CAT_BUS, "edge_fd_send failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

int edge_fd_recv(int sock_fd) {
    if (sock_fd < 0) return -1;
    struct msghdr msg = {0};
    char data[8];
    edge_fd_control_t ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    struct iovec io = {.iov_base = data, .iov_len = sizeof(data)};

    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl.buf;
    msg.msg_controllen = sizeof(ctrl.buf);

    if (recvmsg(sock_fd, &msg, MSG_CMSG_CLOEXEC) < 0) {
        LOG_ERROR(LOG_CAT_BUS, "edge_fd_recv failed: %s", strerror(errno));
        return -1;
    }
    if (msg.msg_flags & MSG_CTRUNC) {
        LOG_ERROR(LOG_CAT_BUS, "edge_fd_recv control data truncated");
        return -1;
    }

    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    if (cmsg && cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
        cmsg->cmsg_len >= CMSG_LEN(sizeof(int)) && cmsg->cmsg_len <= msg.msg_controllen) {
        int fd = -1;
        memcpy(&fd, CMSG_DATA(cmsg), sizeof(int));
        return fd;
    }
    return -1;
}
