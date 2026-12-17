#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "driver_manager.h"

static edge_driver_t mock_protocol = {
    .name = "MOCK_V3",
    .ctx_size = 16,
};

typedef struct {
    driver_manager_t* mgr;
    driver_manager_storage_t mgr_storage;
} test_state_t;

static int setup(void** state) {
    test_state_t* ts = calloc(1, sizeof(test_state_t));
    ts->mgr = driver_manager_create_in(&ts->mgr_storage);
    driver_manager_register(ts->mgr, &mock_protocol);
    *state = ts;
    return 0;
}

static int teardown(void** state) {
    test_state_t* ts = *state;
    driver_manager_destroy(ts->mgr);
    free(ts);
    return 0;
}

static void test_driver_instance_lifecycle(void** state) {
    test_state_t* ts = *state;
    edge_driver_ctx_t* ctx = driver_instance_create(ts->mgr, "MOCK_V3", 101);
    assert_non_null(ctx);
    assert_ptr_equal(ctx->driver, &mock_protocol);
    assert_non_null(ctx->priv);
    assert_int_equal(ctx->device_id, 101);

    driver_instance_destroy(ctx, "MOCK_V3");
}

static void test_driver_instance_invalid(void** state) {
    test_state_t* ts = *state;
    edge_driver_ctx_t* ctx = driver_instance_create(ts->mgr, "UNKNOWN_PROTO", 999);
    assert_null(ctx);
}

/* ModbusTCP 的 ctx_size 只有 sizeof(uint16_t)：必须走 128 槽小会话池。
 * 40 个实例能同时存活，证明没有落入 32 个 16 KiB 有状态槽。 */
static void test_small_sessions_use_stateless_pool(void** state) {
    test_state_t* ts = *state;
    assert_int_equal(modbus_tcp_driver_register(ts->mgr), 0);

    edge_driver_ctx_t* instances[40];
    for (int i = 0; i < 40; i++) {
        instances[i] = driver_instance_create(ts->mgr, "ModbusTCP", (uint32_t)(1000 + i));
        assert_non_null(instances[i]);
        assert_non_null(instances[i]->priv); /* 小会话仍有跨请求 TID 状态 */
    }
    for (int i = 0; i < 40; i++) driver_instance_destroy(instances[i], "ModbusTCP");

    /* 槽位已归还：还能继续创建 */
    edge_driver_ctx_t* again = driver_instance_create(ts->mgr, "ModbusTCP", 2000);
    assert_non_null(again);
    driver_instance_destroy(again, "ModbusTCP");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_driver_instance_lifecycle),
        cmocka_unit_test(test_driver_instance_invalid),
        cmocka_unit_test(test_small_sessions_use_stateless_pool),
    };
    return cmocka_run_group_tests(tests, setup, teardown);
}
