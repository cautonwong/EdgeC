/**
 * @file xbus_scenarios.c
 * @brief XBus loopback 场景套件：主站逻辑 + 模拟从站同一进程内经字节队列真跑。
 *
 * tests/test_xbus.c 与 main.c --selftest 共用 xbus_run_scenarios()。
 * 每个用例打印 PASS/FAIL，末行汇总；任一失败返回非零。
 */
#include "xbus.h"

#include <stdio.h>
#include <string.h>

#define REQUIRE(cond, what) \
    do { \
        if (!(cond)) { \
            fail = (what); \
            goto done; \
        } \
    } while (0)

static void mark_now(xbus_bus_t *bus, uint64_t now_ms) {
    bus->now_ms = now_ms;
}

static void pump_once(xbus_bus_t *bus, xbus_master_t *m, uint64_t *now_ms) {
    (*now_ms)++;
    bus->now_ms = *now_ms;
    xbus_bus_pump(bus, m, *now_ms);
    xbus_master_tick(m, *now_ms);
}

static int run_until_idle(xbus_bus_t *bus, xbus_master_t *m, uint64_t *now_ms,
                          uint32_t max_ms) {
    uint64_t end = *now_ms + max_ms;
    while (xbus_master_busy(m) && *now_ms < end) {
        pump_once(bus, m, now_ms);
    }
    return xbus_master_busy(m) ? -999 : xbus_master_result(m);
}

static void pump_for(xbus_bus_t *bus, xbus_master_t *m, uint64_t *now_ms,
                     uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        pump_once(bus, m, now_ms);
    }
}

static const uint16_t kNewParams[XBUS_MAX_PARAMS] = {501u, 502u, 503u, 504u};

static int setup_single(xbus_bus_t *bus, xbus_master_t *m, uint64_t *now_ms,
                        xbus_slave_t **slave_out) {
    xbus_bus_init(bus);
    xbus_slave_t *s = xbus_bus_add_slave(bus, XBUS_ADDR_UNASSIGNED, 0x1001u);
    if (s == NULL) {
        return -1;
    }
    xbus_master_init(m, xbus_bus_master_tx, bus, NULL);
    if (slave_out != NULL) {
        *slave_out = s;
    }
    *now_ms = 10000u;
    mark_now(bus, *now_ms);
    if (xbus_master_start_discover(m, *now_ms) != XBUS_OK) {
        return -1;
    }
    return run_until_idle(bus, m, now_ms, 500u);
}

static int commit_params(xbus_bus_t *bus, xbus_master_t *m, uint64_t *now_ms,
                         uint8_t idx) {
    if (xbus_master_start_param_set(m, idx, kNewParams, *now_ms) != XBUS_OK) {
        return -1;
    }
    return run_until_idle(bus, m, now_ms, 500u);
}

static void fill_image(uint8_t *image, uint16_t len) {
    for (uint16_t i = 0; i < len; i++) {
        image[i] = (uint8_t)(((i * 37u) + 11u) ^ (i >> 2u));
    }
}

/* 1. 流式解析：噪声/前导重同步 */
static const char *case_parser_noise_resync(void) {
    const char *fail = NULL;
    xbus_parser_t p;
    xbus_parser_init(&p);
    uint8_t payload[4] = {0x21, 0x03, 0x01, 0x02};
    uint8_t frame[XBUS_FRAME_MAX];
    size_t flen = xbus_encode_frame(0x05, 0x11, payload, sizeof(payload), frame,
                                    sizeof(frame));
    REQUIRE(flen == sizeof(payload) + 6u, "encoded length");
    xbus_frame_t out;
    uint8_t noise[] = {0x00, 0xAA, 0xAA, 0x13, 0x7E ^ 0xFF, 0x55};
    for (size_t i = 0; i < sizeof(noise); i++) {
        REQUIRE(xbus_parser_feed(&p, noise[i], &out) == 0, "noise no frame");
    }
    REQUIRE(p.noise_bytes == sizeof(noise), "noise counted");
    int got = 0;
    for (size_t i = 0; i < flen; i++) {
        int rc = xbus_parser_feed(&p, frame[i], &out);
        if (rc == 1) {
            got = 1;
        }
    }
    REQUIRE(got == 1 && p.frames_ok == 1u, "frame parsed after noise");
    REQUIRE(out.addr == 0x05u && out.ctrl == 0x11u && out.len == 4u &&
                out.payload[2] == 0x01u,
            "parsed fields");
done:
    return fail;
}

/* 2. 半帧等待 + 连续帧 */
static const char *case_parser_half_and_consecutive(void) {
    const char *fail = NULL;
    xbus_parser_t p;
    xbus_parser_init(&p);
    uint8_t payload[2] = {0x01, 0x02};
    uint8_t f1[XBUS_FRAME_MAX];
    uint8_t f2[XBUS_FRAME_MAX];
    size_t l1 = xbus_encode_frame(0x01, 0x11, payload, 2, f1, sizeof(f1));
    size_t l2 = xbus_encode_frame(0x02, 0x22, payload, 2, f2, sizeof(f2));
    REQUIRE(l1 > 0 && l2 > 0, "encode");
    xbus_frame_t out;
    for (size_t i = 0; i < 4; i++) {
        REQUIRE(xbus_parser_feed(&p, f1[i], &out) == 0, "half frame waits");
    }
    int got = 0;
    for (size_t i = 4; i < l1; i++) {
        if (xbus_parser_feed(&p, f1[i], &out) == 1) {
            got++;
        }
    }
    REQUIRE(got == 1 && p.frames_ok == 1u, "first frame completes");
    for (size_t i = 0; i < l2; i++) {
        if (xbus_parser_feed(&p, f2[i], &out) == 1) {
            got++;
        }
    }
    REQUIRE(got == 2 && p.frames_ok == 2u && out.addr == 0x02u,
            "consecutive frame");
done:
    return fail;
}

/* 3. len 超限丢弃重同步 */
static const char *case_parser_len_overflow(void) {
    const char *fail = NULL;
    xbus_parser_t p;
    xbus_parser_init(&p);
    uint8_t bad[] = {XBUS_SOF, 0x01, 0x11, 65, 0x00, 0x00};
    xbus_frame_t out;
    int err = 0;
    for (size_t i = 0; i < sizeof(bad); i++) {
        if (xbus_parser_feed(&p, bad[i], &out) < 0) {
            err = 1;
        }
    }
    REQUIRE(err == 1 && p.len_errors == 1u, "len overflow rejected");
    uint8_t payload[1] = {0x42};
    uint8_t good[XBUS_FRAME_MAX];
    size_t glen = xbus_encode_frame(0x03, 0x11, payload, 1, good, sizeof(good));
    int got = 0;
    for (size_t i = 0; i < glen; i++) {
        if (xbus_parser_feed(&p, good[i], &out) == 1) {
            got = 1;
        }
    }
    REQUIRE(got == 1 && p.frames_ok == 1u && out.addr == 0x03u, "resync after len");
done:
    return fail;
}

/* 4. CRC 损坏丢弃重同步（负向） */
static const char *case_parser_crc_corrupt(void) {
    const char *fail = NULL;
    xbus_parser_t p;
    xbus_parser_init(&p);
    uint8_t payload[3] = {0x21, 0x03, 0x01};
    uint8_t bad[XBUS_FRAME_MAX];
    size_t blen = xbus_encode_frame(0x04, 0x11, payload, 3, bad, sizeof(bad));
    bad[blen - 2u] ^= 0x01u;
    xbus_frame_t out;
    int rc_seen = 0;
    for (size_t i = 0; i < blen; i++) {
        if (xbus_parser_feed(&p, bad[i], &out) < 0) {
            rc_seen = 1;
        }
    }
    REQUIRE(rc_seen == 1 && p.crc_errors == 1u && p.frames_ok == 0u,
            "corrupt CRC dropped");
    uint8_t good[XBUS_FRAME_MAX];
    size_t glen = xbus_encode_frame(0x04, 0x11, payload, 3, good, sizeof(good));
    int got = 0;
    for (size_t i = 0; i < glen; i++) {
        if (xbus_parser_feed(&p, good[i], &out) == 1) {
            got = 1;
        }
    }
    REQUIRE(got == 1 && p.frames_ok == 1u, "resync after CRC error");
done:
    return fail;
}

/* 5. 广播发现 + 未分配地址分配 */
static const char *case_discover_assign(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_bus_init(&bus);
    xbus_slave_t *s1 = xbus_bus_add_slave(&bus, XBUS_ADDR_UNASSIGNED, 0x2001u);
    xbus_slave_t *s2 = xbus_bus_add_slave(&bus, XBUS_ADDR_UNASSIGNED, 0x2002u);
    REQUIRE(s1 && s2, "slaves");
    xbus_master_init(&m, xbus_bus_master_tx, &bus, NULL);
    uint64_t now = 10000u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_discover(&m, now) == XBUS_OK, "start discover");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "discover ok");
    REQUIRE(m.slave_count == 2u, "two slaves");
    REQUIRE(s1->addr >= 1u && s1->addr <= XBUS_ADDR_MAX, "s1 assigned");
    REQUIRE(s2->addr >= 1u && s2->addr <= XBUS_ADDR_MAX, "s2 assigned");
    REQUIRE(s1->addr != s2->addr, "distinct addrs");
    REQUIRE(m.stats.assign_requests == 2u, "two assigns");
    int i1 = xbus_master_find_slave(&m, s1->addr);
    int i2 = xbus_master_find_slave(&m, s2->addr);
    REQUIRE(i1 >= 0 && i2 >= 0, "table lookup");
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, (uint8_t)i1, now) == XBUS_OK, "collect1");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect1 ok");
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, (uint8_t)i2, now) == XBUS_OK, "collect2");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect2 ok");
    REQUIRE(m.slaves[i1].sample_valid[0] == 1u, "sample valid");
done:
    return fail;
}

/* 6. 地址冲突：检出、隔离、重新分配其一 */
static const char *case_conflict_isolate_reassign(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_bus_init(&bus);
    xbus_slave_t *s1 = xbus_bus_add_slave(&bus, 0x05u, 0x3001u);
    xbus_slave_t *s2 = xbus_bus_add_slave(&bus, 0x05u, 0x3002u);
    REQUIRE(s1 && s2, "slaves");
    xbus_master_init(&m, xbus_bus_master_tx, &bus, NULL);
    uint64_t now = 10000u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_discover(&m, now) == XBUS_OK, "start");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "resolved ok");
    REQUIRE(m.stats.conflict_detected >= 1u, "conflict detected");
    REQUIRE(m.stats.conflict_resolved >= 1u, "conflict resolved");
    REQUIRE(m.stats.assign_requests >= 1u, "reassigned one");
    REQUIRE(s1->addr != s2->addr, "addresses now distinct");
    REQUIRE(!xbus_master_conflict_unresolved(&m, 0x05u), "no isolation left");
    REQUIRE(xbus_master_find_slave(&m, s1->addr) >= 0, "s1 in table");
    REQUIRE(xbus_master_find_slave(&m, s2->addr) >= 0, "s2 in table");
    int i1 = xbus_master_find_slave(&m, s1->addr);
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, (uint8_t)i1, now) == XBUS_OK, "collect");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect ok");
done:
    return fail;
}

/* 7. 地址冲突未解决：隔离该地址且不采集 */
static const char *case_conflict_unresolved_isolated(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_bus_init(&bus);
    xbus_slave_t *s1 = xbus_bus_add_slave(&bus, 0x07u, 0x3101u);
    xbus_slave_t *s2 = xbus_bus_add_slave(&bus, 0x07u, 0x3102u);
    REQUIRE(s1 && s2, "slaves");
    s2->ignore_assign = 1u;
    xbus_master_init(&m, xbus_bus_master_tx, &bus, NULL);
    uint64_t now = 10000u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_discover(&m, now) == XBUS_OK, "start");
    int rc = run_until_idle(&bus, &m, &now, 500u);
    REQUIRE(rc == XBUS_ERR_TIMEOUT, "assignment failed");
    REQUIRE(m.stats.conflict_detected >= 1u, "conflict detected");
    REQUIRE(m.stats.assign_failures >= 1u, "assign failure counted");
    REQUIRE(xbus_master_conflict_unresolved(&m, 0x07u), "address isolated");
    int i = xbus_master_find_slave(&m, 0x07u);
    REQUIRE(i >= 0, "isolated slave in table");
    uint32_t rx_before = s1->rx_count;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, (uint8_t)i, now) == XBUS_ERR_CONFLICT,
            "collect refused while unresolved");
    REQUIRE(m.stats.conflict_skipped == 1u, "conflict skip counted");
    REQUIRE(s1->rx_count == rx_before, "no collect traffic reached slave");
done:
    return fail;
}

/* 8. 采集分片重组成功 */
static const char *case_collect_fragmented(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    s->fragment_response = 1u;
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(2000u + i);
    }
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start collect");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect ok");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(m.slaves[0].sample_valid[i] == 1u, "point valid");
        REQUIRE(m.slaves[0].sample_raw[i] == (uint16_t)(2000u + i), "point raw");
    }
    REQUIRE(m.stats.reassembly_timeout == 0u, "no reasm timeout");
done:
    return fail;
}

/* 9. 缺片超时丢弃整组（负向） */
static const char *case_missing_fragment_timeout(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    s->fragment_response = 1u;
    s->drop_fragment_count = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "retry succeeds");
    REQUIRE(m.stats.reassembly_timeout >= 1u, "incomplete group discarded");
    REQUIRE(m.stats.retransmits >= 1u, "request retransmitted");
    REQUIRE(m.slaves[0].sample_valid[3] == 1u, "all points after retry");
done:
    return fail;
}

/* 10. 重复片去重（负向/去重） */
static const char *case_duplicate_fragment(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    s->fragment_response = 1u;
    s->duplicate_fragment = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect ok");
    REQUIRE(m.stats.duplicate_fragment >= 1u, "dup fragment counted");
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        REQUIRE(m.slaves[0].sample_valid[i] == 1u, "samples intact");
    }
done:
    return fail;
}

/* 11. 乱序分片丢弃整组（负向） */
static const char *case_out_of_order_fragment(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    s->fragment_response = 1u;
    s->out_of_order_frags = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "retry succeeds");
    REQUIRE(m.stats.out_of_order >= 1u, "out-of-order discarded");
    REQUIRE(m.stats.retransmits >= 1u, "retransmit after discard");
done:
    return fail;
}

/* 12. 响应 seq 不匹配丢弃（负向） */
static const char *case_seq_mismatch(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    s->wrong_seq_next = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "retry succeeds");
    REQUIRE(m.stats.seq_mismatch >= 1u, "seq mismatch discarded");
    REQUIRE(m.stats.retransmits >= 1u, "retransmitted");
    REQUIRE(m.slaves[0].sample_valid[0] == 1u, "sample after retry");
done:
    return fail;
}

/* 13. 重复响应去重 */
static const char *case_duplicate_response(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    s->duplicate_response_next = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect ok");
    pump_for(&bus, &m, &now, 5u);
    REQUIRE(m.stats.duplicate_response >= 1u, "duplicate ignored");
    REQUIRE(m.stats.seq_mismatch == 0u, "not misclassified");
done:
    return fail;
}

/* 14. 重传耗尽判离线 */
static const char *case_retry_exhaustion_offline(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    s->drop_next = 30u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start");
    int rc = run_until_idle(&bus, &m, &now, 1000u);
    REQUIRE(rc == XBUS_ERR_TIMEOUT, "timeout result");
    REQUIRE(m.stats.retransmits >= XBUS_MAX_RETRIES, "max retransmits used");
    REQUIRE(m.stats.timeout_exhausted == 1u, "exhaustion counted");
    REQUIRE(m.slaves[0].online == 0u, "slave marked offline");
    REQUIRE(m.slaves[0].alarm_count >= 1u, "alarm counted");
    REQUIRE(m.stats.offline_events == 1u, "offline event");
    s->drop_next = 0u;
    int saw_recovery = 0;
    for (uint32_t i = 0; i < 2500u; i++) {
        pump_once(&bus, &m, &now);
        if (!m.slaves[0].online && m.op == XBUS_OP_IDLE) {
            /* waiting for periodic probe */
        }
        if (m.slaves[0].online) {
            saw_recovery = 1;
            break;
        }
    }
    REQUIRE(saw_recovery, "periodic probe recovered slave");
    REQUIRE(m.stats.probes >= 1u, "probe sent");
    REQUIRE(m.stats.recoveries >= 1u, "recovery counted");
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "collect after");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect ok");
done:
    return fail;
}

/* 15. 从站掉线恢复：探活 + 重新同步时钟 + 参数影子核对 */
static const char *case_offline_recovery_resync(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    REQUIRE(commit_params(&bus, &m, &now, 0) == XBUS_OK, "commit params");
    uint16_t shadow[XBUS_MAX_PARAMS];
    memcpy(shadow, m.slaves[0].shadow, sizeof(shadow));
    s->online = 0u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "start collect");
    REQUIRE(run_until_idle(&bus, &m, &now, 1000u) == XBUS_ERR_TIMEOUT,
            "collect timeout");
    REQUIRE(m.slaves[0].online == 0u, "offline");
    s->params[0] = 7777u;
    s->clock_offset_s = 9;
    s->online = 1u;
    int recovered = 0;
    for (uint32_t i = 0; i < 2500u; i++) {
        pump_once(&bus, &m, &now);
        if (m.slaves[0].online) {
            recovered = 1;
            break;
        }
    }
    REQUIRE(recovered, "probe recovery");
    REQUIRE(m.stats.recoveries == 1u, "one recovery");
    REQUIRE(s->clock_offset_s == 0, "clock resynced");
    REQUIRE(m.slaves[0].clock_dev_s == 0, "clock deviation zero after sync");
    REQUIRE(s->params[0] == shadow[0] && s->params[1] == shadow[1],
            "params restored to shadow");
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m, 0, now) == XBUS_OK, "collect after");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "collect ok");
done:
    return fail;
}

/* 16. 时钟同步 + 偏差超阈告警 */
static const char *case_clock_sync_alarm(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    uint32_t epoch = (uint32_t)(now / 1000u);
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_clock_set(&m, epoch, now) == XBUS_OK, "clock set");
    pump_for(&bus, &m, &now, 3u);
    REQUIRE(s->clock_offset_s == 0, "broadcast clock synced");
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_clock_read(&m, 0, now) == XBUS_OK, "clock read");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "clock read ok");
    REQUIRE(m.stats.clock_alarms == 0u, "no alarm when synced");
    REQUIRE(m.slaves[0].clock_dev_s == 0, "dev zero");
    s->clock_offset_s = 5;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_clock_read(&m, 0, now) == XBUS_OK, "clock read2");
    REQUIRE(run_until_idle(&bus, &m, &now, 500u) == XBUS_OK, "clock read2 ok");
    REQUIRE(m.slaves[0].clock_dev_s >= 4, "deviation measured");
    REQUIRE(m.stats.clock_alarms >= 1u, "deviation alarm raised");
    REQUIRE(m.slaves[0].alarm_count >= 1u, "slave alarm count");
done:
    return fail;
}

/* 17. 参数下发成功提交影子表 */
static const char *case_param_commit(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    REQUIRE(commit_params(&bus, &m, &now, 0) == XBUS_OK, "param set ok");
    REQUIRE(m.slaves[0].has_shadow == 1u, "shadow committed");
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        REQUIRE(m.slaves[0].shadow[i] == kNewParams[i], "shadow value");
        REQUIRE(s->params[i] == kNewParams[i], "slave value");
    }
    REQUIRE(m.stats.param_failures == 0u, "no failure");
done:
    return fail;
}

/* 18. 参数回读不一致 -> 回滚旧值并上报失败（负向） */
static const char *case_param_readback_mismatch_rollback(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    REQUIRE(commit_params(&bus, &m, &now, 0) == XBUS_OK, "initial commit");
    uint16_t old[XBUS_MAX_PARAMS];
    memcpy(old, m.slaves[0].shadow, sizeof(old));
    uint16_t next[XBUS_MAX_PARAMS] = {901u, 902u, 903u, 904u};
    s->corrupt_param_read = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_param_set(&m, 0, next, now) == XBUS_OK, "start");
    int rc = run_until_idle(&bus, &m, &now, 1000u);
    REQUIRE(rc == XBUS_ERR_PARAM_VERIFY, "failure reported");
    REQUIRE(m.stats.param_rollbacks == 1u, "rollback executed");
    REQUIRE(m.stats.param_failures == 1u, "failure counted");
    REQUIRE(m.slaves[0].has_shadow == 1u, "shadow retained");
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        REQUIRE(m.slaves[0].shadow[i] == old[i], "shadow unchanged");
        REQUIRE(s->params[i] == old[i], "slave rolled back");
    }
done:
    return fail;
}

/* 19. 参数 NAK -> 回滚旧值并上报失败（负向） */
static const char *case_param_nak_rollback(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    REQUIRE(commit_params(&bus, &m, &now, 0) == XBUS_OK, "initial commit");
    uint16_t old[XBUS_MAX_PARAMS];
    memcpy(old, m.slaves[0].shadow, sizeof(old));
    uint16_t next[XBUS_MAX_PARAMS] = {801u, 802u, 803u, 804u};
    s->nak_param = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_param_set(&m, 0, next, now) == XBUS_OK, "start");
    int rc = run_until_idle(&bus, &m, &now, 1000u);
    REQUIRE(rc == XBUS_ERR_PARAM_NAK, "NAK failure reported");
    REQUIRE(m.stats.param_rollbacks == 1u, "rollback executed");
    REQUIRE(m.stats.param_failures == 1u, "failure counted");
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        REQUIRE(m.slaves[0].shadow[i] == old[i], "shadow unchanged");
        REQUIRE(s->params[i] == old[i], "slave holds old values");
    }
done:
    return fail;
}

/* 20. 固件透传升级成功 */
static const char *case_fw_upgrade_success(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    uint8_t image[XBUS_FW_MAX_IMAGE];
    fill_image(image, sizeof(image));
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_fw_update(&m, 0, image, sizeof(image), 0x0101u,
                                        now) == XBUS_OK,
            "start fw");
    REQUIRE(run_until_idle(&bus, &m, &now, 3000u) == XBUS_OK, "fw ok");
    REQUIRE(s->fw_running == 0x0101u, "new version running");
    REQUIRE(m.stats.fw_blocks_sent == 8u, "8 blocks sent");
    REQUIRE(s->fw_blocks_received == 8u, "8 blocks received");
    REQUIRE(memcmp(s->fw_image, image, sizeof(image)) == 0, "image match");
done:
    return fail;
}

/* 21. 固件块 CRC 错 -> 只重传该块（负向） */
static const char *case_fw_block_crc_retransmit(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    uint8_t image[XBUS_FW_MAX_IMAGE];
    fill_image(image, sizeof(image));
    s->fw_corrupt_block = 2u;
    s->fw_corrupt_block_left = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_fw_update(&m, 0, image, sizeof(image), 0x0101u,
                                        now) == XBUS_OK,
            "start fw");
    REQUIRE(run_until_idle(&bus, &m, &now, 3000u) == XBUS_OK, "fw ok");
    REQUIRE(m.stats.fw_block_retries == 1u, "one block retry");
    REQUIRE(s->fw_blocks_retried == 1u, "slave saw one bad block");
    REQUIRE(s->fw_blocks_received == 8u, "all 8 stored after retry");
    REQUIRE(s->fw_running == 0x0101u, "activated after retry");
done:
    return fail;
}

/* 22. 固件整包 CRC 失败不激活（负向） */
static const char *case_fw_overall_crc_fail(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    uint8_t image[XBUS_FW_MAX_IMAGE];
    fill_image(image, sizeof(image));
    s->fw_store_corrupt_left = 1u;
    uint16_t old_version = s->fw_running;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_fw_update(&m, 0, image, sizeof(image), 0x0101u,
                                        now) == XBUS_OK,
            "start fw");
    int rc = run_until_idle(&bus, &m, &now, 3000u);
    REQUIRE(rc == XBUS_ERR_FW_VERIFY, "overall CRC rejected");
    REQUIRE(s->fw_running == old_version, "old firmware still running");
    REQUIRE(s->fw_active == 0u, "not activated");
    REQUIRE(m.stats.fw_failures >= 1u, "failure counted");
done:
    return fail;
}

/* 23. 激活后心跳失败自动回滚旧版本（负向） */
static const char *case_fw_hb_fail_rollback(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    uint8_t image[XBUS_FW_MAX_IMAGE];
    fill_image(image, sizeof(image));
    uint16_t old_version = s->fw_running;
    s->fw_hb_fail_after_activate = 1u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_fw_update(&m, 0, image, sizeof(image), 0x0101u,
                                        now) == XBUS_OK,
            "start fw");
    int rc = run_until_idle(&bus, &m, &now, 3000u);
    REQUIRE(rc == XBUS_ERR_FW_HB, "rollback after heartbeat failure");
    REQUIRE(m.stats.fw_rollbacks == 1u, "rollback counted");
    REQUIRE(s->fw_running == old_version, "old version restored");
    REQUIRE(s->fw_hb_fail_count >= 2u, "heartbeat failures observed");
done:
    return fail;
}

/* 24. 断点续传：查询位图只补缺块 */
static const char *case_fw_resume_missing_only(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m, &now, &s) == XBUS_OK, "setup");
    uint8_t image[XBUS_FW_MAX_IMAGE];
    fill_image(image, sizeof(image));
    xbus_slave_fill_image(s, image, sizeof(image), 3u);
    s->fw_blocks_received = 0u;
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_fw_update(&m, 0, image, sizeof(image), 0x0101u,
                                        now) == XBUS_OK,
            "start fw");
    REQUIRE(run_until_idle(&bus, &m, &now, 3000u) == XBUS_OK, "fw ok");
    REQUIRE(m.stats.fw_blocks_sent == 5u, "only 5 missing blocks sent");
    REQUIRE(s->fw_blocks_received == 5u, "slave received only missing");
    REQUIRE(s->fw_running == 0x0101u, "activated");
done:
    return fail;
}

/* 25. 主站重启恢复：从持久化影子表恢复地址表，不重新冲突分配 */
static const char *case_master_restart_persist(void) {
    const char *fail = NULL;
    xbus_bus_t bus;
    xbus_master_t m1;
    xbus_master_t m2;
    xbus_slave_t *s = NULL;
    uint64_t now = 0;
    REQUIRE(setup_single(&bus, &m1, &now, &s) == XBUS_OK, "setup");
    REQUIRE(commit_params(&bus, &m1, &now, 0) == XBUS_OK, "commit params");
    xbus_kv_t kv;
    xbus_master_save_kv(&m1, &kv);
    REQUIRE(kv.count == 1u, "kv entry saved");
    uint8_t saved_addr = s->addr;
    uint32_t saved_serial = s->serial;
    xbus_master_init(&m2, xbus_bus_master_tx, &bus, &kv);
    REQUIRE(xbus_master_restore_kv(&m2, &kv, now) == XBUS_OK, "restore");
    REQUIRE(m2.slave_count == 1u, "slave restored");
    REQUIRE(m2.slaves[0].addr == saved_addr &&
                m2.slaves[0].serial == saved_serial,
            "address table restored");
    REQUIRE(m2.stats.assign_requests == 0u &&
                m2.stats.conflict_detected == 0u,
            "no rediscovery/conflict alloc");
    mark_now(&bus, now);
    REQUIRE(xbus_master_start_collect(&m2, 0, now) == XBUS_OK,
            "direct collect after restart");
    REQUIRE(run_until_idle(&bus, &m2, &now, 500u) == XBUS_OK, "collect ok");
    REQUIRE(m2.slaves[0].has_shadow == 1u, "shadow restored");
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        REQUIRE(m2.slaves[0].shadow[i] == kNewParams[i], "shadow values");
    }
done:
    (void)fail;
    return fail;
}

struct scenario {
    const char *name;
    const char *(*fn)(void);
};

int xbus_run_scenarios(void) {
    static const struct scenario scenarios[] = {
        {"parser_noise_resync", case_parser_noise_resync},
        {"parser_half_frame_consecutive", case_parser_half_and_consecutive},
        {"parser_len_overflow_resync", case_parser_len_overflow},
        {"parser_crc_corrupt_drop", case_parser_crc_corrupt},
        {"discover_assign", case_discover_assign},
        {"conflict_isolate_reassign", case_conflict_isolate_reassign},
        {"conflict_unresolved_isolated", case_conflict_unresolved_isolated},
        {"collect_fragmented", case_collect_fragmented},
        {"missing_fragment_timeout", case_missing_fragment_timeout},
        {"duplicate_fragment", case_duplicate_fragment},
        {"out_of_order_fragment", case_out_of_order_fragment},
        {"seq_mismatch", case_seq_mismatch},
        {"duplicate_response", case_duplicate_response},
        {"retry_exhaustion_offline", case_retry_exhaustion_offline},
        {"offline_recovery_resync", case_offline_recovery_resync},
        {"clock_sync_alarm", case_clock_sync_alarm},
        {"param_commit", case_param_commit},
        {"param_readback_mismatch_rollback",
         case_param_readback_mismatch_rollback},
        {"param_nak_rollback", case_param_nak_rollback},
        {"fw_upgrade_success", case_fw_upgrade_success},
        {"fw_block_crc_retransmit", case_fw_block_crc_retransmit},
        {"fw_overall_crc_fail", case_fw_overall_crc_fail},
        {"fw_hb_fail_rollback", case_fw_hb_fail_rollback},
        {"fw_resume_missing_only", case_fw_resume_missing_only},
        {"master_restart_persist", case_master_restart_persist},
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
    printf("xbus scenarios: %d passed, %d failed, %zu total\n", pass, fail,
           total);
    return fail == 0 ? 0 : 1;
}
