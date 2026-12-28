/**
 * @file test_arbiter_outlier_retry.c
 * @brief ADR-0023 验收：被动驱逐（连续超时/50% 护栏/半开探活）、
 * arbiter 集成（驱逐期跳过、健康从站越过、探活恢复）、北向 Retry
 * Budget（25%+保底 10）、全抖动退避、70% 流式带宽令牌桶。
 */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "arbiter.h"
#include "arbiter_outlier.h"
#include "edge_clock_port.h"
#include "north_retry_budget.h"
#include "northbound_mgr.h"

/* ---------- 纯逻辑：驱逐 / 护栏 / 探活 ---------- */

static void test_outlier_eject_and_probe(void) {
    arbiter_outlier_table_t table;
    arbiter_outlier_init(&table);
    /* 登记 8 台从站（准入即登记），护栏分母为 8。 */
    for (uint32_t slave = 1; slave <= 8; slave++) {
        assert(arbiter_outlier_admit(&table, 0, slave, 0, NULL) == ARBITER_OUTLIER_ADMIT);
    }
    /* slave 1 连续超时 2 次不驱逐，第 3 次驱逐。 */
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_TIMEOUT, 1000) ==
           ARBITER_OUTLIER_EVENT_NONE);
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_TIMEOUT, 2000) ==
           ARBITER_OUTLIER_EVENT_NONE);
    /* 成功清零连续计数。 */
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_SUCCESS, 3000) ==
           ARBITER_OUTLIER_EVENT_NONE);
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_TIMEOUT, 4000) ==
           ARBITER_OUTLIER_EVENT_NONE);
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_TIMEOUT, 5000) ==
           ARBITER_OUTLIER_EVENT_NONE);
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_TIMEOUT, 6000) ==
           ARBITER_OUTLIER_EVENT_EJECTED);
    /* 驱逐期（5s）内拒绝并给出重试时刻；其余从站不受影响。 */
    uint64_t retry_at = 0;
    assert(arbiter_outlier_admit(&table, 0, 1, 7000, &retry_at) ==
           ARBITER_OUTLIER_REJECT_EJECTED);
    assert(retry_at == 11000);
    assert(arbiter_outlier_admit(&table, 0, 2, 7000, NULL) == ARBITER_OUTLIER_ADMIT);
    /* 到期只放行 1 个探活，探活在途时其余继续被挡。 */
    assert(arbiter_outlier_admit(&table, 0, 1, 11000, NULL) == ARBITER_OUTLIER_ADMIT_PROBE);
    assert(arbiter_outlier_admit(&table, 0, 1, 11000, NULL) ==
           ARBITER_OUTLIER_REJECT_EJECTED);
    /* 探活失败重新驱逐，退避递增为 10s。 */
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_TIMEOUT, 11500) ==
           ARBITER_OUTLIER_EVENT_EJECTED);
    assert(arbiter_outlier_admit(&table, 0, 1, 20000, &retry_at) ==
           ARBITER_OUTLIER_REJECT_EJECTED);
    assert(retry_at == 21500);
    /* 探活成功恢复，后续正常准入。 */
    assert(arbiter_outlier_admit(&table, 0, 1, 21500, NULL) == ARBITER_OUTLIER_ADMIT_PROBE);
    assert(arbiter_outlier_on_result(&table, 0, 1, ARBITER_OUTLIER_RESULT_SUCCESS, 21600) ==
           ARBITER_OUTLIER_EVENT_RECOVERED);
    assert(arbiter_outlier_admit(&table, 0, 1, 21700, NULL) == ARBITER_OUTLIER_ADMIT);
    /* slave_id=0 不跟踪。 */
    assert(arbiter_outlier_admit(&table, 0, 0, 21700, NULL) == ARBITER_OUTLIER_ADMIT);
    printf("outlier eject/probe ok\n");
}

static void test_outlier_max_ejection_guardrail(void) {
    arbiter_outlier_table_t table;
    arbiter_outlier_init(&table);
    for (uint32_t slave = 1; slave <= 8; slave++) {
        (void)arbiter_outlier_admit(&table, 0, slave, 0, NULL);
    }
    /* 整条总线断开：前 4 台（50%）可驱逐，第 5 台被护栏挡下并告警。 */
    for (uint32_t slave = 1; slave <= 4; slave++) {
        for (int i = 0; i < 3; i++) {
            arbiter_outlier_event_t event = arbiter_outlier_on_result(
                &table, 0, slave, ARBITER_OUTLIER_RESULT_TIMEOUT, 1000);
            assert(event == (i == 2 ? ARBITER_OUTLIER_EVENT_EJECTED
                                    : ARBITER_OUTLIER_EVENT_NONE));
        }
    }
    assert(arbiter_outlier_on_result(&table, 0, 5, ARBITER_OUTLIER_RESULT_TIMEOUT, 1000) ==
           ARBITER_OUTLIER_EVENT_NONE);
    assert(arbiter_outlier_on_result(&table, 0, 5, ARBITER_OUTLIER_RESULT_TIMEOUT, 1000) ==
           ARBITER_OUTLIER_EVENT_NONE);
    assert(arbiter_outlier_on_result(&table, 0, 5, ARBITER_OUTLIER_RESULT_TIMEOUT, 1000) ==
           ARBITER_OUTLIER_EVENT_BUS_ALARM);
    /* 被挡从站不驱逐、仍可派发（总线故障要可见，不要静默假死）。 */
    assert(arbiter_outlier_admit(&table, 0, 5, 1000, NULL) == ARBITER_OUTLIER_ADMIT);
    uint32_t known = 0;
    uint32_t ejected = 0;
    arbiter_outlier_bus_stats(&table, 0, 1000, &known, &ejected);
    assert(known == 8 && ejected == 4);

    /* 单从站总线永不驱逐（100% > 50%），只告警。 */
    arbiter_outlier_table_t single;
    arbiter_outlier_init(&single);
    (void)arbiter_outlier_admit(&single, 3, 9, 0, NULL);
    (void)arbiter_outlier_on_result(&single, 3, 9, ARBITER_OUTLIER_RESULT_TIMEOUT, 0);
    (void)arbiter_outlier_on_result(&single, 3, 9, ARBITER_OUTLIER_RESULT_TIMEOUT, 0);
    assert(arbiter_outlier_on_result(&single, 3, 9, ARBITER_OUTLIER_RESULT_TIMEOUT, 0) ==
           ARBITER_OUTLIER_EVENT_BUS_ALARM);
    printf("outlier guardrail ok\n");
}

/* ---------- arbiter 集成（虚拟时钟） ---------- */

static uint64_t g_now_ns;
static uint64_t virtual_now_ns(void *ctx) {
    (void)ctx;
    return g_now_ns;
}
static uint32_t g_dispatched[64];
static int g_dispatched_n;
static int g_events[8];

static void on_start(cmd_msg_t *cmd) { g_dispatched[g_dispatched_n++] = cmd->device_id; }
/* arbiter 结算后自行 free(cmd)，on_cleanup 只清理附属资源（此处无）。 */
static void on_cleanup(cmd_msg_t *cmd) { (void)cmd; }
static void on_outlier_event(void *ctx, int bus_id, uint32_t slave_id,
                             arbiter_outlier_event_t event, uint32_t known, uint32_t ejected) {
    (void)ctx;
    (void)bus_id;
    (void)slave_id;
    (void)known;
    (void)ejected;
    if (event < 8) g_events[event]++;
}

static cmd_msg_t *make_cmd(uint32_t slave_id) {
    cmd_msg_t *cmd = calloc(1, sizeof(cmd_msg_t));
    assert(cmd != NULL);
    cmd_msg_init_read(cmd, 1, ARBITER_PRIO_NORMAL);
    cmd->device_id = slave_id;
    cmd->timeout_ms = 100;
    cmd->on_start = on_start;
    cmd->on_cleanup = on_cleanup;
    return cmd;
}

/* 提交并断言立即派发，结算后推进时钟越过超时恢复窗口。 */
static void run_one(arbiter_t *arb, uint32_t slave_id, int status) {
    int before = g_dispatched_n;
    cmd_msg_t *cmd = make_cmd(slave_id);
    assert(arbiter_submit_cmd(arb, 0, cmd) == 0);
    assert(g_dispatched_n == before + 1);
    assert(g_dispatched[before] == slave_id);
    arbiter_on_io_done(arb, 0, cmd, status);
    g_now_ns += 200ULL * 1000000ULL;
    arbiter_resume(arb);
}

static void test_arbiter_outlier_integration(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);
    g_now_ns = 1000000000ULL;
    g_dispatched_n = 0;
    memset(g_events, 0, sizeof(g_events));
    arbiter_storage_t storage;
    arbiter_t *arb = arbiter_create_in(&storage, &loop);
    assert(arb != NULL);
    edge_clock_port_t clock = {.ctx = NULL, .mono_ns = virtual_now_ns};
    arbiter_set_clock(arb, clock);
    arbiter_set_outlier_alarm_cb(arb, on_outlier_event, NULL);
    arbiter_resume(arb);

    /* 登记 4 台从站，slave 1 连续超时 3 次被驱逐。 */
    run_one(arb, 2, CMD_STATUS_SUCCESS);
    run_one(arb, 3, CMD_STATUS_SUCCESS);
    run_one(arb, 4, CMD_STATUS_SUCCESS);
    run_one(arb, 1, CMD_STATUS_TIMEOUT);
    run_one(arb, 1, CMD_STATUS_TIMEOUT);
    assert(g_events[ARBITER_OUTLIER_EVENT_EJECTED] == 0);
    run_one(arb, 1, CMD_STATUS_TIMEOUT);
    assert(g_events[ARBITER_OUTLIER_EVENT_EJECTED] == 1);

    /* 驱逐期内 slave 1 命令排队不派发，slave 2 越过它先派发。 */
    cmd_msg_t *blocked = make_cmd(1);
    int before = g_dispatched_n;
    assert(arbiter_submit_cmd(arb, 0, blocked) == 0);
    assert(g_dispatched_n == before);
    run_one(arb, 2, CMD_STATUS_SUCCESS);
    assert(g_dispatched_n == before + 1); /* 只派发了 slave 2 */

    /* 未到探活时刻仍不派发；越过 5s 退避后放行探活。 */
    g_now_ns += 1000ULL * 1000000ULL;
    arbiter_resume(arb);
    assert(g_dispatched_n == before + 1);
    g_now_ns += 5000ULL * 1000000ULL;
    arbiter_resume(arb);
    assert(g_dispatched_n == before + 2);
    assert(g_dispatched[before + 1] == 1);
    arbiter_on_io_done(arb, 0, blocked, CMD_STATUS_SUCCESS);
    assert(g_events[ARBITER_OUTLIER_EVENT_RECOVERED] == 1);
    g_now_ns += 200ULL * 1000000ULL;
    run_one(arb, 1, CMD_STATUS_SUCCESS);

    uint32_t known = 0;
    uint32_t ejected = 0;
    arbiter_outlier_stats(arb, 0, &known, &ejected);
    assert(known == 4 && ejected == 0);
    arbiter_destroy(arb);
    uv_run(&loop, UV_RUN_DEFAULT);
    uv_loop_close(&loop);
    printf("arbiter outlier integration ok\n");
}

/* ---------- 北向 Retry Budget / 退避 / 流式桶 ---------- */

static void test_retry_budget_and_backoff(void) {
    north_retry_budget_t budget;
    north_retry_budget_init(&budget);
    /* active=0 时保底 10 并发。 */
    assert(north_retry_budget_limit(&budget) == 10);
    for (int i = 0; i < 10; i++) assert(north_retry_budget_try_acquire(&budget));
    assert(!north_retry_budget_try_acquire(&budget));
    north_retry_budget_release(&budget);
    assert(north_retry_budget_try_acquire(&budget));
    /* active=100 时上限 25% = 25。 */
    budget.active = 100;
    assert(north_retry_budget_limit(&budget) == 25);
    /* active=20 时 25% = 5 < 保底 10，取保底。 */
    budget.active = 20;
    assert(north_retry_budget_limit(&budget) == 10);

    /* 全抖动：rand01 * min(cap, base * 2^attempt)。 */
    assert(north_retry_backoff_ms(0, 100, 10000, 1.0) == 100);
    assert(north_retry_backoff_ms(1, 100, 10000, 0.5) == 100);
    assert(north_retry_backoff_ms(3, 100, 10000, 1.0) == 800);
    assert(north_retry_backoff_ms(30, 100, 10000, 1.0) == 10000);
    assert(north_retry_backoff_ms(3, 100, 10000, 0.0) == 0);
    printf("retry budget/backoff ok\n");
}

static void test_stream_bucket(void) {
    north_stream_bucket_t bucket;
    /* 链路 1000 B/s，70% 配额 = 700 B/s，突发 700。 */
    north_stream_bucket_init(&bucket, 1000, 70, 0);
    assert(north_stream_bucket_try_consume(&bucket, 700, 0));
    assert(!north_stream_bucket_try_consume(&bucket, 1, 0));
    /* 500ms 后补充 350。 */
    assert(north_stream_bucket_try_consume(&bucket, 350, 500));
    assert(!north_stream_bucket_try_consume(&bucket, 1, 500));
    /* 大帧大于突发上限：满桶放行一次并清空。 */
    north_stream_bucket_init(&bucket, 1000, 70, 0);
    assert(north_stream_bucket_try_consume(&bucket, 5000, 0));
    assert(!north_stream_bucket_try_consume(&bucket, 1, 0));
    /* 未配置链路率不限速。 */
    north_stream_bucket_init(&bucket, 0, 70, 0);
    assert(north_stream_bucket_try_consume(&bucket, 1000000, 0));
    printf("stream bucket ok\n");
}

static int g_publish_calls;
static int fake_publish(void *ctx, const char *topic, const uint8_t *payload, size_t len) {
    (void)ctx;
    (void)topic;
    (void)payload;
    (void)len;
    g_publish_calls++;
    return 0;
}
static bool fake_connected(void *ctx) {
    (void)ctx;
    return true;
}

static void test_northbound_mgr_budget_stream(void) {
    static northbound_mgr_t mgr;
    nb_source_ops_t source = {0};
    nb_transport_ops_t transport = {.publish = fake_publish, .is_connected = fake_connected};
    assert(northbound_mgr_init_ex(&mgr, source, "test", NULL, transport) == 0);
    /* Retry Budget 经管理器入口：保底 10。 */
    for (int i = 0; i < 10; i++) assert(northbound_mgr_retry_try_acquire(&mgr));
    assert(!northbound_mgr_retry_try_acquire(&mgr));
    northbound_mgr_retry_set_active(&mgr, 200);
    assert(northbound_mgr_retry_try_acquire(&mgr)); /* 上限升至 50 */
    northbound_mgr_retry_release(&mgr);
    assert(northbound_mgr_retry_backoff_ms(2, 100, 10000, 1.0) == 400);

    /* 流式桶：链路 1000 B/s -> 70% = 700 突发，超额返回 RATE_LIMITED。 */
    g_publish_calls = 0;
    northbound_mgr_set_link_rate(&mgr, 1000);
    uint8_t payload[700] = {0};
    assert(northbound_mgr_publish_stream(&mgr, "stream", payload, sizeof(payload)) == 0);
    assert(g_publish_calls == 1);
    assert(northbound_mgr_publish_stream(&mgr, "stream", payload, 1) == NB_ERR_RATE_LIMITED);
    assert(g_publish_calls == 1);
    /* 实时通道不受流式桶限制。 */
    assert(northbound_mgr_publish_all(&mgr, "live", payload, sizeof(payload)) == 0);
    assert(g_publish_calls == 2);
    northbound_mgr_destroy(&mgr);
    printf("northbound mgr budget/stream ok\n");
}

int main(void) {
    test_outlier_eject_and_probe();
    test_outlier_max_ejection_guardrail();
    test_arbiter_outlier_integration();
    test_retry_budget_and_backoff();
    test_stream_bucket();
    test_northbound_mgr_budget_stream();
    printf("test_arbiter_outlier_retry: all ok\n");
    return 0;
}
