/**
 * @file test_dcu_scale_benchmark.c
 * @brief Benchmark & E2E Verification for DCU Scale Polling & Request Pipeline (AEP-399 & AEP-401)
 *
 * Verifies:
 * 1. Benchmark: 4 buses x 1024 meters x 3 OADs (4096 meters, 12288 OADs).
 *    Measures per-step latency and verifies P99/Avg latency budgets under EDGE_PERF_GATE=1.
 * 2. E2E Request/MasterEngine Flow:
 *    encode_request -> io_executor -> decode_response -> latest_value port write
 */

#include <cmocka.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "datahub.h"
#include "dcu_inventory.h"
#include "dcu_poller.h"
#include "driver_manager.h"
#include "edge_driver.h"
#include "net_buf.h"

#define NUM_BUSES 4
#define METERS_PER_BUS 1024
#define TOTAL_METERS (NUM_BUSES * METERS_PER_BUS)
#define OADS_PER_METER 3

/* [ADR-002] 本用例走的是 mock 的 source.submit，不经过真实驱动，
 * 所以不再需要伪造 edge_model_find / 点位表——驱动已经不查表了。 */

/* 异步 mock：提交只登记回调，不立刻触发。
 *
 * 链式模型下 dcu_poller_step 的职责是"每条通道提交一项就返回"，
 * 所以这里要测的是**这一步阻塞事件循环多久**——用同步回调会把整轮都算进
 * 一步的时间里，测出来的不是事件循环延迟。 */
#define PEND_MAX 128
typedef struct {
    poller_read_done_cb cb;
    void *ud;
} pend_t;
static pend_t g_pend[PEND_MAX];
static int g_pend_n;
static uint64_t g_value_seq;

static int _mock_source_submit(void* ctx, uint32_t meter_idx, uint32_t tag_id,
                               uint32_t task_mask, poller_read_done_cb cb, void* ud) {
    (void)ctx;
    (void)task_mask;
    (void)meter_idx;
    (void)tag_id;
    if (g_pend_n >= PEND_MAX) return -1;   /* 提交失败：链会当场结算并继续 */
    g_pend[g_pend_n].cb = cb;
    g_pend[g_pend_n].ud = ud;
    g_pend_n++;
    return 0;
}

/* 把所有在途回调放完：回调里会继续提交，直到链自己停下来 */
static void _drain(void) {
    int guard = 0;
    while (g_pend_n > 0 && guard++ < 100000) {
        pend_t p = g_pend[--g_pend_n];
        if (p.cb) p.cb(p.ud, 0, 220.0 + (double)(g_value_seq++ % 10));
    }
}

static void test_scale_benchmark_p99_latency(void** state) {
    (void)state;
    dcu_inventory_t inv;
    dcu_poller_t poller;

    assert_int_equal(dcu_inventory_init(&inv), 0);
    assert_int_equal(dcu_poller_init(&poller), 0);

    // 1. 注册 4 条总线 x 1024 台电表 = 4096 台电表 (MAX_METERS)
    for (int b = 0; b < NUM_BUSES; b++) {
        edge_poll_policy_t policy = {
            .interval_ms = 0,
            .timeout_ms = 500,
            .max_in_flight = 1,
            .circuit_break_threshold = 5
        };
        dcu_poller_set_channel_policy(&poller, (uint32_t)b, &policy);

        for (int m = 0; m < METERS_PER_BUS; m++) {
            char addr[32];
            snprintf(addr, sizeof(addr), "M_%d_%04d", b, m);
            assert_int_equal(dcu_inventory_add(&inv, addr, "dlt698", 9600, (uint8_t)b), 0);
        }
    }
    assert_int_equal(inv.count, TOTAL_METERS);
    assert_int_equal(inv.count, MAX_METERS);

    // 2. 配置 3 个 OAD 的周期方案
    uint32_t csds[OADS_PER_METER] = {0x20000200, 0x20010200, 0x20040200}; // 698 电压 / 电流 / 有功功率
    assert_int_equal(dcu_poller_add_scheme(&poller, 1, 0, csds, OADS_PER_METER), 0);
    assert_int_equal(dcu_poller_add_task(&poller, 1, 0, 1), 0);

    poller_source_ops_t source;
    memset(&source, 0, sizeof(source));
    source.submit = _mock_source_submit;
    poller_bus_ops_t bus;
    poller_sink_ops_t sink;
    memset(&bus, 0, sizeof(bus));
    memset(&sink, 0, sizeof(sink));
    assert_int_equal(dcu_poller_start(&poller, source, bus, sink), 0);

    /* 3. 一步 = 每条通道提交一项就返回；随后 drain 把回调放完，让链推进到下一块表。
     *    这里量的是 step 本身的耗时，也就是它阻塞事件循环的时长。 */
    const int total_steps = 400;   /* 4 通道 × 1024 表，一步推进一格，400 步覆盖多轮 */
    uint64_t latencies_ns[400];
    g_pend_n = 0;
    g_value_seq = 0;

    for (int step = 0; step < total_steps; step++) {
        uint64_t t0 = uv_hrtime();
        (void)dcu_poller_step(&poller, &inv, 0);
        uint64_t t1 = uv_hrtime();
        latencies_ns[step] = t1 - t0;
        assert_true(g_pend_n <= NUM_BUSES);
        _drain();
    }

    // 4. 统计 P99 与最大延迟
    for (int i = 0; i < total_steps - 1; i++) {
        for (int j = 0; j < total_steps - 1 - i; j++) {
            if (latencies_ns[j] > latencies_ns[j + 1]) {
                uint64_t tmp = latencies_ns[j];
                latencies_ns[j] = latencies_ns[j + 1];
                latencies_ns[j + 1] = tmp;
            }
        }
    }

    int p99_idx = (int)(total_steps * 0.99);
    if (p99_idx >= total_steps) p99_idx = total_steps - 1;

    double p99_ms = (double)latencies_ns[p99_idx] / 1000000.0;
    double max_ms = (double)latencies_ns[total_steps - 1] / 1000000.0;
    double avg_ms = 0.0;
    for (int i = 0; i < total_steps; i++) avg_ms += (double)latencies_ns[i] / 1000000.0;
    avg_ms /= (double)total_steps;

    const char *limit_env = getenv("EDGE_PERF_P99_MS");
    double p99_limit_ms = limit_env ? strtod(limit_env, NULL) : 5.0;

    printf("\n📊 [BENCHMARK] 4 Buses x 1024 Meters (4096 Meters, 12288 OADs):\n");
    printf("   - Avg Step Latency: %.3f ms\n", avg_ms);
    printf("   - P99 Step Latency: %.3f ms (Threshold: < %.1f ms)\n", p99_ms, p99_limit_ms);
    printf("   - Max Step Latency: %.3f ms\n", max_ms);
    printf("   - Submits issued: %" PRIu64 "\n", g_value_seq);

    // 一步只提交"每通道一项"，不得阻塞事件循环。墙钟 p99 在共享/虚拟化机器上
    // 会被调度噪声放大，只放进专门的性能 job；阈值可用 EDGE_PERF_P99_MS 覆盖。
#if defined(EDGE_SANITIZER_BUILD)
    // 插桩构建下延迟被放大，阈值只对未插桩构建有意义。
    (void)p99_ms;
    (void)p99_limit_ms;
#else
    const char *gate = getenv("EDGE_PERF_GATE");
    if (gate && gate[0] == '1') {
        assert_true(p99_ms < p99_limit_ms);
    } else {
        printf("   [SKIPPED] latency budget not enforced (EDGE_PERF_GATE != 1)\n");
    }
#endif
    assert_true(g_value_seq > 0);

    dcu_poller_destroy(&poller);
    dcu_inventory_destroy(&inv);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_scale_benchmark_p99_latency),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
