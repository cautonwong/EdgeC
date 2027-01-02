#define _POSIX_C_SOURCE 200809L

#include "bacnet_codec.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/socket.h>
#include <unistd.h>

/*
 * Adapter over a descriptor granted by the caller. Ownership stays with the
 * caller/granter: this translation unit never creates, connects, binds,
 * listens, configures or closes descriptors. Errors return -1 with errno
 * preserved from the underlying POSIX call.
 */

int bacnet_fd_init(bacnet_fd_t *handle, int granted_fd, bacnet_fd_kind_t kind) {
    if (!handle || granted_fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (kind != BACNET_FD_UDP && kind != BACNET_FD_SERIAL) {
        errno = EINVAL;
        return -1;
    }
    if (fcntl(granted_fd, F_GETFD) < 0) {
        return -1;
    }
    handle->fd = granted_fd;
    handle->kind = kind;
    return 0;
}

static ssize_t fd_send_udp(bacnet_fd_t *handle, const uint8_t *buf, size_t len) {
    ssize_t n;
    do {
        n = send(handle->fd, buf, len, 0);
    } while (n < 0 && errno == EINTR);
    return n;
}

static ssize_t fd_write_all_serial(bacnet_fd_t *handle, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(handle->fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        sent += (size_t)n;
    }
    if (len > (size_t)SSIZE_MAX) {
        errno = EINVAL;
        return -1;
    }
    return (ssize_t)len;
}

ssize_t bacnet_fd_send(bacnet_fd_t *handle, const uint8_t *buf, size_t len) {
    if (!handle || !buf || handle->fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (handle->kind == BACNET_FD_UDP) {
        if (len > (size_t)SSIZE_MAX) {
            errno = EINVAL;
            return -1;
        }
        return fd_send_udp(handle, buf, len);
    }
    if (handle->kind == BACNET_FD_SERIAL) {
        return fd_write_all_serial(handle, buf, len);
    }
    errno = EINVAL;
    return -1;
}

ssize_t bacnet_fd_send_to(bacnet_fd_t *handle, const uint8_t *buf, size_t len,
                          const void *peer, unsigned peer_len) {
    if (!handle || !buf || !peer || peer_len == 0u || handle->fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (handle->kind != BACNET_FD_UDP) {
        errno = EINVAL;
        return -1;
    }
    if (len > (size_t)SSIZE_MAX) {
        errno = EINVAL;
        return -1;
    }
    ssize_t n;
    do {
        n = sendto(handle->fd, buf, len, 0, (const struct sockaddr *)peer,
                   (socklen_t)peer_len);
    } while (n < 0 && errno == EINTR);
    return n;
}

ssize_t bacnet_fd_recv(bacnet_fd_t *handle, uint8_t *buf, size_t cap) {
    if (!handle || !buf || handle->fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (cap > (size_t)SSIZE_MAX) {
        errno = EINVAL;
        return -1;
    }
    ssize_t n;
    if (handle->kind == BACNET_FD_UDP) {
        do {
            n = recv(handle->fd, buf, cap, 0);
        } while (n < 0 && errno == EINTR);
        return n;
    }
    if (handle->kind == BACNET_FD_SERIAL) {
        do {
            n = read(handle->fd, buf, cap);
        } while (n < 0 && errno == EINTR);
        return n;
    }
    errno = EINVAL;
    return -1;
}

ssize_t bacnet_fd_recv_from(bacnet_fd_t *handle, uint8_t *buf, size_t cap, void *peer,
                            unsigned *peer_len) {
    if (!handle || !buf || !peer || !peer_len || handle->fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (handle->kind != BACNET_FD_UDP) {
        errno = EINVAL;
        return -1;
    }
    if (cap > (size_t)SSIZE_MAX) {
        errno = EINVAL;
        return -1;
    }
    socklen_t slen = (socklen_t)(*peer_len);
    ssize_t n;
    do {
        n = recvfrom(handle->fd, buf, cap, 0, (struct sockaddr *)peer, &slen);
    } while (n < 0 && errno == EINTR);
    if (n >= 0) {
        *peer_len = (unsigned)slen;
    }
    return n;
}
