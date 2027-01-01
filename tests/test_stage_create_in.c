/*
 * #412: caller-allocated standard stage constructors (pipeline_stage_storage_t).
 *
 * Covers construction/ownership, NULL storage rejection, behavior equivalence
 * against the engine-arena constructors, and storage reuse after detach.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "stream_engine.h"

static stream_engine_storage_t g_engine_storage;
static stream_engine_t *g_engine;
static uint32_t g_next_trigger = 1000;

typedef struct {
    double last_val;
    int calls;
} _capture_state_t;

static stage_ret_t _capture_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    _capture_state_t *c = s->priv_state;
    c->last_val = ev->payload.val.f;
    c->calls++;
    return STAGE_OK;
}

static int _dummy_control(void *ctx, int bus_id, uint32_t tag_id, double value, const char *proto) {
    (void)ctx; (void)bus_id; (void)tag_id; (void)value; (void)proto;
    return 0;
}

static void test_create_in_constructs_all_eleven(void **state) {
    (void)state;
    static pipeline_stage_storage_t storages[11];
    stream_control_ops_t ops = {.ctx = NULL, .submit_control = _dummy_control};
    const char *expected_names[11] = {
        "filter", "filter_range", "transform", "ema", "clamp", "peak_shave",
        "accumulate", "freeze", "time_guard", "reflex", "rbe"
    };
    pipeline_stage_t *s[11];

    s[0] = stage_filter_create_in(&storages[0], 42);
    s[1] = stage_filter_range_create_in(&storages[1], -1.0, 1.0);
    s[2] = stage_transform_create_in(&storages[2], 2.0, 1.0);
    s[3] = stage_ema_create_in(&storages[3], 0.5);
    s[4] = stage_clamp_create_in(&storages[4], 0.0, 10.0);
    s[5] = stage_peak_shaving_create_in(&storages[5], 5000.0, 2001);
    s[6] = stage_accumulate_create_in(&storages[6]);
    s[7] = stage_periodic_freeze_create_in(&storages[7], 7);
    s[8] = stage_time_guard_create_in(&storages[8]);
    s[9] = stage_reflex_logic_create_in(&storages[9], ops, 0, "modbus", 99, 1.0, true, 2.0);
    s[10] = stage_rbe_create_in(&storages[10], 10.0);

    for (int i = 0; i < 11; i++) {
        assert_non_null(s[i]);
        assert_ptr_equal((void *)s[i], (void *)&storages[i]);
        assert_true(s[i]->node_pooled);
        assert_non_null(s[i]->process);
        assert_string_equal(s[i]->name, expected_names[i]);
    }
}

static void test_create_in_null_storage_returns_null(void **state) {
    (void)state;
    stream_control_ops_t ops = {.ctx = NULL, .submit_control = _dummy_control};

    assert_null(stage_filter_create_in(NULL, 42));
    assert_null(stage_filter_range_create_in(NULL, -1.0, 1.0));
    assert_null(stage_transform_create_in(NULL, 2.0, 1.0));
    assert_null(stage_ema_create_in(NULL, 0.5));
    assert_null(stage_clamp_create_in(NULL, 0.0, 10.0));
    assert_null(stage_peak_shaving_create_in(NULL, 5000.0, 2001));
    assert_null(stage_accumulate_create_in(NULL));
    assert_null(stage_periodic_freeze_create_in(NULL, 7));
    assert_null(stage_time_guard_create_in(NULL));
    assert_null(stage_reflex_logic_create_in(NULL, ops, 0, "modbus", 99, 1.0, true, 2.0));
    assert_null(stage_rbe_create_in(NULL, 10.0));
}

/* Feed the same scalar sequence through an arena stage and a caller-storage
 * stage attached to two independent pipelines, and compare outputs + stats. */
static void _assert_stage_equivalent(pipeline_stage_t *arena_stage,
                                     pipeline_stage_t *caller_stage,
                                     const double *inputs, int count) {
    uint32_t tag_a = g_next_trigger++;
    uint32_t tag_b = g_next_trigger++;
    char id_a[32], id_b[32];
    snprintf(id_a, sizeof(id_a), "eq_a_%u", tag_a);
    snprintf(id_b, sizeof(id_b), "eq_b_%u", tag_b);

    pipeline_t *pa = stream_engine_add_pipeline(g_engine, id_a, tag_a);
    pipeline_t *pb = stream_engine_add_pipeline(g_engine, id_b, tag_b);
    assert_non_null(pa);
    assert_non_null(pb);

    _capture_state_t cap_a = {0}, cap_b = {0};
    assert_non_null(pipeline_add_stage_node(pa, arena_stage));
    assert_non_null(pipeline_add_stage(pa, "capture", _capture_proc, &cap_a, NULL, NULL, NULL));
    assert_non_null(pipeline_add_stage_node(pb, caller_stage));
    assert_non_null(pipeline_add_stage(pb, "capture", _capture_proc, &cap_b, NULL, NULL, NULL));

    for (int i = 0; i < count; i++) {
        pipe_msg_t msg_a = {0};
        msg_a.type = PIPEMSG_TYPE_SCALAR;
        msg_a.tag_id = tag_a;
        msg_a.payload.val.f = inputs[i];
        stream_engine_push(g_engine, &msg_a);

        pipe_msg_t msg_b = {0};
        msg_b.type = PIPEMSG_TYPE_SCALAR;
        msg_b.tag_id = tag_b;
        msg_b.payload.val.f = inputs[i];
        stream_engine_push(g_engine, &msg_b);

        assert_float_equal(cap_a.last_val, cap_b.last_val, 1e-9);
        assert_int_equal(cap_a.calls, cap_b.calls);
        assert_int_equal(arena_stage->total_events, caller_stage->total_events);
        assert_int_equal(arena_stage->health, caller_stage->health);
    }
    assert_int_equal(cap_a.calls, cap_b.calls);
    assert_int_equal(arena_stage->total_events, caller_stage->total_events);
    assert_int_equal(arena_stage->health, caller_stage->health);
}

static void test_ema_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *arena = stage_ema_create(g_engine, 0.5);
    pipeline_stage_t *caller = stage_ema_create_in(&storage, 0.5);
    assert_non_null(arena);
    assert_non_null(caller);
    const double inputs[] = {100.0, 200.0, 200.0};
    _assert_stage_equivalent(arena, caller, inputs, 3);
}

static void test_clamp_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *arena = stage_clamp_create(g_engine, 0.0, 100.0);
    pipeline_stage_t *caller = stage_clamp_create_in(&storage, 0.0, 100.0);
    assert_non_null(arena);
    assert_non_null(caller);
    const double inputs[] = {-10.0, 50.5, 150.0};
    _assert_stage_equivalent(arena, caller, inputs, 3);
}

static void test_filter_range_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *arena = stage_filter_range_create(g_engine, 0.0, 10.0);
    pipeline_stage_t *caller = stage_filter_range_create_in(&storage, 0.0, 10.0);
    assert_non_null(arena);
    assert_non_null(caller);
    const double inputs[] = {5.0, -1.0, 20.0, 10.0};
    _assert_stage_equivalent(arena, caller, inputs, 4);
}

static void test_rbe_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *arena = stage_rbe_create(g_engine, 10.0);
    pipeline_stage_t *caller = stage_rbe_create_in(&storage, 10.0);
    assert_non_null(arena);
    assert_non_null(caller);
    const double inputs[] = {100.0, 105.0, 110.0, 104.0};
    _assert_stage_equivalent(arena, caller, inputs, 4);
}

static void test_accumulate_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *arena = stage_accumulate_create(g_engine);
    pipeline_stage_t *caller = stage_accumulate_create_in(&storage);
    assert_non_null(arena);
    assert_non_null(caller);
    const double inputs[] = {1.5, 2.25, 3.0};
    _assert_stage_equivalent(arena, caller, inputs, 3);
    assert_float_equal(*(double *)arena->priv_state, *(double *)caller->priv_state, 1e-9);
    assert_float_equal(*(double *)caller->priv_state, 6.75, 1e-9);
}

static void test_storage_reuse_after_detach_no_state_leak(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    uint32_t trig1 = g_next_trigger++;
    uint32_t trig2 = g_next_trigger++;

    pipeline_t *p1 = stream_engine_add_pipeline(g_engine, "reuse_ema", trig1);
    assert_non_null(p1);
    pipeline_stage_t *ema = stage_ema_create_in(&storage, 0.5);
    assert_non_null(ema);
    _capture_state_t cap1 = {0};
    assert_non_null(pipeline_add_stage_node(p1, ema));
    assert_non_null(pipeline_add_stage(p1, "capture", _capture_proc, &cap1, NULL, NULL, NULL));

    pipe_msg_t msg = {0};
    msg.type = PIPEMSG_TYPE_SCALAR;
    msg.tag_id = trig1;
    msg.payload.val.f = 100.0;
    stream_engine_push(g_engine, &msg);
    msg.payload.val.f = 200.0;
    stream_engine_push(g_engine, &msg);
    assert_float_equal(cap1.last_val, 150.0, 1e-9);

    /* Detach the caller-storage node; the engine must not free it. */
    assert_int_equal(stream_engine_clear_pipeline_stages(g_engine, "reuse_ema"), 0);

    /* Reconstruct a different stage in the same storage: no ema state leaks. */
    pipeline_stage_t *rbe = stage_rbe_create_in(&storage, 10.0);
    assert_non_null(rbe);
    assert_ptr_equal((void *)rbe, (void *)&storage);
    assert_true(rbe->node_pooled);
    assert_string_equal(rbe->name, "rbe");

    pipeline_t *p2 = stream_engine_add_pipeline(g_engine, "reuse_rbe", trig2);
    assert_non_null(p2);
    _capture_state_t cap2 = {0};
    assert_non_null(pipeline_add_stage_node(p2, rbe));
    assert_non_null(pipeline_add_stage(p2, "capture", _capture_proc, &cap2, NULL, NULL, NULL));

    /* A stale has_last=150 from the old ema state would drop 160 (diff 10 < 15);
     * a freshly initialized rbe passes its first value. */
    pipe_msg_t msg2 = {0};
    msg2.type = PIPEMSG_TYPE_SCALAR;
    msg2.tag_id = trig2;
    msg2.payload.val.f = 160.0;
    stream_engine_push(g_engine, &msg2);
    assert_int_equal(cap2.calls, 1);
    assert_float_equal(cap2.last_val, 160.0, 1e-9);
    assert_int_equal(rbe->total_events, 1);
}

int main(void) {
    g_engine = stream_engine_create_in(&g_engine_storage, NULL, NULL, NULL, NULL);
    if (!g_engine) return 1;
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_create_in_constructs_all_eleven),
        cmocka_unit_test(test_create_in_null_storage_returns_null),
        cmocka_unit_test(test_ema_equivalence),
        cmocka_unit_test(test_clamp_equivalence),
        cmocka_unit_test(test_filter_range_equivalence),
        cmocka_unit_test(test_rbe_equivalence),
        cmocka_unit_test(test_accumulate_equivalence),
        cmocka_unit_test(test_storage_reuse_after_detach_no_state_leak),
    };
    int rc = cmocka_run_group_tests(tests, NULL, NULL);
    stream_engine_destroy(g_engine);
    return rc;
}
