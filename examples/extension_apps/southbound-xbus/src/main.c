/**
 * @file main.c
 * @brief southbound-xbus .eapp 入口（native, ABI v2）。
 *
 * 真设备 I/O 只能经 launcher 授予的 device fd（EDGEC_DEVICE_FDS，fd 4..15）
 * 访问；没有授权时 fail-closed：
 *   --selftest  跑 loopback 场景套件（与 tests/test_xbus.c 同一套函数）
 *   无参数      解析 EDGEC_DEVICE_FDS，取第一个 live granted fd，用真实
 *               CLOCK_MONOTONIC 经传输层跑 discover + 每从站 collect 一轮，
 *               总 deadline 由 XBUS_RUN_DEADLINE_MS 控制（默认 5000ms）。
 *               无 grant / fd 无效 / transport init 失败 / 超时 / 无从站或
 *               采集失败均非零退出。
 *
 * 无 reconnect 回调：grant fd 断链后传输层保持 DOWN 并报错退出，绝不自己
 * open() 设备路径重连。host ABI 缺口（grant 重发、串口参数元数据、TCP
 * endpoint grant）见 README「非目标」。
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "xbus.h"
#include "xbus_transport.h"

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int select_granted_fd(void) {
    const char *fds = getenv("EDGEC_DEVICE_FDS");
    if (fds == NULL || fds[0] == '\0') {
        fprintf(stderr,
                "southbound-xbus: fail-closed: EDGEC_DEVICE_FDS is not set; "
                "device_io capability + grant scope is required before any "
                "bus I/O\n");
        return -1;
    }
    char copy[128];
    if (strlen(fds) >= sizeof(copy)) {
        fprintf(stderr, "southbound-xbus: EDGEC_DEVICE_FDS too long\n");
        return -1;
    }
    strcpy(copy, fds);
    int selected = -1;
    char *save = NULL;
    for (char *tok = strtok_r(copy, ",", &save); tok != NULL;
         tok = strtok_r(NULL, ",", &save)) {
        char *end = NULL;
        errno = 0;
        long fd = strtol(tok, &end, 10);
        if (errno != 0 || end == tok || *end != '\0' || fd < 4 || fd > 15) {
            fprintf(stderr, "southbound-xbus: invalid device fd grant %s\n",
                    tok);
            return -1;
        }
        if (selected < 0 && fcntl((int)fd, F_GETFD) >= 0) {
            selected = (int)fd;
        }
    }
    if (selected < 0) {
        fprintf(stderr,
                "southbound-xbus: fail-closed: granted device fd(s) not open\n");
        return -1;
    }
    return selected;
}

static int parse_deadline_ms(uint32_t *out) {
    const char *s = getenv("XBUS_RUN_DEADLINE_MS");
    if (s == NULL) {
        *out = 5000u;
        return 0;
    }
    if (s[0] < '0' || s[0] > '9') {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v == 0 ||
        v > 0xFFFFFFFFul) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static void print_link_stats(const xbus_transport_t *t) {
    const xbus_transport_stats_t *st = &t->stats;
    printf("southbound-xbus: link stats tx_bytes=%" PRIu64
           " rx_bytes=%" PRIu64 " tx_timeouts=%u link_down_events=%u"
           " reconnect_attempts=%u reconnect_success=%u"
           " current_backoff_ms=%u\n",
           st->tx_bytes, st->rx_bytes, st->tx_timeouts, st->link_down_events,
           st->reconnect_attempts, st->reconnect_success,
           st->current_backoff_ms);
}

static void print_slave_samples(const xbus_master_t *m, uint8_t idx) {
    const xbus_slave_state_t *s = &m->slaves[idx];
    printf("southbound-xbus: slave %u addr=0x%02X serial=0x%08" PRIX32,
           (unsigned)idx, (unsigned)s->addr, s->serial);
    for (size_t p = 0; p < XBUS_MAX_POINTS; p++) {
        printf(" %s=", xbus_points[p].name);
        if (s->sample_valid[p]) {
            printf("%u", (unsigned)s->sample_raw[p]);
        } else {
            printf("invalid");
        }
    }
    printf("\n");
}

static int run_master_loop(xbus_link_t *link, uint64_t deadline) {
    while (xbus_master_busy(link->master)) {
        uint64_t t = monotonic_ms();
        if (t >= deadline) {
            return XBUS_ERR_TIMEOUT;
        }
        (void)xbus_link_pump(link, t);
    }
    return xbus_master_result(link->master);
}

static int run_bus(int fd) {
    uint32_t deadline_ms = 0;
    if (parse_deadline_ms(&deadline_ms) != 0) {
        fprintf(stderr, "southbound-xbus: invalid XBUS_RUN_DEADLINE_MS\n");
        return 1;
    }
    xbus_transport_cfg_t cfg = xbus_transport_cfg_default();
    xbus_transport_t transport;
    int rc = xbus_transport_init(&transport, fd, &cfg, NULL, NULL);
    if (rc != XBUS_TR_OK) {
        fprintf(stderr, "southbound-xbus: fail-closed: transport init failed: %s\n",
                xbus_transport_strerror(rc));
        return 1;
    }
    xbus_master_t master;
    xbus_link_t link;
    xbus_link_init(&link, &master, &transport);
    xbus_master_init(&master, xbus_link_tx, &link, NULL);

    uint64_t deadline = monotonic_ms() + (uint64_t)deadline_ms;
    int exit_ok = 1;
    int rc_op = xbus_master_start_discover(&master, monotonic_ms());
    if (rc_op != XBUS_OK) {
        fprintf(stderr, "southbound-xbus: discover start failed: %d\n", rc_op);
        exit_ok = 0;
    } else {
        int res = run_master_loop(&link, deadline);
        if (res != XBUS_OK) {
            fprintf(stderr, "southbound-xbus: discover failed: %d\n", res);
            exit_ok = 0;
        } else if (master.slave_count == 0u) {
            fprintf(stderr, "southbound-xbus: no slaves discovered\n");
            exit_ok = 0;
        } else {
            for (uint8_t i = 0; i < master.slave_count; i++) {
                rc_op = xbus_master_start_collect(&master, i, monotonic_ms());
                if (rc_op != XBUS_OK) {
                    fprintf(stderr,
                            "southbound-xbus: collect start failed for slave "
                            "%u: %d\n",
                            (unsigned)i, rc_op);
                    exit_ok = 0;
                    continue;
                }
                res = run_master_loop(&link, deadline);
                if (res != XBUS_OK) {
                    fprintf(stderr,
                            "southbound-xbus: collect failed for slave %u: %d\n",
                            (unsigned)i, res);
                    exit_ok = 0;
                }
                print_slave_samples(&master, i);
            }
        }
    }
    print_link_stats(&transport);
    xbus_transport_close(&transport);
    return exit_ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0) {
        return xbus_run_scenarios();
    }
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--selftest]\n", argv[0]);
        return 2;
    }
    int fd = select_granted_fd();
    if (fd < 0) {
        return 1;
    }
    return run_bus(fd);
}
