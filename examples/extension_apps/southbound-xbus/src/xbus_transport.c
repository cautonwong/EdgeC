/**
 * @file xbus_transport.c
 * @brief fd 传输层实现：串口/流式 socket 配置、写全量/读超时、链路退避恢复。
 *
 * 零堆分配、无全局可写状态。真实 CLOCK_MONOTONIC 只用于 tx/rx 超时；
 * tick(now_ms) 的退避调度完全由调用方注入的时钟驱动。
 */
#define _POSIX_C_SOURCE 200809L

#include "xbus_transport.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/serial.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static uint64_t add_sat(uint64_t base, uint32_t delta) {
    if (base > UINT64_MAX - (uint64_t)delta) {
        return UINT64_MAX;
    }
    return base + (uint64_t)delta;
}

xbus_transport_cfg_t xbus_transport_cfg_default(void) {
    xbus_transport_cfg_t cfg;
    cfg.kind = XBUS_TRANSPORT_AUTO;
    cfg.baud = 115200u;
    cfg.data_bits = 8u;
    cfg.parity = XBUS_PARITY_NONE;
    cfg.stop_bits = 1u;
    cfg.rs485 = 0u;
    cfg.tcp_nodelay = 0u;
    cfg.write_timeout_ms = 1000u;
    cfg.backoff_initial_ms = 100u;
    cfg.backoff_max_ms = 5000u;
    return cfg;
}

static int baud_to_speed(uint32_t baud, speed_t *out) {
    speed_t sp;
    switch (baud) {
    case 9600u:
        sp = B9600;
        break;
    case 19200u:
        sp = B19200;
        break;
    case 38400u:
        sp = B38400;
        break;
    case 57600u:
        sp = B57600;
        break;
    case 115200u:
        sp = B115200;
        break;
    case 230400u:
        sp = B230400;
        break;
    case 460800u:
        sp = B460800;
        break;
    case 500000u:
        sp = B500000;
        break;
    case 576000u:
        sp = B576000;
        break;
    case 921600u:
        sp = B921600;
        break;
    default:
        return -1;
    }
    if (out != NULL) {
        *out = sp;
    }
    return 0;
}

static int validate_cfg(const xbus_transport_cfg_t *cfg) {
    if (cfg == NULL) {
        return XBUS_TR_ERR_ARG;
    }
    if (cfg->kind != XBUS_TRANSPORT_AUTO &&
        cfg->kind != XBUS_TRANSPORT_SERIAL &&
        cfg->kind != XBUS_TRANSPORT_STREAM) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (baud_to_speed(cfg->baud, NULL) != 0) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (cfg->data_bits != 7u && cfg->data_bits != 8u) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (cfg->parity != XBUS_PARITY_NONE &&
        cfg->parity != XBUS_PARITY_EVEN &&
        cfg->parity != XBUS_PARITY_ODD) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (cfg->stop_bits != 1u && cfg->stop_bits != 2u) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (cfg->rs485 > 1u || cfg->tcp_nodelay > 1u) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (cfg->write_timeout_ms == 0u) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (cfg->backoff_initial_ms == 0u ||
        cfg->backoff_max_ms < cfg->backoff_initial_ms) {
        return XBUS_TR_ERR_CONFIG;
    }
    return XBUS_TR_OK;
}

static int check_fd_kind(int fd, int *is_tty) {
    struct stat st;
    if (fstat(fd, &st) != 0) {
        return XBUS_TR_ERR_IO;
    }
    if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (!S_ISCHR(st.st_mode) && !S_ISSOCK(st.st_mode)) {
        return XBUS_TR_ERR_CONFIG;
    }
    errno = 0;
    struct termios probe;
    if (tcgetattr(fd, &probe) == 0) {
        *is_tty = 1;
    } else if (errno == ENOTTY || errno == EINVAL) {
        *is_tty = 0;
    } else {
        return XBUS_TR_ERR_IO;
    }
    if (!*is_tty && !S_ISSOCK(st.st_mode)) {
        /* char device that is neither a tty nor a socket: fail-closed */
        return XBUS_TR_ERR_CONFIG;
    }
    return XBUS_TR_OK;
}

static int configure_serial(int fd, const xbus_transport_cfg_t *cfg) {
    struct termios tio;
    if (tcgetattr(fd, &tio) != 0) {
        return XBUS_TR_ERR_CONFIG;
    }
    speed_t sp;
    if (baud_to_speed(cfg->baud, &sp) != 0) {
        return XBUS_TR_ERR_CONFIG;
    }
    /* Raw mode: no canonical/echo/signals/flow control/output processing. */
    tio.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR |
                               IGNCR | ICRNL | IXON | IXOFF | IXANY);
    tio.c_oflag &= ~(tcflag_t)OPOST;
    tio.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    tio.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | PARODD | CSTOPB);
    tio.c_cflag |= (tcflag_t)(CLOCAL | CREAD);
    tio.c_cflag |= (cfg->data_bits == 7u) ? (tcflag_t)CS7 : (tcflag_t)CS8;
    if (cfg->parity == XBUS_PARITY_EVEN) {
        tio.c_cflag |= (tcflag_t)PARENB;
    } else if (cfg->parity == XBUS_PARITY_ODD) {
        tio.c_cflag |= (tcflag_t)(PARENB | PARODD);
    }
    if (cfg->stop_bits == 2u) {
        tio.c_cflag |= (tcflag_t)CSTOPB;
    }
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    if (cfsetispeed(&tio, sp) != 0 || cfsetospeed(&tio, sp) != 0) {
        return XBUS_TR_ERR_CONFIG;
    }
    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        return XBUS_TR_ERR_IO;
    }
    if (tcflush(fd, TCIOFLUSH) != 0) {
        return XBUS_TR_ERR_IO;
    }
    if (cfg->rs485 != 0u) {
        struct serial_rs485 rs;
        memset(&rs, 0, sizeof(rs));
        rs.flags = SER_RS485_ENABLED;
        if (ioctl(fd, TIOCSRS485, &rs) != 0) {
            return XBUS_TR_ERR_CONFIG;
        }
    }
    return XBUS_TR_OK;
}

static int configure_stream(int fd, const xbus_transport_cfg_t *cfg) {
    if (cfg->tcp_nodelay != 0u) {
        int one = 1;
        if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) != 0) {
            return XBUS_TR_ERR_CONFIG;
        }
    }
    return XBUS_TR_OK;
}

static int configure_fd(int fd, const xbus_transport_cfg_t *cfg,
                        int *resolved_kind) {
    if (fd < 0) {
        return XBUS_TR_ERR_ARG;
    }
    int is_tty = 0;
    int rc = check_fd_kind(fd, &is_tty);
    if (rc != XBUS_TR_OK) {
        return rc;
    }
    int kind = (int)cfg->kind;
    if (kind == XBUS_TRANSPORT_AUTO) {
        kind = is_tty ? XBUS_TRANSPORT_SERIAL : XBUS_TRANSPORT_STREAM;
    }
    if (kind == XBUS_TRANSPORT_SERIAL) {
        if (!is_tty) {
            return XBUS_TR_ERR_CONFIG;
        }
        if (cfg->tcp_nodelay != 0u) {
            return XBUS_TR_ERR_CONFIG;
        }
    } else {
        if (is_tty) {
            return XBUS_TR_ERR_CONFIG;
        }
        if (cfg->rs485 != 0u) {
            return XBUS_TR_ERR_CONFIG;
        }
    }
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0) {
        return XBUS_TR_ERR_IO;
    }
    if (fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) {
        return XBUS_TR_ERR_IO;
    }
    int fdfl = fcntl(fd, F_GETFD);
    if (fdfl < 0) {
        (void)fcntl(fd, F_SETFL, fl);
        return XBUS_TR_ERR_IO;
    }
    if (fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) != 0) {
        (void)fcntl(fd, F_SETFL, fl);
        return XBUS_TR_ERR_IO;
    }
    if (kind == XBUS_TRANSPORT_SERIAL) {
        rc = configure_serial(fd, cfg);
    } else {
        rc = configure_stream(fd, cfg);
    }
    if (rc != XBUS_TR_OK) {
        /* Roll back flags; a rollback failure must not mask the original rc. */
        (void)fcntl(fd, F_SETFD, fdfl);
        (void)fcntl(fd, F_SETFL, fl);
        return rc;
    }
    if (resolved_kind != NULL) {
        *resolved_kind = kind;
    }
    return XBUS_TR_OK;
}

int xbus_transport_init(xbus_transport_t *t, int fd,
                        const xbus_transport_cfg_t *cfg,
                        xbus_reconnect_cb_t reconnect_cb, void *cb_ctx) {
    if (t == NULL) {
        return XBUS_TR_ERR_ARG;
    }
    memset(t, 0, sizeof(*t));
    t->fd = -1;
    if (fd < 0 || cfg == NULL) {
        return XBUS_TR_ERR_ARG;
    }
    int rc = validate_cfg(cfg);
    if (rc != XBUS_TR_OK) {
        return rc;
    }
    int resolved = 0;
    rc = configure_fd(fd, cfg, &resolved);
    if (rc != XBUS_TR_OK) {
        return rc;
    }
    t->fd = fd;
    t->owns_fd = 1;
    t->resolved_kind = resolved;
    t->cfg = *cfg;
    t->reconnect_cb = reconnect_cb;
    t->cb_ctx = cb_ctx;
    t->link_down = 0;
    t->retry_scheduled = 0;
    t->next_retry_ms = 0;
    t->backoff_ms = cfg->backoff_initial_ms;
    t->stats.current_backoff_ms = 0;
    return XBUS_TR_OK;
}

static void mark_link_down(xbus_transport_t *t) {
    if (!t->link_down) {
        t->link_down = 1;
        t->stats.link_down_events++;
        t->backoff_ms = t->cfg.backoff_initial_ms;
        t->retry_scheduled = 0;
        t->next_retry_ms = 0;
        t->stats.current_backoff_ms = 0;
    }
}

static ssize_t tx_write(int fd, int is_stream, const uint8_t *data,
                        size_t len) {
    if (is_stream) {
        return send(fd, data, len, MSG_NOSIGNAL);
    }
    return write(fd, data, len);
}

int xbus_transport_tx(xbus_transport_t *t, const uint8_t *data, size_t len) {
    if (t == NULL || (len > 0 && data == NULL)) {
        return XBUS_TR_ERR_ARG;
    }
    if (t->fd < 0 || t->link_down) {
        return XBUS_TR_ERR_LINK_DOWN;
    }
    if (len == 0) {
        return XBUS_TR_OK;
    }
    int is_stream = (t->resolved_kind == XBUS_TRANSPORT_STREAM);
    uint64_t deadline = add_sat(monotonic_ms(), t->cfg.write_timeout_ms);
    size_t off = 0;
    while (off < len) {
        ssize_t n = tx_write(t->fd, is_stream, data + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            t->stats.tx_bytes += (uint64_t)n;
            continue;
        }
        if (n < 0) {
            int err = errno;
            if (err == EINTR) {
                continue;
            }
            if (err == EAGAIN || err == EWOULDBLOCK) {
                uint64_t now = monotonic_ms();
                if (now >= deadline) {
                    t->stats.tx_timeouts++;
                    return XBUS_TR_ERR_TIMEOUT;
                }
                uint64_t rem = deadline - now;
                int timeout = rem > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)rem;
                struct pollfd pfd;
                pfd.fd = t->fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                int pr = poll(&pfd, 1, timeout);
                if (pr < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return XBUS_TR_ERR_IO;
                }
                if (pr == 0) {
                    t->stats.tx_timeouts++;
                    return XBUS_TR_ERR_TIMEOUT;
                }
                if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                    mark_link_down(t);
                    return XBUS_TR_ERR_LINK_DOWN;
                }
                continue;
            }
            if (err == EPIPE || err == ECONNRESET || err == EIO ||
                err == ENOTCONN) {
                mark_link_down(t);
                return XBUS_TR_ERR_LINK_DOWN;
            }
            return XBUS_TR_ERR_IO;
        }
        /* write()==0 for non-empty buffer: the link is dead, not just busy. */
        mark_link_down(t);
        return XBUS_TR_ERR_IO;
    }
    return XBUS_TR_OK;
}

int xbus_transport_rx(xbus_transport_t *t, uint8_t *buf, size_t cap,
                      uint32_t timeout_ms) {
    if (t == NULL || buf == NULL || cap == 0u) {
        return XBUS_TR_ERR_ARG;
    }
    if (t->fd < 0 || t->link_down) {
        return XBUS_TR_ERR_LINK_DOWN;
    }
    uint64_t deadline = add_sat(monotonic_ms(), timeout_ms);
    for (;;) {
        int timeout = 0;
        if (timeout_ms != 0u) {
            uint64_t now = monotonic_ms();
            if (now >= deadline) {
                return 0;
            }
            uint64_t rem = deadline - now;
            timeout = rem > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)rem;
        }
        struct pollfd pfd;
        pfd.fd = t->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, timeout);
        if (pr < 0) {
            if (errno == EINTR) {
                if (timeout_ms != 0u && monotonic_ms() >= deadline) {
                    return 0;
                }
                continue;
            }
            return XBUS_TR_ERR_IO;
        }
        if (pr == 0) {
            return 0;
        }
        if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) {
            mark_link_down(t);
            return XBUS_TR_ERR_LINK_DOWN;
        }
        if ((pfd.revents & POLLIN) != 0) {
            ssize_t n = read(t->fd, buf, cap);
            if (n > 0) {
                t->stats.rx_bytes += (uint64_t)n;
                return (int)n;
            }
            if (n == 0) {
                mark_link_down(t);
                return XBUS_TR_ERR_LINK_DOWN;
            }
            int err = errno;
            if (err == EINTR) {
                if (timeout_ms != 0u && monotonic_ms() >= deadline) {
                    return 0;
                }
                continue;
            }
            if (err == EAGAIN || err == EWOULDBLOCK) {
                if ((pfd.revents & POLLHUP) != 0) {
                    mark_link_down(t);
                    return XBUS_TR_ERR_LINK_DOWN;
                }
                if (timeout_ms == 0u || monotonic_ms() >= deadline) {
                    return 0;
                }
                continue;
            }
            if (err == ECONNRESET || err == EIO || err == ENOTCONN) {
                mark_link_down(t);
                return XBUS_TR_ERR_LINK_DOWN;
            }
            return XBUS_TR_ERR_IO;
        }
        if ((pfd.revents & POLLHUP) != 0) {
            mark_link_down(t);
            return XBUS_TR_ERR_LINK_DOWN;
        }
        if (timeout_ms == 0u || monotonic_ms() >= deadline) {
            return 0;
        }
    }
}

int xbus_transport_tick(xbus_transport_t *t, uint64_t now_ms) {
    if (t == NULL) {
        return XBUS_TR_ERR_ARG;
    }
    if (!t->link_down) {
        return 0;
    }
    if (!t->retry_scheduled) {
        t->next_retry_ms = add_sat(now_ms, t->backoff_ms);
        t->retry_scheduled = 1;
        t->stats.current_backoff_ms = t->backoff_ms;
        return XBUS_TR_ERR_LINK_DOWN;
    }
    if (now_ms < t->next_retry_ms) {
        return XBUS_TR_ERR_LINK_DOWN;
    }

    int recovered = 0;
    if (t->reconnect_cb != NULL) {
        t->stats.reconnect_attempts++;
        int newfd = t->reconnect_cb(t->cb_ctx);
        if (newfd >= 0) {
            int resolved = 0;
            int rc = configure_fd(newfd, &t->cfg, &resolved);
            if (rc == XBUS_TR_OK) {
                if (t->owns_fd && t->fd >= 0 && t->fd != newfd) {
                    (void)close(t->fd);
                }
                t->fd = newfd;
                t->owns_fd = 1;
                t->resolved_kind = resolved;
                recovered = 1;
            } else {
                /* Config failure on the offered fd = this attempt failed. */
                (void)close(newfd);
            }
        }
    } else if (t->resolved_kind == XBUS_TRANSPORT_SERIAL && t->fd >= 0) {
        t->stats.reconnect_attempts++;
        int resolved = 0;
        if (configure_fd(t->fd, &t->cfg, &resolved) == XBUS_TR_OK) {
            t->resolved_kind = resolved;
            recovered = 1;
        }
    }

    if (recovered) {
        t->link_down = 0;
        t->retry_scheduled = 0;
        t->next_retry_ms = 0;
        t->backoff_ms = t->cfg.backoff_initial_ms;
        t->stats.current_backoff_ms = 0;
        t->stats.reconnect_success++;
        return 0;
    }

    uint32_t next = t->backoff_ms;
    if (next > t->cfg.backoff_max_ms / 2u) {
        next = t->cfg.backoff_max_ms;
    } else {
        next = next * 2u;
        if (next > t->cfg.backoff_max_ms) {
            next = t->cfg.backoff_max_ms;
        }
    }
    t->backoff_ms = next;
    t->next_retry_ms = add_sat(now_ms, t->backoff_ms);
    t->stats.current_backoff_ms = t->backoff_ms;
    return XBUS_TR_ERR_LINK_DOWN;
}

int xbus_transport_link_up(const xbus_transport_t *t) {
    return t != NULL && t->fd >= 0 && !t->link_down;
}

void xbus_transport_close(xbus_transport_t *t) {
    if (t == NULL) {
        return;
    }
    if (t->owns_fd && t->fd >= 0) {
        (void)close(t->fd);
    }
    t->fd = -1;
    t->owns_fd = 0;
    t->link_down = 1;
}

const char *xbus_transport_strerror(int rc) {
    switch (rc) {
    case XBUS_TR_OK:
        return "ok";
    case XBUS_TR_ERR_ARG:
        return "invalid argument";
    case XBUS_TR_ERR_CONFIG:
        return "config or fd kind rejected";
    case XBUS_TR_ERR_IO:
        return "i/o error";
    case XBUS_TR_ERR_TIMEOUT:
        return "timeout";
    case XBUS_TR_ERR_LINK_DOWN:
        return "link down";
    default:
        return "unknown error";
    }
}

void xbus_link_init(xbus_link_t *link, xbus_master_t *master,
                    xbus_transport_t *transport) {
    if (link == NULL) {
        return;
    }
    link->master = master;
    link->transport = transport;
}

int xbus_link_tx(void *ctx, const uint8_t *data, size_t len) {
    xbus_link_t *link = (xbus_link_t *)ctx;
    if (link == NULL || link->transport == NULL) {
        return -1;
    }
    return xbus_transport_tx(link->transport, data, len) == XBUS_TR_OK ? 0 : -1;
}

int xbus_link_pump(xbus_link_t *link, uint64_t now_ms) {
    if (link == NULL || link->master == NULL || link->transport == NULL) {
        return 0;
    }
    uint8_t buf[256];
    for (;;) {
        int n = xbus_transport_rx(link->transport, buf, sizeof(buf), 0u);
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                xbus_master_feed_byte(link->master, buf[i], now_ms);
            }
            continue;
        }
        if (n == 0) {
            /* Short real wait bounds CPU while still waking promptly. */
            n = xbus_transport_rx(link->transport, buf, sizeof(buf), 1u);
            if (n > 0) {
                for (int i = 0; i < n; i++) {
                    xbus_master_feed_byte(link->master, buf[i], now_ms);
                }
                continue;
            }
        }
        break;
    }
    (void)xbus_transport_tick(link->transport, now_ms);
    xbus_master_tick(link->master, now_ms);
    return xbus_transport_link_up(link->transport);
}
