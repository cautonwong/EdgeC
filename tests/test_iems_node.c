/**
 * @file test_iems_node.c
 * @brief IEMS 商业储能聚合根与核心业务领域模型单元测试 (No-Contract)
 */

#include <cmocka.h>
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "datahub_priv.h"
#include "iems_coordinator_settings.h"
#include "iems_driver_adapter.h"
#include "iems_node.h"
#include "support/node_create_test.h"

typedef struct {
    uv_loop_t loop;
    iems_node_storage_t storage;
    iems_node_t *node;
} test_fixture_t;

// 每个测试进程用独立 shm,避开上一轮残留的镜像内容
static char g_shm_name[64];

static iems_node_t *g_node_for_reads;

static int _read_tag(datahub_t *hub, uint32_t tag_id, pipe_msg_t *out) {
    (void)hub;
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(g_node_for_reads);
    if (!port || !port->read) return -1;
    return port->read(port->ctx, tag_id, out);
}

static int setup_node(void **state) {
    test_fixture_t *fix = calloc(1, sizeof(test_fixture_t));
    uv_loop_init(&fix->loop);
    snprintf(g_shm_name, sizeof(g_shm_name), "IEMS_TEST_SHM_%d", (int)getpid());

    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = g_shm_name,
        .datahub_capacity = 256,
        .max_pcs_power_kw = 500.0,
        .transformer_capacity_kva = 630.0,
        .demand_limit_kw = 500.0,
    };

    fix->node = iems_node_create_in_test(&fix->storage, &fix->loop, &cfg);
    assert_non_null(fix->node);

    int rc = iems_node_start(fix->node);
    assert_int_equal(rc, 0);
    g_node_for_reads = fix->node;

    *state = fix;
    return 0;
}

static int teardown_node(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    if (fix) {
        if (fix->node) {
            iems_node_destroy(fix->node);
        }
        uv_run(&fix->loop, UV_RUN_NOWAIT);
        uv_loop_close(&fix->loop);
        free(fix);
    }
    return 0;
}

/* 1. 验证聚合根创建、子聚合装配完整性 */
static void test_iems_node_assembly(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;

    assert_non_null(iems_node_get_bms(node));
    assert_non_null(iems_node_get_pcs(node));
    assert_non_null(iems_node_get_coordinator(node));
    assert_non_null(iems_node_get_fire_safety(node));
    assert_non_null(iems_node_get_pcs_dispatcher(node));
    assert_non_null(iems_node_get_datahub(node));
    assert_non_null(iems_node_get_container(node));
}

/* 2. 验证常规功率调度与多 PCS 分摊 */
static void test_iems_node_dispatch_normal(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;

    // 先上报健康 BMS 状态 (SOC 50%, 无告警)
    int rc = iems_node_update_bms_rack(node, 1, 750.0, 10.0, 50.0, 28.0);
    assert_int_equal(rc, 0);

    double actual_kw = 0.0;
    rc = iems_node_dispatch_power(node, 200.0, &actual_kw);
    assert_int_equal(rc, 0);
    assert_float_equal(actual_kw, 200.0, 0.001);

    // 检查 DataHub 影子寄存器
    datahub_t *hub = iems_node_get_datahub(node);
    pipe_msg_t shadow_msg;
    rc = _read_tag(hub, IEMS_TAG_PCS_CONTROL, &shadow_msg);
    assert_int_equal(rc, 0);
    assert_float_equal(shadow_msg.payload.val.f, 200.0, 0.001);
}

/* 3. 验证充放电 SOC 边界保护 */
static void test_iems_node_soc_boundaries(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;

    // 充满态 (SOC 99%)
    iems_node_update_bms_rack(node, 1, 780.0, 0.0, 99.0, 30.0);
    double actual_kw = 0.0;
    // 尝试继续充电 (-100 kW)，应当被约束截断为 0 kW
    int rc = iems_node_dispatch_power(node, -100.0, &actual_kw);
    assert_int_equal(rc, 0);
    assert_float_equal(actual_kw, 0.0, 0.001);

    // 放电应当正常允许
    rc = iems_node_dispatch_power(node, 100.0, &actual_kw);
    assert_int_equal(rc, 0);
    assert_float_equal(actual_kw, 100.0, 0.001);

    // 放空态 (SOC 3%)
    iems_node_update_bms_rack(node, 1, 620.0, 0.0, 3.0, 25.0);
    // 尝试继续放电 (100 kW)，应当被截断为 0 kW
    rc = iems_node_dispatch_power(node, 100.0, &actual_kw);
    assert_int_equal(rc, 0);
    assert_float_equal(actual_kw, 0.0, 0.001);

    // 充电应当正常允许
    rc = iems_node_dispatch_power(node, -100.0, &actual_kw);
    assert_int_equal(rc, 0);
    assert_float_equal(actual_kw, -100.0, 0.001);
}

/* D2: the SOC clamp reads the coordinator bounds only. Changing the pair in
 * either direction moves the node execution clamp, with inclusive edges. */
static void assert_node_dispatch_at_soc(iems_node_t *node, double target_kw, double soc_pct,
                                        double expected_kw) {
    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 0.0, soc_pct, 28.0), 0);
    double actual_kw = 0.0;
    assert_int_equal(iems_node_dispatch_power(node, target_kw, &actual_kw), 0);
    assert_float_equal(actual_kw, expected_kw, 0.001);
}

static void test_iems_node_soc_bounds_follow_coordinator(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    iems_microgrid_coordinator_t *coord = iems_node_get_coordinator(node);

    /* Default c14 pair 10/95. */
    assert_node_dispatch_at_soc(node, -100.0, 96.0, 0.0);
    assert_node_dispatch_at_soc(node, -100.0, 94.0, -100.0);
    assert_node_dispatch_at_soc(node, 100.0, 9.0, 0.0);
    assert_node_dispatch_at_soc(node, 100.0, 11.0, 100.0);

    /* Config-applied pair 95/10 (the app pipeline default). */
    iems_pcs_settings_t settings;
    memset(&settings, 0, sizeof(settings));
    settings.ems_present = true;
    settings.ems.SOCmax_present = true;
    settings.ems.SOCmax = 95;
    settings.ems.SOCmin_present = true;
    settings.ems.SOCmin = 10;
    char err[128] = {0};
    assert_int_equal(iems_coordinator_apply_soc_bounds(coord, &settings, err, sizeof(err)), 0);
    assert_node_dispatch_at_soc(node, -100.0, 96.0, 0.0);
    assert_node_dispatch_at_soc(node, -100.0, 94.0, -100.0);
    assert_node_dispatch_at_soc(node, 100.0, 4.0, 0.0);
    assert_node_dispatch_at_soc(node, 100.0, 11.0, 100.0);

    /* Config-applied v3 site pair 5/95 (the WBS 96/94/4/6 cases). */
    settings.ems.SOCmin = 5;
    assert_int_equal(iems_coordinator_apply_soc_bounds(coord, &settings, err, sizeof(err)), 0);
    assert_node_dispatch_at_soc(node, -100.0, 96.0, 0.0);
    assert_node_dispatch_at_soc(node, -100.0, 94.0, -100.0);
    assert_node_dispatch_at_soc(node, 100.0, 4.0, 0.0);
    assert_node_dispatch_at_soc(node, 100.0, 6.0, 100.0);

    /* Site pair 20/80 through the one setter: both edges are inclusive. */
    assert_int_equal(iems_coordinator_set_soc_bounds(coord, 20.0, 80.0), 0);
    assert_node_dispatch_at_soc(node, -100.0, 81.0, 0.0);
    assert_node_dispatch_at_soc(node, -100.0, 80.0, 0.0);
    assert_node_dispatch_at_soc(node, -100.0, 79.0, -100.0);
    assert_node_dispatch_at_soc(node, 100.0, 19.0, 0.0);
    assert_node_dispatch_at_soc(node, 100.0, 20.0, 0.0);
    assert_node_dispatch_at_soc(node, 100.0, 21.0, 100.0);

    /* W2-03: a 1/99 band leaves the policy hard range and clamps to the soft
     * defaults 10/95; both edges stay inclusive at the clamped values. */
    assert_int_equal(iems_coordinator_set_soc_bounds(coord, 1.0, 99.0), 0);
    assert_node_dispatch_at_soc(node, -100.0, 96.0, 0.0);
    assert_node_dispatch_at_soc(node, -100.0, 94.0, -100.0);
    assert_node_dispatch_at_soc(node, 100.0, 9.0, 0.0);
    assert_node_dispatch_at_soc(node, 100.0, 11.0, 100.0);
}

/* D2: the node file must not keep a second SOC source. */
static void test_iems_node_no_soc_literal(void **state) {
    (void)state;
    FILE *src = fopen(IEMS_NODE_SOURCE, "rb");
    assert_non_null(src);
    static char text[65536];
    size_t n = fread(text, 1, sizeof(text) - 1, src);
    fclose(src);
    assert_true(n > 0);
    assert_true(n < sizeof(text) - 1);
    text[n] = '\0';
    assert_null(strstr(text, "98.0"));
    assert_null(strstr(text, "5.0"));
}

/* 4. 验证 BMS 二级降额与三级热失控闭锁不变量 */
static void test_iems_node_bms_invariants(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;

    // 触发二级告警 (Temp = 48.0°C > 45.0°C: 降半功率)
    iems_node_update_bms_rack(node, 1, 750.0, 10.0, 60.0, 48.0);
    double actual_kw = 0.0;
    int rc = iems_node_dispatch_power(node, 200.0, &actual_kw);
    assert_int_equal(rc, 0);
    assert_float_equal(actual_kw, 100.0, 0.001);

    // 触发三级告警 (Temp = 58.0°C > 55.0°C: 热失控严重告警，彻底闭锁停机)
    iems_node_update_bms_rack(node, 1, 750.0, 10.0, 60.0, 58.0);
    rc = iems_node_dispatch_power(node, 200.0, &actual_kw);
    assert_int_equal(rc, -3);
    assert_float_equal(actual_kw, 0.0, 0.001);
}

/* 5. 验证消防安全联动闭锁与紧急停机 */
static void test_iems_node_fire_safety_trip(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;

    // 正常状态
    iems_node_update_bms_rack(node, 1, 750.0, 0.0, 50.0, 25.0);
    double actual_kw = 0.0;
    assert_int_equal(iems_node_dispatch_power(node, 150.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 150.0, 0.001);

    // 触发紧急停机
    int rc = iems_node_emergency_trip(node, "SMOKE_DETECTED_ZONE_1");
    assert_int_equal(rc, 0);
    /* mode switches to FAULT only after GRID_PQ zeroing; current stays 0. */
    assert_float_equal(iems_node_get_pcs(node)->current_active_kw, 0.0, 0.001);
    assert_int_equal(iems_node_get_pcs(node)->mode, PCS_MODE_FAULT);

    // 停机后再次尝试调度功率必须被拒绝 (-2)
    rc = iems_node_dispatch_power(node, 100.0, &actual_kw);
    assert_int_equal(rc, -2);
    assert_float_equal(actual_kw, 0.0, 0.001);

    // 验证 DataHub PCS 状态归零
    datahub_t *hub = iems_node_get_datahub(node);
    pipe_msg_t msg;
    assert_int_equal(_read_tag(hub, IEMS_TAG_PCS_CONTROL, &msg), 0);
    assert_float_equal(msg.payload.val.f, 0.0, 0.001);
}

/* 5b. stop 先把有功归零再切 STANDBY。 */
static void test_iems_node_stop_zeroes_power(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;

    iems_node_update_bms_rack(node, 1, 750.0, 0.0, 50.0, 25.0);
    double actual_kw = 0.0;
    assert_int_equal(iems_node_dispatch_power(node, 120.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 120.0, 0.001);

    assert_int_equal(iems_node_stop(node), 0);
    assert_float_equal(iems_node_get_pcs(node)->current_active_kw, 0.0, 0.001);
    assert_int_equal(iems_node_get_pcs(node)->mode, PCS_MODE_STANDBY);
}

/* 6. 验证控制环路延迟统计与看门狗超时降级 (AEP-407) */
static void test_iems_node_control_loop_latency_watchdog(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;

    // 1. 验证默认看门狗配置 (10ms = 10000us)
    iems_loop_watchdog_stats_t stats;
    assert_int_equal(iems_node_get_watchdog_stats(node, &stats), 0);
    assert_int_equal(stats.watchdog_budget_us, 10000);
    assert_false(stats.watchdog_degraded);
    assert_int_equal(stats.watchdog_trips, 0);

    // 2. 正常工况下连续调度并度量延迟分布 (50 轮循环)
    iems_node_update_bms_rack(node, 1, 750.0, 0.0, 60.0, 25.0);
    for (int i = 0; i < 50; i++) {
        double actual_kw = 0.0;
        int rc = iems_node_dispatch_power(node, 100.0 + (double)i, &actual_kw);
        assert_int_equal(rc, 0);
        assert_float_equal(actual_kw, (float)(100.0 + (double)i), 0.001f);
    }

    assert_int_equal(iems_node_get_watchdog_stats(node, &stats), 0);
    assert_false(stats.watchdog_degraded);
    assert_int_equal(stats.watchdog_trips, 0);
    assert_true(stats.max_cycle_us < 10000);  // 远低于 10ms 工业安全预算

    // 3. 注入看门狗超限条件 (budget = 0 强制触发超时)
    assert_int_equal(iems_node_set_watchdog_budget(node, 0), 0);
    double degraded_kw = -1.0;
    int rc = iems_node_dispatch_power(node, 50.0, &degraded_kw);
    // 第一步超限完成并触发看门狗置位
    assert_int_equal(iems_node_get_watchdog_stats(node, &stats), 0);
    assert_true(stats.watchdog_degraded);
    assert_true(stats.watchdog_trips >= 1);

    // 4. 处于超时降级状态时，后续写调度必须被拒绝 (-4) 并强制零功率
    rc = iems_node_dispatch_power(node, 80.0, &degraded_kw);
    assert_int_equal(rc, -4);
    assert_float_equal(degraded_kw, 0.0, 0.001);

    // 5. 恢复安全预算并重置降级状态
    assert_int_equal(iems_node_set_watchdog_budget(node, 10000), 0);
    assert_int_equal(iems_node_reset_watchdog_degrade(node), 0);
    assert_int_equal(iems_node_get_watchdog_stats(node, &stats), 0);
    assert_false(stats.watchdog_degraded);

    // 恢复后可正常调度
    rc = iems_node_dispatch_power(node, 60.0, &degraded_kw);
    assert_int_equal(rc, 0);
    assert_float_equal(degraded_kw, 60.0, 0.001);
}

static int fake_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                      const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    (void)ctx;
    (void)bus_id;
    (void)slave_id;
    (void)tag_id;
    (void)value;
    (void)proto;
    (void)on_done;
    (void)on_done_user;
    return 0;
}

/* 7. 南向采样镜像写入口:写进去能读出来,非法入参被拒 */
static void test_iems_node_ingest_sample(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    datahub_t *hub = iems_node_get_datahub(node);
    assert_non_null(hub);

    // An unwritten slot is -ENOENT; a fabricated zero sample is never returned.
    pipe_msg_t before;
    assert_int_not_equal(_read_tag(hub, 42, &before), 0);

    assert_int_equal(iems_node_ingest_sample(node, 0, IEMS_TAG_VOLTAGE_PHASE_A, 231.7, uv_hrtime()),
                     0);

    pipe_msg_t out;
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &out), 0);
    assert_int_equal(out.tag_id, IEMS_TAG_VOLTAGE_PHASE_A);
    assert_true(out.ts > 0);
    assert_float_equal(out.payload.val.f, 231.7, 0.001);

    assert_int_equal(iems_node_ingest_sample(NULL, 0, IEMS_TAG_VOLTAGE_PHASE_A, 1.0, 1), -1);
    assert_int_equal(iems_node_ingest_sample(node, 0, 0, 1.0, 1), -1);
    // 不在 tag 映射里且超出 shadow 容量的 tag:写入失败要能看出来
    assert_int_equal(iems_node_ingest_sample(node, 0, 9999, 1.0, 1), -1);
}

/* 8. 迟到的轮询采样不得覆盖更晚的控制写;采样确实更新时仍要生效 */
static void test_iems_node_stale_sample_does_not_overwrite_control(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    datahub_t *hub = iems_node_get_datahub(node);
    assert_non_null(hub);

    iems_execution_port_t port = {.ctx = NULL, .write_tag = fake_write};
    assert_int_equal(iems_node_set_execution_port(node, port), 0);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);

    // 控制写先落 shadow,ts 是写提交时刻
    assert_int_equal(iems_node_write_tag(node, 0, 1, 0, IEMS_TAG_VOLTAGE_PHASE_A, 220.0,
                                         "ModbusRTU", NULL, NULL),
                     0);
    pipe_msg_t after_write;
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &after_write), 0);
    assert_float_equal(after_write.payload.val.f, 220.0, 0.001);
    assert_true(after_write.ts > 0);

    // 读帧在控制写之前就已编码发出,结果现在才回来:采样更旧,必须丢弃
    assert_int_equal(
        iems_node_ingest_sample(node, 0, IEMS_TAG_VOLTAGE_PHASE_A, 231.7, after_write.ts - 1), 0);
    pipe_msg_t stale;
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &stale), 0);
    assert_float_equal(stale.payload.val.f, 220.0, 0.001);

    // 采样发生在控制写之后:新读数必须生效,守卫不能变成永久保控制值
    assert_int_equal(
        iems_node_ingest_sample(node, 0, IEMS_TAG_VOLTAGE_PHASE_A, 222.0, after_write.ts + 1), 0);
    pipe_msg_t fresh;
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &fresh), 0);
    assert_float_equal(fresh.payload.val.f, 222.0, 0.001);
}

static pipe_msg_t _read_device_shadow(datahub_t *hub, uint32_t tag_id, uint32_t device_id) {
    (void)hub;
    pipe_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(g_node_for_reads);
    assert_non_null(port);
    assert_int_equal(port->read_device(port->ctx, tag_id, device_id, &msg), 0);
    return msg;
}

/* P6-04b1 A2: 样本身份是 (device_id, tag_id)。同 tag 两台设备互不覆盖；
 * device 0 的 tag 级视图取更晚者；设备槽与视图各用自己的 ts 守卫。 */
static void test_iems_node_per_device_slots(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    datahub_t *hub = iems_node_get_datahub(node);
    assert_non_null(hub);

    const uint64_t t1 = 1000000;
    const uint64_t mid = t1 + 50;
    const uint64_t t2 = t1 + 100;
    const uint64_t t3 = t2 + 100;

    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_SOC, 11.1, t1), 0);
    assert_int_equal(iems_node_ingest_sample(node, 5, IEMS_TAG_BATTERY_SOC, 55.5, t2), 0);

    pipe_msg_t dev1 = _read_device_shadow(hub, IEMS_TAG_BATTERY_SOC, 1);
    assert_int_equal(dev1.device_id, 1);
    assert_float_equal(dev1.payload.val.f, 11.1, 0.001);
    pipe_msg_t dev5 = _read_device_shadow(hub, IEMS_TAG_BATTERY_SOC, 5);
    assert_int_equal(dev5.device_id, 5);
    assert_float_equal(dev5.payload.val.f, 55.5, 0.001);

    pipe_msg_t view;
    assert_int_equal(_read_tag(hub, IEMS_TAG_BATTERY_SOC, &view), 0);
    assert_int_equal(view.device_id, 0);
    assert_float_equal(view.payload.val.f, 55.5, 0.001);

    /* 比设备 1 自己更旧的采样丢弃：设备槽和视图都不动 */
    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_SOC, 9.9, t1 - 1), 0);
    dev1 = _read_device_shadow(hub, IEMS_TAG_BATTERY_SOC, 1);
    assert_float_equal(dev1.payload.val.f, 11.1, 0.001);
    assert_int_equal(_read_tag(hub, IEMS_TAG_BATTERY_SOC, &view), 0);
    assert_float_equal(view.payload.val.f, 55.5, 0.001);

    /* 设备 1 的新采样仍早于视图（设备 5 的 t2）：设备槽要更新，视图保持更晚者。
     * 守卫按设备判新旧，不能拿全局视图把设备自己的新采样丢掉。 */
    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_SOC, 33.3, mid), 0);
    dev1 = _read_device_shadow(hub, IEMS_TAG_BATTERY_SOC, 1);
    assert_float_equal(dev1.payload.val.f, 33.3, 0.001);
    assert_int_equal(_read_tag(hub, IEMS_TAG_BATTERY_SOC, &view), 0);
    assert_float_equal(view.payload.val.f, 55.5, 0.001);

    /* 更晚的采样同时更新设备槽与视图 */
    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_SOC, 22.2, t3), 0);
    dev1 = _read_device_shadow(hub, IEMS_TAG_BATTERY_SOC, 1);
    assert_float_equal(dev1.payload.val.f, 22.2, 0.001);
    assert_int_equal(_read_tag(hub, IEMS_TAG_BATTERY_SOC, &view), 0);
    assert_float_equal(view.payload.val.f, 22.2, 0.001);
}

/* P6-04b1 A3: 控制写先落目标设备影子（无设备守卫），再发布视图；
 * 轮询结果按 (device, tag) 的时间戳丢弃更旧的采样。 */
static void test_iems_node_control_write_lands_in_device_slot(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    datahub_t *hub = iems_node_get_datahub(node);
    assert_non_null(hub);

    iems_execution_port_t port = {.ctx = NULL, .write_tag = fake_write};
    assert_int_equal(iems_node_set_execution_port(node, port), 0);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);

    assert_int_equal(iems_node_write_tag(node, 0, 1, 1, IEMS_TAG_VOLTAGE_PHASE_A, 220.0,
                                         "ModbusRTU", NULL, NULL),
                     0);
    pipe_msg_t dev1 = _read_device_shadow(hub, IEMS_TAG_VOLTAGE_PHASE_A, 1);
    assert_int_equal(dev1.device_id, 1);
    assert_float_equal(dev1.payload.val.f, 220.0, 0.001);
    pipe_msg_t view;
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &view), 0);
    assert_float_equal(view.payload.val.f, 220.0, 0.001);
    const uint64_t write_ts = dev1.ts;

    /* 读帧在控制写之前编码、结果晚到：采样更旧，设备槽和视图都不覆盖 */
    assert_int_equal(
        iems_node_ingest_sample(node, 1, IEMS_TAG_VOLTAGE_PHASE_A, 111.0, write_ts - 1), 0);
    dev1 = _read_device_shadow(hub, IEMS_TAG_VOLTAGE_PHASE_A, 1);
    assert_float_equal(dev1.payload.val.f, 220.0, 0.001);
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &view), 0);
    assert_float_equal(view.payload.val.f, 220.0, 0.001);

    /* 另一台设备的新采样只改自己和视图，控制写落的设备槽不动 */
    assert_int_equal(
        iems_node_ingest_sample(node, 5, IEMS_TAG_VOLTAGE_PHASE_A, 555.0, write_ts + 100), 0);
    pipe_msg_t dev5 = _read_device_shadow(hub, IEMS_TAG_VOLTAGE_PHASE_A, 5);
    assert_int_equal(dev5.device_id, 5);
    assert_float_equal(dev5.payload.val.f, 555.0, 0.001);
    dev1 = _read_device_shadow(hub, IEMS_TAG_VOLTAGE_PHASE_A, 1);
    assert_float_equal(dev1.payload.val.f, 220.0, 0.001);
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &view), 0);
    assert_float_equal(view.payload.val.f, 555.0, 0.001);

    /* 设备 1 自己的新采样（仍早于视图）只更新设备槽：守卫按设备，不按视图 */
    assert_int_equal(
        iems_node_ingest_sample(node, 1, IEMS_TAG_VOLTAGE_PHASE_A, 222.0, write_ts + 50), 0);
    dev1 = _read_device_shadow(hub, IEMS_TAG_VOLTAGE_PHASE_A, 1);
    assert_float_equal(dev1.payload.val.f, 222.0, 0.001);
    assert_int_equal(_read_tag(hub, IEMS_TAG_VOLTAGE_PHASE_A, &view), 0);
    assert_float_equal(view.payload.val.f, 555.0, 0.001);
}

typedef struct {
    int count;
    pipe_msg_t last;
} view_event_count_t;

static void _count_view_event(datahub_t *hub, const pipe_msg_t *msg, void *user_ctx) {
    (void)hub;
    view_event_count_t *c = (view_event_count_t *)user_ctx;
    c->count++;
    c->last = *msg;
}

/* P6-04b1 A5: 设备样本只让 tag 级读者收到一条视图事件；per-device 影子不进 ring。
 * app host 订阅用 device_id = 0，和这里验证的 filter 一致。 */
static void test_iems_node_device_sample_emits_single_view_event(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    datahub_t *hub = iems_node_get_datahub(node);
    assert_non_null(hub);

    datahub_sub_filter_t filter = {
        .tag_id = IEMS_TAG_VOLTAGE_PHASE_A,
        .tag_mask = 0,
        .domain_mask = 0,
        .device_id = 0,
        .notify_on_change_only = false,
        .deadband = 0.0,
    };
    view_event_count_t events = {0};
    int sub_id = datahub_subscribe_filtered(hub, &filter, _count_view_event, &events);
    assert_true(sub_id > 0);

    uint64_t ring_seq = datahub_get_ring_seq(hub);
    assert_int_equal(iems_node_ingest_sample(node, 2, IEMS_TAG_VOLTAGE_PHASE_A, 231.7, uv_hrtime()),
                     0);

    assert_int_equal(events.count, 1);
    assert_int_equal(events.last.device_id, 0);
    assert_int_equal(events.last.tag_id, IEMS_TAG_VOLTAGE_PHASE_A);
    assert_float_equal(events.last.payload.val.f, 231.7, 0.001);

    /* 设备自己的槽拿到了带身份的样本 */
    pipe_msg_t dev = _read_device_shadow(hub, IEMS_TAG_VOLTAGE_PHASE_A, 2);
    assert_int_equal(dev.device_id, 2);
    assert_float_equal(dev.payload.val.f, 231.7, 0.001);

    /* ring 里只有一条 device 0 的视图消息（per-device 影子不写 ring） */
    pipe_msg_t ring_msg;
    assert_int_equal(datahub_read_ring(hub, &ring_seq, &ring_msg), 0);
    assert_int_equal(ring_msg.device_id, 0);
    assert_int_equal(ring_msg.tag_id, IEMS_TAG_VOLTAGE_PHASE_A);
    assert_float_equal(ring_msg.payload.val.f, 231.7, 0.001);
    assert_int_equal(datahub_read_ring(hub, &ring_seq, &ring_msg), -1);

    assert_int_equal(datahub_unsubscribe(hub, sub_id), 0);
}

/* P6-04b1 A6: 设备槽越界必须失败且不写视图；空参数/0 tag 行为不变。 */
static void test_iems_node_device_slot_failure_is_visible(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    datahub_t *hub = iems_node_get_datahub(node);
    assert_non_null(hub);

    pipe_msg_t view = {0};
    assert_int_equal(_read_tag(hub, IEMS_TAG_BATTERY_SOC, &view), -ENOENT);
    assert_int_equal(view.ts, 0);

    /* 设备槽只允许落在产品区：device 8192 的槽 8192*16+dense 进入应用区，
     * 写失败可见，视图不写。 */
    assert_int_equal(iems_node_ingest_sample(node, 8192, IEMS_TAG_BATTERY_SOC, 1.5, 1000), -1);
    assert_int_equal(_read_tag(hub, IEMS_TAG_BATTERY_SOC, &view), -ENOENT);
    assert_int_equal(view.ts, 0);

    assert_int_equal(iems_node_ingest_sample(NULL, 1, IEMS_TAG_BATTERY_SOC, 1.0, 1), -1);
    assert_int_equal(iems_node_ingest_sample(node, 1, 0, 1.0, 1), -1);
}

/* c17 A4/A5: the node startup envelope takes the transformer/demand from its
 * config and the PCS pair from the hardware rating. A sync mirrors the
 * coordinator's configured PCS pair into the controller, clamping above the
 * rating with a visible counter. */
static void assert_node_envelope(iems_microgrid_coordinator_t *coord, iems_power_envelope_t want) {
    iems_power_envelope_t got = {0};
    assert_int_equal(iems_coordinator_get_power_envelope(coord, &got), 0);
    assert_float_equal(got.transformer_kva, want.transformer_kva, 0.001);
    assert_float_equal(got.demand_limit_kw, want.demand_limit_kw, 0.001);
    assert_float_equal(got.anti_reverse_kw, want.anti_reverse_kw, 0.001);
    assert_float_equal(got.pcs_charge_max_kw, want.pcs_charge_max_kw, 0.001);
    assert_float_equal(got.pcs_discharge_max_kw, want.pcs_discharge_max_kw, 0.001);
}

static void test_iems_node_power_envelope(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_microgrid_coordinator_t *coord = iems_node_get_coordinator(fix->node);
    iems_pcs_controller_t *pcs = iems_node_get_pcs(fix->node);

    assert_node_envelope(coord, (iems_power_envelope_t){630.0, 500.0, 5.0, 500.0, 500.0});
    assert_float_equal(pcs->max_charge_kw, 500.0, 0.001);
    assert_float_equal(pcs->max_discharge_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 0u);

    /* Config below the 500 kW rating: controller follows with no clamp. */
    iems_power_envelope_t in = {700.0, 600.0, 7.0, 400.0, 450.0};
    assert_int_equal(iems_coordinator_set_power_envelope(coord, &in), 0);
    iems_node_sync_pcs_envelope(fix->node);
    assert_float_equal(pcs->max_charge_kw, 400.0, 0.001);
    assert_float_equal(pcs->max_discharge_kw, 450.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 0u);

    /* Config above the rating: explicit clamp in both directions, counted;
     * the coordinator keeps the configured envelope as the single source. */
    in = (iems_power_envelope_t){700.0, 600.0, 7.0, 700.0, 600.0};
    assert_int_equal(iems_coordinator_set_power_envelope(coord, &in), 0);
    iems_node_sync_pcs_envelope(fix->node);
    assert_float_equal(pcs->max_charge_kw, 500.0, 0.001);
    assert_float_equal(pcs->max_discharge_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 2u);
    assert_node_envelope(coord, in);
    printf("c17 node clamps 700/600 -> %.1f/%.1f count=%u\n", pcs->max_charge_kw,
           pcs->max_discharge_kw, (unsigned)pcs->hardware_clamp_count);

    iems_node_sync_pcs_envelope(NULL);
}

/* A1: node 额定超过 8005 合同 max 时 boot 显式夹到 max 并计数，不拒绝启动；
 * dispatch 对有效额定再夹一次并计数。 */
static void test_iems_node_rating_above_8005_max_clamped(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_node_storage_t storage;
    char shm[64];
    snprintf(shm, sizeof(shm), "IEMS_TEST_RATING_%d", (int)getpid());
    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = shm,
        .datahub_capacity = 256,
        .max_pcs_power_kw = 800.0,
        .transformer_capacity_kva = 630.0,
        .demand_limit_kw = 500.0,
    };
    iems_node_t *node = iems_node_create_in_test(&storage, &loop, &cfg);
    assert_non_null(node);
    iems_pcs_controller_t *pcs = iems_node_get_pcs(node);
    assert_float_equal(pcs->hardware_max_charge_kw, 500.0, 0.001);
    assert_float_equal(pcs->hardware_max_discharge_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 1u);
    assert_node_envelope(iems_node_get_coordinator(node),
                         (iems_power_envelope_t){630.0, 500.0, 5.0, 500.0, 500.0});

    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 10.0, 50.0, 28.0), 0);
    double actual_kw = 0.0;
    assert_int_equal(iems_node_dispatch_power(node, 600.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 500.0, 0.001);
    assert_float_equal(pcs->current_active_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 2u);
    printf("A1 rating 800 -> %.1f kW clamps=%u dispatch 600 -> %.1f\n", pcs->hardware_max_charge_kw,
           (unsigned)pcs->hardware_clamp_count, actual_kw);

    iems_node_destroy(node);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

/* A1: 未配置额定（<=0）取 v3 唯一默认 500 kW，不计数。 */
static void test_iems_node_rating_default_500(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_node_storage_t storage;
    char shm[64];
    snprintf(shm, sizeof(shm), "IEMS_TEST_RATING_DEFAULT_%d", (int)getpid());
    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = shm,
        .datahub_capacity = 256,
        .max_pcs_power_kw = 0.0,
        .transformer_capacity_kva = 630.0,
        .demand_limit_kw = 500.0,
    };
    iems_node_t *node = iems_node_create_in_test(&storage, &loop, &cfg);
    assert_non_null(node);
    iems_pcs_controller_t *pcs = iems_node_get_pcs(node);
    assert_float_equal(pcs->hardware_max_charge_kw, 500.0, 0.001);
    assert_float_equal(pcs->hardware_max_discharge_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 0u);
    assert_node_envelope(iems_node_get_coordinator(node),
                         (iems_power_envelope_t){630.0, 500.0, 5.0, 500.0, 500.0});

    iems_node_destroy(node);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

/* A1: 800 kW 配置不再让 hardware 额定穿过 8005 合同（boot 夹到 500）。
 * 配置 800/700 的 PCS pair 仍在 envelope setter 显式夹并计数。 */
static void test_iems_node_power_envelope_800kw(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_node_storage_t storage;
    char shm[64];
    snprintf(shm, sizeof(shm), "IEMS_TEST_800_%d", (int)getpid());
    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = shm,
        .datahub_capacity = 256,
        .max_pcs_power_kw = 800.0,
        .transformer_capacity_kva = 630.0,
        .demand_limit_kw = 500.0,
    };
    iems_node_t *node = iems_node_create_in_test(&storage, &loop, &cfg);
    assert_non_null(node);
    iems_microgrid_coordinator_t *coord = iems_node_get_coordinator(node);
    iems_pcs_controller_t *pcs = iems_node_get_pcs(node);

    assert_node_envelope(coord, (iems_power_envelope_t){630.0, 500.0, 5.0, 500.0, 500.0});
    assert_float_equal(pcs->max_charge_kw, 500.0, 0.001);
    assert_float_equal(pcs->max_discharge_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 1u); /* boot 夹 */

    iems_power_envelope_t in = {800.0, 720.0, 5.0, 800.0, 700.0};
    assert_int_equal(iems_coordinator_set_power_envelope(coord, &in), 0);
    iems_node_sync_pcs_envelope(node);
    assert_float_equal(pcs->max_charge_kw, 500.0, 0.001);
    assert_float_equal(pcs->max_discharge_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 3u);

    in = (iems_power_envelope_t){800.0, 720.0, 5.0, 800.0, 800.0};
    assert_int_equal(iems_coordinator_set_power_envelope(coord, &in), 0);
    iems_node_sync_pcs_envelope(node);
    assert_int_equal(pcs->hardware_clamp_count, 5u);
    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 10.0, 50.0, 28.0), 0);
    double actual_kw = 0.0;
    assert_int_equal(iems_node_dispatch_power(node, 800.0, &actual_kw), 0);
    printf("A1 node dispatch 800 -> actual %.1f pcs %.1f clamps=%u\n", actual_kw,
           pcs->current_active_kw, (unsigned)pcs->hardware_clamp_count);
    assert_float_equal(actual_kw, 500.0, 0.001);
    assert_float_equal(pcs->current_active_kw, 500.0, 0.001);
    assert_int_equal(pcs->hardware_clamp_count, 6u);

    iems_node_destroy(node);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

/* P0-1: BMS samples injected through the product sampling seam feed the
 * cluster and the SOC gate; no fresh SOC fails closed in both directions. */
static void test_iems_node_bms_seam_soc_fail_closed(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    iems_bms_cluster_engine_t *bms = iems_node_get_bms(node);

    /* No BMS data at all: charging is refused (not permitted as 0%). */
    double actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(node, -100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);
    assert_int_equal(bms->active_rack_count, 0u);

    const uint64_t ts = uv_hrtime();
    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_SOC, 100.0, ts), 0);
    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_CURRENT, 10.0, ts), 0);
    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_POWER, 7.5, ts), 0);
    assert_int_equal(bms->active_rack_count, 1u);
    assert_float_equal(bms->racks[0].soc_pct, 100.0, 1e-6);
    assert_float_equal(bms->racks[0].current_a, 10.0, 1e-6);
    assert_float_equal(bms->racks[0].total_voltage_v, 750.0, 1e-6);
    assert_int_equal(bms->racks[0].valid_fields & BMS_RACK_FIELD_TEMP_MAX, 0u);
    assert_float_equal(bms->racks[0].cell_t_max_c, 0.0, 1e-9);

    actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(node, -100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);

    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_SOC, 0.0, uv_hrtime()), 0);
    actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(node, 100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);

    assert_int_equal(iems_node_ingest_sample(node, 1, IEMS_TAG_BATTERY_SOC, 50.0, uv_hrtime()),
                     0);
    actual_kw = 0.0;
    assert_int_equal(iems_node_dispatch_power(node, 100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 100.0, 1e-6);

    /* A stale-only sample does not authorize anything. */
    test_fixture_t stale_fix;
    memset(&stale_fix, 0, sizeof(stale_fix));
    assert_int_equal(uv_loop_init(&stale_fix.loop), 0);
    char stale_shm[64];
    snprintf(stale_shm, sizeof(stale_shm), "IEMS_TEST_BMS_STALE_%d", (int)getpid());
    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = stale_shm,
        .datahub_capacity = 256,
        .max_pcs_power_kw = 500.0,
    };
    stale_fix.node = iems_node_create_in_test(&stale_fix.storage, &stale_fix.loop, &cfg);
    assert_non_null(stale_fix.node);
    const uint64_t old_ts = uv_hrtime() - 4000ULL * 1000000ULL;
    assert_int_equal(
        iems_node_ingest_sample(stale_fix.node, 1, IEMS_TAG_BATTERY_SOC, 50.0, old_ts), 0);
    assert_false(iems_node_bms_fresh(stale_fix.node));
    actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(stale_fix.node, -100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);
    iems_node_destroy(stale_fix.node);
    uv_run(&stale_fix.loop, UV_RUN_NOWAIT);
    uv_loop_close(&stale_fix.loop);
}

/* Defense: an invalid direct BMS sample (SOC 150 / NaN) is excluded from the
 * aggregate mean and must not be published as normal-quality telemetry. */
static void test_iems_node_bms_invalid_sample_not_published(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    iems_bms_cluster_engine_t *bms = iems_node_get_bms(node);
    pipe_msg_t msg;

    /* Only an invalid sample: no active rack, no mean, published only as
     * bad-quality telemetry (never as a normal-quality reading). */
    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 0.0, 150.0, 28.0), 0);
    assert_false(bms->racks[0].sample_valid);
    assert_int_equal(bms->active_rack_count, 0u);
    assert_float_equal(bms->sys_avg_soc_pct, 0.0, 1e-9);
    assert_true(bms->is_emergency_trip);
    assert_int_equal(_read_tag(NULL, IEMS_TAG_BATTERY_SOC, &msg), 0);
    assert_true(msg.quality != 0u);
    assert_int_equal(_read_tag(NULL, IEMS_TAG_BATTERY_POWER, &msg), 0);
    assert_true(msg.quality != 0u);

    /* Healthy rack publishes good quality at the aggregate mean. */
    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 10.0, 40.0, 28.0), 0);
    assert_int_equal(bms->active_rack_count, 1u);
    assert_float_equal(bms->sys_avg_soc_pct, 40.0, 1e-6);
    assert_false(bms->is_emergency_trip);
    assert_int_equal(_read_tag(NULL, IEMS_TAG_BATTERY_SOC, &msg), 0);
    assert_float_equal(msg.payload.val.f, 40.0, 1e-6);
    assert_int_equal(msg.quality, 0u);

    /* Out-of-range second rack: excluded from the mean and published bad. */
    assert_int_equal(iems_node_update_bms_rack(node, 2, 750.0, 0.0, 150.0, 28.0), 0);
    assert_false(bms->racks[1].sample_valid);
    assert_int_equal(bms->active_rack_count, 1u);
    assert_float_equal(bms->sys_avg_soc_pct, 40.0, 1e-6);
    assert_true(bms->is_emergency_trip);
    assert_int_equal(_read_tag(NULL, IEMS_TAG_BATTERY_SOC, &msg), 0);
    assert_float_equal(msg.payload.val.f, 40.0, 1e-6);
    assert_true(msg.quality != 0u);
    assert_int_equal(_read_tag(NULL, IEMS_TAG_BATTERY_POWER, &msg), 0);
    assert_true(msg.quality != 0u);

    /* NaN second rack: same exclusion and bad-quality publish. */
    assert_int_equal(iems_node_update_bms_rack(node, 2, 750.0, 0.0, NAN, 28.0), 0);
    assert_false(bms->racks[1].sample_valid);
    assert_int_equal(bms->active_rack_count, 1u);
    assert_float_equal(bms->sys_avg_soc_pct, 40.0, 1e-6);
    assert_true(bms->is_emergency_trip);
    assert_int_equal(_read_tag(NULL, IEMS_TAG_BATTERY_SOC, &msg), 0);
    assert_float_equal(msg.payload.val.f, 40.0, 1e-6);
    assert_true(msg.quality != 0u);
}

/* P0-1/P2-3: direct rack update uses real voltage/current/SOC/temp only and
 * non-finite inputs become the highest alarm, never NONE. */
static void test_iems_node_bms_real_fields_and_nan(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    iems_bms_cluster_engine_t *bms = iems_node_get_bms(node);

    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 10.0, 50.0, 28.0), 0);
    assert_int_equal(bms->racks[0].valid_fields,
                     BMS_RACK_FIELD_VOLTAGE | BMS_RACK_FIELD_CURRENT | BMS_RACK_FIELD_SOC |
                         BMS_RACK_FIELD_TEMP_MAX);
    assert_float_equal(bms->racks[0].total_voltage_v, 750.0, 1e-6);
    assert_float_equal(bms->racks[0].cell_t_max_c, 28.0, 1e-6);
    /* Previously fabricated fields are now explicitly unmeasured. */
    assert_float_equal(bms->racks[0].soh_pct, 0.0, 1e-9);
    assert_float_equal(bms->racks[0].cell_v_max_v, 0.0, 1e-9);
    assert_float_equal(bms->racks[0].cell_v_min_v, 0.0, 1e-9);
    assert_float_equal(bms->racks[0].cell_t_min_c, 0.0, 1e-9);
    assert_float_equal(bms->racks[0].temp_rate_c_per_min, 0.0, 1e-9);
    assert_float_equal(bms->racks[0].pos_insulation_kohm, 0.0, 1e-9);
    assert_int_equal(bms->racks[0].alarm_level, BMS_ALARM_NONE);

    assert_int_equal(iems_node_update_bms_rack(node, 1, NAN, 0.0, 50.0, 28.0), 0);
    assert_int_equal(bms->racks[0].alarm_level, BMS_ALARM_LEVEL_3);
    assert_false(bms->racks[0].sample_valid);
    assert_true(bms->is_emergency_trip);

    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 0.0, 50.0, 28.0), 0);
    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 0.0, NAN, 28.0), 0);
    assert_int_equal(bms->racks[0].alarm_level, BMS_ALARM_LEVEL_3);

    assert_int_equal(iems_node_update_bms_rack(node, 1, 750.0, 0.0, 50.0, INFINITY), 0);
    assert_int_equal(bms->racks[0].alarm_level, BMS_ALARM_LEVEL_3);
    double actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(node, 100.0, &actual_kw), -3);
    assert_float_equal(actual_kw, 0.0, 1e-9);
}

typedef struct {
    int calls;
    uint32_t tag_id;
    double value;
} count_exec_t;

static int count_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                       const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    count_exec_t *exec = ctx;
    (void)bus_id;
    (void)slave_id;
    (void)proto;
    (void)on_done;
    (void)on_done_user;
    exec->calls++;
    exec->tag_id = tag_id;
    exec->value = value;
    return 0;
}

/* P0-2 primitive: SAFETY zero is sent once on the fault edge, closes the
 * write gate, and re-arms after reset. */
static void test_iems_node_safety_zero_edge_latch(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    count_exec_t exec = {0};
    iems_execution_port_t port = {.ctx = &exec, .write_tag = count_write};
    assert_int_equal(iems_node_set_execution_port(node, port), 0);
    assert_int_equal(iems_node_set_safety_route(node, 0, 7, "ModbusRTU"), 0);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);

    assert_int_equal(iems_node_safety_zero(node, "edge test"), 0);
    assert_int_equal(exec.calls, 1);
    assert_int_equal(exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(exec.value, 0.0, 1e-9);
    assert_false(iems_node_write_enabled(node));

    /* Sustained fault: no repeated write every beat. */
    assert_int_equal(iems_node_safety_zero(node, "edge test"), 0);
    assert_int_equal(exec.calls, 1);

    iems_node_safety_zero_reset(node);
    assert_int_equal(iems_node_safety_zero(node, "edge test again"), 0);
    assert_int_equal(exec.calls, 2);
}

/* SAFETY zero latches only after a successful submit: without a route two
 * consecutive beats both attempt and return the route error (not latched);
 * once the route is restored the zero is sent and latched so sustained fault
 * beats do not resend it. */
static void test_iems_node_safety_zero_retries_until_sent(void **state) {
    test_fixture_t *fix = (test_fixture_t *)*state;
    iems_node_t *node = fix->node;
    count_exec_t exec = {0};
    iems_execution_port_t port = {.ctx = &exec, .write_tag = count_write};
    assert_int_equal(iems_node_set_execution_port(node, port), 0);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);

    /* No safety route injected (default): both beats must attempt, fail with
     * the same route error, and leave the edge unlatched. */
    assert_int_equal(iems_node_safety_zero(node, "no route beat 1"), IEMS_WRITE_DENIED_NO_ROUTE);
    assert_int_equal(exec.calls, 0);
    assert_int_equal(iems_node_safety_zero(node, "no route beat 2"), IEMS_WRITE_DENIED_NO_ROUTE);
    assert_int_equal(exec.calls, 0);

    /* Route restored: the retry reaches the sink once and then latches. */
    assert_int_equal(iems_node_set_safety_route(node, 0, 7, "ModbusRTU"), 0);
    assert_int_equal(iems_node_safety_zero(node, "route restored"), 0);
    assert_int_equal(exec.calls, 1);
    assert_int_equal(exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(exec.value, 0.0, 1e-9);
    assert_false(iems_node_write_enabled(node));

    assert_int_equal(iems_node_safety_zero(node, "sustained"), 0);
    assert_int_equal(exec.calls, 1);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_iems_node_assembly, setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_dispatch_normal, setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_soc_boundaries, setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_soc_bounds_follow_coordinator, setup_node,
                                        teardown_node),
        cmocka_unit_test(test_iems_node_no_soc_literal),
        cmocka_unit_test_setup_teardown(test_iems_node_bms_invariants, setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_fire_safety_trip, setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_stop_zeroes_power, setup_node,
                                        teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_control_loop_latency_watchdog, setup_node,
                                        teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_ingest_sample, setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_stale_sample_does_not_overwrite_control,
                                        setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_per_device_slots, setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_control_write_lands_in_device_slot,
                                        setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_device_sample_emits_single_view_event,
                                        setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_device_slot_failure_is_visible, setup_node,
                                        teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_power_envelope, setup_node, teardown_node),
        cmocka_unit_test(test_iems_node_power_envelope_800kw),
        cmocka_unit_test(test_iems_node_rating_above_8005_max_clamped),
        cmocka_unit_test(test_iems_node_rating_default_500),
        cmocka_unit_test_setup_teardown(test_iems_node_bms_seam_soc_fail_closed, setup_node,
                                        teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_bms_real_fields_and_nan, setup_node,
                                        teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_bms_invalid_sample_not_published,
                                        setup_node, teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_safety_zero_edge_latch, setup_node,
                                        teardown_node),
        cmocka_unit_test_setup_teardown(test_iems_node_safety_zero_retries_until_sent, setup_node,
                                        teardown_node),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
