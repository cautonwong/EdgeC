/**
 * @file test_dcu_698_demand.c
 * @brief Class 2 最大需量 15 分钟滑差引擎（DCU-D5-01b）。期望值按规格手工推导。
 */

#include <math.h>
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dcu_698_axdr.h"
#include "dcu_698_demand.h"
#include "dcu_698_object_model.h"
#include "dcu_inventory.h"
#include "dcu_poller.h"
#include "edge_slave_plane.h"

#define T0 1700000040ULL /* 分钟对齐：T0 % 60 == 0 */
#define OI_P 0x1010
#define TM(m) (T0 + (uint64_t)(m) * 60u)
#define MK_OAD(oi, attr) (((uint32_t)(oi) << 16) | ((uint32_t)(attr) << 8))

static dcu_inventory_t g_inv;
static dcu_poller_t g_poller;

static int setup(void **s) {
    (void)s;
    dcu_698_demand_reset(-1);
    return 0;
}

static int setup_model(void **s) {
    (void)s;
    dcu_698_demand_reset(-1);
    assert_int_equal(dcu_inventory_init(&g_inv), 0);
    assert_int_equal(dcu_poller_init(&g_poller), 0);
    router_sink_ops_t sink = {0};
    router_bus_ops_t bus = {0};
    assert_int_equal(
        dcu_698_object_model_init(&g_inv, &g_poller, sink, NULL, NULL, NULL, NULL, bus), 0);
    return 0;
}

static int teardown_model(void **s) {
    (void)s;
    dcu_698_object_model_reset();
    return 0;
}

static void test_is_oi(void **s) {
    (void)s;
    assert_true(dcu_698_demand_is_oi(0x1010));
    assert_true(dcu_698_demand_is_oi(0x1013));
    assert_true(dcu_698_demand_is_oi(0x1043));
    assert_false(dcu_698_demand_is_oi(0x1014));
    assert_false(dcu_698_demand_is_oi(0x1000));
    assert_false(dcu_698_demand_is_oi(0x1050));
}

static void test_no_sample_is_zero_and_null_time(void **s) {
    (void)s;
    double kw = 9;
    uint64_t ts = 9;
    for (uint8_t e = 0; e < DCU_DEMAND_ENTRIES; e++) {
        assert_int_equal(dcu_698_demand_get(0, OI_P, e, &kw, &ts), 0);
        assert_true(kw == 0.0);
        assert_int_equal(ts, 0);
    }
    uint8_t buf[128];
    size_t len = 0;
    assert_int_equal(dcu_698_demand_encode_attr(0, 0x10100200u, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, 2 + 5 * 8);
    assert_int_equal(buf[0], 0x01);
    assert_int_equal(buf[1], 5);
    const uint8_t zero[8] = {0x02, 0x02, 0x06, 0, 0, 0, 0, 0x00};
    for (int i = 0; i < 5; i++) assert_memory_equal(&buf[2 + i * 8], zero, 8);
}

static void test_partial_window_does_not_update(void **s) {
    (void)s;
    for (int m = 0; m < 14; m++) assert_int_equal(dcu_698_demand_ingest(0, OI_P, 5.0, 0, TM(m)), 0);
    double kw;
    uint64_t ts;
    dcu_698_demand_get(0, OI_P, 0, &kw, &ts);
    assert_int_equal(ts, 0);
}

static void test_full_window_updates_total_and_tariff(void **s) {
    (void)s;
    for (int m = 0; m < 15; m++) assert_int_equal(dcu_698_demand_ingest(0, OI_P, 2.0, 1, TM(m)), 0);
    double kw;
    uint64_t ts;
    dcu_698_demand_get(0, OI_P, 0, &kw, &ts);
    assert_true(kw == 2.0);
    assert_int_equal(ts, T0 + 14 * 60);
    dcu_698_demand_get(0, OI_P, 2, &kw, &ts);
    assert_true(kw == 2.0);
    assert_int_equal(ts, T0 + 14 * 60);
    dcu_698_demand_get(0, OI_P, 1, &kw, &ts);
    assert_int_equal(ts, 0);
    /* 其他表/通道不受影响 */
    dcu_698_demand_get(1, OI_P, 0, &kw, &ts);
    assert_int_equal(ts, 0);
    dcu_698_demand_get(0, 0x1011, 0, &kw, &ts);
    assert_int_equal(ts, 0);
}

static void test_sliding_average_and_peak_time(void **s) {
    (void)s;
    /* 15 分钟 1kW，之后每分钟 4kW：第 k 个 4kW 后窗口均值 = (15-k)*1+k*4)/15 = 1+k/5 */
    for (int m = 0; m < 15; m++) dcu_698_demand_ingest(0, OI_P, 1.0, 0, TM(m));
    for (int k = 1; k <= 5; k++) dcu_698_demand_ingest(0, OI_P, 4.0, 0, TM(14 + k));
    double kw;
    uint64_t ts;
    dcu_698_demand_get(0, OI_P, 0, &kw, &ts);
    assert_true(kw > 1.999999 && kw < 2.000001); /* k=5 → 2.0 */
    assert_int_equal(ts, T0 + 19 * 60);
    /* 之后降为 0：窗口均值下降，最大值与时标保持 */
    for (int k = 6; k <= 25; k++) dcu_698_demand_ingest(0, OI_P, 0.0, 0, TM(14 + k));
    double kw2;
    uint64_t ts2;
    dcu_698_demand_get(0, OI_P, 0, &kw2, &ts2);
    assert_true(kw2 == kw);
    assert_int_equal(ts2, ts);
}

static void test_minute_gap_breaks_window(void **s) {
    (void)s;
    for (int m = 0; m < 14; m++) dcu_698_demand_ingest(0, OI_P, 3.0, 0, TM(m));
    /* 跳过第 14 分钟，直接第 15 分钟：窗口不连续 */
    dcu_698_demand_ingest(0, OI_P, 3.0, 0, T0 + 15 * 60);
    double kw;
    uint64_t ts;
    dcu_698_demand_get(0, OI_P, 0, &kw, &ts);
    assert_int_equal(ts, 0);
}

static void test_reset_clears(void **s) {
    (void)s;
    for (int m = 0; m < 15; m++) dcu_698_demand_ingest(0, OI_P, 2.0, 0, TM(m));
    for (int m = 0; m < 15; m++) dcu_698_demand_ingest(1, OI_P, 2.0, 0, TM(m));
    dcu_698_demand_reset(0);
    double kw;
    uint64_t ts;
    dcu_698_demand_get(0, OI_P, 0, &kw, &ts);
    assert_int_equal(ts, 0);
    assert_true(kw == 0.0);
    dcu_698_demand_get(1, OI_P, 0, &kw, &ts);
    assert_int_not_equal(ts, 0);
    dcu_698_demand_reset(-1);
    dcu_698_demand_get(1, OI_P, 0, &kw, &ts);
    assert_int_equal(ts, 0);
}

static void test_rejects_bad_input(void **s) {
    (void)s;
    assert_int_equal(dcu_698_demand_ingest(-1, OI_P, 1.0, 0, T0), -1);
    assert_int_equal(dcu_698_demand_ingest(DCU_DEMAND_MAX_METERS, OI_P, 1.0, 0, T0), -1);
    assert_int_equal(dcu_698_demand_ingest(0, 0x1014, 1.0, 0, T0), -1);
    assert_int_equal(dcu_698_demand_ingest(0, OI_P, 1.0, 4, T0), -1);
    assert_int_equal(dcu_698_demand_ingest(0, OI_P, -1.0, 0, T0), -1);
    assert_int_equal(dcu_698_demand_ingest(0, OI_P, INFINITY, 0, T0), -1);
    assert_int_equal(dcu_698_demand_ingest(0, OI_P, 1.0, 0, T0 + 600), 0);
    assert_int_equal(dcu_698_demand_ingest(0, OI_P, 1.0, 0, T0), -1); /* 乱序 */
    uint8_t buf[128];
    size_t len;
    assert_int_equal(dcu_698_demand_encode_attr(0, 0x10100300u, buf, sizeof(buf), &len), -1);
    assert_int_equal(dcu_698_demand_encode_attr(0, 0x10140200u, buf, sizeof(buf), &len), -1);
    assert_int_equal(dcu_698_demand_encode_attr(0, 0x10100200u, buf, 10, &len), -1);
}

static void test_encode_value_and_time(void **s) {
    (void)s;
    for (int m = 0; m < 15; m++) dcu_698_demand_ingest(0, 0x1020, 1.2345, 0, TM(m));
    uint8_t buf[128];
    size_t len = 0;
    assert_int_equal(dcu_698_demand_encode_attr(0, 0x10200200u, buf, sizeof(buf), &len), 0);
    /* 1.2345 kW → 12345 = 0x00003039；总条目带 date_time_s(tag 0x1C + 7 字节 => 8 字节) */
    assert_int_equal(buf[0], 0x01);
    assert_int_equal(buf[1], 5);
    assert_int_equal(buf[2], 0x02);
    assert_int_equal(buf[3], 0x02);
    assert_int_equal(buf[4], 0x06);
    const uint8_t v[4] = {0x00, 0x00, 0x30, 0x39};
    assert_memory_equal(&buf[5], v, 4);
    assert_int_equal(buf[9], 0x1C);
    /* 总(15 字节) + 费率1(带时标 15 字节) + 3 个空费率(8 字节) + 头 2 字节 */
    assert_int_equal(len, 2 + 15 + 15 + 3 * 8);
}

static void test_north_resolve_demand_no_sample(void **s) {
    (void)s;
    uint8_t buf[128];
    size_t len = 0;
    const uint8_t zero[8] = {0x02, 0x02, 0x06, 0, 0, 0, 0, 0x00};
    for (uint16_t oi = 0x1010; oi <= 0x1013; oi++) {
        assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(oi, 2), buf, sizeof(buf), &len), 0);
        assert_int_equal(buf[0], 0x01);
        assert_int_equal(buf[1], 5);
        assert_int_equal(len, 2 + 5 * 8);
        for (int i = 0; i < 5; i++) assert_memory_equal(&buf[2 + i * 8], zero, 8);
    }
}

static void test_north_resolve_demand_dar_mapping(void **s) {
    (void)s;
    uint8_t buf[128];
    size_t len = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x1010, 1), buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x1010, 3), buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x1010, 9), buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x9999, 2), buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_NOT_FOUND);
}

static void test_north_resolve_demand_after_ingest(void **s) {
    (void)s;
    for (int m = 0; m < DCU_DEMAND_WINDOW_MIN; m++)
        assert_int_equal(dcu_698_demand_ingest(0, OI_P, 1.2345, 0, TM(m)), 0);
    uint8_t buf[128];
    size_t len = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x1010, 2), buf, sizeof(buf), &len), 0);
    /* 条目 0：structure(2) / double-long-unsigned(6) / 12345 = 0x00003039 */
    const uint8_t head[7] = {0x02, 0x02, 0x06, 0x00, 0x00, 0x30, 0x39};
    assert_memory_equal(&buf[2], head, sizeof(head));
    assert_int_equal(buf[9], 0x1C); /* 真实 date_time_s，而非 NULL */
    assert_int_equal(len, 2 + 15 + 15 + 3 * 8);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup(test_is_oi, setup),
        cmocka_unit_test_setup(test_no_sample_is_zero_and_null_time, setup),
        cmocka_unit_test_setup(test_partial_window_does_not_update, setup),
        cmocka_unit_test_setup(test_full_window_updates_total_and_tariff, setup),
        cmocka_unit_test_setup(test_sliding_average_and_peak_time, setup),
        cmocka_unit_test_setup(test_minute_gap_breaks_window, setup),
        cmocka_unit_test_setup(test_reset_clears, setup),
        cmocka_unit_test_setup(test_rejects_bad_input, setup),
        cmocka_unit_test_setup(test_encode_value_and_time, setup),
        cmocka_unit_test_setup_teardown(test_north_resolve_demand_no_sample, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_north_resolve_demand_dar_mapping, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_north_resolve_demand_after_ingest, setup_model,
                                        teardown_model),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
