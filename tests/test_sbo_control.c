/**
 * @file test_sbo_control.c
 * @brief SBO invariants: reject OPERATE without/after SELECT, token, expiry.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "edge_sbo.h"

typedef struct {
    uint64_t now;
    int audits;
    int last_result;
    int clock_reads;
} sbo_env_t;

static uint64_t fake_now(void *ctx) {
    sbo_env_t *env = (sbo_env_t *)ctx;
    env->clock_reads++;
    return env->now;
}

static void fake_audit(void *ctx, uint16_t switch_id, edge_sbo_op_t op, uint32_t token,
                       int result) {
    sbo_env_t *env = (sbo_env_t *)ctx;
    (void)switch_id;
    (void)op;
    (void)token;
    env->audits++;
    env->last_result = result;
}

static edge_sbo_t *make_sbo(sbo_env_t *env) {
    void *storage = malloc(edge_sbo_storage_size());
    assert_non_null(storage);
    edge_sbo_config_t cfg = {
        .select_ttl_ms = 500,
        .now_ms = fake_now,
        .now_ctx = env,
        .audit = fake_audit,
        .audit_ctx = env,
    };
    edge_sbo_t *sbo = edge_sbo_init_in(storage, edge_sbo_storage_size(), &cfg);
    assert_non_null(sbo);
    return sbo;
}

static void test_operate_requires_select(void **state) {
    (void)state;
    sbo_env_t env = {.now = 1000};
    edge_sbo_t *sbo = make_sbo(&env);
    assert_int_equal(edge_sbo_operate(sbo, 0, 1, 7), EDGE_SBO_ERR_NO_SELECT);
    assert_int_equal(edge_sbo_select(sbo, 0, 1, 7), EDGE_SBO_OK);
    assert_true(edge_sbo_selected(sbo, 0));
    /* Second select on the same switch is busy, even with another token. */
    assert_int_equal(edge_sbo_select(sbo, 0, 1, 8), EDGE_SBO_ERR_BUSY);
    assert_int_equal(edge_sbo_operate(sbo, 0, 1, 8), EDGE_SBO_ERR_TOKEN);
    assert_int_equal(edge_sbo_operate(sbo, 0, 1, 7), EDGE_SBO_OK);
    assert_false(edge_sbo_selected(sbo, 0));
    /* SELECT is consumed: a second OPERATE fails closed. */
    assert_int_equal(edge_sbo_operate(sbo, 0, 1, 7), EDGE_SBO_ERR_NO_SELECT);
    assert_true(env.audits >= 5);
    free(sbo);
}

static void test_select_expiry_is_monotonic(void **state) {
    (void)state;
    sbo_env_t env = {.now = 10};
    edge_sbo_t *sbo = make_sbo(&env);
    assert_int_equal(edge_sbo_select(sbo, 3, 0, 42), EDGE_SBO_OK);
    env.now = 10 + 500; /* exactly at the deadline: still selectable */
    assert_true(edge_sbo_selected(sbo, 3));
    env.now = 10 + 501;
    assert_false(edge_sbo_selected(sbo, 3));
    assert_int_equal(edge_sbo_operate(sbo, 3, 0, 42), EDGE_SBO_ERR_EXPIRED);
    free(sbo);
}

static void test_cancel_and_target_mismatch(void **state) {
    (void)state;
    sbo_env_t env = {.now = 0};
    edge_sbo_t *sbo = make_sbo(&env);
    assert_int_equal(edge_sbo_select(sbo, 5, 1, 1), EDGE_SBO_OK);
    assert_int_equal(edge_sbo_operate(sbo, 5, 0, 1), EDGE_SBO_ERR_ARG);
    assert_int_equal(edge_sbo_cancel(sbo, 5, 1), EDGE_SBO_OK);
    assert_int_equal(edge_sbo_cancel(sbo, 5, 1), EDGE_SBO_ERR_NO_SELECT);
    free(sbo);
}

static void test_init_rejects_bad_ttl(void **state) {
    (void)state;
    sbo_env_t env = {.now = 1};
    void *storage = malloc(edge_sbo_storage_size());
    assert_non_null(storage);
    edge_sbo_config_t cfg = {.select_ttl_ms = 0, .now_ms = fake_now, .now_ctx = &env};
    assert_null(edge_sbo_init_in(storage, edge_sbo_storage_size(), &cfg));
    cfg.select_ttl_ms = (uint32_t)INT32_MAX + 1u;
    assert_null(edge_sbo_init_in(storage, edge_sbo_storage_size(), &cfg));
    cfg.select_ttl_ms = (uint32_t)INT32_MAX;
    assert_non_null(edge_sbo_init_in(storage, edge_sbo_storage_size(), &cfg));
    free(storage);
}

static void test_cancel_expired_select(void **state) {
    (void)state;
    sbo_env_t env = {.now = 10};
    edge_sbo_t *sbo = make_sbo(&env);
    assert_int_equal(edge_sbo_select(sbo, 1, 1, 3), EDGE_SBO_OK);
    env.now = 10 + 501;
    assert_int_equal(edge_sbo_cancel(sbo, 1, 3), EDGE_SBO_ERR_EXPIRED);
    assert_false(edge_sbo_selected(sbo, 1));
    free(sbo);
}


static void test_single_clock_read_per_operation(void **state) {
    (void)state;
    sbo_env_t env = {.now = 1000};
    edge_sbo_t *sbo = make_sbo(&env);

    assert_int_equal(edge_sbo_select(sbo, 2, 1, 9), EDGE_SBO_OK);
    assert_int_equal(env.clock_reads, 1);
    assert_int_equal(edge_sbo_selected(sbo, 2), true);
    assert_int_equal(env.clock_reads, 2);
    assert_int_equal(edge_sbo_select(sbo, 2, 1, 10), EDGE_SBO_ERR_BUSY);
    assert_int_equal(env.clock_reads, 3);
    assert_int_equal(edge_sbo_operate(sbo, 2, 1, 9), EDGE_SBO_OK);
    assert_int_equal(env.clock_reads, 4);
    assert_int_equal(edge_sbo_select(sbo, 2, 1, 11), EDGE_SBO_OK);
    assert_int_equal(env.clock_reads, 5);
    assert_int_equal(edge_sbo_cancel(sbo, 2, 11), EDGE_SBO_OK);
    assert_int_equal(env.clock_reads, 6);
    free(sbo);
}

static void test_uint64_expiry_does_not_wrap(void **state) {
    (void)state;
    sbo_env_t env = {.now = 0x100000000ULL + 10ULL};
    edge_sbo_t *sbo = make_sbo(&env);
    assert_int_equal(edge_sbo_select(sbo, 4, 1, 77), EDGE_SBO_OK);
    env.now += 500;
    assert_true(edge_sbo_selected(sbo, 4));
    env.now += 1;
    assert_false(edge_sbo_selected(sbo, 4));
    assert_int_equal(edge_sbo_operate(sbo, 4, 1, 77), EDGE_SBO_ERR_EXPIRED);
    free(sbo);
}

static void test_cancel_checks_live_and_token(void **state) {
    (void)state;
    sbo_env_t env = {.now = 10};
    edge_sbo_t *sbo = make_sbo(&env);
    assert_int_equal(edge_sbo_select(sbo, 6, 1, 5), EDGE_SBO_OK);
    assert_int_equal(edge_sbo_cancel(sbo, 6, 6), EDGE_SBO_ERR_TOKEN);
    assert_true(edge_sbo_selected(sbo, 6));
    env.now = 10 + 501;
    assert_int_equal(edge_sbo_cancel(sbo, 6, 5), EDGE_SBO_ERR_EXPIRED);
    assert_false(edge_sbo_selected(sbo, 6));
    free(sbo);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_operate_requires_select),
        cmocka_unit_test(test_select_expiry_is_monotonic),
        cmocka_unit_test(test_cancel_and_target_mismatch),
        cmocka_unit_test(test_init_rejects_bad_ttl),
        cmocka_unit_test(test_cancel_expired_select),
        cmocka_unit_test(test_single_clock_read_per_operation),
        cmocka_unit_test(test_uint64_expiry_does_not_wrap),
        cmocka_unit_test(test_cancel_checks_live_and_token),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
