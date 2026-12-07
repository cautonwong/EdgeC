/**
 * @file test_acq.c
 * @brief Acquisition scheduler: due times, one-shot, remove, rearm.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "edge_acq.h"

typedef struct {
    int runs;
    uint32_t last_id;
    uint64_t last_now;
} acq_env_t;

static void on_task(void *ctx, uint32_t task_id, uint64_t now_ms) {
    acq_env_t *env = (acq_env_t *)ctx;
    env->runs++;
    env->last_id = task_id;
    env->last_now = now_ms;
}

static void test_due_and_one_shot(void **state) {
    (void)state;
    void *storage = malloc(edge_acq_storage_size());
    assert_non_null(storage);
    edge_acq_t *acq = edge_acq_init_in(storage, edge_acq_storage_size());
    assert_non_null(acq);
    acq_env_t env = {0};
    assert_int_equal(edge_acq_add(acq, 1, 100, 0, on_task, &env), 0);
    assert_int_equal(edge_acq_add(acq, 2, 0, 0, on_task, &env), 0);
    /* One-shot is due at its add time; the periodic task at now + period. */
    assert_int_equal(edge_acq_tick(acq, 0), 1);
    assert_int_equal(edge_acq_tick(acq, 99), 0);
    assert_int_equal(edge_acq_tick(acq, 100), 1); /* periodic only; one-shot consumed */
    assert_int_equal(env.runs, 2);
    assert_int_equal(edge_acq_tick(acq, 200), 1); /* periodic only; one-shot consumed */
    /* A callback reschedules itself explicitly. */
    assert_int_equal(edge_acq_rearm(acq, 1, 250), 0);
    assert_int_equal(edge_acq_tick(acq, 349), 0);
    assert_int_equal(edge_acq_tick(acq, 350), 1);
    assert_int_equal(edge_acq_remove(acq, 1), 0);
    assert_int_equal(edge_acq_remove(acq, 1), -1);
    assert_int_equal(edge_acq_tick(acq, 1000), 0);
    assert_int_equal(edge_acq_add(acq, 1, 10, 1000, on_task, &env), 0);
    assert_int_equal(edge_acq_add(acq, 1, 10, 1000, on_task, &env), -1); /* duplicate id */
    free(storage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_due_and_one_shot),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
