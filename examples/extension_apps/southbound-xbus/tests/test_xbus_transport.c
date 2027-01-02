/**
 * @file test_xbus_transport.c
 * @brief XBus 传输层故障注入场景套件（单进程单线程，真实 fd loopback）。
 *
 * 主站侧经 xbus_transport + xbus_link_pump；peer 侧 harness 读主站帧 ->
 * xbus_bus_master_tx 入队 -> xbus_bus_dispatch -> drain master_rx -> 可选
 * 故障变换 -> 写回 peer fd。虚拟 now_ms 每 pump +1ms 推进主站/退避逻辑，
 * 真实 poll timeout 为 1ms；写阻塞超时用真实 CLOCK_MONOTONIC。
 */
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "xbus.h"
#include "xbus_transport.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define REQUIRE(cond, what) \
    do { \
        if (!(cond)) { \
            fail = (what); \
            goto done; \
        } \
    } while (0)

static const uint16_t kNewParams[XBUS_MAX_PARAMS] = {501u, 502u, 503u, 504u};

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int set_nonblocking(int fd) {
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0) {
        return -1;
    }
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

typedef struct {
    int peer_fd;
    xbus_bus_t bus;
    xbus_master_t master;
    xbus_transport_t transport;
    xbus_link_t link;
    int have_transport;
    uint64_t now;
    xbus_parser_t peer_parser;
    uint8_t wire[4096];
    size_t wire_len;
    size_t wire_off;
    size_t bytes_per_pump; /* 0 = unlimited */
    int noise_first_only;
    int noise_done;
    int corrupt_crc_once;
    int corrupt_done;
    int wire_overflow;
    /* reconnect injection */
    int reconnect_fail_remaining;
    uint64_t cb_now;
    uint64_t cb_times[16];
    int cb_time_count;
} harness_t;

static int wire_append(harness_t *h, const uint8_t *p, size_t n) {
    if (h->wire_len + n > sizeof(h->wire)) {
        h->wire_overflow = 1;
        return -1;
    }
    memcpy(&h->wire[h->wire_len], p, n);
    h->wire_len += n;
    return 0;
}

static int harness_reconnect_cb(void *ctx) {
    harness_t *h = (harness_t *)ctx;
    if (h->cb_time_count < 16) {
        h->cb_times[h->cb_time_count] = h->cb_now;
    }
    h->cb_time_count++;
    if (h->reconnect_fail_remaining > 0) {
        h->reconnect_fail_remaining--;
        return -1;
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return -1;
    }
    if (set_nonblocking(sv[1]) != 0) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    if (h->peer_fd >= 0) {
        (void)close(h->peer_fd);
    }
    h->peer_fd = sv[1];
    xbus_parser_init(&h->peer_parser);
    h->wire_len = 0;
    h->wire_off = 0;
    return sv[0];
}

static void harness_begin(harness_t *h, int peer_fd) {
    memset(h, 0, sizeof(*h));
    h->peer_fd = peer_fd;
    xbus_bus_init(&h->bus);
    xbus_parser_init(&h->peer_parser);
    h->now = 10000u;
    h->bus.now_ms = h->now;
}

static int harness_init_transport(harness_t *h, int fd,
                                  const xbus_transport_cfg_t *cfg,
                                  int with_cb) {
    int rc = xbus_transport_init(&h->transport, fd, cfg,
                                 with_cb ? harness_reconnect_cb : NULL,
                                 with_cb ? (void *)h : NULL);
    if (rc == XBUS_TR_OK) {
        h->have_transport = 1;
    }
    return rc;
}

static void harness_attach_master(harness_t *h) {
    xbus_link_init(&h->link, &h->master, &h->transport);
    xbus_master_init(&h->master, xbus_link_tx, &h->link, NULL);
}

static void harness_cleanup(harness_t *h) {
    if (h->have_transport) {
        xbus_transport_close(&h->transport);
        h->have_transport = 0;
    }
    if (h->peer_fd >= 0) {
        (void)close(h->peer_fd);
        h->peer_fd = -1;
    }
}

static void harness_read_peer(harness_t *h) {
    if (h->peer_fd < 0) {
        return;
    }
    uint8_t buf[512];
    for (;;) {
        ssize_t n = read(h->peer_fd, buf, sizeof(buf));
        if (n > 0) {
            for (ssize_t i = 0; i < n; i++) {
                xbus_frame_t f;
                int rc = xbus_parser_feed(&h->peer_parser, buf[i], &f);
                if (rc == 1) {
                    uint8_t raw[XBUS_FRAME_MAX];
                    size_t rlen = xbus_encode_frame(
                        f.addr, f.ctrl, f.payload, f.len, raw, sizeof(raw));
                    if (rlen > 0) {
                        h->bus.now_ms = h->now;
                        (void)xbus_bus_master_tx(&h->bus, raw, rlen);
                    }
                }
            }
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
}

static void harness_process_bus(harness_t *h) {
    static const uint8_t noise[] = {0xAA, 0x55, 0x7E, 0x01, 0x00, 0xFF};
    h->bus.now_ms = h->now;
    xbus_bus_dispatch(&h->bus, h->now);
    for (size_t i = 0; i < XBUS_BUS_QUEUE_FRAMES; i++) {
        xbus_bus_msg_t *msg = &h->bus.master_rx[i];
        if (!msg->valid || msg->due_ms > h->now) {
            continue;
        }
        xbus_bus_msg_t copy = *msg;
        msg->valid = 0u;
        if (h->noise_first_only && !h->noise_done) {
            if (wire_append(h, noise, sizeof(noise)) != 0) {
                continue;
            }
            h->noise_done = 1;
        }
        uint8_t frame[XBUS_FRAME_MAX];
        memcpy(frame, copy.data, copy.len);
        if (h->corrupt_crc_once && !h->corrupt_done && copy.len > 0) {
            frame[copy.len - 1u] ^= 0xFFu;
            h->corrupt_done = 1;
        }
        (void)wire_append(h, frame, copy.len);
    }
}

static void harness_flush_wire(harness_t *h) {
    if (h->peer_fd < 0) {
        h->wire_len = 0;
        h->wire_off = 0;
        return;
    }
    if (h->wire_off < h->wire_len) {
        size_t remaining = h->wire_len - h->wire_off;
        size_t chunk = remaining;
        if (h->bytes_per_pump != 0 && chunk > h->bytes_per_pump) {
            chunk = h->bytes_per_pump;
        }
        ssize_t w = write(h->peer_fd, &h->wire[h->wire_off], chunk);
        if (w > 0) {
            h->wire_off += (size_t)w;
        } else if (w < 0 && errno != EINTR && errno != EAGAIN &&
                   errno != EWOULDBLOCK) {
            h->wire_len = 0;
            h->wire_off = 0;
        }
    }
    if (h->wire_off == h->wire_len) {
        h->wire_off = 0;
        h->wire_len = 0;
    } else if (h->wire_off > 0) {
        memmove(h->wire, &h->wire[h->wire_off], h->wire_len - h->wire_off);
        h->wire_len -= h->wire_off;
        h->wire_off = 0;
    }
}

static void harness_pump(harness_t *h) {
    h->now++;
    h->bus.now_ms = h->now;
    harness_read_peer(h);
    harness_process_bus(h);
    harness_flush_wire(h);
    h->cb_now = h->now;
    (void)xbus_link_pump(&h->link, h->now);
}

static int harness_run_until_idle(harness_t *h, uint32_t max_ms) {
    uint64_t end = h->now + (uint64_t)max_ms;
    while (xbus_master_busy(&h->master) && h->now < end) {
        harness_pump(h);
    }
    if (xbus_master_busy(&h->master)) {
        return -999;
    }
    return xbus_master_result(&h->master);
}

static int discover_harness(harness_t *h) {
    h->bus.now_ms = h->now;
    if (xbus_master_start_discover(&h->master, h->now) != XBUS_OK) {
        return -998;
    }
    return harness_run_until_idle(h, 1000u);
}

static int collect_harness(harness_t *h, uint8_t idx, uint32_t max_ms) {
    h->bus.now_ms = h->now;
    if (xbus_master_start_collect(&h->master, idx, h->now) != XBUS_OK) {
        return -998;
    }
    return harness_run_until_idle(h, max_ms);
}

static int param_set_harness(harness_t *h, uint8_t idx,
                             const uint16_t params[XBUS_MAX_PARAMS],
                             uint32_t max_ms) {
    h->bus.now_ms = h->now;
    if (xbus_master_start_param_set(&h->master, idx, params, h->now) !=
        XBUS_OK) {
        return -998;
    }
    return harness_run_until_idle(h, max_ms);
}

/* Create socketpair-backed STREAM harness. On success both fds are owned by
 * h; on failure caller keeps nothing open. */
static int stream_harness_init(harness_t *h, const xbus_transport_cfg_t *cfg,
                               int with_cb) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return XBUS_TR_ERR_IO;
    }
    if (set_nonblocking(sv[1]) != 0) {
        close(sv[0]);
        close(sv[1]);
        return XBUS_TR_ERR_IO;
    }
    harness_begin(h, sv[1]);
    int rc = harness_init_transport(h, sv[0], cfg, with_cb);
    if (rc != XBUS_TR_OK) {
        close(sv[0]);
        close(sv[1]);
        h->peer_fd = -1;
        return rc;
    }
    harness_attach_master(h);
    return XBUS_TR_OK;
}

static int open_pty_pair(int *master_out, int *slave_out) {
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) {
        return -1;
    }
    if (grantpt(master) != 0 || unlockpt(master) != 0) {
        close(master);
        return -1;
    }
    const char *name = ptsname(master);
    if (name == NULL) {
        close(master);
        return -1;
    }
    int slave = open(name, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        close(master);
        return -1;
    }
    *master_out = master;
    *slave_out = slave;
    return 0;
}

static int open_tcp_loopback(int *client_out, int *server_out,
                             int *listener_out) {
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        return -1;
    }
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(lfd, 1) != 0) {
        close(lfd);
        return -1;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(lfd, (struct sockaddr *)&addr, &alen) != 0) {
        close(lfd);
        return -1;
    }
    int cfd = socket(AF_INET, SOCK_STREAM, 0);
    if (cfd < 0) {
        close(lfd);
        return -1;
    }
    int rc;
    do {
        rc = connect(cfd, (struct sockaddr *)&addr, sizeof(addr));
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        close(cfd);
        close(lfd);
        return -1;
    }
    int sfd;
    do {
        sfd = accept(lfd, NULL, NULL);
    } while (sfd < 0 && errno == EINTR);
    if (sfd < 0) {
        close(cfd);
        close(lfd);
        return -1;
    }
    *client_out = cfd;
    *server_out = sfd;
    *listener_out = lfd;
    return 0;
}

/* 1. pty 串口配置 + discover/collect */
static const char *case_pty_serial(void) {
    const char *fail = NULL;
    int master = -1;
    int slave = -1;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    REQUIRE(open_pty_pair(&master, &slave) == 0, "open pty pair");
    REQUIRE(set_nonblocking(master) == 0, "pty master nonblocking");

    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_SERIAL;
    harness_begin(&h, master);
    master = -1; /* owned by h.peer_fd */
    REQUIRE(harness_init_transport(&h, slave, &cfg, 0) == XBUS_TR_OK,
            "serial init on pty");
    slave = -1; /* owned by transport */

    struct termios tio;
    REQUIRE(tcgetattr(h.transport.fd, &tio) == 0, "tcgetattr readback");
    REQUIRE(cfgetispeed(&tio) == B115200 && cfgetospeed(&tio) == B115200,
            "baud 115200");
    REQUIRE((tio.c_cflag & CSIZE) == CS8, "CS8");
    REQUIRE((tio.c_cflag & PARENB) == 0u, "parity off");
    REQUIRE((tio.c_cflag & CSTOPB) == 0u, "one stop bit");
    REQUIRE((tio.c_cflag & (CLOCAL | CREAD)) == (CLOCAL | CREAD),
            "CLOCAL|CREAD");
    REQUIRE((tio.c_lflag & (ICANON | ECHO | ISIG | IEXTEN)) == 0,
            "raw lflag");
    REQUIRE((tio.c_iflag & (IXON | ICRNL)) == 0, "raw iflag");
    REQUIRE((tio.c_oflag & OPOST) == 0, "raw oflag");
    REQUIRE(tio.c_cc[VMIN] == 0 && tio.c_cc[VTIME] == 0, "VMIN/VTIME");

    harness_attach_master(&h);
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1101u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(3000u + 7u * i);
    }
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover over pty");
    REQUIRE(h.master.slave_count == 1u, "one slave discovered");
    REQUIRE(collect_harness(&h, 0, 1000u) == XBUS_OK, "collect over pty");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h.master.slaves[0].sample_valid[i] == 1u, "pty sample valid");
        REQUIRE(h.master.slaves[0].sample_raw[i] ==
                    (uint16_t)(3000u + 7u * i),
                "pty sample value");
    }
    REQUIRE(h.transport.stats.tx_bytes > 0u &&
                h.transport.stats.rx_bytes > 0u,
            "pty bytes counted");
done:
    harness_cleanup(&h);
    if (slave >= 0) {
        close(slave);
    }
    if (master >= 0) {
        close(master);
    }
    return fail;
}

/* 2. 非法配置 fail-closed */
static const char *case_invalid_config(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    xbus_transport_t t;
    xbus_transport_cfg_t base = xbus_transport_cfg_default();
    base.kind = XBUS_TRANSPORT_STREAM;
    base.tcp_nodelay = 0u;
    xbus_transport_cfg_t bad;

    bad = base;
    bad.baud = 12345u;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "unsupported baud rejected");
    bad = base;
    bad.baud = 1000000u;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "out-of-table baud rejected");
    bad = base;
    bad.data_bits = 9u;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "data_bits=9 rejected");
    bad = base;
    bad.parity = (xbus_parity_t)7;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "invalid parity rejected");
    bad = base;
    bad.stop_bits = 3u;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "stop_bits=3 rejected");
    bad = base;
    bad.write_timeout_ms = 0u;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "zero write timeout rejected");
    bad = base;
    bad.backoff_initial_ms = 0u;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "zero initial backoff rejected");
    bad = base;
    bad.backoff_max_ms = bad.backoff_initial_ms - 1u;
    REQUIRE(xbus_transport_init(&t, sv[0], &bad, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "max backoff below initial rejected");
    REQUIRE(xbus_transport_init(&t, sv[0], NULL, NULL, NULL) ==
                XBUS_TR_ERR_ARG,
            "null cfg rejected");
    REQUIRE(xbus_transport_init(NULL, sv[0], &base, NULL, NULL) ==
                XBUS_TR_ERR_ARG,
            "null transport rejected");
    /* Failed inits must not take ownership; fd remains usable. */
    REQUIRE(xbus_transport_init(&t, sv[0], &base, NULL, NULL) == XBUS_TR_OK,
            "valid config still works");
    xbus_transport_close(&t);
done:
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    return fail;
}

/* 3. fd 类型与 kind 不匹配 fail-closed */
static const char *case_fd_kind_mismatch(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    int master = -1;
    int slave = -1;
    int file_fd = -1;
    int dir_fd = -1;
    char path[] = "/tmp/xbus_transport_kind_XXXXXX";
    xbus_transport_t t;
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();

    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    cfg.kind = XBUS_TRANSPORT_SERIAL;
    REQUIRE(xbus_transport_init(&t, sv[0], &cfg, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "SERIAL on socketpair rejected");
    close(sv[0]);
    close(sv[1]);
    sv[0] = sv[1] = -1;

    REQUIRE(open_pty_pair(&master, &slave) == 0, "open pty pair");
    cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    REQUIRE(xbus_transport_init(&t, slave, &cfg, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "STREAM on pty rejected");
    close(slave);
    close(master);
    slave = master = -1;

    file_fd = mkstemp(path);
    REQUIRE(file_fd >= 0, "mkstemp");
    unlink(path);
    cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_AUTO;
    REQUIRE(xbus_transport_init(&t, file_fd, &cfg, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "AUTO on regular file rejected");
    cfg.kind = XBUS_TRANSPORT_STREAM;
    REQUIRE(xbus_transport_init(&t, file_fd, &cfg, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "STREAM on regular file rejected");
    close(file_fd);
    file_fd = -1;

    dir_fd = open("/tmp", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    REQUIRE(dir_fd >= 0, "open /tmp dir");
    cfg.kind = XBUS_TRANSPORT_AUTO;
    REQUIRE(xbus_transport_init(&t, dir_fd, &cfg, NULL, NULL) ==
                XBUS_TR_ERR_CONFIG,
            "AUTO on directory rejected");
done:
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    if (slave >= 0) {
        close(slave);
    }
    if (master >= 0) {
        close(master);
    }
    if (file_fd >= 0) {
        close(file_fd);
    }
    if (dir_fd >= 0) {
        close(dir_fd);
    }
    return fail;
}

/* 4. socketpair STREAM discover+collect+param_set */
static const char *case_stream_discover_collect_param(void) {
    const char *fail = NULL;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    cfg.backoff_initial_ms = 20u;
    cfg.backoff_max_ms = 100u;
    REQUIRE(stream_harness_init(&h, &cfg, 0) == XBUS_TR_OK,
            "stream harness init");
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1201u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(4000u + 13u * i);
    }
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover");
    REQUIRE(h.master.slave_count == 1u, "one slave");
    REQUIRE(collect_harness(&h, 0, 1000u) == XBUS_OK, "collect");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h.master.slaves[0].sample_valid[i] == 1u, "sample valid");
        REQUIRE(h.master.slaves[0].sample_raw[i] ==
                    (uint16_t)(4000u + 13u * i),
                "sample value");
    }
    REQUIRE(param_set_harness(&h, 0, kNewParams, 1000u) == XBUS_OK,
            "param set");
    REQUIRE(h.master.slaves[0].has_shadow == 1u, "shadow committed");
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        REQUIRE(h.master.slaves[0].shadow[i] == kNewParams[i],
                "shadow value");
        REQUIRE(s->params[i] == kNewParams[i], "slave param value");
    }
    REQUIRE(xbus_transport_link_up(&h.transport) == 1, "link up");
    REQUIRE(h.transport.stats.tx_bytes > 0u &&
                h.transport.stats.rx_bytes > 0u,
            "byte stats");
done:
    harness_cleanup(&h);
    (void)h.wire_overflow;
    return fail;
}

/* 5. TCP loopback tcp_nodelay=1 */
static const char *case_tcp_loopback(void) {
    const char *fail = NULL;
    int client = -1;
    int server = -1;
    int listener = -1;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    REQUIRE(open_tcp_loopback(&client, &server, &listener) == 0,
            "tcp loopback");
    REQUIRE(set_nonblocking(server) == 0, "server nonblocking");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 1u;
    harness_begin(&h, server);
    server = -1;
    REQUIRE(harness_init_transport(&h, client, &cfg, 0) == XBUS_TR_OK,
            "tcp transport init");
    client = -1;
    int nodelay = 0;
    socklen_t nlen = sizeof(nodelay);
    REQUIRE(getsockopt(h.transport.fd, IPPROTO_TCP, TCP_NODELAY, &nodelay,
                       &nlen) == 0 &&
                nodelay == 1,
            "TCP_NODELAY set");
    harness_attach_master(&h);
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1301u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(5000u + 3u * i);
    }
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover over tcp");
    REQUIRE(collect_harness(&h, 0, 1000u) == XBUS_OK, "collect over tcp");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h.master.slaves[0].sample_valid[i] == 1u, "tcp sample valid");
        REQUIRE(h.master.slaves[0].sample_raw[i] ==
                    (uint16_t)(5000u + 3u * i),
                "tcp sample value");
    }
done:
    harness_cleanup(&h);
    if (client >= 0) {
        close(client);
    }
    if (server >= 0) {
        close(server);
    }
    if (listener >= 0) {
        close(listener);
    }
    return fail;
}

/* 6. 半包：响应逐字节滴漏 */
static const char *case_half_packet_drip(void) {
    const char *fail = NULL;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    REQUIRE(stream_harness_init(&h, &cfg, 0) == XBUS_TR_OK, "stream init");
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1401u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(6000u + 5u * i);
    }
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover");
    h.bytes_per_pump = 1u;
    REQUIRE(collect_harness(&h, 0, 1000u) == XBUS_OK, "drip collect");
    REQUIRE(h.master.stats.retransmits == 0u, "no timeout during drip");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h.master.slaves[0].sample_valid[i] == 1u, "drip sample valid");
        REQUIRE(h.master.slaves[0].sample_raw[i] ==
                    (uint16_t)(6000u + 5u * i),
                "drip sample value");
    }
done:
    harness_cleanup(&h);
    return fail;
}

/* 7. 噪声：响应前注入垃圾（含假 SOF+坏 len） */
static const char *case_noise_injection(void) {
    const char *fail = NULL;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    REQUIRE(stream_harness_init(&h, &cfg, 0) == XBUS_TR_OK, "stream init");
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1501u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(7000u + 9u * i);
    }
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover");
    uint32_t noise_before = h.master.parser.noise_bytes;
    h.noise_first_only = 1;
    REQUIRE(collect_harness(&h, 0, 1000u) == XBUS_OK, "collect after noise");
    REQUIRE(h.noise_done == 1, "noise injected");
    REQUIRE(h.master.parser.noise_bytes > noise_before, "noise counted");
    REQUIRE(h.master.parser.len_errors > 0u, "fake SOF bad len resynced");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h.master.slaves[0].sample_valid[i] == 1u, "noise sample valid");
        REQUIRE(h.master.slaves[0].sample_raw[i] ==
                    (uint16_t)(7000u + 9u * i),
                "noise sample value");
    }
done:
    harness_cleanup(&h);
    return fail;
}

/* 8. 线上 CRC 损坏一次 -> 重传后成功 */
static const char *case_corrupt_crc_retransmit(void) {
    const char *fail = NULL;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    REQUIRE(stream_harness_init(&h, &cfg, 0) == XBUS_TR_OK, "stream init");
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1601u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(8000u + 11u * i);
    }
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover");
    h.corrupt_crc_once = 1;
    REQUIRE(collect_harness(&h, 0, 1000u) == XBUS_OK, "collect after retry");
    REQUIRE(h.corrupt_done == 1, "corruption injected");
    REQUIRE(h.master.stats.retransmits > 0u, "master retransmitted");
    REQUIRE(h.master.stats.crc_dropped > 0u, "crc drop counted");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h.master.slaves[0].sample_valid[i] == 1u, "crc sample valid");
        REQUIRE(h.master.slaves[0].sample_raw[i] ==
                    (uint16_t)(8000u + 11u * i),
                "crc sample value");
    }
done:
    harness_cleanup(&h);
    return fail;
}

/* 9. 断链 + 重连自愈（不重新 discover，地址/影子保留） */
static const char *case_disconnect_reconnect_selfheal(void) {
    const char *fail = NULL;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    cfg.write_timeout_ms = 100u;
    cfg.backoff_initial_ms = 5u;
    cfg.backoff_max_ms = 40u;
    REQUIRE(stream_harness_init(&h, &cfg, 1) == XBUS_TR_OK,
            "stream init with reconnect cb");
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1701u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(9000u + 17u * i);
    }
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover");
    REQUIRE(param_set_harness(&h, 0, kNewParams, 1000u) == XBUS_OK,
            "commit params");
    uint8_t saved_addr = h.master.slaves[0].addr;
    uint32_t saved_serial = h.master.slaves[0].serial;
    uint32_t saved_assigns = h.master.stats.assign_requests;
    uint16_t saved_shadow[XBUS_MAX_PARAMS];
    memcpy(saved_shadow, h.master.slaves[0].shadow, sizeof(saved_shadow));

    REQUIRE(xbus_master_start_collect(&h.master, 0, h.now) == XBUS_OK,
            "start collect");
    /* Peer side drops mid-collect. */
    if (h.peer_fd >= 0) {
        close(h.peer_fd);
        h.peer_fd = -1;
    }
    int saw_down = 0;
    int saw_up = 0;
    for (int i = 0; i < 400; i++) {
        harness_pump(&h);
        if (h.transport.stats.link_down_events > 0u) {
            saw_down = 1;
        }
        if (saw_down && xbus_transport_link_up(&h.transport)) {
            saw_up = 1;
            break;
        }
    }
    REQUIRE(saw_down, "link down observed");
    REQUIRE(saw_up, "link reconnected");
    REQUIRE(h.transport.stats.reconnect_attempts >= 1u, "reconnect attempted");
    REQUIRE(h.transport.stats.reconnect_success == 1u, "reconnect succeeded");
    REQUIRE(h.peer_fd >= 0, "replacement peer fd attached");

    if (xbus_master_busy(&h.master)) {
        (void)harness_run_until_idle(&h, 1000u);
    }
    int rc = xbus_master_result(&h.master);
    if (rc != XBUS_OK) {
        rc = collect_harness(&h, 0, 1000u);
    }
    REQUIRE(rc == XBUS_OK, "collect after reconnect");
    REQUIRE(h.master.slave_count == 1u, "slave table retained");
    REQUIRE(h.master.slaves[0].addr == saved_addr &&
                h.master.slaves[0].serial == saved_serial,
            "address retained");
    REQUIRE(h.master.stats.assign_requests == saved_assigns,
            "no rediscover after reconnect");
    REQUIRE(h.master.slaves[0].has_shadow == 1u, "shadow retained");
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        REQUIRE(h.master.slaves[0].shadow[i] == saved_shadow[i],
                "shadow values retained");
    }
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h.master.slaves[0].sample_valid[i] == 1u,
                "post-reconnect sample valid");
        REQUIRE(h.master.slaves[0].sample_raw[i] ==
                    (uint16_t)(9000u + 17u * i),
                "post-reconnect sample value");
    }
done:
    harness_cleanup(&h);
    return fail;
}

/* 10. 退避时序（虚拟时钟确定性）与成功后重置 */
static const char *case_backoff_timing(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    int peer_after = -1;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    xbus_transport_t t;
    memset(&t, 0, sizeof(t));
    int have_t = 0;
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    cfg.write_timeout_ms = 100u;
    cfg.backoff_initial_ms = 10u;
    cfg.backoff_max_ms = 40u;
    h.peer_fd = sv[1];
    h.reconnect_fail_remaining = 3;
    REQUIRE(xbus_transport_init(&t, sv[0], &cfg, harness_reconnect_cb, &h) ==
                XBUS_TR_OK,
            "transport init");
    have_t = 1;
    sv[0] = -1; /* owned by t */
    REQUIRE(shutdown(sv[1], SHUT_RDWR) == 0, "shutdown peer");
    uint8_t b[4];
    REQUIRE(xbus_transport_rx(&t, b, sizeof(b), 100u) ==
                XBUS_TR_ERR_LINK_DOWN,
            "rx detects link down");
    REQUIRE(t.stats.link_down_events == 1u, "link down event");
    close(sv[1]);
    sv[1] = -1;
    h.peer_fd = -1;

    REQUIRE(xbus_transport_tick(&t, 1000u) == XBUS_TR_ERR_LINK_DOWN,
            "schedule initial retry");
    REQUIRE(t.stats.reconnect_attempts == 0u, "no immediate attempt");
    REQUIRE(t.stats.current_backoff_ms == 10u, "initial backoff 10");
    h.cb_now = 1009u;
    REQUIRE(xbus_transport_tick(&t, 1009u) == XBUS_TR_ERR_LINK_DOWN &&
                t.stats.reconnect_attempts == 0u,
            "waits initial interval");

    h.cb_now = 1010u;
    REQUIRE(xbus_transport_tick(&t, 1010u) == XBUS_TR_ERR_LINK_DOWN &&
                t.stats.reconnect_attempts == 1u,
            "attempt 1 at 1010");
    REQUIRE(t.stats.current_backoff_ms == 20u, "backoff doubled to 20");
    h.cb_now = 1029u;
    REQUIRE(xbus_transport_tick(&t, 1029u) == XBUS_TR_ERR_LINK_DOWN &&
                t.stats.reconnect_attempts == 1u,
            "waits 20");
    h.cb_now = 1030u;
    REQUIRE(xbus_transport_tick(&t, 1030u) == XBUS_TR_ERR_LINK_DOWN &&
                t.stats.reconnect_attempts == 2u,
            "attempt 2 at 1030");
    REQUIRE(t.stats.current_backoff_ms == 40u, "backoff doubled to 40");
    h.cb_now = 1069u;
    REQUIRE(xbus_transport_tick(&t, 1069u) == XBUS_TR_ERR_LINK_DOWN &&
                t.stats.reconnect_attempts == 2u,
            "waits 40");
    h.cb_now = 1070u;
    REQUIRE(xbus_transport_tick(&t, 1070u) == XBUS_TR_ERR_LINK_DOWN &&
                t.stats.reconnect_attempts == 3u,
            "attempt 3 at 1070");
    REQUIRE(t.stats.current_backoff_ms == 40u, "backoff capped at 40");
    h.cb_now = 1109u;
    REQUIRE(xbus_transport_tick(&t, 1109u) == XBUS_TR_ERR_LINK_DOWN &&
                t.stats.reconnect_attempts == 3u,
            "waits capped 40");
    h.cb_now = 1110u;
    REQUIRE(xbus_transport_tick(&t, 1110u) == 0, "attempt 4 reconnects");
    REQUIRE(t.stats.reconnect_attempts == 4u, "4 attempts total");
    REQUIRE(t.stats.reconnect_success == 1u, "one reconnect success");
    REQUIRE(t.stats.current_backoff_ms == 0u, "backoff reset after success");
    REQUIRE(t.backoff_ms == cfg.backoff_initial_ms, "internal backoff reset");
    REQUIRE(xbus_transport_link_up(&t) == 1, "link up after reconnect");
    REQUIRE(h.reconnect_fail_remaining == 0, "three injected failures used");
    REQUIRE(h.cb_time_count == 4, "callback called four times");
    static const uint64_t want_times[4] = {1010u, 1030u, 1070u, 1110u};
    for (size_t i = 0; i < 4; i++) {
        REQUIRE(h.cb_times[i] == want_times[i], "attempt timestamp");
    }
    peer_after = h.peer_fd;
done:
    if (have_t) {
        xbus_transport_close(&t);
    }
    if (peer_after >= 0) {
        close(peer_after);
    }
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    if (h.peer_fd >= 0 && h.peer_fd != peer_after) {
        close(h.peer_fd);
    }
    return fail;
}

static const char *eof_case(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    xbus_transport_t t;
    memset(&t, 0, sizeof(t));
    int have_t = 0;
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    REQUIRE(xbus_transport_init(&t, sv[0], &cfg, NULL, NULL) == XBUS_TR_OK,
            "transport init");
    have_t = 1;
    sv[0] = -1;
    REQUIRE(shutdown(sv[1], SHUT_WR) == 0, "peer SHUT_WR");
    uint8_t b[8];
    REQUIRE(xbus_transport_rx(&t, b, sizeof(b), 1000u) ==
                XBUS_TR_ERR_LINK_DOWN,
            "rx EOF returns link down");
    REQUIRE(t.stats.link_down_events == 1u, "one link down event");
    uint64_t start = monotonic_ms();
    for (int i = 0; i < 100; i++) {
        REQUIRE(xbus_transport_rx(&t, b, sizeof(b), 1000u) ==
                    XBUS_TR_ERR_LINK_DOWN,
                "repeat rx stays link down");
    }
    uint64_t elapsed = monotonic_ms() - start;
    REQUIRE(elapsed < 200u, "repeat rx does not block or busy-spin");
    REQUIRE(t.stats.link_down_events == 1u, "event counted once");
    uint8_t one = 0;
    REQUIRE(xbus_transport_tx(&t, &one, 1) == XBUS_TR_ERR_LINK_DOWN,
            "tx on down link returns immediately");
done:
    if (have_t) {
        xbus_transport_close(&t);
    }
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    return fail;
}

static const char *hup_case(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    xbus_transport_t t;
    memset(&t, 0, sizeof(t));
    int have_t = 0;
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    REQUIRE(xbus_transport_init(&t, sv[0], &cfg, NULL, NULL) == XBUS_TR_OK,
            "transport init");
    have_t = 1;
    sv[0] = -1;
    close(sv[1]);
    sv[1] = -1;
    uint8_t b[8];
    REQUIRE(xbus_transport_rx(&t, b, sizeof(b), 1000u) ==
                XBUS_TR_ERR_LINK_DOWN,
            "rx HUP returns link down");
    REQUIRE(t.stats.link_down_events == 1u, "HUP link down event");
done:
    if (have_t) {
        xbus_transport_close(&t);
    }
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    return fail;
}

/* 11. EOF/HUP + 重复调用不忙循环 */
static const char *case_eof_hup_no_busyloop(void) {
    const char *f1 = eof_case();
    if (f1 != NULL) {
        return f1;
    }
    return hup_case();
}

/* 12. 写阻塞超时（真实时钟） */
static const char *case_tx_block_timeout(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    xbus_transport_t t;
    memset(&t, 0, sizeof(t));
    int have_t = 0;
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    int small = 4096;
    REQUIRE(setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &small,
                       sizeof(small)) == 0,
            "shrink sndbuf");
    REQUIRE(setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF, &small,
                       sizeof(small)) == 0,
            "shrink rcvbuf");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    cfg.write_timeout_ms = 200u;
    REQUIRE(xbus_transport_init(&t, sv[0], &cfg, NULL, NULL) == XBUS_TR_OK,
            "transport init");
    have_t = 1;
    sv[0] = -1;
    /* Peer never reads: large write must block until deadline, not hang. */
    uint8_t big[65536];
    for (size_t i = 0; i < sizeof(big); i++) {
        big[i] = (uint8_t)(i * 31u + 7u);
    }
    uint64_t start = monotonic_ms();
    int rc = xbus_transport_tx(&t, big, sizeof(big));
    uint64_t elapsed = monotonic_ms() - start;
    REQUIRE(rc == XBUS_TR_ERR_TIMEOUT, "large tx times out");
    REQUIRE(elapsed >= 190u, "waited around write deadline");
    REQUIRE(elapsed < 2000u, "timeout did not hang");
    REQUIRE(t.stats.tx_timeouts == 1u, "timeout counted");
    REQUIRE(t.stats.tx_bytes > 0u && t.stats.tx_bytes < sizeof(big),
            "partial write accounted");
    /* Drain peer, then a subsequent tx must complete. */
    REQUIRE(set_nonblocking(sv[1]) == 0, "peer nonblocking");
    uint8_t sink[4096];
    for (;;) {
        ssize_t n = read(sv[1], sink, sizeof(sink));
        if (n > 0) {
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    uint8_t small_msg[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    REQUIRE(xbus_transport_tx(&t, small_msg, sizeof(small_msg)) == XBUS_TR_OK,
            "tx completes after drain");
done:
    if (have_t) {
        xbus_transport_close(&t);
    }
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    return fail;
}

/* 13. rs485 在 pty 上 init fail-closed */
static const char *case_rs485_pty_fails(void) {
    const char *fail = NULL;
    int master = -1;
    int slave = -1;
    xbus_transport_t t;
    memset(&t, 0, sizeof(t));
    REQUIRE(open_pty_pair(&master, &slave) == 0, "open pty pair");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_SERIAL;
    cfg.rs485 = 1u;
    int rc = xbus_transport_init(&t, slave, &cfg, NULL, NULL);
    REQUIRE(rc != XBUS_TR_OK, "rs485 ioctl failure is not ignored");
    REQUIRE(rc == XBUS_TR_ERR_CONFIG, "rs485 init error is config error");
done:
    if (slave >= 0) {
        close(slave);
    }
    if (master >= 0) {
        close(master);
    }
    return fail;
}

/* 14. 固件透传经 TCP：256B 镜像升级成功 */
static const char *case_fw_over_tcp(void) {
    const char *fail = NULL;
    int client = -1;
    int server = -1;
    int listener = -1;
    harness_t h;
    memset(&h, 0, sizeof(h));
    h.peer_fd = -1;
    REQUIRE(open_tcp_loopback(&client, &server, &listener) == 0,
            "tcp loopback");
    REQUIRE(set_nonblocking(server) == 0, "server nonblocking");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 1u;
    harness_begin(&h, server);
    server = -1;
    REQUIRE(harness_init_transport(&h, client, &cfg, 0) == XBUS_TR_OK,
            "tcp transport init");
    client = -1;
    harness_attach_master(&h);
    xbus_slave_t *s =
        xbus_bus_add_slave(&h.bus, XBUS_ADDR_UNASSIGNED, 0x1801u);
    REQUIRE(s != NULL, "add slave");
    REQUIRE(discover_harness(&h) == XBUS_OK, "discover over tcp");
    uint8_t image[XBUS_FW_MAX_IMAGE];
    for (size_t i = 0; i < sizeof(image); i++) {
        image[i] = (uint8_t)(((i * 37u) + 11u) ^ (i >> 2u));
    }
    REQUIRE(xbus_master_start_fw_update(&h.master, 0, image, sizeof(image),
                                        0x0101u, h.now) == XBUS_OK,
            "start fw update");
    REQUIRE(harness_run_until_idle(&h, 3000u) == XBUS_OK, "fw update ok");
    REQUIRE(s->fw_running == 0x0101u, "running version updated");
    REQUIRE(memcmp(s->fw_image, image, sizeof(image)) == 0,
            "firmware image mirrored");
    REQUIRE(h.master.stats.fw_blocks_sent == 8u, "8 blocks sent");
done:
    harness_cleanup(&h);
    if (client >= 0) {
        close(client);
    }
    if (server >= 0) {
        close(server);
    }
    if (listener >= 0) {
        close(listener);
    }
    return fail;
}

/* 15. 无 cb 的 STREAM 断链保持 DOWN */
static const char *case_stream_down_without_cb(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    xbus_transport_t t;
    memset(&t, 0, sizeof(t));
    int have_t = 0;
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    cfg.backoff_initial_ms = 10u;
    cfg.backoff_max_ms = 100u;
    REQUIRE(xbus_transport_init(&t, sv[0], &cfg, NULL, NULL) == XBUS_TR_OK,
            "transport init without cb");
    have_t = 1;
    sv[0] = -1;
    close(sv[1]);
    sv[1] = -1;
    uint8_t b[4];
    REQUIRE(xbus_transport_rx(&t, b, sizeof(b), 100u) ==
                XBUS_TR_ERR_LINK_DOWN,
            "stream EOF marks down");
    REQUIRE(t.stats.link_down_events == 1u, "link down event");
    for (int i = 1; i <= 50; i++) {
        uint64_t tnow = 1000u + (uint64_t)i * 100u;
        REQUIRE(xbus_transport_tick(&t, tnow) == XBUS_TR_ERR_LINK_DOWN,
                "tick stays down");
        REQUIRE(xbus_transport_link_up(&t) == 0, "never fakes link up");
    }
    REQUIRE(t.stats.reconnect_attempts == 0u,
            "stream without cb has no recovery attempt");
    REQUIRE(t.stats.reconnect_success == 0u, "no fake reconnect success");
    REQUIRE(t.stats.link_down_events == 1u, "still one link down event");
done:
    if (have_t) {
        xbus_transport_close(&t);
    }
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    return fail;
}

/* 16. 主站重启 + 传输重建：kv 影子恢复后经新 fd collect */
static const char *case_restart_rebuild_transport(void) {
    const char *fail = NULL;
    harness_t h1;
    harness_t h2;
    memset(&h1, 0, sizeof(h1));
    memset(&h2, 0, sizeof(h2));
    h1.peer_fd = -1;
    h2.peer_fd = -1;
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 0u;
    REQUIRE(stream_harness_init(&h1, &cfg, 0) == XBUS_TR_OK, "old link init");
    xbus_slave_t *s =
        xbus_bus_add_slave(&h1.bus, XBUS_ADDR_UNASSIGNED, 0x1901u);
    REQUIRE(s != NULL, "add slave");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(4100u + 23u * i);
    }
    REQUIRE(discover_harness(&h1) == XBUS_OK, "discover");
    REQUIRE(param_set_harness(&h1, 0, kNewParams, 1000u) == XBUS_OK,
            "commit params");
    xbus_kv_t kv;
    xbus_master_save_kv(&h1.master, &kv);
    REQUIRE(kv.count == 1u, "kv entry saved");
    xbus_bus_t saved_bus = h1.bus;
    uint8_t saved_addr = h1.master.slaves[0].addr;
    uint32_t saved_serial = h1.master.slaves[0].serial;
    xbus_slave_t saved_slave = *s;
    harness_cleanup(&h1);

    int sv[2];
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "new socketpair");
    REQUIRE(set_nonblocking(sv[1]) == 0, "new peer nonblocking");
    harness_begin(&h2, sv[1]);
    h2.bus = saved_bus;
    REQUIRE(xbus_transport_init(&h2.transport, sv[0], &cfg, NULL, NULL) ==
                XBUS_TR_OK,
            "rebuilt transport init");
    h2.have_transport = 1;
    xbus_link_init(&h2.link, &h2.master, &h2.transport);
    xbus_master_init(&h2.master, xbus_link_tx, &h2.link, &kv);
    REQUIRE(xbus_master_restore_kv(&h2.master, &kv, h2.now) == XBUS_OK,
            "restore kv");
    REQUIRE(h2.master.slave_count == 1u, "slave restored");
    REQUIRE(h2.master.slaves[0].addr == saved_addr &&
                h2.master.slaves[0].serial == saved_serial,
            "address table restored");
    REQUIRE(h2.master.stats.assign_requests == 0u,
            "no rediscovery on restore");
    REQUIRE(collect_harness(&h2, 0, 1000u) == XBUS_OK,
            "collect via rebuilt transport");
    REQUIRE(h2.master.slaves[0].has_shadow == 1u, "shadow restored");
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        REQUIRE(h2.master.slaves[0].shadow[i] == kNewParams[i],
                "shadow param restored");
    }
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(h2.master.slaves[0].sample_valid[i] == 1u,
                "restart sample valid");
        REQUIRE(h2.master.slaves[0].sample_raw[i] == saved_slave.points[i],
                "restart sample value");
    }
done:
    harness_cleanup(&h1);
    harness_cleanup(&h2);
    return fail;
}

/* 17. init 失败时回滚 fd flags（socketpair AF_UNIX + TCP_NODELAY 必失败） */
static const char *case_fd_flags_rollback(void) {
    const char *fail = NULL;
    int sv[2] = {-1, -1};
    xbus_transport_t t;
    memset(&t, 0, sizeof(t));
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    int fl_before = fcntl(sv[0], F_GETFL);
    int fdfl_before = fcntl(sv[0], F_GETFD);
    REQUIRE(fl_before >= 0 && fdfl_before >= 0, "read initial flags");
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    cfg.kind = XBUS_TRANSPORT_STREAM;
    cfg.tcp_nodelay = 1u;
    int rc = xbus_transport_init(&t, sv[0], &cfg, NULL, NULL);
    REQUIRE(rc == XBUS_TR_ERR_CONFIG, "TCP_NODELAY on AF_UNIX rejected");
    int fl_after = fcntl(sv[0], F_GETFL);
    int fdfl_after = fcntl(sv[0], F_GETFD);
    REQUIRE(fl_after >= 0 && fdfl_after >= 0, "read flags after failure");
    REQUIRE((fl_after & O_NONBLOCK) == (fl_before & O_NONBLOCK),
            "O_NONBLOCK restored");
    REQUIRE((fdfl_after & FD_CLOEXEC) == (fdfl_before & FD_CLOEXEC),
            "FD_CLOEXEC restored");
    REQUIRE(fl_after == fl_before, "F_GETFL flags restored exactly");
    REQUIRE(fdfl_after == fdfl_before, "F_GETFD flags restored exactly");
done:
    if (sv[0] >= 0) {
        close(sv[0]);
    }
    if (sv[1] >= 0) {
        close(sv[1]);
    }
    return fail;
}

struct scenario {
    const char *name;
    const char *(*fn)(void);
};

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    static const struct scenario scenarios[] = {
        {"pty_serial_115200_8n1", case_pty_serial},
        {"invalid_config_fail_closed", case_invalid_config},
        {"fd_kind_mismatch_fail_closed", case_fd_kind_mismatch},
        {"stream_discover_collect_param", case_stream_discover_collect_param},
        {"tcp_loopback_nodelay", case_tcp_loopback},
        {"half_packet_drip", case_half_packet_drip},
        {"noise_injection", case_noise_injection},
        {"corrupt_crc_retransmit", case_corrupt_crc_retransmit},
        {"disconnect_reconnect_selfheal", case_disconnect_reconnect_selfheal},
        {"backoff_timing", case_backoff_timing},
        {"eof_hup_no_busyloop", case_eof_hup_no_busyloop},
        {"tx_block_timeout", case_tx_block_timeout},
        {"rs485_pty_fails_closed", case_rs485_pty_fails},
        {"fw_over_tcp", case_fw_over_tcp},
        {"stream_down_without_cb", case_stream_down_without_cb},
        {"restart_rebuild_transport", case_restart_rebuild_transport},
        {"fd_flags_rollback_on_init_failure", case_fd_flags_rollback},
    };
    int pass = 0;
    int fail = 0;
    size_t total = sizeof(scenarios) / sizeof(scenarios[0]);
    for (size_t i = 0; i < total; i++) {
        const char *why = scenarios[i].fn();
        if (why == NULL) {
            printf("PASS %s\n", scenarios[i].name);
            pass++;
        } else {
            printf("FAIL %s: %s\n", scenarios[i].name, why);
            fail++;
        }
    }
    printf("xbus transport scenarios: %d passed, %d failed, %zu total\n",
           pass, fail, total);
    return fail == 0 ? 0 : 1;
}
