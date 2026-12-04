/**
 * @file test_dcu_node_pipeline.c
 * @brief DCU-D3-07c: production sink path and feed path share one sampling seam.
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "dcu_698_axdr.h"
#include "dcu_698_demand.h"
#include "dlt698_codec.h"
#include "dcu_698_object_internal.h"
#include "dcu_698_outage_bridge.h"
#include "dcu_698_stat.h"
#include "dcu_node.h"
#include "support/node_create_test.h"
#include "dcu_poller.h"
#include "dcu_router.h"
#include "dcu_soe_event_engine.h"

static const char *unique_db_path(char *buf, size_t cap, const char *tag) {
    snprintf(buf, cap, "/tmp/%s_%ld.db", tag, (long)getpid());
    return buf;
}

static void on_walk_close(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static int setup(void **state) {
    uv_loop_t *loop = (uv_loop_t *)malloc(sizeof(uv_loop_t));
    uv_loop_init(loop);
    *state = loop;
    return 0;
}

static int teardown(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    uv_walk(loop, on_walk_close, NULL);
    while (uv_loop_close(loop) == UV_EBUSY) uv_run(loop, UV_RUN_ONCE);
    free(loop);
    return 0;
}

static dcu_node_t *make_node(uv_loop_t *loop, const char *db_path, void **node_mem) {
    dcu_node_config_t cfg = {.product_name = "DCU_Pipeline_Test",
                             .db_path = db_path,
                             .datahub_capacity = 1024,
                             .poll_interval_ms = 100};
    size_t size = dcu_node_storage_size(&cfg);
    *node_mem = malloc(size);
    return dcu_node_create_in_test(*node_mem, size, loop, &cfg);
}

/* 生产 sink 路径：与 poller 回调同一函数指针与 ctx。 */
static int sink_feed(dcu_node_t *node, const char *addr, uint32_t device_id, uint32_t tag_id,
                     double val) {
    dcu_poller_t *poller = dcu_node_get_poller(node);
    assert_non_null(poller->sink_ops.record_telemetry);
    return poller->sink_ops.record_telemetry(poller->sink_ops.ctx, addr, device_id, tag_id, val);
}

#define MK_OMD(oi, method) (((uint32_t)(oi) << 16) | ((uint32_t)(method) << 8))

static int archive_call(uint8_t method, dcu_archive_op_t *op) {
    return dcu_698_call(MK_OMD(OI_METER_ARCHIVE, method), op, NULL);
}

/* 主站 6000 M127：单表加入档案，走对象表分派与 SQLite 落库。 */
static void archive_add(const char *addr) {
    dcu_archive_op_t op = {0};
    op.method = 127;
    op.unit_count = 1;
    strncpy(op.units[0].address, addr, sizeof(op.units[0].address) - 1);
    op.units[0].baud_code = 6;      /* 9600 */
    op.units[0].protocol_code = 3;  /* DL/T698.45 */
    op.units[0].port = 1;
    assert_int_equal(archive_call(127, &op), 0);
}

/* 主站 6000 M134：清空档案（标准路径，经 router sink 删库）。 */
static void archive_clear(void) {
    dcu_archive_op_t op = {0};
    op.method = 134;
    assert_int_equal(archive_call(134, &op), 0);
}

/* 1 分钟子周期的受控民用时标样本。 */
static uint64_t minute_stamp(uint64_t base_s, int minute) {
    return (base_s + (uint64_t)minute * 60u) * UINT64_C(1000000000);
}

static void config_stat(uint32_t src_oad) {
    dcu_698_stat_reset();
    dcu_698_object_t obj = {.oi = 0x2110, .class_id = IC_AVERAGE};
    dcu_stat_op_t op = {.method = 3, .src_oad = src_oad, .period_s = 60};
    assert_int_equal(dcu_698_stat_execute(&obj, 3, &op, NULL), 0);
}

static uint32_t stat_count(uint16_t oi) {
    const dcu_stat_entry_t *entries = NULL;
    size_t count = 0;
    assert_int_equal(dcu_698_stat_get_entries(oi, &entries, &count), 0);
    assert_int_equal(count, 1);
    return entries[0].count;
}

static const dcu_soe_event_record_t *find_soe(const dcu_soe_event_engine_t *engine, uint16_t code,
                                              dcu_event_state_t state) {
    for (int i = 0; i < DCU_MAX_SOE_EVENTS; i++) {
        const dcu_soe_event_record_t *r = &engine->records[i];
        if (r->event_id != 0 && r->oad_event_code == code && r->state == state) return r;
    }
    return NULL;
}

static void test_sink_path_stats_and_soe(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    char db_file[96];
    const char *db_path = unique_db_path(db_file, sizeof(db_file), "test_dcu_pipeline_sink");
    unlink(db_path);
    void *node_mem = NULL;
    dcu_node_t *node = make_node(loop, db_path, &node_mem);
    assert_non_null(node);
    dcu_698_demand_reset(-1);
    config_stat(OAD_ACTIVE_POWER_TOTAL);
    /* 生产 sink 只轮询档案里的表；slot 0 因此在空档案上要先加入。 */
    assert_int_equal(dcu_inventory_add(dcu_node_get_inventory(node), "10000001", "DLT698", 9600, 1),
                     0);

    /* 功率样本经生产 sink：先落盘再进缝，统计计数递增。 */
    assert_int_equal(sink_feed(node, "10000001", 0, OAD_ACTIVE_POWER_TOTAL, 5.0), 0);
    assert_int_equal(sink_feed(node, "10000001", 0, OAD_ACTIVE_POWER_TOTAL, 7.0), 0);
    assert_int_equal(stat_count(0x2110), 2);

    const dcu_soe_event_engine_t *soe = dcu_node_get_soe_engine(node);
    assert_non_null(soe);

    /* 三相全失压：3011 / 3106 各一条触发。 */
    assert_int_equal(sink_feed(node, "10000001", 0, OAD_VOLTAGE, 0.0), 0);
    assert_int_equal(sink_feed(node, "10000001", 0, TAG_VOLTAGE_B, 0.0), 0);
    assert_int_equal(sink_feed(node, "10000001", 0, TAG_VOLTAGE_C, 0.0), 0);
    assert_int_equal(soe->total_events_logged, 2);
    assert_non_null(find_soe(soe, OAD_EVT_OUTAGE_LASTGASP, EVT_STATE_TRIGGERED));
    assert_non_null(find_soe(soe, DCU_OAD_EVT_POWER_ON_OFF, EVT_STATE_TRIGGERED));

    /* 稳态重复喂入同一失压样本不新增记录。 */
    assert_int_equal(sink_feed(node, "10000001", 0, TAG_VOLTAGE_C, 0.0), 0);
    assert_int_equal(soe->total_events_logged, 2);

    /* 恢复三相：各一条恢复。 */
    assert_int_equal(sink_feed(node, "10000001", 0, OAD_VOLTAGE, 220.0), 0);
    assert_int_equal(sink_feed(node, "10000001", 0, TAG_VOLTAGE_B, 220.0), 0);
    assert_int_equal(sink_feed(node, "10000001", 0, TAG_VOLTAGE_C, 220.0), 0);
    assert_int_equal(soe->total_events_logged, 4);
    assert_non_null(find_soe(soe, OAD_EVT_OUTAGE_LASTGASP, EVT_STATE_RESTORED));
    assert_non_null(find_soe(soe, DCU_OAD_EVT_POWER_ON_OFF, EVT_STATE_RESTORED));

    dcu_node_destroy(node);
    free(node_mem);
    unlink(db_path);
}

static void test_feed_path_demand_window(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    char db_file[96];
    const char *db_path = unique_db_path(db_file, sizeof(db_file), "test_dcu_pipeline_demand");
    unlink(db_path);
    void *node_mem = NULL;
    dcu_node_t *node = make_node(loop, db_path, &node_mem);
    assert_non_null(node);
    dcu_698_demand_reset(-1);
    config_stat(OAD_ACTIVE_POWER_TOTAL);

    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    assert_int_equal(dcu_inventory_add(inv, "10000001", "DLT698", 9600, 1), 0);

    /* 15 个连续分钟的受控民用时标样本。 */
    const uint64_t base_s = UINT64_C(1700000000);
    for (int minute = 0; minute < DCU_DEMAND_WINDOW_MIN; minute++) {
        uint64_t ts_s = base_s + (uint64_t)(minute * 60);
        assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", OAD_ACTIVE_POWER_TOTAL, 5.0,
                                                     ts_s * UINT64_C(1000000000)),
                         0);
    }

    double kw = 0.0;
    uint64_t ts_s = 0;
    assert_int_equal(dcu_698_demand_get(0, 0x1010, 0, &kw, &ts_s), 0);
    assert_true(kw > 4.99 && kw < 5.01);
    assert_true(ts_s == base_s + (uint64_t)(DCU_DEMAND_WINDOW_MIN - 1) * (uint64_t)60);
    assert_true(dcu_698_epoch_is_civil(ts_s));
    /* 同一入料也进统计：两个入口共用采样缝。 */
    assert_int_equal(stat_count(0x2110), DCU_DEMAND_WINDOW_MIN);

    dcu_node_destroy(node);
    free(node_mem);
    unlink(db_path);
}

static void test_non_slot0_isolation(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    char db_file[96];
    const char *db_path = unique_db_path(db_file, sizeof(db_file), "test_dcu_pipeline_slot");
    unlink(db_path);
    void *node_mem = NULL;
    dcu_node_t *node = make_node(loop, db_path, &node_mem);
    assert_non_null(node);
    dcu_698_demand_reset(-1);
    config_stat(OAD_ACTIVE_POWER_TOTAL);

    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    assert_int_equal(dcu_inventory_add(inv, "10000001", "DLT698", 9600, 1), 0);
    assert_int_equal(dcu_inventory_add(inv, "10000002", "DLT698", 9600, 1), 0);

    const dcu_soe_event_engine_t *soe = dcu_node_get_soe_engine(node);
    /* 槽位 1 三相电压为 0：不产生 SOE。 */
    assert_int_equal(sink_feed(node, "10000002", 1, OAD_VOLTAGE, 0.0), 0);
    assert_int_equal(sink_feed(node, "10000002", 1, TAG_VOLTAGE_B, 0.0), 0);
    assert_int_equal(sink_feed(node, "10000002", 1, TAG_VOLTAGE_C, 0.0), 0);
    assert_int_equal(soe->total_events_logged, 0);

    /* 槽位 1 功率样本：槽位 0 的统计与需量都不变。 */
    assert_int_equal(sink_feed(node, "10000002", 1, OAD_ACTIVE_POWER_TOTAL, 9.0), 0);
    assert_int_equal(stat_count(0x2110), 0);
    double kw = -1.0;
    uint64_t ts_s = 1;
    assert_int_equal(dcu_698_demand_get(0, 0x1010, 0, &kw, &ts_s), 0);
    assert_true(kw == 0.0);
    assert_true(ts_s == 0);

    dcu_node_destroy(node);
    free(node_mem);
    unlink(db_path);
}

static void test_monotonic_clock_civil_fallback(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    char db_file[96];
    const char *db_path = unique_db_path(db_file, sizeof(db_file), "test_dcu_pipeline_mono");
    unlink(db_path);
    void *node_mem = NULL;
    dcu_node_t *node = make_node(loop, db_path, &node_mem);
    assert_non_null(node);
    dcu_698_demand_reset(-1);
    config_stat(OAD_ACTIVE_POWER_TOTAL);

    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    assert_int_equal(dcu_inventory_add(inv, "10000001", "DLT698", 9600, 1), 0);

    /* 单调时钟（uv_hrtime）不是民用时间，缝内必须回退 time(NULL) 再进 698。 */
    for (int i = 0; i < DCU_DEMAND_WINDOW_MIN; i++) {
        assert_int_equal(
            dcu_node_feed_meter_reading(node, "10000001", OAD_ACTIVE_POWER_TOTAL, 5.0, uv_hrtime()),
            0);
    }

    /* 统计时标落成民用时间，证明单调值没有进入编码器。 */
    const dcu_stat_entry_t *entries = NULL;
    size_t count = 0;
    assert_int_equal(dcu_698_stat_get_entries(0x2110, &entries, &count), 0);
    assert_int_equal(count, 1);
    assert_int_equal(entries[0].count, DCU_DEMAND_WINDOW_MIN);
    assert_true(dcu_698_epoch_is_civil(entries[0].last_ts_s));

    /* 需量编码仍可读：合法 A-XDR 数组，时标为 NULL 而非垃圾单调值。 */
    uint8_t buf[256];
    size_t len = 0;
    assert_int_equal(dcu_698_demand_encode_attr(0, 0x10100200u, buf, sizeof(buf), &len), 0);
    assert_true(len > 2);
    assert_int_equal(buf[0], 0x01); /* AXDR array */
    assert_int_equal(buf[1], DCU_DEMAND_ENTRIES);

    dcu_node_destroy(node);
    free(node_mem);
    unlink(db_path);
}

/* 表49 date_time_s 布局：tag + 年(2) + 月 + 日 + 时 + 分 + 秒。期望值由标准构造，
 * 不读被测编码器的输出。 */
static size_t put_expected_stamp(uint8_t *out, size_t off, uint64_t epoch_s) {
    time_t t = (time_t)epoch_s;
    struct tm tm;
    localtime_r(&t, &tm);
    int year = tm.tm_year + 1900;
    out[off++] = DLT698_TAG_DATE_TIME_S;
    out[off++] = (uint8_t)((unsigned)year >> 8);
    out[off++] = (uint8_t)year;
    out[off++] = (uint8_t)(tm.tm_mon + 1);
    out[off++] = (uint8_t)tm.tm_mday;
    out[off++] = (uint8_t)tm.tm_hour;
    out[off++] = (uint8_t)tm.tm_min;
    out[off++] = (uint8_t)tm.tm_sec;
    return off;
}

/* 表3301 标准事件记录单元：序号, 发生, 结束, NULL 源, 空上报状态。 */
static size_t put_expected_unit(uint8_t *out, size_t off, uint16_t index, uint64_t start_s,
                                bool active, uint64_t end_s) {
    out[off++] = 0x02; /* structure */
    out[off++] = 0x05;
    out[off++] = 0x06; /* double-long-unsigned */
    out[off++] = 0x00;
    out[off++] = 0x00;
    out[off++] = (uint8_t)(index >> 8);
    out[off++] = (uint8_t)index;
    off = put_expected_stamp(out, off, start_s);
    if (active) {
        out[off++] = DLT698_TAG_DATE_TIME_S;
        for (int i = 0; i < 7; i++) out[off++] = 0xFF; /* 表49 非法时标 */
    } else {
        off = put_expected_stamp(out, off, end_s);
    }
    out[off++] = 0x00; /* 发生源 NULL */
    out[off++] = 0x01; /* 上报状态 array(0) */
    out[off++] = 0x00;
    return off;
}

static void test_outage_3011_event_records(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    char db_file[96];
    const char *db_path = unique_db_path(db_file, sizeof(db_file), "test_dcu_pipeline_3011");
    unlink(db_path);
    void *node_mem = NULL;
    dcu_node_t *node = make_node(loop, db_path, &node_mem);
    assert_non_null(node);

    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    assert_int_equal(dcu_inventory_add(inv, "10000001", "DLT698", 9600, 1), 0);

    uint8_t buf[256];
    size_t len = 0;

    /* 空表：array(0) = 01 00。 */
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, 2);
    assert_int_equal(buf[0], 0x01);
    assert_int_equal(buf[1], 0x00);

    /* 非 A2：类定义未实现 DAR 5，未定义 DAR 4。 */
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110300u, buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110900u, buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110B00u, buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_UNDEFINED);

    const uint64_t base_s = UINT64_C(1700000000);
    const uint64_t start_s = base_s + 12;   /* C 相也失压，形成全停电边沿 */
    const uint64_t recover_s = base_s + 20; /* A 相恢复，离开全停电 */
    const uint64_t start2_s = base_s + 32;  /* 第二次全停电 */

    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", OAD_VOLTAGE, 0.0,
                                                 (base_s + 10) * UINT64_C(1000000000)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_B, 0.0,
                                                 (base_s + 11) * UINT64_C(1000000000)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_C, 0.0,
                                                 start_s * UINT64_C(1000000000)),
                     0);

    uint8_t want[256];
    size_t want_len = 0;
    want[want_len++] = 0x01; /* array */
    want[want_len++] = 0x01;
    want_len = put_expected_unit(want, want_len, 1, start_s, true, 0);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, want_len);
    assert_memory_equal(buf, want, want_len);

    /* 恢复：同一记录的结束时间变为真实时标。 */
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", OAD_VOLTAGE, 220.0,
                                                 recover_s * UINT64_C(1000000000)),
                     0);
    want_len = 0;
    want[want_len++] = 0x01;
    want[want_len++] = 0x01;
    want_len = put_expected_unit(want, want_len, 1, start_s, false, recover_s);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, want_len);
    assert_memory_equal(buf, want, want_len);

    /* 其余两相恢复是稳态，不追加记录。 */
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_B, 220.0,
                                                 (base_s + 21) * UINT64_C(1000000000)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_C, 220.0,
                                                 (base_s + 22) * UINT64_C(1000000000)),
                     0);

    /* 第二次停电：新记录在 records[0]，index=2；旧记录保留其结束时间。 */
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", OAD_VOLTAGE, 0.0,
                                                 (base_s + 30) * UINT64_C(1000000000)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_B, 0.0,
                                                 (base_s + 31) * UINT64_C(1000000000)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_C, 0.0,
                                                 start2_s * UINT64_C(1000000000)),
                     0);
    want_len = 0;
    want[want_len++] = 0x01;
    want[want_len++] = 0x02;
    want_len = put_expected_unit(want, want_len, 2, start2_s, true, 0);
    want_len = put_expected_unit(want, want_len, 1, start_s, false, recover_s);
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, want_len);
    assert_memory_equal(buf, want, want_len);

    dcu_node_destroy(node);
    free(node_mem);
    unlink(db_path);
}

/* 审计 P0-5：6000 M134 清空档案并重新加表后，终端计量点不能永久失效。
 * 期望值来自 DCU-AUDIT-05 spec：清空后第一只重新加入的表接任终端计量点，
 * next_slot 不复用，引擎逻辑点号仍为 0。 */
static void test_terminal_point_survives_archive_clear(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    char db_file[96];
    const char *db_path = unique_db_path(db_file, sizeof(db_file), "test_dcu_pipeline_clear");
    unlink(db_path);
    void *node_mem = NULL;
    dcu_node_t *node = make_node(loop, db_path, &node_mem);
    assert_non_null(node);
    config_stat(OAD_ACTIVE_POWER_TOTAL);

    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    archive_add("10000001");
    assert_int_equal(inv->count, 1);
    const uint32_t old_slot = inv->meters[0].slot_id;
    assert_int_equal(old_slot, 0);

    /* 清空前终端点可用：两只受控样本进统计。 */
    const uint64_t pre_s = UINT64_C(1699999000);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", OAD_ACTIVE_POWER_TOTAL, 3.0,
                                                 minute_stamp(pre_s, 0)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", OAD_ACTIVE_POWER_TOTAL, 3.0,
                                                 minute_stamp(pre_s, 1)),
                     0);
    assert_int_equal(stat_count(0x2110), 2);

    /* 主站标准 6000 M134。 */
    archive_clear();
    assert_int_equal(inv->count, 0);

    /* 重新加表：slot 单调，不复用旧 slot。 */
    archive_add("10000001");
    assert_int_equal(inv->count, 1);
    const uint32_t new_slot = inv->meters[0].slot_id;
    assert_true(new_slot > old_slot);

    /* 15 分钟滑差需量：新表样本必须进逻辑槽 0。 */
    const uint64_t base_s = UINT64_C(1700000100);
    for (int minute = 0; minute < DCU_DEMAND_WINDOW_MIN; minute++) {
        assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", OAD_ACTIVE_POWER_TOTAL, 5.0,
                                                     minute_stamp(base_s, minute)),
                         0);
    }
    double kw = 0.0;
    uint64_t ts_s = 0;
    assert_int_equal(stat_count(0x2110), 2 + DCU_DEMAND_WINDOW_MIN);
    assert_int_equal(dcu_698_demand_get(0, 0x1010, 0, &kw, &ts_s), 0);
    assert_true(kw > 4.99 && kw < 5.01);
    assert_true(ts_s == base_s + (uint64_t)(DCU_DEMAND_WINDOW_MIN - 1) * 60u);

    /* 生产 sink 路径用新表的 slot；样本仍进统计（时标为墙上时钟）。 */
    assert_int_equal(sink_feed(node, "10000001", new_slot, OAD_ACTIVE_POWER_TOTAL, 4.0), 0);
    assert_int_equal(stat_count(0x2110), 3 + DCU_DEMAND_WINDOW_MIN);

    /* 停电检测与 3011/3106 边沿仍由终端点驱动。 */
    const dcu_soe_event_engine_t *soe = dcu_node_get_soe_engine(node);
    assert_int_equal(soe->total_events_logged, 0);
    const uint64_t outage_s = base_s + 900;
    assert_int_equal(
        dcu_node_feed_meter_reading(node, "10000001", OAD_VOLTAGE, 0.0, minute_stamp(outage_s, 0)),
        0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_B, 0.0,
                                                 minute_stamp(outage_s, 1)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000001", TAG_VOLTAGE_C, 0.0,
                                                 minute_stamp(outage_s, 2)),
                     0);
    assert_int_equal(soe->total_events_logged, 2);

    uint8_t buf[256];
    size_t len = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, 0x30110200u, buf, sizeof(buf), &len), 0);
    assert_true(len >= 2);
    assert_int_equal(buf[0], 0x01); /* array */
    assert_int_equal(buf[1], 0x01); /* 一条发生记录 */

    dcu_node_destroy(node);
    free(node_mem);
    unlink(db_path);
}

/* 审计 P0-5：删除 slot 0 的表后，终端计量点改绑到仍存活的最早表；
 * 更高 slot 的新表不接任，保持多表隔离。 */
static void test_terminal_point_moves_when_bound_meter_deleted(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    char db_file[96];
    const char *db_path = unique_db_path(db_file, sizeof(db_file), "test_dcu_pipeline_delete");
    unlink(db_path);
    void *node_mem = NULL;
    dcu_node_t *node = make_node(loop, db_path, &node_mem);
    assert_non_null(node);
    config_stat(OAD_ACTIVE_POWER_TOTAL);

    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    archive_add("10000001"); /* 配置序号 1，slot 0 */
    archive_add("10000002"); /* 配置序号 2，slot 1 */
    assert_int_equal(inv->count, 2);
    assert_int_equal(inv->meters[0].slot_id, 0);
    assert_int_equal(inv->meters[1].slot_id, 1);

    /* 删除前：非终端表的样本不进引擎。 */
    assert_int_equal(sink_feed(node, "10000002", 1, OAD_ACTIVE_POWER_TOTAL, 9.0), 0);
    assert_int_equal(stat_count(0x2110), 0);

    /* 主站标准 6000 M131 删除配置序号 1（slot 0）。 */
    dcu_archive_op_t del = {0};
    del.method = 131;
    del.config_seq = 1;
    assert_int_equal(archive_call(131, &del), 0);
    assert_int_equal(inv->count, 1);
    const production_meter_t *survivor = dcu_inventory_get(inv, "10000002");
    assert_non_null(survivor);
    assert_int_equal(survivor->slot_id, 1);

    /* 剩余表接任终端点：统计、需量与停电检测恢复更新。 */
    const uint64_t base_s = UINT64_C(1700001000);
    for (int minute = 0; minute < DCU_DEMAND_WINDOW_MIN; minute++) {
        assert_int_equal(dcu_node_feed_meter_reading(node, "10000002", OAD_ACTIVE_POWER_TOTAL, 5.0,
                                                     minute_stamp(base_s, minute)),
                         0);
    }
    double kw = 0.0;
    uint64_t ts_s = 0;
    assert_int_equal(stat_count(0x2110), DCU_DEMAND_WINDOW_MIN);
    assert_int_equal(dcu_698_demand_get(0, 0x1010, 0, &kw, &ts_s), 0);
    assert_true(kw > 4.99 && kw < 5.01);
    assert_true(ts_s == base_s + (uint64_t)(DCU_DEMAND_WINDOW_MIN - 1) * 60u);

    const dcu_soe_event_engine_t *soe = dcu_node_get_soe_engine(node);
    assert_int_equal(soe->total_events_logged, 0);
    const uint64_t outage_s = base_s + 900;
    assert_int_equal(
        dcu_node_feed_meter_reading(node, "10000002", OAD_VOLTAGE, 0.0, minute_stamp(outage_s, 0)),
        0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000002", TAG_VOLTAGE_B, 0.0,
                                                 minute_stamp(outage_s, 1)),
                     0);
    assert_int_equal(dcu_node_feed_meter_reading(node, "10000002", TAG_VOLTAGE_C, 0.0,
                                                 minute_stamp(outage_s, 2)),
                     0);
    assert_int_equal(soe->total_events_logged, 2);

    /* 再新增更高 slot 的表：不接任终端点，样本被隔离。 */
    archive_add("10000003");
    assert_int_equal(inv->count, 2);
    const production_meter_t *newest = dcu_inventory_get(inv, "10000003");
    assert_non_null(newest);
    assert_true(newest->slot_id > survivor->slot_id);
    assert_int_equal(sink_feed(node, "10000003", newest->slot_id, OAD_ACTIVE_POWER_TOTAL, 99.0),
                     0);
    assert_int_equal(stat_count(0x2110), DCU_DEMAND_WINDOW_MIN);
    double kw_after = 0.0;
    uint64_t ts_after = 0;
    assert_int_equal(dcu_698_demand_get(0, 0x1010, 0, &kw_after, &ts_after), 0);
    assert_true(kw_after == kw);
    assert_true(ts_after == ts_s);

    dcu_node_destroy(node);
    free(node_mem);
    unlink(db_path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_sink_path_stats_and_soe, setup, teardown),
        cmocka_unit_test_setup_teardown(test_feed_path_demand_window, setup, teardown),
        cmocka_unit_test_setup_teardown(test_non_slot0_isolation, setup, teardown),
        cmocka_unit_test_setup_teardown(test_monotonic_clock_civil_fallback, setup, teardown),
        cmocka_unit_test_setup_teardown(test_outage_3011_event_records, setup, teardown),
        cmocka_unit_test_setup_teardown(test_terminal_point_survives_archive_clear, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_terminal_point_moves_when_bound_meter_deleted, setup,
                                        teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
