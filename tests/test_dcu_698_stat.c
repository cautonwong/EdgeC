#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dcu_698_axdr.h"
#include "dcu_698_object_model.h"
#include "dcu_698_stat.h"
#include "dcu_inventory.h"
#include "dcu_north_adapter.h"
#include "dcu_poller.h"
#include "dlt698_codec.h"
#include "edge_slave_plane.h"

#define MK_OAD(oi, attr) (((uint32_t)(oi) << 16) | ((uint32_t)(attr) << 8))
#define MK_OMD(oi, method) (((uint32_t)(oi) << 16) | ((uint32_t)(method) << 8))

static dcu_inventory_t g_inv;
static dcu_poller_t g_poller;

static int setup_stat(void **state) {
    (void)state;
    assert_int_equal(dcu_inventory_init(&g_inv), 0);
    assert_int_equal(dcu_poller_init(&g_poller), 0);
    router_sink_ops_t sink = {0};
    router_bus_ops_t bus = {0};
    assert_int_equal(dcu_698_object_model_init(&g_inv, &g_poller, sink, NULL, NULL, NULL, NULL, bus),
                     0);
    dcu_698_stat_reset();
    return 0;
}

static int teardown_stat(void **state) {
    (void)state;
    dcu_698_object_model_reset();
    dcu_poller_destroy(&g_poller);
    dcu_inventory_destroy(&g_inv);
    return 0;
}

static size_t _encode_m3_c14(uint8_t *out, uint32_t oad, uint8_t cycles, uint8_t ti_unit,
                             uint16_t ti_val) {
    size_t off = 0;
    out[off++] = DLT698_TAG_STRUCTURE;
    out[off++] = 4;
    out[off++] = DLT698_TAG_OAD;
    out[off++] = (uint8_t)(oad >> 24);
    out[off++] = (uint8_t)(oad >> 16);
    out[off++] = (uint8_t)(oad >> 8);
    out[off++] = (uint8_t)oad;
    out[off++] = DLT698_TAG_ARRAY;
    out[off++] = 0;
    out[off++] = DLT698_TAG_UNSIGNED;
    out[off++] = cycles;
    out[off++] = DLT698_TAG_TI;
    out[off++] = ti_unit;
    out[off++] = (uint8_t)(ti_val >> 8);
    out[off++] = (uint8_t)ti_val;
    return off;
}

static size_t _encode_m3_c15_16(uint8_t *out, uint32_t oad, uint8_t cycles, uint8_t ti_unit,
                                uint16_t ti_val) {
    size_t off = 0;
    out[off++] = DLT698_TAG_STRUCTURE;
    out[off++] = 3;
    out[off++] = DLT698_TAG_OAD;
    out[off++] = (uint8_t)(oad >> 24);
    out[off++] = (uint8_t)(oad >> 16);
    out[off++] = (uint8_t)(oad >> 8);
    out[off++] = (uint8_t)oad;
    out[off++] = DLT698_TAG_UNSIGNED;
    out[off++] = cycles;
    out[off++] = DLT698_TAG_TI;
    out[off++] = ti_unit;
    out[off++] = (uint8_t)(ti_val >> 8);
    out[off++] = (uint8_t)ti_val;
    return off;
}

static size_t _encode_m4_oad(uint8_t *out, uint32_t oad) {
    out[0] = DLT698_TAG_OAD;
    out[1] = (uint8_t)(oad >> 24);
    out[2] = (uint8_t)(oad >> 16);
    out[3] = (uint8_t)(oad >> 8);
    out[4] = (uint8_t)oad;
    return 5;
}

static int32_t _be_i32(const uint8_t *p) {
    uint32_t u = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    return (int32_t)u;
}

static uint32_t _be_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void test_stat_unconfigured_returns_empty_array(void **state) {
    (void)state;
    static const uint16_t ois[] = {
        0x2100, 0x2101, 0x2102, 0x2103, 0x2104, 0x2110, 0x2111, 0x2112,
        0x2113, 0x2114, 0x2120, 0x2121, 0x2122, 0x2123, 0x2124,
    };
    uint8_t buf[64];
    for (size_t i = 0; i < sizeof(ois) / sizeof(ois[0]); i++) {
        size_t len = 0;
        assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(ois[i], 2), buf, sizeof(buf), &len), 0);
        assert_int_equal(len, 2);
        assert_int_equal(buf[0], DLT698_TAG_ARRAY);
        assert_int_equal(buf[1], 0x00);

        uint32_t count = 99;
        assert_int_equal(dcu_698_read(MK_OAD(ois[i], 2), &count), 0);
        assert_int_equal(count, 0);
    }
}

static void test_stat_interval_avg_extremum_ingest_and_axdr(void **state) {
    (void)state;
    uint8_t p[32];
    size_t plen = 0;
    const uint32_t src = 0x20000200u;

    /* Configure 0x2100 (Class 14), 0x2110 (Class 15), 0x2120 (Class 16) for src=0x20000200 */
    plen = _encode_m3_c14(p, src, 1, 1, 15);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2100, 3), p, plen), 0);

    plen = _encode_m3_c15_16(p, src, 1, 1, 15);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 3), p, plen), 0);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2120, 3), p, plen), 0);

    /* Before any samples: count == 0 */
    const dcu_stat_entry_t *entries = NULL;
    size_t cnt = 0;
    assert_int_equal(dcu_698_stat_get_entries(0x2110, &entries, &cnt), 0);
    assert_int_equal(cnt, 1);
    assert_int_equal(entries[0].count, 0);

    /* Ingest 3 samples with civil timestamps */
    const uint64_t ts1 = 1700000000ULL;
    const uint64_t ts2 = 1700000060ULL;
    const uint64_t ts3 = 1700000120ULL;
    dcu_698_stat_ingest(src, 220.5, ts1);
    dcu_698_stat_ingest(src, 235.25, ts2);
    dcu_698_stat_ingest(src, 210.0, ts3);

    /* Verify domain state */
    assert_int_equal(dcu_698_stat_get_entries(0x2120, &entries, &cnt), 0);
    assert_int_equal(cnt, 1);
    assert_int_equal(entries[0].count, 3);
    assert_true(entries[0].sum > 665.74 && entries[0].sum < 665.76);
    assert_true(entries[0].avg > 221.91 && entries[0].avg < 221.92);
    assert_true(entries[0].min == 210.0);
    assert_true(entries[0].max == 235.25);
    assert_int_equal((int)entries[0].min_ts_s, (int)ts3);
    assert_int_equal((int)entries[0].max_ts_s, (int)ts2);
    assert_int_equal((int)entries[0].last_ts_s, (int)ts3);

    /* Verify Class 14 A-XDR (0x21000200): elapsed=120s, count=3 */
    uint8_t buf[256];
    size_t len = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21000200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(buf[0], DLT698_TAG_ARRAY);
    assert_int_equal(buf[1], 1);
    assert_int_equal(buf[2], DLT698_TAG_STRUCTURE);
    assert_int_equal(buf[3], 2);
    assert_int_equal(buf[4], DLT698_TAG_OAD);
    assert_int_equal(_be_u32(buf + 5), src);
    assert_int_equal(buf[9], DLT698_TAG_ARRAY);
    assert_int_equal(buf[10], 1);
    assert_int_equal(buf[11], DLT698_TAG_STRUCTURE);
    assert_int_equal(buf[12], 2);
    assert_int_equal(buf[13], DLT698_TAG_DOUBLE_LONG_UNSIGNED);
    assert_int_equal(_be_u32(buf + 14), 120u);
    assert_int_equal(buf[18], DLT698_TAG_DOUBLE_LONG_UNSIGNED);
    assert_int_equal(_be_u32(buf + 19), 3u);
    assert_int_equal(len, 23);

    /* Verify Class 15 A-XDR (0x21100200): sum*100 = 66575, avg*100 = 22192 */
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21100200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(buf[0], DLT698_TAG_ARRAY);
    assert_int_equal(buf[1], 1);
    assert_int_equal(buf[2], DLT698_TAG_STRUCTURE);
    assert_int_equal(buf[3], 3);
    assert_int_equal(buf[4], DLT698_TAG_OAD);
    assert_int_equal(_be_u32(buf + 5), src);
    assert_int_equal(buf[9], DLT698_TAG_DOUBLE_LONG);
    assert_int_equal(_be_i32(buf + 10), 66575);
    assert_int_equal(buf[14], DLT698_TAG_DOUBLE_LONG);
    assert_int_equal(_be_i32(buf + 15), 22192);
    assert_int_equal(len, 19);

    /* Verify Class 16 A-XDR (0x21200200): max*100 = 23525 @ ts2, min*100 = 21000 @ ts3 */
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21200200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(buf[0], DLT698_TAG_ARRAY);
    assert_int_equal(buf[1], 1);
    assert_int_equal(buf[2], DLT698_TAG_STRUCTURE);
    assert_int_equal(buf[3], 5);
    assert_int_equal(buf[4], DLT698_TAG_OAD);
    assert_int_equal(_be_u32(buf + 5), src);
    assert_int_equal(buf[9], DLT698_TAG_DOUBLE_LONG);
    assert_int_equal(_be_i32(buf + 10), 23525);
    assert_int_equal(buf[14], DLT698_TAG_DATE_TIME_S);
    uint64_t decoded_max_ts = 0;
    assert_int_equal(dcu_698_date_time_s_to_epoch(buf + 14, 8, &decoded_max_ts), 0);
    assert_int_equal((int)decoded_max_ts, (int)ts2);
    assert_int_equal(buf[22], DLT698_TAG_DOUBLE_LONG);
    assert_int_equal(_be_i32(buf + 23), 21000);
    assert_int_equal(buf[27], DLT698_TAG_DATE_TIME_S);
    uint64_t decoded_min_ts = 0;
    assert_int_equal(dcu_698_date_time_s_to_epoch(buf + 27, 8, &decoded_min_ts), 0);
    assert_int_equal((int)decoded_min_ts, (int)ts3);
    assert_int_equal(len, 35);
}

static void test_stat_unsampled_invalid_stamp(void **state) {
    (void)state;
    uint8_t p[32];
    size_t plen = 0;
    const uint32_t src = 0x20000200u;

    plen = _encode_m3_c15_16(p, src, 1, 1, 15);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2120, 3), p, plen), 0);

    /* 表49 的无效 date_time_s：年 0xFFFF，其余字段 0xFF。 */
    static const uint8_t invalid_stamp[] = {
        DLT698_TAG_DATE_TIME_S, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    };
    uint8_t buf[64];
    size_t len = 0;
    assert_int_equal(dcu_698_stat_encode_axdr(0x21200201u, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, 33);
    assert_memory_equal(buf + 12, invalid_stamp, sizeof(invalid_stamp));
    assert_memory_equal(buf + 25, invalid_stamp, sizeof(invalid_stamp));

    /* 有样本时公历时标保持不变，可经 mktime 往返。 */
    const uint64_t ts = 1700000120ULL;
    dcu_698_stat_ingest(src, 220.5, ts);
    assert_int_equal(dcu_698_stat_encode_axdr(0x21200201u, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, 33);
    uint64_t decoded_max_ts = 0;
    uint64_t decoded_min_ts = 0;
    assert_int_equal(dcu_698_date_time_s_to_epoch(buf + 12, 8, &decoded_max_ts), 0);
    assert_int_equal(dcu_698_date_time_s_to_epoch(buf + 25, 8, &decoded_min_ts), 0);
    assert_int_equal((int)decoded_max_ts, (int)ts);
    assert_int_equal((int)decoded_min_ts, (int)ts);
}

static void test_stat_reset_and_delete(void **state) {
    (void)state;
    uint8_t p[32];
    size_t plen = 0;
    const uint32_t src1 = 0x20000200u;
    const uint32_t src2 = 0x20010200u;

    plen = _encode_m3_c15_16(p, src1, 1, 1, 5);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 3), p, plen), 0);
    plen = _encode_m3_c15_16(p, src2, 1, 1, 5);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 3), p, plen), 0);

    dcu_698_stat_ingest(src1, 10.0, 1700000000ULL);
    dcu_698_stat_ingest(src2, 20.0, 1700000000ULL);

    /* Method 1 reset: clears count/metrics, preserves both entries */
    uint8_t m1_arg[] = {DLT698_TAG_INTEGER, 0};
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 1), m1_arg, sizeof(m1_arg)), 0);

    const dcu_stat_entry_t *entries = NULL;
    size_t cnt = 0;
    assert_int_equal(dcu_698_stat_get_entries(0x2110, &entries, &cnt), 0);
    assert_int_equal(cnt, 2);
    assert_int_equal(entries[0].count, 0);
    assert_int_equal(entries[1].count, 0);

    /* Method 4 delete src1: array length drops from 2 to 1, src2 remains */
    plen = _encode_m4_oad(p, src1);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 4), p, plen), 0);
    assert_int_equal(dcu_698_stat_get_entries(0x2110, &entries, &cnt), 0);
    assert_int_equal(cnt, 1);
    assert_int_equal(entries[0].src_oad, src2);

    /* Deleting already-deleted src1 returns DAR 6 (NOT_FOUND) */
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 4), p, plen),
                     EDGE_SLAVE_SRC_NOT_FOUND);
}

static void test_stat_negative_and_capacity(void **state) {
    (void)state;
    uint8_t p[32];

    /* Malformed A-XDR -> DAR 7 (TYPE_MISMATCH) */
    uint8_t bad_tag[] = {DLT698_TAG_UNSIGNED, 1};
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 3), bad_tag, sizeof(bad_tag)),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 4), bad_tag, sizeof(bad_tag)),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 1), bad_tag, sizeof(bad_tag)),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);

    /* Trailing byte -> DAR 7 */
    size_t plen = _encode_m4_oad(p, 0x20000200u);
    p[plen++] = 0xAA;
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 4), p, plen),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);

    /* Fill up to DCU_STAT_MAX_ENTRIES (8), 9th fails with TEMPORARY */
    for (uint32_t i = 0; i < DCU_STAT_MAX_ENTRIES; i++) {
        plen = _encode_m3_c15_16(p, 0x20000200u + i, 1, 1, 1);
        assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 3), p, plen), 0);
    }
    plen = _encode_m3_c15_16(p, 0x20000299u, 1, 1, 1);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 3), p, plen),
                     EDGE_SLAVE_SRC_TEMPORARY);

    /* Small buffer on resolve_axdr -> DAR 7 */
    uint8_t tiny[1];
    size_t out_len = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21100200u, tiny, sizeof(tiny), &out_len),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21000200u, tiny, sizeof(tiny), &out_len),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21200200u, tiny, sizeof(tiny), &out_len),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);

    /* Indexed element access (elem_idx 1 valid, elem_idx 99 NOT_FOUND) */
    uint8_t elem_buf[64];
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21100201u, elem_buf, sizeof(elem_buf), &out_len),
                     0);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21100263u, elem_buf, sizeof(elem_buf), &out_len),
                     EDGE_SLAVE_SRC_NOT_FOUND);

    /* Undefined attr -> DAR 4; M3 with TI units 0,2,3 + nested threshold array */
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x21109900u, elem_buf, sizeof(elem_buf), &out_len),
                     EDGE_SLAVE_SRC_UNDEFINED);
    uint8_t m3_c14_nested[] = {
        DLT698_TAG_STRUCTURE, 4,
        DLT698_TAG_OAD, 0x20, 0x04, 0x02, 0x00,
        DLT698_TAG_ARRAY, 1,
        DLT698_TAG_STRUCTURE, 1,
        DLT698_TAG_DOUBLE_LONG, 0, 0, 0, 10,
        DLT698_TAG_UNSIGNED, 1,
        DLT698_TAG_TI, 3, 0x00, 0x01,
    };
    assert_int_equal(
        dcu_north_accept_action(NULL, MK_OMD(0x2100, 3), m3_c14_nested, sizeof(m3_c14_nested)), 0);
    dcu_stat_op_t op;
    uint8_t m3_sec[] = {
        DLT698_TAG_STRUCTURE, 3,
        DLT698_TAG_OAD, 0x20, 0x05, 0x02, 0x00,
        DLT698_TAG_UNSIGNED, 1,
        DLT698_TAG_TI, 0, 0x00, 0x05,
    };
    assert_int_equal(dcu_698_stat_decode_op(0x2110, 3, m3_sec, sizeof(m3_sec), &op), 0);
    m3_sec[10] = 2; /* hours */
    assert_int_equal(dcu_698_stat_decode_op(0x2110, 3, m3_sec, sizeof(m3_sec), &op), 0);
    m3_sec[10] = 9; /* default unit */
    assert_int_equal(dcu_698_stat_decode_op(0x2110, 3, m3_sec, sizeof(m3_sec), &op), 0);

    /* Non-civil timestamp (0) encodes the table-49 invalid stamp in Class 16 */
    plen = _encode_m3_c15_16(p, 0x20000200u, 1, 1, 1);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2120, 3), p, plen), 0);
    /* Re-adding same OAD keeps the OI-unit window; TI is sampling metadata. */
    plen = _encode_m3_c15_16(p, 0x20000200u, 1, 1, 10);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2120, 3), p, plen), 0);
    dcu_698_stat_ingest(0x20000200u, 12.34, 0ULL);
    assert_int_equal(dcu_698_stat_encode_axdr(0x21200201u, elem_buf, sizeof(elem_buf), &out_len), 0);
    assert_int_equal(dcu_698_stat_encode_axdr(0x21200201u, elem_buf, 15, &out_len),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);

    /* Scalar dcu_698_stat_read / dcu_698_stat_execute error branches */
    uint32_t scnt = 0;
    const dcu_698_object_t *sobj = dcu_698_find(0x2120);
    assert_non_null(sobj);
    assert_int_equal(dcu_698_stat_read(sobj, 1, 0, &scnt), EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_698_stat_read(sobj, 99, 0, &scnt), EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_698_stat_execute(sobj, 2, &op, NULL), EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_698_stat_execute(sobj, 99, &op, NULL), EDGE_SLAVE_SRC_UNDEFINED);
}

static void _configure_avg(uint16_t oi, uint32_t src, uint8_t cycles, uint8_t ti_unit,
                           uint16_t ti_val) {
    uint8_t p[32];
    size_t plen = _encode_m3_c15_16(p, src, cycles, ti_unit, ti_val);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(oi, 3), p, plen), 0);
}

static const dcu_stat_entry_t *_single_entry(uint16_t oi) {
    const dcu_stat_entry_t *entries = NULL;
    size_t cnt = 0;
    assert_int_equal(dcu_698_stat_get_entries(oi, &entries, &cnt), 0);
    assert_int_equal(cnt, 1);
    return entries;
}

static void _read_avg_axdr(uint32_t oad, int32_t *sum_x100, int32_t *avg_x100) {
    uint8_t buf[64];
    size_t len = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, oad, buf, sizeof(buf), &len), 0);
    assert_int_equal(buf[0], DLT698_TAG_ARRAY);
    assert_int_equal(buf[1], 1);
    assert_int_equal(buf[2], DLT698_TAG_STRUCTURE);
    assert_int_equal(buf[3], 3);
    assert_int_equal(buf[4], DLT698_TAG_OAD);
    assert_int_equal(buf[9], DLT698_TAG_DOUBLE_LONG);
    if (sum_x100) *sum_x100 = _be_i32(buf + 10);
    assert_int_equal(buf[14], DLT698_TAG_DOUBLE_LONG);
    if (avg_x100) *avg_x100 = _be_i32(buf + 15);
    assert_int_equal(len, 19);
}

static void _ingest_many(uint32_t src, double value, uint64_t base, uint64_t step, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        dcu_698_stat_ingest(src, value, base + (uint64_t)i * step);
    }
}

/* O1: 2113 cycles=1 -> 30d window, 15min buckets. 2880 buckets of 220. */
static void test_class15_month_bucket_sum(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    _configure_avg(0x2113, src, 1, 0, 5);
    assert_int_equal(_single_entry(0x2113)->period_s, 2592000u);

    _ingest_many(src, 220.0, 1700352000ULL, 5, 518400u);

    const dcu_stat_entry_t *e = _single_entry(0x2113);
    assert_int_equal(e->count, 518400u);
    assert_true(e->sum > 633599.9 && e->sum < 633600.1);
    assert_true(e->avg > 219.99 && e->avg < 220.01);

    int32_t sum_x100 = 0;
    int32_t avg_x100 = 0;
    _read_avg_axdr(0x21130200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 63360000);
    assert_int_equal(avg_x100, 22000);
}

/* O2: 2111 cycles=1 -> 1h window, 4 buckets of 220. */
static void test_class15_hour_window_buckets(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    _configure_avg(0x2111, src, 1, 0, 5);
    assert_int_equal(_single_entry(0x2111)->period_s, 3600u);

    _ingest_many(src, 220.0, 1700002800ULL, 5, 720u);

    const dcu_stat_entry_t *e = _single_entry(0x2111);
    assert_int_equal(e->count, 720u);
    assert_true(e->sum > 879.99 && e->sum < 880.01);
    assert_true(e->avg > 219.99 && e->avg < 220.01);

    int32_t sum_x100 = 0;
    int32_t avg_x100 = 0;
    _read_avg_axdr(0x21110200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 88000);
    assert_int_equal(avg_x100, 22000);
}

/* O3: 2110 cycles=15 -> 15min window, one 15min bucket. */
static void test_class15_quarter_hour_window(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    _configure_avg(0x2110, src, 15, 0, 5);
    assert_int_equal(_single_entry(0x2110)->period_s, 900u);

    _ingest_many(src, 220.0, 1700000100ULL, 5, 180u);

    const dcu_stat_entry_t *e = _single_entry(0x2110);
    assert_int_equal(e->count, 180u);
    assert_true(e->sum > 219.99 && e->sum < 220.01);
    assert_true(e->avg > 219.99 && e->avg < 220.01);

    int32_t sum_x100 = 0;
    int32_t avg_x100 = 0;
    _read_avg_axdr(0x21100200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 22000);
    assert_int_equal(avg_x100, 22000);
}

/* O4: 2110 cycles=1 -> 60s window, 60s buckets. */
static void test_class15_minute_window(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    const uint64_t base = 1700000040ULL;
    _configure_avg(0x2110, src, 1, 0, 5);
    assert_int_equal(_single_entry(0x2110)->period_s, 60u);

    dcu_698_stat_ingest(src, 100.0, base);
    dcu_698_stat_ingest(src, 300.0, base + 10u);
    const dcu_stat_entry_t *e = _single_entry(0x2110);
    assert_int_equal(e->count, 2);
    assert_true(e->sum > 199.99 && e->sum < 200.01);
    assert_true(e->avg > 199.99 && e->avg < 200.01);

    dcu_698_stat_ingest(src, 400.0, base + 60u);
    e = _single_entry(0x2110);
    assert_int_equal(e->count, 3);
    assert_true(e->sum > 599.99 && e->sum < 600.01);
    assert_true(e->avg > 299.99 && e->avg < 300.01);

    int32_t sum_x100 = 0;
    int32_t avg_x100 = 0;
    _read_avg_axdr(0x21100200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 60000);
    assert_int_equal(avg_x100, 30000);
}

/* O6: bucket boundary, open bucket included live. */
static void test_class15_bucket_boundary(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    const uint64_t base = 1700000100ULL;
    _configure_avg(0x2111, src, 1, 0, 5);

    dcu_698_stat_ingest(src, 100.0, base);
    dcu_698_stat_ingest(src, 200.0, base + 60u);
    const dcu_stat_entry_t *e = _single_entry(0x2111);
    assert_int_equal(e->count, 2);
    assert_true(e->sum > 149.99 && e->sum < 150.01);
    assert_true(e->avg > 149.99 && e->avg < 150.01);

    dcu_698_stat_ingest(src, 300.0, base + 900u);
    e = _single_entry(0x2111);
    assert_int_equal(e->count, 3);
    assert_true(e->sum > 449.99 && e->sum < 450.01);
    assert_true(e->avg > 224.99 && e->avg < 225.01);

    dcu_698_stat_ingest(src, 500.0, base + 960u);
    e = _single_entry(0x2111);
    assert_int_equal(e->count, 4);
    assert_true(e->sum > 549.99 && e->sum < 550.01);
    assert_true(e->avg > 274.99 && e->avg < 275.01);

    dcu_698_stat_ingest(src, 400.0, base + 1800u);
    e = _single_entry(0x2111);
    assert_int_equal(e->count, 5);
    assert_true(e->sum > 949.99 && e->sum < 950.01);
    assert_true(e->avg > 316.66 && e->avg < 316.67);

    int32_t sum_x100 = 0;
    int32_t avg_x100 = 0;
    _read_avg_axdr(0x21110200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 95000);
    assert_int_equal(avg_x100, 31667);
}

/* O7: older bucket sample is dropped without touching any field. */
static void test_class15_timestamp_rollback(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    const uint64_t base = 1700000100ULL;
    _configure_avg(0x2111, src, 1, 0, 5);

    dcu_698_stat_ingest(src, 220.0, base);
    dcu_698_stat_ingest(src, 1000.0, base - 900u);
    const dcu_stat_entry_t *e = _single_entry(0x2111);
    assert_int_equal(e->count, 1);
    assert_true(e->sum > 219.99 && e->sum < 220.01);
    assert_true(e->avg > 219.99 && e->avg < 220.01);
    assert_true(e->min == 220.0);
    assert_true(e->max == 220.0);

    dcu_698_stat_ingest(src, 240.0, base + 60u);
    e = _single_entry(0x2111);
    assert_int_equal(e->count, 2);
    assert_true(e->sum > 229.99 && e->sum < 230.01);
    assert_true(e->avg > 229.99 && e->avg < 230.01);

    dcu_698_stat_ingest(src, 300.0, base + 900u);
    e = _single_entry(0x2111);
    assert_int_equal(e->count, 3);
    assert_true(e->sum > 529.99 && e->sum < 530.01);
    assert_true(e->avg > 264.99 && e->avg < 265.01);
    assert_true(e->min == 220.0);
    assert_true(e->max == 300.0);

    int32_t sum_x100 = 0;
    int32_t avg_x100 = 0;
    _read_avg_axdr(0x21110200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 53000);
    assert_int_equal(avg_x100, 26500);
}

/* O8: skipped bucket keys contribute nothing. */
static void test_class15_bucket_gap(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    const uint64_t base = 1700000100ULL;
    _configure_avg(0x2111, src, 1, 0, 5);

    dcu_698_stat_ingest(src, 10.0, base);
    dcu_698_stat_ingest(src, 20.0, base + 300u);
    const dcu_stat_entry_t *e = _single_entry(0x2111);
    assert_int_equal(e->count, 2);
    assert_true(e->sum > 14.99 && e->sum < 15.01);
    assert_true(e->avg > 14.99 && e->avg < 15.01);

    dcu_698_stat_ingest(src, 30.0, base + 2700u);
    e = _single_entry(0x2111);
    assert_int_equal(e->count, 3);
    assert_true(e->sum > 44.99 && e->sum < 45.01);
    assert_true(e->avg > 22.49 && e->avg < 22.51);

    dcu_698_stat_ingest(src, 40.0, base + 3600u);
    e = _single_entry(0x2111);
    assert_int_equal(e->count, 4);
    assert_true(e->sum > 84.99 && e->sum < 85.01);
    assert_true(e->avg > 28.33 && e->avg < 28.34);

    int32_t sum_x100 = 0;
    int32_t avg_x100 = 0;
    _read_avg_axdr(0x21110200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 8500);
    assert_int_equal(avg_x100, 2833);
}

/* O9: count=0, TI-only reconfig keeps data, window change resets, M1 clears. */
static void test_class15_count_zero_and_window_switch(void **state) {
    (void)state;
    const uint32_t src = 0x20000200u;
    const uint64_t base = 1700000040ULL;
    _configure_avg(0x2110, src, 1, 0, 5);
    const dcu_stat_entry_t *e = _single_entry(0x2110);
    assert_int_equal(e->period_s, 60u);
    assert_int_equal(e->count, 0);
    assert_true(e->sum == 0.0);
    assert_true(e->avg == 0.0);

    int32_t sum_x100 = -1;
    int32_t avg_x100 = -1;
    _read_avg_axdr(0x21100200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 0);
    assert_int_equal(avg_x100, 0);

    dcu_698_stat_ingest(src, 100.0, base);
    dcu_698_stat_ingest(src, 300.0, base + 60u);
    e = _single_entry(0x2110);
    assert_int_equal(e->count, 2);
    assert_true(e->sum > 399.99 && e->sum < 400.01);
    assert_true(e->avg > 199.99 && e->avg < 200.01);

    /* TI-only reconfig: same window, keep data. */
    _configure_avg(0x2110, src, 1, 0, 9);
    e = _single_entry(0x2110);
    assert_int_equal(e->period_s, 60u);
    assert_int_equal(e->count, 2);
    assert_true(e->sum > 399.99 && e->sum < 400.01);
    assert_true(e->avg > 199.99 && e->avg < 200.01);

    /* Window change: reset runtime metrics. */
    _configure_avg(0x2110, src, 2, 0, 5);
    e = _single_entry(0x2110);
    assert_int_equal(e->period_s, 120u);
    assert_int_equal(e->count, 0);
    assert_true(e->sum == 0.0);
    assert_true(e->avg == 0.0);
    _read_avg_axdr(0x21100200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 0);
    assert_int_equal(avg_x100, 0);

    /* M1 reset clears a fresh accumulation. */
    dcu_698_stat_ingest(src, 500.0, base + 120u);
    dcu_698_stat_ingest(src, 700.0, base + 130u);
    e = _single_entry(0x2110);
    assert_int_equal(e->count, 2);
    assert_true(e->sum > 599.99 && e->sum < 600.01);
    assert_true(e->avg > 599.99 && e->avg < 600.01);

    uint8_t m1_arg[] = {DLT698_TAG_INTEGER, 0};
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x2110, 1), m1_arg, sizeof(m1_arg)), 0);
    e = _single_entry(0x2110);
    assert_int_equal(e->count, 0);
    assert_true(e->sum == 0.0);
    assert_true(e->avg == 0.0);
    _read_avg_axdr(0x21100200u, &sum_x100, &avg_x100);
    assert_int_equal(sum_x100, 0);
    assert_int_equal(avg_x100, 0);
}

static void test_class15_window_unit_and_ti_ignored(void **state) {
    (void)state;
    uint8_t p[32];
    dcu_stat_op_t op;
    size_t len;

    /* 2112 日平均：window = cycles × 86400，TI 不参与。 */
    len = _encode_m3_c15_16(p, 0x20000200u, 2, 1, 5);
    assert_int_equal(dcu_698_stat_decode_op(0x2112, 3, p, len, &op), 0);
    assert_int_equal(op.period_s, 172800u);

    /* 2114 年平均：window = 365d。 */
    len = _encode_m3_c15_16(p, 0x20000200u, 1, 1, 15);
    assert_int_equal(dcu_698_stat_decode_op(0x2114, 3, p, len, &op), 0);
    assert_int_equal(op.period_s, 31536000u);

    /* 2110：TI 从 5s 变 15min，window 仍是 1 分钟。 */
    len = _encode_m3_c15_16(p, 0x20000200u, 1, 0, 5);
    assert_int_equal(dcu_698_stat_decode_op(0x2110, 3, p, len, &op), 0);
    assert_int_equal(op.period_s, 60u);
    len = _encode_m3_c15_16(p, 0x20000200u, 1, 1, 15);
    assert_int_equal(dcu_698_stat_decode_op(0x2110, 3, p, len, &op), 0);
    assert_int_equal(op.period_s, 60u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_stat_unconfigured_returns_empty_array, setup_stat,
                                        teardown_stat),
        cmocka_unit_test_setup_teardown(test_stat_interval_avg_extremum_ingest_and_axdr,
                                        setup_stat, teardown_stat),
        cmocka_unit_test_setup_teardown(test_stat_unsampled_invalid_stamp, setup_stat,
                                        teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_month_bucket_sum, setup_stat, teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_hour_window_buckets, setup_stat,
                                        teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_quarter_hour_window, setup_stat,
                                        teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_minute_window, setup_stat, teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_bucket_boundary, setup_stat, teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_timestamp_rollback, setup_stat, teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_bucket_gap, setup_stat, teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_count_zero_and_window_switch, setup_stat,
                                        teardown_stat),
        cmocka_unit_test_setup_teardown(test_class15_window_unit_and_ti_ignored, setup_stat,
                                        teardown_stat),
        cmocka_unit_test_setup_teardown(test_stat_reset_and_delete, setup_stat, teardown_stat),
        cmocka_unit_test_setup_teardown(test_stat_negative_and_capacity, setup_stat, teardown_stat),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
