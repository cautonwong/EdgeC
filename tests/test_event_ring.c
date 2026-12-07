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
} store_env_t;

static int fake_store(void *ctx, const edge_soe_event_t *event) {
    store_env_t *env = (store_env_t *)ctx;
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

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_monotonic_and_replay),
        cmocka_unit_test(test_overflow_is_explicit),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
