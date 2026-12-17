/**
 * @file test_iems_pcs_sink.c
 * @brief P5-03b c20: 8005 单一 writer sink 的验收用例 (A2-A11)。
 *
 * 期望值来自 ticket 的五栏规格与 v3 auto 语义，不从实现输出反推：
 * - auto 下只有 STRATEGY 是命令来源；operator/远程 8005 写拒绝并计数；
 *   SAFETY 是既有紧急停机旁路。
 * - write_enable 默认 false（本切片不打开执行写）；打开后一次 accepted beat
 *   至多一次 8005 execution 写和一次 shadow publish。
 * - tag 合同 ±500 kW（点表 8005 min/max）在 sink ingress 夹；dispatch 负责
 *   ramp/分摊、max_pcs 硬件限与 PCS 配置方向夹，out 报最终夹后值。
 * - 0.5 kW 死区内且未到 1000 ms 心跳不重写；等值心跳强制写一次。
 * - shadow 模式 8005 字节不变、零 execution 调用。
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "iems_driver_adapter.h"
#include "iems_node.h"
#include "support/node_create_test.h"

#define ROUTE_BUS 0
#define ROUTE_SLAVE 7u
#define ROUTE_PROTO "ModbusRTU"

typedef struct {
    int calls;
    int bus_id;
    uint32_t slave_id;
    uint32_t tag_id;
    double value;
} fake_exec_t;

static int fake_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                      const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    fake_exec_t *exec = ctx;
    (void)proto;
    (void)on_done;
    (void)on_done_user;
    exec->calls++;
    exec->bus_id = bus_id;
    exec->slave_id = slave_id;
    exec->tag_id = tag_id;
    exec->value = value;
    return 0;
}

typedef struct {
    uv_loop_t loop;
    iems_node_storage_t storage;
    iems_node_t *node;
    fake_exec_t exec;
} fixture_t;

static uint64_t now_ms(void) {
    return uv_hrtime() / 1000000ULL;
}

static void fixture_up_rating(fixture_t *f, const char *tag, bool shadow, double max_pcs_kw) {
    memset(f, 0, sizeof(*f));
    assert_int_equal(uv_loop_init(&f->loop), 0);
    char shm[64];
    snprintf(shm, sizeof(shm), "P5C20_%s_%d", tag, (int)getpid());
    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = shm,
        .datahub_capacity = 256,
        .max_pcs_power_kw = max_pcs_kw,
    };
    f->node = iems_node_create_in_test(&f->storage, &f->loop, &cfg);
    assert_non_null(f->node);
    assert_int_equal(iems_node_start(f->node), 0);
    iems_execution_port_t port = {
        .ctx = &f->exec,
        .shadow_mode = shadow,
        .write_tag = fake_write,
    };
    assert_int_equal(iems_node_set_execution_port(f->node, port), 0);
    /* 健康 BMS：SOC 50%，无告警。 */
    assert_int_equal(iems_node_update_bms_rack(f->node, 1, 750.0, 10.0, 50.0, 28.0), 0);
}

static void fixture_up(fixture_t *f, const char *tag, bool shadow) {
    fixture_up_rating(f, tag, shadow, 500.0);
}

static void fixture_down(fixture_t *f) {
    iems_node_destroy(f->node);
    for (int i = 0; i < 10 && uv_loop_alive(&f->loop); i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    uv_loop_close(&f->loop);
}

static iems_pcs_command_t strategy_cmd(double p_kw, uint64_t ts_ms, uint64_t seq) {
    iems_pcs_command_t cmd = {
        .source = IEMS_PCS_SOURCE_STRATEGY,
        .seq = seq,
        .ts_ms = ts_ms,
        .p_kw = p_kw,
        .valid_mask = IEMS_PCS_COMMAND_VALID_P,
        .ttl_ms = IEMS_PCS_COMMAND_TTL_MS,
        .group_result = IEMS_STRAT_OK,
    };
    return cmd;
}

/* Q-only: station reactive kvar, no 8005 P bit. */
static iems_pcs_command_t strategy_q_cmd(double q_kvar, uint64_t ts_ms, uint64_t seq) {
    iems_pcs_command_t cmd = {
        .source = IEMS_PCS_SOURCE_STRATEGY,
        .seq = seq,
        .ts_ms = ts_ms,
        .q_kvar = q_kvar,
        .valid_mask = IEMS_PCS_COMMAND_VALID_Q,
        .ttl_ms = IEMS_PCS_COMMAND_TTL_MS,
        .group_result = IEMS_STRAT_OK,
    };
    return cmd;
}

static int apply(fixture_t *f, const iems_pcs_command_t *cmd) {
    return iems_node_apply_pcs_command(f->node, cmd, ROUTE_BUS, ROUTE_SLAVE, ROUTE_PROTO);
}

static double shadow_8005(iems_node_t *node) {
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(node);
    assert_non_null(port);
    pipe_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    assert_int_equal(port->read(port->ctx, IEMS_TAG_PCS_CONTROL, &msg), 0);
    return msg.payload.val.f;
}

static void seed_shadow_8005(iems_node_t *node, double value) {
    assert_int_equal(iems_node_ingest_sample(node, 0, IEMS_TAG_PCS_CONTROL, value, 1000), 0);
}

/* A0: 本切片默认 write_enable=false，strategy 命令也不得产生执行写或改 8005。 */
static void test_a0_write_disabled_by_default(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A0", false);
    seed_shadow_8005(f.node, 55.0);

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms(), 1);
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_WRITE_DISABLED);
    assert_int_equal(f.exec.calls, 0);
    assert_float_equal(shadow_8005(f.node), 55.0, 0.001);
    assert_float_equal(iems_node_get_pcs(f.node)->current_active_kw, 0.0, 0.001);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].rejected, 1u);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].accepted, 0u);

    fixture_down(&f);
}

/* A2: host 100 kW -> 一次 dispatch/execution 100/shadow 8005=100/source +1。 */
static void test_a2_strategy_command_is_one_write(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A2", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    const uint64_t ts = now_ms() - 10;
    iems_pcs_command_t cmd = strategy_cmd(100.0, ts, 42);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_int_equal(f.exec.bus_id, ROUTE_BUS);
    assert_int_equal(f.exec.slave_id, ROUTE_SLAVE);
    assert_int_equal(f.exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(f.exec.value, 100.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 100.0, 0.001);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].accepted, 1u);
    assert_int_equal(stats.last_source, IEMS_PCS_SOURCE_STRATEGY);
    assert_int_equal(stats.last_seq, 42u);
    assert_int_equal(stats.last_ts_ms, ts);
    assert_float_equal(stats.last_applied_kw, 100.0, 0.001);

    fixture_down(&f);
}

/* A3a: tag 合同 ±500 与 max_pcs 夹；PCS 配置方向夹后的值写执行口和 shadow。
 * A1: 8005 ingress 夹显式计数，方向夹不混入硬件计数。 */
static void test_a3_tag_and_direction_clamps(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A3a", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t cmd = strategy_cmd(600.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, 500.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 500.0, 0.001);
    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_float_equal(stats.last_applied_kw, 500.0, 0.001);
    assert_int_equal(iems_node_get_pcs(f.node)->hardware_clamp_count, 1u);

    /* c17 residual: 配置方向 450 时 external 500 必须报 450，而不是 pre-clamp。 */
    assert_int_equal(iems_pcs_set_power_limits(iems_node_get_pcs(f.node), 500.0, 450.0), 0);
    cmd = strategy_cmd(480.0, now_ms() - 5, 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, 450.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 450.0, 0.001);
    assert_float_equal(iems_node_get_pcs(f.node)->current_active_kw, 450.0, 0.001);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_float_equal(stats.last_applied_kw, 450.0, 0.001);
    assert_int_equal(iems_node_get_pcs(f.node)->hardware_clamp_count, 1u);

    fixture_down(&f);
}

/* A4: a 400 kW command inside the rating is data, not a clamp: execution and
 * shadow receive 400 and the hardware clamp counter does not move. */
static void test_a4_400_kw_is_not_clamped(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A4b", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t cmd = strategy_cmd(400.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 400.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 400.0, 0.001);
    assert_int_equal(iems_node_get_pcs(f.node)->hardware_clamp_count, 0u);

    fixture_down(&f);
}

/* A3b: NaN/Inf 拒绝；dispatcher ramp 结果生效，分摊目标和等于执行值。 */
static void test_a3_invalid_and_ramp_split(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A3b", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t bad = strategy_cmd(NAN, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &bad), IEMS_WRITE_DENIED_INVALID);
    bad.p_kw = INFINITY;
    assert_int_equal(apply(&f, &bad), IEMS_WRITE_DENIED_INVALID);
    assert_int_equal(f.exec.calls, 0);

    /* 50 kW/s、dt=1s：100 -> 50；同一个 100 再拍必须再写（死区基线是实际 50），
     * 才能继续 ramp；200 -> 150。旧实现会跳过 ramp 直接写需求值。 */
    iems_multi_pcs_dispatcher_t *disp = iems_node_get_pcs_dispatcher(f.node);
    assert_non_null(disp);
    disp->ramp_rate_limit_kw_per_sec = 50.0;

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - 10, 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, 50.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 50.0, 0.001);

    cmd = strategy_cmd(100.0, now_ms() - 5, 3);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, 100.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 100.0, 0.001);

    cmd = strategy_cmd(200.0, now_ms(), 4);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, 150.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 150.0, 0.001);
    double split_sum = disp->units[0].target_power_kw + disp->units[1].target_power_kw;
    assert_float_equal(split_sum, 150.0, 0.001);
    printf("c20 ramp split 200 -> %.1f (units %.1f+%.1f)\n", f.exec.value,
           disp->units[0].target_power_kw, disp->units[1].target_power_kw);

    fixture_down(&f);
}

/* A3c: 点表合同 ±500 先于节点硬件额定；A1 起 800 kW 配置在 boot 夹到 500
 * （计数），600 kW 命令再触发一次 ingress 夹（计数），execution/shadow 均 500。 */
static void test_a3_tag_contract_beats_rating(void **state) {
    (void)state;
    fixture_t f;
    fixture_up_rating(&f, "A3c", false, 800.0);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);
    assert_int_equal(iems_node_get_pcs(f.node)->hardware_clamp_count, 1u);

    iems_pcs_command_t cmd = strategy_cmd(600.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, 500.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 500.0, 0.001);
    assert_int_equal(iems_node_get_pcs(f.node)->hardware_clamp_count, 2u);

    /* G2 range trap: the contract is symmetric, so -600 kW must clamp to -500. */
    cmd = strategy_cmd(-600.0, now_ms(), 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, -500.0, 0.001);
    assert_float_equal(shadow_8005(f.node), -500.0, 0.001);
    assert_int_equal(iems_node_get_pcs(f.node)->hardware_clamp_count, 3u);

    fixture_down(&f);
}

/* A1 符号合同：内部正=放电、负=充电，sink 到 execution/shadow/PCS 同号不反转。
 * v3 PcsActivePower/BATT_CHADIS_POWER_LIMIT 是正充负放；若在暴露边界映射
 * 8005，只允许在该边界取反（本切片没有 v3 暴露点）。 */
static void test_a3_sign_contract_both_directions(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A3sign", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t cmd = strategy_cmd(120.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, 120.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 120.0, 0.001);
    assert_float_equal(iems_node_get_pcs(f.node)->current_active_kw, 120.0, 0.001);

    cmd = strategy_cmd(-80.0, now_ms() - 5, 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(f.exec.value, -80.0, 0.001);
    assert_float_equal(shadow_8005(f.node), -80.0, 0.001);
    assert_float_equal(iems_node_get_pcs(f.node)->current_active_kw, -80.0, 0.001);
    printf("A1 sign: +120 discharge / -80 charge reach execution and shadow unchanged\n");

    fixture_down(&f);
}

/* A4: shadow 模式 8005 字节不变、零 execution，denied 计数。 */
static void test_a4_shadow_keeps_8005_and_zero_exec(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A4", true);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);
    seed_shadow_8005(f.node, 55.0);

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_SHADOW);
    assert_int_equal(f.exec.calls, 0);
    assert_float_equal(shadow_8005(f.node), 55.0, 0.001);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].rejected, 1u);

    fixture_down(&f);
}

/* A5: 超过 ttl 的命令拒绝，保留上一条有效目标；新命令恢复。 */
static void test_a5_stale_command_holds_last_value(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A5", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);
    seed_shadow_8005(f.node, 55.0);

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - IEMS_PCS_COMMAND_TTL_MS - 1, 1);
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_STALE);
    assert_int_equal(f.exec.calls, 0);
    assert_float_equal(shadow_8005(f.node), 55.0, 0.001);

    cmd = strategy_cmd(100.0, now_ms() - 10, 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 100.0, 0.001);

    fixture_down(&f);
}

/* A6: group_result != OK 不写，保留目标；OK 后恢复。 */
static void test_a6_group_result_gates_write(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A6", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);
    seed_shadow_8005(f.node, 55.0);

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - 10, 1);
    cmd.group_result = IEMS_STRAT_IDLE;
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_GROUP_RESULT);
    assert_int_equal(f.exec.calls, 0);
    assert_float_equal(shadow_8005(f.node), 55.0, 0.001);

    cmd.group_result = IEMS_STRAT_OK;
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 100.0, 0.001);

    fixture_down(&f);
}

/* A7: fire/BMS L3 写 0 并抑制到复位；复位后 strategy 继续。 */
static void test_a7_safety_writes_zero_until_reset(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A7", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(f.node);
    assert_non_null(fire);
    fire->current_stage = FIRE_STAGE_2_ALARM;

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), -2);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 0.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 0.0, 0.001);

    cmd = strategy_cmd(100.0, now_ms() - 5, 2);
    assert_int_equal(apply(&f, &cmd), -2);
    assert_int_equal(f.exec.calls, 2);
    assert_float_equal(f.exec.value, 0.0, 0.001);

    fire->current_stage = FIRE_STAGE_NORMAL;
    cmd = strategy_cmd(100.0, now_ms(), 3);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 3);
    assert_float_equal(f.exec.value, 100.0, 0.001);

    assert_int_equal(iems_node_update_bms_rack(f.node, 1, 750.0, 10.0, 50.0, 58.0), 0);
    cmd = strategy_cmd(120.0, now_ms(), 4);
    assert_int_equal(apply(&f, &cmd), -3);
    assert_int_equal(f.exec.calls, 4);
    assert_float_equal(f.exec.value, 0.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 0.0, 0.001);

    fixture_down(&f);
}

/* A8: 路由不完整拒绝，零 execution，不猜地址。 */
static void test_a8_incomplete_route_rejected(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A8", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - 10, 1);
    assert_int_equal(iems_node_apply_pcs_command(f.node, &cmd, ROUTE_BUS, 0, ROUTE_PROTO),
                     IEMS_WRITE_DENIED_NO_ROUTE);
    assert_int_equal(iems_node_apply_pcs_command(f.node, &cmd, ROUTE_BUS, ROUTE_SLAVE, NULL),
                     IEMS_WRITE_DENIED_NO_ROUTE);
    assert_int_equal(iems_node_apply_pcs_command(f.node, &cmd, ROUTE_BUS, ROUTE_SLAVE, ""),
                     IEMS_WRITE_DENIED_NO_ROUTE);
    assert_int_equal(iems_node_apply_pcs_command(f.node, &cmd, -1, ROUTE_SLAVE, ROUTE_PROTO),
                     IEMS_WRITE_DENIED_NO_ROUTE);
    assert_int_equal(f.exec.calls, 0);

    fixture_down(&f);
}

/* A9: 0.5 kW 死区内不重写，心跳强制一次。 */
static void test_a9_deadband_and_heartbeat(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A9", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);
    const uint64_t base = now_ms() - 2000;

    iems_pcs_command_t cmd = strategy_cmd(100.0, base, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);

    cmd = strategy_cmd(100.4, base + 100, 2);
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_DEADBAND);
    assert_int_equal(f.exec.calls, 1);

    cmd = strategy_cmd(100.6, base + 200, 3);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 2);
    assert_float_equal(f.exec.value, 100.6, 0.001);

    cmd = strategy_cmd(100.6, base + 200 + IEMS_PCS_COMMAND_HEARTBEAT_MS, 4);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 3);
    assert_float_equal(f.exec.value, 100.6, 0.001);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].accepted, 3u);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].dropped, 1u);

    fixture_down(&f);
}

/* A10: auto 下 north/operator 8005 与 c10 交替：north 拒绝并计数，只有 strategy
 * 落下恰好一次写，8005 与执行值一致（无撕裂）。 */
static void test_a10_north_rejected_strategy_still_single_writer(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A10", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - 100, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);

    for (int i = 0; i < 20; i++) {
        double north_kw = 200.0 + (double)i;
        assert_int_equal(iems_node_write_tag(f.node, ROUTE_BUS, ROUTE_SLAVE, 0,
                                             IEMS_TAG_PCS_CONTROL, north_kw, ROUTE_PROTO, NULL,
                                             NULL),
                         IEMS_WRITE_DENIED_NOT_OWNER);
        assert_int_equal(f.exec.calls, 1);
    }

    cmd = strategy_cmd(110.0, now_ms() - 10, 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 2);
    assert_float_equal(f.exec.value, 110.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 110.0, 0.001);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_OPERATOR].rejected, 20u);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_OPERATOR].accepted, 0u);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].accepted, 2u);

    fixture_down(&f);
}

/* A11: island pipeline 退役（不再有 8005 producer），8005 点合同仍在。 */
static void test_a11_island_pipeline_retired(void **state) {
    (void)state;
    uint32_t count = 0;
    const edge_pipeline_def_t *pipelines = iems_get_pipelines(&count);
    assert_non_null(pipelines);
    for (uint32_t i = 0; i < count; i++) {
        assert_string_not_equal(pipelines[i].id, "island_protection");
        for (uint32_t s = 0; s < pipelines[i].stage_count; s++) {
            const edge_stage_def_t *stage = &pipelines[i].stages[s];
            assert_true(stage->params.u1 != IEMS_TAG_PCS_CONTROL);
            assert_true(stage->params.u2 != IEMS_TAG_PCS_CONTROL);
            assert_true(stage->params.u3 != IEMS_TAG_PCS_CONTROL);
        }
    }
    printf("c20 pipelines=%u; island producer retired\n", (unsigned)count);

    const edge_tag_meta_t *meta = iems_get_tag_meta(IEMS_TAG_PCS_CONTROL);
    assert_non_null(meta);
    assert_float_equal(meta->min, -500.0, 0.001);
    assert_float_equal(meta->max, 500.0, 0.001);
}

/* A12: the execution SOC clamp takes its bounds from the coordinator, so the
 * 8005 shadow and the execution write both follow a changed bound pair. */
static void test_a12_soc_bounds_follow_coordinator(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A12", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);
    iems_microgrid_coordinator_t *coord = iems_node_get_coordinator(f.node);
    assert_int_equal(iems_coordinator_set_soc_bounds(coord, 20.0, 80.0), 0);

    /* SOC above the 80 ceiling: charge clamps to 0 on both write surfaces. */
    assert_int_equal(iems_node_update_bms_rack(f.node, 1, 780.0, 0.0, 85.0, 30.0), 0);
    iems_pcs_command_t cmd = strategy_cmd(-100.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 0.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 0.0, 0.001);

    /* SOC below the 20 floor: discharge clamps to 0 on both surfaces. */
    assert_int_equal(iems_node_update_bms_rack(f.node, 1, 620.0, 0.0, 15.0, 25.0), 0);
    cmd = strategy_cmd(100.0, now_ms() - 5, 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 2);
    assert_float_equal(f.exec.value, 0.0, 0.001);
    assert_float_equal(shadow_8005(f.node), 0.0, 0.001);

    /* Inside the pair: the command passes unchanged. */
    assert_int_equal(iems_node_update_bms_rack(f.node, 1, 780.0, 0.0, 79.0, 30.0), 0);
    cmd = strategy_cmd(-100.0, now_ms(), 3);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 3);
    assert_float_equal(f.exec.value, -100.0, 0.001);
    assert_float_equal(shadow_8005(f.node), -100.0, 0.001);

    fixture_down(&f);
}

static void test_stats_null_guards(void **state) {
    (void)state;
    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(NULL, &stats), -1);
    assert_int_equal(iems_node_set_write_enable(NULL, true), -1);
    assert_int_equal(iems_node_apply_pcs_command(NULL, NULL, 0, 1, ROUTE_PROTO), -1);
}

/* A13: Q is a station-level companion command. Positive and negative kvar
 * reach the PCS controller unchanged, in either order; a Q-only command never
 * writes 8005 or moves the P deadband baseline. */
static void test_a13_reactive_q_applies_without_8005_write(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A13", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t cmd = strategy_cmd(100.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 100.0, 0.001);

    cmd = strategy_q_cmd(80.0, now_ms() - 5, 2);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1); /* no 8005 execution write */
    assert_float_equal(shadow_8005(f.node), 100.0, 0.001);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, 80.0, 0.001);

    cmd = strategy_q_cmd(-40.0, now_ms(), 3);
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, -40.0, 0.001);

    /* The Q-only commands did not touch the P deadband baseline: the same
     * 100 kW demand inside the 0.5 kW deadband still drops. */
    cmd = strategy_cmd(100.4, now_ms(), 4);
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_DEADBAND);
    assert_int_equal(f.exec.calls, 1);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_float_equal(stats.last_applied_kw, 100.0, 0.001);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].accepted, 3u);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].dropped, 1u);

    fixture_down(&f);
}

/* A14: P and Q in one command apply both; the 8005 contract clamp stays on P
 * and does not scale Q. Q NaN/missing P-only bit behavior is fail-closed. */
static void test_a14_reactive_companion_and_validation(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A14", false);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);

    iems_pcs_command_t cmd = strategy_cmd(600.0, now_ms() - 10, 1);
    cmd.q_kvar = 80.0;
    cmd.valid_mask = IEMS_PCS_COMMAND_VALID_P | IEMS_PCS_COMMAND_VALID_Q;
    assert_int_equal(apply(&f, &cmd), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 500.0, 0.001); /* 8005 contract */
    assert_float_equal(shadow_8005(f.node), 500.0, 0.001);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, 80.0, 0.001);

    /* A P bit alone ignores the q_kvar field but preserves the independently
     * applied Q target; P and Q are separate channels. */
    cmd = strategy_cmd(400.0, now_ms() - 5, 2);
    cmd.q_kvar = 90.0;
    assert_int_equal(apply(&f, &cmd), 0);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, 80.0, 0.001);

    /* Q-only with a non-finite value is rejected, state unchanged. */
    cmd = strategy_q_cmd(NAN, now_ms(), 3);
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_INVALID);
    assert_int_equal(f.exec.calls, 2);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, 80.0, 0.001);

    /* No P and no Q bit is not a command. */
    cmd = strategy_cmd(0.0, now_ms(), 4);
    cmd.valid_mask = 0u;
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_INVALID);
    assert_int_equal(f.exec.calls, 2);

    fixture_down(&f);
}

/* A15: shadow denies a Q-only command before the controller; zero execution,
 * 8005 bytes unchanged. Operator/remote and stale Q commands are also denied. */
static void test_a15_reactive_gates_and_shadow(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A15", true);
    assert_int_equal(iems_node_set_write_enable(f.node, true), 0);
    seed_shadow_8005(f.node, 55.0);

    iems_pcs_command_t cmd = strategy_q_cmd(80.0, now_ms() - 10, 1);
    assert_int_equal(apply(&f, &cmd), IEMS_WRITE_DENIED_SHADOW);
    assert_int_equal(f.exec.calls, 0);
    assert_float_equal(shadow_8005(f.node), 55.0, 0.001);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, 0.0, 0.001);
    fixture_down(&f);

    fixture_t normal;
    fixture_up(&normal, "A15b", false);
    assert_int_equal(iems_node_set_write_enable(normal.node, true), 0);

    cmd = strategy_q_cmd(80.0, now_ms() - 10, 1);
    cmd.source = IEMS_PCS_SOURCE_OPERATOR;
    assert_int_equal(apply(&normal, &cmd), IEMS_WRITE_DENIED_NOT_OWNER);
    assert_float_equal(iems_node_get_pcs(normal.node)->current_reactive_kvar, 0.0, 0.001);

    cmd = strategy_q_cmd(80.0, now_ms() - IEMS_PCS_COMMAND_TTL_MS - 1, 2);
    assert_int_equal(apply(&normal, &cmd), IEMS_WRITE_DENIED_STALE);
    assert_int_equal(normal.exec.calls, 0);
    assert_float_equal(iems_node_get_pcs(normal.node)->current_reactive_kvar, 0.0, 0.001);

    fixture_down(&normal);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a0_write_disabled_by_default),
        cmocka_unit_test(test_a2_strategy_command_is_one_write),
        cmocka_unit_test(test_a3_tag_and_direction_clamps),
        cmocka_unit_test(test_a4_400_kw_is_not_clamped),
        cmocka_unit_test(test_a3_invalid_and_ramp_split),
        cmocka_unit_test(test_a3_tag_contract_beats_rating),
        cmocka_unit_test(test_a3_sign_contract_both_directions),
        cmocka_unit_test(test_a4_shadow_keeps_8005_and_zero_exec),
        cmocka_unit_test(test_a5_stale_command_holds_last_value),
        cmocka_unit_test(test_a6_group_result_gates_write),
        cmocka_unit_test(test_a7_safety_writes_zero_until_reset),
        cmocka_unit_test(test_a8_incomplete_route_rejected),
        cmocka_unit_test(test_a9_deadband_and_heartbeat),
        cmocka_unit_test(test_a10_north_rejected_strategy_still_single_writer),
        cmocka_unit_test(test_a11_island_pipeline_retired),
        cmocka_unit_test(test_a12_soc_bounds_follow_coordinator),
        cmocka_unit_test(test_a13_reactive_q_applies_without_8005_write),
        cmocka_unit_test(test_a14_reactive_companion_and_validation),
        cmocka_unit_test(test_a15_reactive_gates_and_shadow),
        cmocka_unit_test(test_stats_null_guards),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
