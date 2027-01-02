#define _POSIX_C_SOURCE 200809L

#include "can_j1939_transport.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(sizeof(can_socketcan_frame_t) == CAN_SOCKETCAN_FRAME_SIZE,
               "SocketCAN frame must be 16 bytes");
_Static_assert(offsetof(can_socketcan_frame_t, can_id) == 0,
               "can_id must be at offset 0");
_Static_assert(offsetof(can_socketcan_frame_t, can_dlc) == 4,
               "can_dlc must be at offset 4");
_Static_assert(offsetof(can_socketcan_frame_t, data) == 8,
               "data must be at offset 8");

int can_socketcan_to_frame(const can_socketcan_frame_t *sc,
                           can_frame_t *out) {
    if (sc == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (sc->__pad != 0u || sc->__res0 != 0u || sc->len8_dlc != 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    if ((sc->can_id & CAN_SOCKETCAN_ERR_FLAG) != 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    if (sc->can_dlc > CAN_CLASSIC_MAX_DLC) {
        return CAN_J1939_ERR_INVALID;
    }
    bool extended = (sc->can_id & CAN_SOCKETCAN_EFF_FLAG) != 0u;
    bool rtr = (sc->can_id & CAN_SOCKETCAN_RTR_FLAG) != 0u;
    uint32_t id = sc->can_id & CAN_SOCKETCAN_EFF_MASK;
    if (!extended && id > CAN_CLASSIC_MAX_STD_ID) {
        return CAN_J1939_ERR_RANGE; /* reserved id bits set in std frame */
    }
    can_frame_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.id = id;
    tmp.extended = extended;
    tmp.rtr = rtr;
    tmp.dlc = sc->can_dlc;
    if (!rtr && sc->can_dlc > 0u) {
        memcpy(tmp.data, sc->data, sc->can_dlc);
    }
    int rc = can_frame_validate(&tmp);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    *out = tmp;
    return CAN_J1939_OK;
}

int can_frame_to_socketcan(const can_frame_t *frame,
                           can_socketcan_frame_t *out) {
    if (frame == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    int rc = can_frame_validate(frame);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    can_socketcan_frame_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    uint32_t id = frame->id & CAN_SOCKETCAN_EFF_MASK;
    if (frame->extended) {
        id |= CAN_SOCKETCAN_EFF_FLAG;
    }
    if (frame->rtr) {
        id |= CAN_SOCKETCAN_RTR_FLAG;
    }
    tmp.can_id = id;
    tmp.can_dlc = frame->dlc;
    if (!frame->rtr && frame->dlc > 0u) {
        memcpy(tmp.data, frame->data, frame->dlc);
    }
    *out = tmp;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Transport                                                                 */
/* ------------------------------------------------------------------------- */

int can_transport_init(can_transport_t *t, int fd) {
    if (t == NULL) {
        return CAN_TR_ERR_ARG;
    }
    memset(t, 0, sizeof(*t));
    t->fd = -1;
    if (fd < 0) {
        return CAN_TR_ERR_ARG;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        return CAN_TR_ERR_IO;
    }
    if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) {
        return CAN_TR_ERR_CONFIG;
    }
    if (!S_ISSOCK(st.st_mode) && !S_ISCHR(st.st_mode)) {
        return CAN_TR_ERR_CONFIG;
    }
    t->fd = fd;
    t->owned = 1;
    t->link_down = 0;
    return CAN_TR_OK;
}

void can_transport_close(can_transport_t *t) {
    if (t == NULL) {
        return;
    }
    if (t->owned && t->fd >= 0) {
        (void)close(t->fd);
    }
    t->fd = -1;
    t->owned = 0;
    t->link_down = 0;
}

bool can_transport_link_up(const can_transport_t *t) {
    return t != NULL && t->owned != 0 && t->fd >= 0 && t->link_down == 0;
}

static int transport_poll(can_transport_t *t, short events,
                          uint32_t timeout_ms, short *out_revents) {
    struct pollfd pfd;
    pfd.fd = t->fd;
    pfd.events = events;
    pfd.revents = 0;
    int timeout = timeout_ms > (uint32_t)INT_MAX ? INT_MAX : (int)timeout_ms;
    int rc = 0;
    do {
        rc = poll(&pfd, 1, timeout);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
        t->errors++;
        t->link_down = 1;
        return CAN_TR_ERR_IO;
    }
    if (rc == 0) {
        t->timeouts++;
        return CAN_TR_ERR_TIMEOUT;
    }
    *out_revents = pfd.revents;
    return CAN_TR_OK;
}

int can_transport_read_frame(can_transport_t *t, can_frame_t *out,
                             uint32_t timeout_ms) {
    if (t == NULL) {
        return CAN_TR_ERR_ARG;
    }
    if (t->owned == 0 || t->fd < 0) {
        return CAN_TR_ERR_ARG;
    }
    if (t->link_down != 0) {
        return CAN_TR_ERR_LINK_DOWN;
    }
    if (out == NULL) {
        return CAN_TR_ERR_ARG;
    }
    short revents = 0;
    int rc = transport_poll(t, POLLIN, timeout_ms, &revents);
    if (rc != CAN_TR_OK) {
        return rc;
    }
    if ((revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        t->errors++;
        t->link_down = 1;
        return CAN_TR_ERR_LINK_DOWN;
    }
    can_socketcan_frame_t raw;
    memset(&raw, 0, sizeof(raw));
    ssize_t n = 0;
    do {
        n = read(t->fd, &raw, sizeof(raw));
    } while (n < 0 && errno == EINTR);
    if (n == 0) {
        t->errors++;
        t->link_down = 1;
        return CAN_TR_ERR_LINK_DOWN;
    }
    if (n < 0) {
        if (errno == EAGAIN) { /* EWOULDBLOCK is the same value on Linux */
            t->timeouts++;
            return CAN_TR_ERR_TIMEOUT;
        }
        t->errors++;
        t->link_down = 1;
        if (errno == EIO || errno == ECONNRESET || errno == EPIPE ||
            errno == ENOTCONN) {
            return CAN_TR_ERR_LINK_DOWN;
        }
        return CAN_TR_ERR_IO;
    }
    if ((size_t)n < sizeof(raw)) {
        t->errors++;
        t->link_down = 1;
        return CAN_TR_ERR_SHORT;
    }
    can_frame_t decoded;
    rc = can_socketcan_to_frame(&raw, &decoded);
    if (rc != CAN_J1939_OK) {
        t->errors++;
        return CAN_TR_ERR_IO;
    }
    t->rx_frames++;
    *out = decoded;
    return CAN_TR_OK;
}

int can_transport_write_frame(can_transport_t *t, const can_frame_t *frame,
                              uint32_t timeout_ms) {
    if (t == NULL || frame == NULL) {
        return CAN_TR_ERR_ARG;
    }
    if (t->owned == 0 || t->fd < 0) {
        return CAN_TR_ERR_ARG;
    }
    if (t->link_down != 0) {
        return CAN_TR_ERR_LINK_DOWN;
    }
    can_socketcan_frame_t raw;
    int rc = can_frame_to_socketcan(frame, &raw);
    if (rc != CAN_J1939_OK) {
        return CAN_TR_ERR_ARG;
    }
    short revents = 0;
    rc = transport_poll(t, POLLOUT, timeout_ms, &revents);
    if (rc != CAN_TR_OK) {
        return rc;
    }
    if ((revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        t->errors++;
        t->link_down = 1;
        return CAN_TR_ERR_LINK_DOWN;
    }
    ssize_t n = 0;
    do {
        n = write(t->fd, &raw, sizeof(raw));
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        if (errno == EAGAIN) { /* EWOULDBLOCK is the same value on Linux */
            t->timeouts++;
            return CAN_TR_ERR_TIMEOUT;
        }
        t->errors++;
        t->link_down = 1;
        if (errno == EIO || errno == ECONNRESET || errno == EPIPE ||
            errno == ENOTCONN) {
            return CAN_TR_ERR_LINK_DOWN;
        }
        return CAN_TR_ERR_IO;
    }
    if (n == 0 || (size_t)n < sizeof(raw)) {
        t->errors++;
        t->link_down = 1;
        return CAN_TR_ERR_SHORT;
    }
    t->tx_frames++;
    return CAN_TR_OK;
}
