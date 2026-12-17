#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "edge_guard.h"

// Mock 契约元数据
static const edge_tag_meta_t mock_meta = {
    .id = 5001, .name = "CRITICAL_VALVE_CONTROL", .min = 0.0, .max = 100.0, .unit = "%"};
/* 独立 tag：每个用例使用自己的引擎实例，互不清空对方的采样。 */
static const edge_tag_meta_t mock_meta_rate = {
    .id = 5002, .name = "CRITICAL_VALVE_RATE", .min = 0.0, .max = 100.0, .unit = "%"};

static const edge_tag_meta_t *mock_meta_lookup(uint32_t id) {
    if (id == 5001) return &mock_meta;
    if (id == 5002) return &mock_meta_rate;
    return NULL;
}

static void test_dpi_range_protection(void** state) {
    (void)state;
    edge_guard_dpi_storage_t storage;
    dpi_engine_t *engine = dpi_engine_create_in(&storage);
    assert_non_null(engine);
    assert_int_equal(dpi_engine_set_meta_lookup(engine, mock_meta_lookup), 0);

    // 1. 合法范围内写入 (50%)
    cmd_msg_t* cmd_ok = calloc(1, sizeof(cmd_msg_t));
    cmd_msg_init_write(cmd_ok, 5001, 50.0, ARBITER_PRIO_NORMAL);
    assert_int_equal(dpi_validate_command(engine, cmd_ok), DPI_PASS);
    free(cmd_ok);

    // 2. 超出上限写入 (150%)
    cmd_msg_t* cmd_bad = calloc(1, sizeof(cmd_msg_t));
    cmd_msg_init_write(cmd_bad, 5001, 150.0, ARBITER_PRIO_NORMAL);
    assert_int_equal(dpi_validate_command(engine, cmd_bad), DPI_BLOCK_RANGE);
    free(cmd_bad);

    dpi_engine_destroy(engine);
}

static void test_dpi_rate_of_change(void** state) {
    (void)state;
    edge_guard_dpi_storage_t storage;
    dpi_engine_t *engine = dpi_engine_create_in(&storage);
    assert_non_null(engine);
    assert_int_equal(dpi_engine_set_meta_lookup(engine, mock_meta_lookup), 0);

    // 第一次写入 10%
    assert_int_equal(dpi_validate_telemetry(engine, 5002, 10.0), DPI_PASS);

    // 我们需要模拟时间流逝。由于 dpi_validate_telemetry 内部使用 uv_now()，
    // 我们无法直接控制它。但我们可以等待 10ms。
    // 但是 10ms 内跳变 80% 依然是巨大的变化率 (8000%/s)
    usleep(10000);

    // 立即写入 90% (瞬间跳变 80%，超过 50%/s 的默认逻辑阈值)
    assert_int_equal(dpi_validate_telemetry(engine, 5002, 90.0), DPI_BLOCK_RATE);

    dpi_engine_destroy(engine);
}

static void test_dpi_two_instances_are_isolated(void** state) {
    (void)state;
    edge_guard_dpi_storage_t storage_a;
    edge_guard_dpi_storage_t storage_b;
    dpi_engine_t *a = dpi_engine_create_in(&storage_a);
    dpi_engine_t *b = dpi_engine_create_in(&storage_b);
    assert_non_null(a);
    assert_non_null(b);
    assert_int_equal(dpi_engine_set_meta_lookup(a, mock_meta_lookup), 0);

    // A 有契约约束，B 没有：同一越界值在 A 拒绝、在 B 放行。
    assert_int_equal(dpi_validate_telemetry(a, 5001, 150.0), DPI_BLOCK_RANGE);
    assert_int_equal(dpi_validate_telemetry(b, 5001, 150.0), DPI_PASS);

    // 采样状态也不共享：A 的第一次采样后立刻大跳变被限速，B 不受影响。
    assert_int_equal(dpi_validate_telemetry(a, 5002, 10.0), DPI_PASS);
    assert_int_equal(dpi_validate_telemetry(b, 5002, 90.0), DPI_PASS);
    usleep(10000);
    assert_int_equal(dpi_validate_telemetry(a, 5002, 90.0), DPI_BLOCK_RATE);
    assert_int_equal(dpi_validate_telemetry(b, 5002, 95.0), DPI_PASS);

    dpi_engine_destroy(a);
    dpi_engine_destroy(b);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_dpi_range_protection),
        cmocka_unit_test(test_dpi_rate_of_change),
        cmocka_unit_test(test_dpi_two_instances_are_isolated),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
