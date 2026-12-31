/**
 * @file test_event_ring.c
 * @brief SOE ring: monotonic seq, overflow counter, store port.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "edge_event_ring.h"

typedef struct {
    int stored;
    uint64_t last_seq;
    int fail_rc;
} store_env_t;

static int fake_store(void *ctx, const edge_soe_event_t *event) {
    store_env_t *env = (store_env_t *)ctx;
    if (env->fail_rc != 0) {
        return env->fail_rc;
    }
    env->stored++;
    env->last_seq = event->seq;
    return 0;
}

static edge_event_ring_t *make_ring(uint32_t capacity, store_env_t *env) {
    void *storage = malloc(edge_event_ring_storage_size());
    assert_non_null(storage);
    edge_event_ring_config_t cfg = {
        .capacity = capacity,
        .store = {.store = fake_store, .ctx = env},
    };
    edge_event_ring_t *ring = edge_event_ring_init_in(storage, edge_event_ring_storage_size(), &cfg);
    assert_non_null(ring);
    return ring;
}

static edge_soe_event_t ev(uint64_t seq, uint32_t point) {
    edge_soe_event_t e = {.seq = seq, .point_id = point, .new_val = 1};
    return e;
}

static void test_monotonic_and_replay(void **state) {
    (void)state;
    store_env_t env = {0};
    edge_event_ring_t *ring = make_ring(4, &env);
    edge_soe_event_t e = ev(10, 1);
    assert_int_equal(edge_event_ring_push(ring, &e), 0);
    e = ev(10, 1);
    assert_int_equal(edge_event_ring_push(ring, &e), -1);
    e = ev(9, 1);
    assert_int_equal(edge_event_ring_push(ring, &e), -1);
    e = ev(11, 1);
    assert_int_equal(edge_event_ring_push(ring, &e), 0);
    assert_int_equal(edge_event_ring_size(ring), 2u);
    assert_int_equal(env.stored, 2);
    free(ring);
}

static void test_overflow_is_explicit(void **state) {
    (void)state;
    store_env_t env = {0};
    edge_event_ring_t *ring = make_ring(2, &env);
    for (uint64_t seq = 1; seq <= 5; seq++) {
        edge_soe_event_t e = ev(seq, 1);
        assert_int_equal(edge_event_ring_push(ring, &e), 0);
    }
    assert_int_equal(edge_event_ring_size(ring), 2u);
    assert_int_equal(edge_event_ring_overflow_count(ring), 3u);
    edge_soe_event_t out = {0};
    assert_int_equal(edge_event_ring_pop(ring, &out), 0);
    assert_int_equal(out.seq, 4u); /* oldest dropped, newest kept */
    assert_int_equal(edge_event_ring_pop(ring, &out), 0);
    assert_int_equal(out.seq, 5u);
    assert_int_equal(edge_event_ring_pop(ring, &out), 1);
    free(ring);
}


static void test_store_error_is_propagated_and_counted(void **state) {
    (void)state;
    store_env_t env = {0};
    edge_event_ring_t *ring = make_ring(2, &env);
    edge_soe_event_t e = ev(1, 1);

    env.fail_rc = -5;
    assert_int_equal(edge_event_ring_push(ring, &e), -5);
    assert_int_equal(edge_event_ring_size(ring), 0u);
    assert_int_equal(edge_event_ring_overflow_count(ring), 0u);
    assert_int_equal(edge_event_ring_store_error_count(ring), 1u);
    assert_int_equal(env.stored, 0);

    /* The failed sequence was never committed, so retrying the same seq is
     * accepted once the store recovers. */
    env.fail_rc = 0;
    assert_int_equal(edge_event_ring_push(ring, &e), 0);
    assert_int_equal(edge_event_ring_size(ring), 1u);
    assert_int_equal(edge_event_ring_store_error_count(ring), 1u);
    assert_int_equal(env.stored, 1);
    assert_int_equal(env.last_seq, 1u);

    /* A full ring must not evict the oldest record when the store fails. */
    store_env_t env2 = {0};
    edge_event_ring_t *ring2 = make_ring(1, &env2);
    edge_soe_event_t a = ev(1, 1);
    edge_soe_event_t b = ev(2, 2);
    assert_int_equal(edge_event_ring_push(ring2, &a), 0);
    env2.fail_rc = -13;
    assert_int_equal(edge_event_ring_push(ring2, &b), -13);
    assert_int_equal(edge_event_ring_size(ring2), 1u);
    assert_int_equal(edge_event_ring_overflow_count(ring2), 0u);
    edge_soe_event_t out = {0};
    assert_int_equal(edge_event_ring_pop(ring2, &out), 0);
    assert_int_equal(out.seq, 1u);
    free(ring);
    free(ring2);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_monotonic_and_replay),
        cmocka_unit_test(test_overflow_is_explicit),
        cmocka_unit_test(test_store_error_is_propagated_and_counted),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
