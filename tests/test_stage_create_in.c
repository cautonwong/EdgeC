/*
 * #412: caller-allocated standard stage constructors (pipeline_stage_storage_t).
 *
 * Covers construction/ownership, NULL storage rejection, behavior equivalence
 * against the engine-arena constructors, and storage reuse after detach.
 */
#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_battery_types.h"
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

/* --- Batch 2 (#412): algorithm stream_ring stages --- */

static void _assert_scalar_sequence_equivalent(pipeline_stage_t *legacy,
                                               pipeline_stage_t *caller,
                                               const double *inputs, int count) {
    for (int i = 0; i < count; i++) {
        pipe_msg_t msg_a = {0};
        pipe_msg_t msg_b = {0};
        msg_a.type = PIPEMSG_TYPE_SCALAR;
        msg_b.type = PIPEMSG_TYPE_SCALAR;
        msg_a.tag_id = 1001;
        msg_b.tag_id = 1001;
        msg_a.payload.val.f = inputs[i];
        msg_b.payload.val.f = inputs[i];
        msg_a.ts = (uint64_t)(i + 1) * (uint64_t)1000000;
        msg_b.ts = msg_a.ts;

        stage_ret_t ra = legacy->process(legacy, &msg_a);
        stage_ret_t rb = caller->process(caller, &msg_b);
        assert_int_equal(ra, rb);
        assert_int_equal(msg_a.tag_id, msg_b.tag_id);
        assert_float_equal(msg_a.payload.val.f, msg_b.payload.val.f, 1e-12);
    }
}

static void test_create_in_batch2_constructs_all_ten(void **state) {
    (void)state;
    static pipeline_stage_storage_t storages[10];
    static battery_limit_t limits = {.max_charge_pwr = 1000.0f, .max_discharge_pwr = 2000.0f};
    static edge_stage_def_t tf_def;
    memset(&tf_def, 0, sizeof(tf_def));
    tf_def.params.f1 = 1000.0;
    tf_def.params.f2 = 1.0;
    tf_def.params.f3 = 0.0;
    tf_def.params.u1 = 1;
    const double b[2] = {0.5, 0.5};
    const double a[2] = {1.0, 0.2};

    pipeline_stage_t *s[10];
    s[0] = stage_advanced_pid_create_in(&storages[0], 2.0, 0.5, 0.1, 10.0, -100.0, 100.0, 99);
    s[1] = stage_battery_guard_create_in(&storages[1], &limits);
    s[2] = stage_dsp_rms_create_in(&storages[2], 42);
    s[3] = stage_energy_integrator_create_in(&storages[3], 43);
    s[4] = stage_foc_core_create_in(&storages[4], 7001, 24.0, 0.0001, 2.0, 20.0);
    s[5] = stage_iir_filter_create_in(&storages[5], 1, b, a);
    s[6] = stage_kinematics_create_in(&storages[6], 8888, 0.4, 0.3);
    s[7] = stage_moving_average_create_in(&storages[7], 4);
    s[8] = stage_notch_filter_create_in(&storages[8], 60.0, 1000.0, 30.0, 1002);
    s[9] = stage_transfer_fn_create_in(&storages[9], &tf_def);

    const char *expected_names[10] = {
        "Advanced_PID", "batt_guard", "dsp_rms", "energy_integrator", "FOC_CORE",
        "IIR_Filter_1", "KINEMATICS_IK", "moving_average", "NOTCH_FILTER", "TF_S_to_Z"
    };
    for (int i = 0; i < 10; i++) {
        assert_non_null(s[i]);
        assert_ptr_equal((void *)s[i], (void *)&storages[i]);
        assert_true(s[i]->node_pooled);
        assert_non_null(s[i]->process);
        assert_string_equal(s[i]->name, expected_names[i]);
        assert_null(s[i]->cleanup_state);
        assert_null(s[i]->cleanup_cfg);
    }
    /* battery_guard copies limits into storage_cfg instead of owning the pointer. */
    assert_ptr_not_equal(s[1]->priv_cfg, (void *)&limits);
    const battery_limit_t *copied = s[1]->priv_cfg;
    assert_float_equal(copied->max_charge_pwr, 1000.0f, 1e-6);
    assert_float_equal(copied->max_discharge_pwr, 2000.0f, 1e-6);
}

static void test_create_in_batch2_null_storage_returns_null(void **state) {
    (void)state;
    battery_limit_t limits = {.max_charge_pwr = 1000.0f, .max_discharge_pwr = 2000.0f};
    static edge_stage_def_t tf_def;
    const double b[2] = {0.5, 0.5};
    const double a[2] = {1.0, 0.2};

    assert_null(stage_advanced_pid_create_in(NULL, 2.0, 0.5, 0.1, 10.0, -100.0, 100.0, 99));
    assert_null(stage_battery_guard_create_in(NULL, &limits));
    assert_null(stage_dsp_rms_create_in(NULL, 42));
    assert_null(stage_energy_integrator_create_in(NULL, 43));
    assert_null(stage_foc_core_create_in(NULL, 7001, 24.0, 0.0001, 2.0, 20.0));
    assert_null(stage_iir_filter_create_in(NULL, 1, b, a));
    assert_null(stage_kinematics_create_in(NULL, 8888, 0.4, 0.3));
    assert_null(stage_moving_average_create_in(NULL, 4));
    assert_null(stage_notch_filter_create_in(NULL, 60.0, 1000.0, 30.0, 1002));
    assert_null(stage_transfer_fn_create_in(NULL, &tf_def));
}

static void test_create_in_batch2_rejects_invalid_params(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    const double b[2] = {0.5, 0.5};
    const double a[2] = {1.0, 0.2};

    assert_null(stage_iir_filter_create_in(&storage, 0, b, a));
    assert_null(stage_iir_filter_create_in(&storage, 33, b, a));
    assert_null(stage_iir_filter_create_in(&storage, 1, NULL, a));
    assert_null(stage_iir_filter_create_in(&storage, 1, b, NULL));

    assert_null(stage_battery_guard_create_in(&storage, NULL));
    assert_null(stage_transfer_fn_create_in(&storage, NULL));
    assert_null(stage_transfer_fn_create(NULL, NULL));

    assert_null(stage_moving_average_create_in(&storage,
                                               STAGE_MOVING_AVERAGE_INLINE_MAX_WINDOW + 1));
    pipeline_stage_t *max_ma = stage_moving_average_create_in(
        &storage, STAGE_MOVING_AVERAGE_INLINE_MAX_WINDOW);
    assert_non_null(max_ma);
    assert_ptr_equal((void *)max_ma, (void *)&storage);
    assert_true(max_ma->node_pooled);
    assert_string_equal(max_ma->name, "moving_average");
}

/* dsp_rms and energy_integrator are covered by construction/NULL tests only:
 * their procs dereference stage->pipeline->engine->bus and must not run
 * without a wired pipeline. */
static void test_create_in_batch2_iir_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    const double b[2] = {0.5, 0.5};
    const double a[2] = {1.0, 0.2};
    pipeline_stage_t *legacy = stage_iir_filter_create(g_engine, 1, b, a);
    pipeline_stage_t *caller = stage_iir_filter_create_in(&storage, 1, b, a);
    assert_non_null(legacy);
    assert_non_null(caller);
    const double inputs[] = {1.0, 2.0, 3.0, -1.0, 0.5};
    _assert_scalar_sequence_equivalent(legacy, caller, inputs, 5);
    /* legacy node is arena-owned by g_engine; no free(). */
}

static void test_create_in_batch2_notch_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_notch_filter_create(60.0, 1000.0, 30.0, 1002);
    pipeline_stage_t *caller = stage_notch_filter_create_in(&storage, 60.0, 1000.0, 30.0, 1002);
    assert_non_null(legacy);
    assert_non_null(caller);
    const double inputs[] = {1.0, -0.5, 0.25, 0.75, 0.1, -0.9, 0.0};
    _assert_scalar_sequence_equivalent(legacy, caller, inputs, 7);
    free(legacy);
}

static void test_create_in_batch2_moving_average_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_moving_average_create(g_engine, 4);
    pipeline_stage_t *caller = stage_moving_average_create_in(&storage, 4);
    assert_non_null(legacy);
    assert_non_null(caller);
    const double inputs[] = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0};
    _assert_scalar_sequence_equivalent(legacy, caller, inputs, 6);
    /* legacy node is arena-owned; release only its heap window. */
    if (legacy->cleanup_state) legacy->cleanup_state(legacy->priv_state);
}

static void test_create_in_batch2_advanced_pid_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy =
        stage_advanced_pid_create(2.0, 0.5, 0.1, 10.0, -100.0, 100.0, 99);
    pipeline_stage_t *caller =
        stage_advanced_pid_create_in(&storage, 2.0, 0.5, 0.1, 10.0, -100.0, 100.0, 99);
    assert_non_null(legacy);
    assert_non_null(caller);

    const double inputs[] = {5.0, 7.5, 12.0, 8.0};
    for (int i = 0; i < 4; i++) {
        pipe_msg_t msg_a = {0};
        pipe_msg_t msg_b = {0};
        msg_a.type = PIPEMSG_TYPE_SCALAR;
        msg_b.type = PIPEMSG_TYPE_SCALAR;
        msg_a.tag_id = 1001;
        msg_b.tag_id = 1001;
        msg_a.payload.val.f = inputs[i];
        msg_b.payload.val.f = inputs[i];
        msg_a.ts = (uint64_t)(i + 1) * (uint64_t)1000000;
        msg_b.ts = msg_a.ts;

        stage_ret_t ra = legacy->process(legacy, &msg_a);
        stage_ret_t rb = caller->process(caller, &msg_b);
        if (i == 0) {
            assert_int_equal(ra, STAGE_DROP);
            assert_int_equal(rb, STAGE_DROP);
        } else {
            assert_int_equal(ra, rb);
            assert_int_equal(msg_a.tag_id, 99);
            assert_int_equal(msg_b.tag_id, 99);
            assert_float_equal(msg_a.payload.val.f, msg_b.payload.val.f, 1e-12);
        }
    }
    free(legacy);
}

static void test_create_in_batch2_battery_guard_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    battery_limit_t limits = {.max_charge_pwr = 500.0f, .max_discharge_pwr = 1000.0f};
    pipeline_stage_t *legacy = stage_battery_guard_create(&limits);
    pipeline_stage_t *caller = stage_battery_guard_create_in(&storage, &limits);
    assert_non_null(legacy);
    assert_non_null(caller);
    assert_ptr_equal(legacy->priv_cfg, (void *)&limits);
    assert_non_null(legacy->cleanup_cfg);
    assert_null(caller->cleanup_cfg);
    const double inputs[] = {-2000.0, 0.0, 2000.0, 500.0, -500.0};
    _assert_scalar_sequence_equivalent(legacy, caller, inputs, 5);
    free(legacy);
}

static void test_create_in_batch2_kinematics_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_kinematics_create(8888, 0.4, 0.3);
    pipeline_stage_t *caller = stage_kinematics_create_in(&storage, 8888, 0.4, 0.3);
    assert_non_null(legacy);
    assert_non_null(caller);

    const double cases[2][4] = {
        {0.7, 0.0, 0.1, 0.0},
        {0.4, 0.3, 0.2, 0.0},
    };
    for (int c = 0; c < 2; c++) {
        double data_a[4], data_b[4];
        memcpy(data_a, cases[c], sizeof(data_a));
        memcpy(data_b, cases[c], sizeof(data_b));
        local_batch_t batch_a = {.values = data_a, .count = 4, .capacity = 4096};
        local_batch_t batch_b = {.values = data_b, .count = 4, .capacity = 4096};
        pipe_msg_t msg_a = {0};
        pipe_msg_t msg_b = {0};
        msg_a.type = PIPEMSG_TYPE_BATCH;
        msg_b.type = PIPEMSG_TYPE_BATCH;
        msg_a.tag_id = 1001;
        msg_b.tag_id = 1001;
        msg_a.payload.batch.local = &batch_a;
        msg_b.payload.batch.local = &batch_b;

        stage_ret_t ra = legacy->process(legacy, &msg_a);
        stage_ret_t rb = caller->process(caller, &msg_b);
        assert_int_equal(ra, rb);
        assert_int_equal(msg_a.tag_id, msg_b.tag_id);
        for (int i = 0; i < 4; i++) {
            assert_float_equal(data_a[i], data_b[i], 1e-12);
        }
    }
    free(legacy);
}

static void test_create_in_batch2_foc_core_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_foc_core_create(7001, 24.0, 0.0001, 2.0, 20.0);
    pipeline_stage_t *caller = stage_foc_core_create_in(&storage, 7001, 24.0, 0.0001, 2.0, 20.0);
    assert_non_null(legacy);
    assert_non_null(caller);

    double data_a[5] = {1.5, -0.5, 0.785, 0.0, 2.0};
    double data_b[5] = {1.5, -0.5, 0.785, 0.0, 2.0};
    local_batch_t batch_a = {.values = data_a, .count = 5, .capacity = 4096};
    local_batch_t batch_b = {.values = data_b, .count = 5, .capacity = 4096};
    pipe_msg_t msg_a = {0};
    pipe_msg_t msg_b = {0};
    msg_a.type = PIPEMSG_TYPE_BATCH;
    msg_b.type = PIPEMSG_TYPE_BATCH;
    msg_a.tag_id = 1001;
    msg_b.tag_id = 1001;
    msg_a.payload.batch.local = &batch_a;
    msg_b.payload.batch.local = &batch_b;

    stage_ret_t ra = legacy->process(legacy, &msg_a);
    stage_ret_t rb = caller->process(caller, &msg_b);
    assert_int_equal(ra, rb);
    assert_int_equal(msg_a.tag_id, 7001);
    assert_int_equal(msg_b.tag_id, 7001);
    assert_int_equal(batch_a.count, batch_b.count);
    for (int i = 0; i < 3; i++) {
        assert_float_equal(data_a[i], data_b[i], 1e-12);
    }
    free(legacy);
}

static void test_create_in_batch2_transfer_fn_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    edge_stage_def_t def;
    memset(&def, 0, sizeof(def));
    def.params.f1 = 1000.0;
    def.params.f2 = 1.0;
    def.params.f3 = 0.0;
    def.params.u1 = 1;
    pipeline_stage_t *legacy = stage_transfer_fn_create(g_engine, &def);
    pipeline_stage_t *caller = stage_transfer_fn_create_in(&storage, &def);
    assert_non_null(legacy);
    assert_non_null(caller);
    const double inputs[] = {1.0, 2.0, -1.0, 0.5, 0.0};
    _assert_scalar_sequence_equivalent(legacy, caller, inputs, 5);
    /* legacy node is arena-owned by g_engine; no free(). */
}

static void test_create_in_batch2_storage_reuse(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;

    pipeline_stage_t *notch = stage_notch_filter_create_in(&storage, 60.0, 1000.0, 30.0, 1002);
    assert_non_null(notch);
    assert_string_equal(notch->name, "NOTCH_FILTER");
    stage_proc_fn old_proc = notch->process;

    pipeline_stage_t *ma = stage_moving_average_create_in(&storage, 2);
    assert_non_null(ma);
    assert_ptr_equal((void *)ma, (void *)&storage);
    assert_true(ma->node_pooled);
    assert_string_equal(ma->name, "moving_average");
    assert_true(ma->process != old_proc);
    assert_null(ma->cleanup_state);

    /* Fresh moving-average state: first sample is not polluted by the old notch. */
    pipe_msg_t msg = {0};
    msg.type = PIPEMSG_TYPE_SCALAR;
    msg.tag_id = 1001;
    msg.payload.val.f = 42.0;
    assert_int_equal(ma->process(ma, &msg), STAGE_OK);
    assert_float_equal(msg.payload.val.f, 42.0, 1e-12);
}

static edge_stage_def_t _valid_tf_def(void) {
    edge_stage_def_t def;
    memset(&def, 0, sizeof(def));
    def.params.f1 = 1000.0;
    def.params.f2 = 1.0;
    def.params.f3 = 0.0;
    def.params.u1 = 1;
    return def;
}

static void test_transfer_fn_rejects_nonfinite_params(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    const struct {
        double f1;
        double f2;
        double f3;
        const char *label;
    } cases[] = {
        {1000.0, NAN, 0.0, "f2 NAN"},
        {INFINITY, 1.0, 0.0, "f1 INFINITY"},
        {1000.0, 1.0, INFINITY, "f3 INFINITY"},
        {NAN, 1.0, 0.0, "f1 NAN"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        edge_stage_def_t def = _valid_tf_def();
        def.params.f1 = cases[i].f1;
        def.params.f2 = cases[i].f2;
        def.params.f3 = cases[i].f3;
        assert_null(stage_transfer_fn_create_in(&storage, &def));
        pipeline_stage_t *rejected = (pipeline_stage_t *)(void *)storage.raw;
        assert_null(rejected->process);
        assert_null(rejected->priv_state);
        assert_string_equal(rejected->name, "");
        assert_null(stage_transfer_fn_create(g_engine, &def));
    }
    edge_stage_def_t good = _valid_tf_def();
    assert_non_null(stage_transfer_fn_create_in(&storage, &good));
    assert_non_null(stage_transfer_fn_create(g_engine, &good));
}

static void test_transfer_fn_failure_releases_pool_slot(void **state) {
    (void)state;
    edge_stage_def_t bad = _valid_tf_def();
    bad.params.f2 = NAN;
    for (int i = 0; i < STREAM_ENGINE_MAX_STAGES + 8; i++) {
        assert_null(stage_transfer_fn_create(g_engine, &bad));
    }
    edge_stage_def_t good = _valid_tf_def();
    assert_non_null(stage_transfer_fn_create(g_engine, &good));
}

static void test_moving_average_oversized_window_rejected_without_pool_leak(void **state) {
    (void)state;
    /* Oversized windows must be rejected before pool allocation. Previously
     * this test used UINT32_MAX through the heap path to force calloc(0xFFFFFFFF,
     * sizeof(double)) to fail, but ASAN/TSAN allocators abort on such requests
     * instead of returning NULL unless allocator_may_return_null is set. The
     * calloc-failure release path still shares stream_stage_release_node with
     * test_transfer_fn_failure_releases_pool_slot, so here we pin the bound
     * guard: both UINT32_MAX and MAX+1 return NULL without consuming pool slots. */
    const uint32_t rejected[] = {UINT32_MAX, STAGE_MOVING_AVERAGE_MAX_WINDOW + 1u};
    for (int i = 0; i < STREAM_ENGINE_MAX_STAGES + 8; i++) {
        assert_null(stage_moving_average_create(g_engine, rejected[i % 2]));
    }
    pipeline_stage_t *s = stage_moving_average_create(g_engine, 4);
    assert_non_null(s);
    if (s && s->cleanup_state) {
        s->cleanup_state(s->priv_state);
    }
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
        cmocka_unit_test(test_create_in_batch2_constructs_all_ten),
        cmocka_unit_test(test_create_in_batch2_null_storage_returns_null),
        cmocka_unit_test(test_create_in_batch2_rejects_invalid_params),
        cmocka_unit_test(test_create_in_batch2_iir_equivalence),
        cmocka_unit_test(test_create_in_batch2_notch_equivalence),
        cmocka_unit_test(test_create_in_batch2_moving_average_equivalence),
        cmocka_unit_test(test_create_in_batch2_advanced_pid_equivalence),
        cmocka_unit_test(test_create_in_batch2_battery_guard_equivalence),
        cmocka_unit_test(test_create_in_batch2_kinematics_equivalence),
        cmocka_unit_test(test_create_in_batch2_foc_core_equivalence),
        cmocka_unit_test(test_create_in_batch2_transfer_fn_equivalence),
        cmocka_unit_test(test_create_in_batch2_storage_reuse),
        cmocka_unit_test(test_transfer_fn_rejects_nonfinite_params),
        cmocka_unit_test(test_transfer_fn_failure_releases_pool_slot),
        cmocka_unit_test(test_moving_average_oversized_window_rejected_without_pool_leak),
    };
    int rc = cmocka_run_group_tests(tests, NULL, NULL);
    stream_engine_destroy(g_engine);
    return rc;
}
