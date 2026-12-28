#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <uv.h>

#include "edge_params.h"
#include "edge_params_sqlite_adapter.h"
#include "sqlite_service.h"

static const edge_param_info_t k_params[] = {
    {
        .id = 0,
        .name = "voltage_a",
        .type = PARAM_TYPE_FLOAT,
        .def_val = {.f = 220.0},
        .min = 200.0,
        .max = 240.0,
    },
};

static void pump(uv_loop_t *loop) {
    for (int i = 0; i < 20; i++) uv_run(loop, UV_RUN_NOWAIT);
}

static void test_null_float_keeps_declared_default(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    sqlite_config_t cfg = {.db_path = ":memory:", .strategy = STRATEGY_LITE};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);

    edge_params_store_t store = edge_params_sqlite_store(db);
    edge_params_storage_t storage;
    edge_params_t *params = edge_params_create_in(&storage, &store, NULL);
    assert_non_null(params);
    assert_int_equal(store.insert_default_int(store.ctx, "voltage_a", 999), 0);

    edge_params_register_metadata(params, k_params, 1);
    pump(&loop);
    assert_float_equal(edge_params_get_float(params, 0), 220.0f, 0.001);
    edge_params_destroy(params);

    sqlite_svc_destroy(db);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

static void test_params_roundtrip_through_store(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    sqlite_config_t cfg = {.db_path = ":memory:", .strategy = STRATEGY_LITE};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);

    edge_params_store_t store = edge_params_sqlite_store(db);
    edge_params_storage_t storage;
    edge_params_t *params = edge_params_create_in(&storage, &store, NULL);
    assert_non_null(params);
    edge_params_register_metadata(params, k_params, 1);
    pump(&loop);
    assert_float_equal(edge_params_get_float(params, 0), 220.0f, 0.001);
    assert_int_equal(edge_param_set_float(params, "voltage_a", 231.0), EDGE_OK);
    pump(&loop);
    assert_float_equal(edge_params_get_float(params, 0), 231.0f, 0.001);
    edge_params_destroy(params);

    edge_params_storage_t reloaded_storage;
    edge_params_t *reloaded = edge_params_create_in(&reloaded_storage, &store, NULL);
    assert_non_null(reloaded);
    edge_params_register_metadata(reloaded, k_params, 1);
    pump(&loop);
    assert_float_equal(edge_params_get_float(reloaded, 0), 231.0f, 0.001);
    edge_params_destroy(reloaded);

    sqlite_svc_destroy(db);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

static void test_rejects_non_contiguous_ids(void **state) {
    (void)state;
    edge_params_storage_t storage;
    edge_params_t *params = edge_params_create_in(&storage, NULL, NULL);
    assert_non_null(params);

    edge_param_info_t bad[] = {
        {.name = "bad", .type = PARAM_TYPE_FLOAT, .def_val = {.f = 1.0}, .id = 1},
    };
    edge_params_register_metadata(params, bad, 1);
    /* 注册被拒绝后，按名字查询必须回落到调用方给的默认值。 */
    assert_float_equal(edge_param_get_float(params, "bad", 123.0), 123.0, 0.001);
    edge_params_destroy(params);
}

static void test_params_instances_are_isolated(void **state) {
    (void)state;
    edge_params_storage_t storage_a;
    edge_params_storage_t storage_b;
    edge_params_t *a = edge_params_create_in(&storage_a, NULL, NULL);
    edge_params_t *b = edge_params_create_in(&storage_b, NULL, NULL);
    assert_non_null(a);
    assert_non_null(b);

    edge_params_register_metadata(a, k_params, 1);
    edge_params_register_metadata(b, k_params, 1);
    assert_int_equal(edge_param_set_float(a, "voltage_a", 231.0), EDGE_OK);
    assert_float_equal(edge_params_get_float(a, 0), 231.0f, 0.001);
    assert_float_equal(edge_params_get_float(b, 0), 220.0f, 0.001);

    edge_params_destroy(a);
    assert_float_equal(edge_params_get_float(b, 0), 220.0f, 0.001);
    edge_params_destroy(b);
}

/* NaN/Inf must be rejected, not cached/persisted: NaN makes every
 * range and step comparison false, so without an isfinite guard it
 * sails through (and the old integer cast of steps was UB). */
static void test_set_float_rejects_non_finite_and_off_step(void **state) {
    (void)state;
    static const edge_param_info_t params[] = {
        {
            .id = 0,
            .name = "setpoint",
            .type = PARAM_TYPE_FLOAT,
            .def_val = {.f = 10.0},
            .min = 0.0,
            .max = 100.0,
            .increment = 0.5,
        },
    };
    edge_params_storage_t storage;
    edge_params_t *ctx = edge_params_create_in(&storage, NULL, NULL);
    assert_non_null(ctx);
    edge_params_register_metadata(ctx, params, 1);

    assert_int_equal(edge_param_set_float(ctx, "setpoint", NAN),
                     EDGE_ERR_INVALID_PARAM);
    assert_int_equal(edge_param_set_float(ctx, "setpoint", INFINITY),
                     EDGE_ERR_INVALID_PARAM);
    assert_int_equal(edge_param_set_float(ctx, "setpoint", -INFINITY),
                     EDGE_ERR_INVALID_PARAM);
    assert_float_equal(edge_params_get_float(ctx, 0), 10.0f, 0.001);

    /* Step validation still works in both directions. */
    assert_int_equal(edge_param_set_float(ctx, "setpoint", 10.3),
                     EDGE_ERR_INVALID_PARAM);
    assert_int_equal(edge_param_set_float(ctx, "setpoint", 10.5), EDGE_OK);
    assert_float_equal(edge_params_get_float(ctx, 0), 10.5f, 0.001);
    edge_params_destroy(ctx);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_params_roundtrip_through_store),
        cmocka_unit_test(test_null_float_keeps_declared_default),
        cmocka_unit_test(test_rejects_non_contiguous_ids),
        cmocka_unit_test(test_params_instances_are_isolated),
        cmocka_unit_test(test_set_float_rejects_non_finite_and_off_step),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
