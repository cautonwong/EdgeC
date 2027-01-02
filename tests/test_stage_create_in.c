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
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <uv.h>

#include "edge_battery_types.h"
#include "edge_linalg.h"
#include "js_engine.h"
#include "script_loader.h"
#include "stream_engine.h"
#include "dcu_event_monitor.h"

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

/* --- Batch 3 (#412): stream_ring remaining stages + edge_matrix_init_in --- */

static void _fill_sentinel(void *p, size_t n, unsigned char v) { memset(p, v, n); }

static void _assert_sentinel(const void *p, size_t n, unsigned char v) {
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) assert_int_equal(b[i], v);
}

/* --- Batch 3 engine with a recording bus (vibration publish checks) --- */

typedef struct {
    int count;
    uint32_t tags[16];
    double vals[16];
} pub_capture_t;

static pub_capture_t g_pub;
static stream_engine_storage_t g_aux_engine_storage;
static stream_engine_t *g_aux_engine;

static int _record_publish(void *ctx, const pipe_msg_t *msg) {
    (void)ctx;
    if (msg && msg->type == PIPEMSG_TYPE_SCALAR && g_pub.count < 16) {
        g_pub.tags[g_pub.count] = msg->tag_id;
        g_pub.vals[g_pub.count] = msg->payload.val.f;
        g_pub.count++;
    }
    return 0;
}

static stream_bus_port_t g_aux_bus = {.publish = _record_publish};

static void test_edge_matrix_init_in(void **state) {
    (void)state;
    union {
        max_align_t a;
        uint8_t raw[EDGE_MATRIX_STORAGE_BYTES(64)];
    } buf;
    union {
        max_align_t a;
        uint8_t raw[EDGE_MATRIX_STORAGE_BYTES(4) + 32];
    } small;

    /* Normal placement, zero init, set/get, rows/cols. */
    edge_matrix_t *m = edge_matrix_init_in(buf.raw, sizeof(buf.raw), 8, 8);
    assert_non_null(m);
    assert_ptr_equal((void *)m, (void *)buf.raw);
    assert_int_equal(edge_matrix_rows(m), 8);
    assert_int_equal(edge_matrix_cols(m), 8);
    assert_float_equal(edge_matrix_get(m, 7, 7), 0.0, 1e-12);
    assert_int_equal(edge_matrix_set(m, 0, 0, 1.5), 0);
    assert_int_equal(edge_matrix_set(m, 7, 7, -2.5), 0);
    assert_float_equal(edge_matrix_get(m, 0, 0), 1.5, 1e-12);
    assert_float_equal(edge_matrix_get(m, 7, 7), -2.5, 1e-12);
    /* edge_matrix_free on a placement matrix is a no-op (state stays valid). */
    edge_matrix_free(m);
    assert_float_equal(edge_matrix_get(m, 0, 0), 1.5, 1e-12);
    assert_float_equal(edge_matrix_get(m, 7, 7), -2.5, 1e-12);

    /* Exact small capacity: 2x2 needs EDGE_MATRIX_STORAGE_BYTES(4). */
    m = edge_matrix_init_in(small.raw, EDGE_MATRIX_STORAGE_BYTES(4), 2, 2);
    assert_non_null(m);
    assert_int_equal(edge_matrix_set(m, 1, 1, 9.0), 0);
    assert_float_equal(edge_matrix_get(m, 1, 1), 9.0, 1e-12);
    edge_matrix_free(m);
    assert_float_equal(edge_matrix_get(m, 1, 1), 9.0, 1e-12);

    /* Rejections must not write storage. */
    _fill_sentinel(buf.raw, sizeof(buf.raw), 0xA5);
    assert_null(edge_matrix_init_in(NULL, sizeof(buf.raw), 2, 2));
    assert_null(edge_matrix_init_in(buf.raw, sizeof(buf.raw), 0, 2));
    assert_null(edge_matrix_init_in(buf.raw, sizeof(buf.raw), 2, 0));
    assert_null(edge_matrix_init_in(buf.raw, sizeof(buf.raw), 8, 9)); /* 72 > 64 */
    assert_null(edge_matrix_init_in(buf.raw, sizeof(buf.raw), 1, 65));
    _assert_sentinel(buf.raw, sizeof(buf.raw), 0xA5);

    _fill_sentinel(small.raw, sizeof(small.raw), 0x5A);
    assert_null(edge_matrix_init_in(small.raw, EDGE_MATRIX_STORAGE_BYTES(4) - 1, 2, 2));
    _assert_sentinel(small.raw, sizeof(small.raw), 0x5A);

    /* Misaligned storage rejected without writes. */
    _fill_sentinel(small.raw, sizeof(small.raw), 0x3C);
    uint8_t *mis = small.raw + 1;
    assert_true(((uintptr_t)mis % _Alignof(max_align_t)) != 0);
    assert_null(edge_matrix_init_in(mis, sizeof(small.raw) - 1, 2, 2));
    _assert_sentinel(small.raw, sizeof(small.raw), 0x3C);
}

static int _dummy_sql_exec(void *ctx, const char *sql) {
    (void)ctx;
    (void)sql;
    return 0;
}

static void test_create_in_batch3_constructs(void **state) {
    (void)state;
    static pipeline_stage_storage_t storages[8];
    static pipeline_stage_storage_t sqlite_storage;
    static pipeline_stage_storage_t logger_storage;
    static stage_radar_tracker_storage_t radar_storage;
    static stage_event_monitor_storage_t monitor_storage;
    stream_sqlite_port_t dummy_db = {.exec = _dummy_sql_exec};

    pipeline_stage_t *s[11];
    s[0] = stage_ahrs_quaternion_create_in(&storages[0], 100, 200);
    s[1] = stage_ekf_soc_create_in(&storages[1], 1, 2, 3);
    s[2] = stage_mpc_dispatcher_create_in(&storages[2], 1001, 2001, 1.0, 100.0, 50.0);
    s[3] = stage_sensor_fusion_create_in(&storages[3], 100, 200, 300);
    s[4] = stage_compactor_create_in(&storages[4], 1001, 4, 5001);
    s[5] = stage_vibration_features_create_in(&storages[5], 4, 2001, 2002, 2003);
    s[6] = stage_wavelet_anomaly_create_in(&storages[6], 9999, 5.0, 8, 1);
    s[7] = stage_vpp_logger_create_in(&storages[7], "secret123", true);
    s[8] = stage_radar_tracker_create_in(&radar_storage, 5001);
    s[9] = stage_sqlite_sink_create_in(&sqlite_storage, &dummy_db, "t_ok");
    s[10] = stage_event_monitor_create_in(&monitor_storage, NULL, NULL, NULL);

    const char *expected_names[11] = {
        "AHRS_QUATERNION", "EKF_SOC", "MPC_DISPATCH", "SENSOR_FUSION", "COMPACTOR",
        "VIBRA_FEAT",      "WAVELET_ANOMALY", "VPP_LOGGER", "RADAR_TRACKER", "sqlite_sink",
        "EVT_MONITOR",
    };
    const void *expected_ptr[11] = {
        (const void *)&storages[0], (const void *)&storages[1], (const void *)&storages[2],
        (const void *)&storages[3], (const void *)&storages[4], (const void *)&storages[5],
        (const void *)&storages[6], (const void *)&storages[7], (const void *)&radar_storage,
        (const void *)&sqlite_storage, (const void *)&monitor_storage,
    };
    for (int i = 0; i < 11; i++) {
        assert_non_null(s[i]);
        assert_ptr_equal((void *)s[i], expected_ptr[i]);
        assert_true(s[i]->node_pooled);
        assert_non_null(s[i]->process);
        assert_string_equal(s[i]->name, expected_names[i]);
        assert_null(s[i]->cleanup_state);
    }

    pipeline_stage_t *logger =
        stage_event_logger_create_in(&logger_storage, NULL, NULL, NULL, NULL, (event_sink_ops_t){0});
    assert_non_null(logger);
    assert_ptr_equal((void *)logger, (void *)&logger_storage);
    assert_true(logger->node_pooled);
    assert_non_null(logger->process);
    assert_string_equal(logger->name, "EVT_LOGGER");
    assert_null(logger->cleanup_state);
}

static void test_create_in_batch3_null_storage(void **state) {
    (void)state;
    stream_sqlite_port_t dummy_db = {.exec = _dummy_sql_exec};

    assert_null(stage_ahrs_quaternion_create_in(NULL, 100, 200));
    assert_null(stage_ekf_soc_create_in(NULL, 1, 2, 3));
    assert_null(stage_mpc_dispatcher_create_in(NULL, 1001, 2001, 1.0, 100.0, 50.0));
    assert_null(stage_sensor_fusion_create_in(NULL, 100, 200, 300));
    assert_null(stage_compactor_create_in(NULL, 1001, 4, 5001));
    assert_null(stage_vibration_features_create_in(NULL, 4, 1, 2, 3));
    assert_null(stage_wavelet_anomaly_create_in(NULL, 9999, 5.0, 8, 1));
    assert_null(stage_vpp_logger_create_in(NULL, "secret", true));
    assert_null(stage_radar_tracker_create_in(NULL, 5001));
    assert_null(stage_sqlite_sink_create_in(NULL, &dummy_db, "t"));
    assert_null(stage_js_rule_create_in(NULL, NULL, NULL, false));
    assert_null(stage_event_monitor_create_in(NULL, NULL, NULL, NULL));
    assert_null(stage_event_logger_create_in(NULL, NULL, NULL, NULL, NULL, (event_sink_ops_t){0}));
    assert_null(script_loader_create_in(NULL, NULL, NULL, NULL, 1000));
}

static void test_create_in_batch3_rejects_invalid_params(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    const unsigned char S = 0x6B;

    /* compactor: cap 125 accepted, cap+1 and >4096 rejected before storage. */
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_compactor_create_in(&storage, 1001,
                                          STAGE_COMPACTOR_INLINE_MAX_ELEMENTS + 1, 5001));
    _assert_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_compactor_create_in(&storage, 1001, 5000, 5001));
    _assert_sentinel(&storage, sizeof(storage), S);
    pipeline_stage_t *cap = stage_compactor_create_in(
        &storage, 1001, STAGE_COMPACTOR_INLINE_MAX_ELEMENTS, 5001);
    assert_non_null(cap);
    assert_ptr_equal((void *)cap, (void *)&storage);
    cap = stage_compactor_create_in(&storage, 1001, 0, 5001); /* default 10 */
    assert_non_null(cap);

    /* vibration: cap 251 accepted, cap+1 rejected. */
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_vibration_features_create_in(&storage,
                                                   STAGE_VIBRATION_INLINE_MAX_WINDOW + 1, 1, 2, 3));
    _assert_sentinel(&storage, sizeof(storage), S);
    cap = stage_vibration_features_create_in(&storage, STAGE_VIBRATION_INLINE_MAX_WINDOW, 1, 2, 3);
    assert_non_null(cap);
    cap = stage_vibration_features_create_in(&storage, 0, 1, 2, 3); /* default 128 */
    assert_non_null(cap);

    /* wavelet: cap 82 accepted; 83 and size==0 (legacy default 256) rejected. */
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_wavelet_anomaly_create_in(&storage, 9999, 5.0,
                                                STAGE_WAVELET_INLINE_MAX_SIZE + 1, 1));
    _assert_sentinel(&storage, sizeof(storage), S);
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_wavelet_anomaly_create_in(&storage, 9999, 5.0, 0, 1));
    _assert_sentinel(&storage, sizeof(storage), S);
    cap = stage_wavelet_anomaly_create_in(&storage, 9999, 5.0,
                                          STAGE_WAVELET_INLINE_MAX_SIZE, 1);
    assert_non_null(cap);
    /* size < 4 would divide by zero in proc (size/4): rejected on both paths. */
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_wavelet_anomaly_create_in(&storage, 9999, 5.0, 2, 1));
    _assert_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_wavelet_anomaly_create(g_engine, 9999, 5.0, 2, 1));

    /* vpp_logger: production missing/empty/overlong secret rejected untouched. */
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_vpp_logger_create_in(&storage, NULL, true));
    _assert_sentinel(&storage, sizeof(storage), S);
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_vpp_logger_create_in(&storage, "", true));
    _assert_sentinel(&storage, sizeof(storage), S);
    char long_secret[257];
    memset(long_secret, 'a', 256);
    long_secret[256] = '\0';
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_vpp_logger_create_in(&storage, long_secret, true));
    _assert_sentinel(&storage, sizeof(storage), S);
    char max_secret[256];
    memset(max_secret, 'b', 255);
    max_secret[255] = '\0';
    cap = stage_vpp_logger_create_in(&storage, max_secret, true);
    assert_non_null(cap);
    assert_int_equal(((pipeline_stage_t *)(void *)storage.raw)->storage_cfg[0], 'b');

    /* sqlite_sink: invalid table / db / exec / table==NULL rejected untouched. */
    static stream_sqlite_port_t bad_db = {.ctx = NULL, .exec = _dummy_sql_exec};
    static stream_sqlite_port_t no_exec = {.ctx = NULL, .exec = NULL};
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_sqlite_sink_create_in(&storage, &bad_db, "bad;drop"));
    _assert_sentinel(&storage, sizeof(storage), S);
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_sqlite_sink_create_in(&storage, &bad_db, ""));
    _assert_sentinel(&storage, sizeof(storage), S);
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_sqlite_sink_create_in(&storage, NULL, "ok_table"));
    _assert_sentinel(&storage, sizeof(storage), S);
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_sqlite_sink_create_in(&storage, &no_exec, "ok_table"));
    _assert_sentinel(&storage, sizeof(storage), S);
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_sqlite_sink_create_in(&storage, &bad_db, NULL));
    _assert_sentinel(&storage, sizeof(storage), S);
    /* Overlong table name must not silently truncate in create_in. */
    char long_table[65];
    memset(long_table, 't', 64);
    long_table[64] = '\0';
    _fill_sentinel(&storage, sizeof(storage), S);
    assert_null(stage_sqlite_sink_create_in(&storage, &bad_db, long_table));
    _assert_sentinel(&storage, sizeof(storage), S);
}

/* --- Batch 3 equivalence helpers --- */

static void test_create_in_batch3_ahrs_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_ahrs_quaternion_create(100, 200);
    pipeline_stage_t *caller = stage_ahrs_quaternion_create_in(&storage, 100, 200);
    assert_non_null(legacy);
    assert_non_null(caller);
    const double steps[3][4] = {
        {0.5, 0.0, 0.0, 0.0},
        {0.0, 0.25, 0.0, 0.0},
        {0.1, -0.2, 0.3, 0.0},
    };
    for (int i = 0; i < 3; i++) {
        double a[4], b[4];
        memcpy(a, steps[i], sizeof(a));
        memcpy(b, steps[i], sizeof(b));
        local_batch_t ba = {.values = a, .count = 4, .capacity = 4096};
        local_batch_t bb = {.values = b, .count = 4, .capacity = 4096};
        pipe_msg_t ma = {0}, mb = {0};
        ma.type = mb.type = PIPEMSG_TYPE_BATCH;
        ma.tag_id = mb.tag_id = 100;
        ma.payload.batch.local = &ba;
        mb.payload.batch.local = &bb;
        ma.ts = mb.ts = (uint64_t)(i + 1) * (uint64_t)10000000;
        assert_int_equal(legacy->process(legacy, &ma), caller->process(caller, &mb));
        assert_int_equal(ma.tag_id, mb.tag_id);
        assert_int_equal(ba.count, bb.count);
        for (int k = 0; k < 4; k++) assert_float_equal(a[k], b[k], 1e-12);
    }
    free(legacy);
}

static void test_create_in_batch3_ekf_soc_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_ekf_soc_create(1, 2, 3);
    pipeline_stage_t *caller = stage_ekf_soc_create_in(&storage, 1, 2, 3);
    assert_non_null(legacy);
    assert_non_null(caller);
    const double currents[4] = {0.0, 5.0, 10.0, 4.0};
    const double volts[4] = {3.6, 3.55, 3.4, 3.45};
    for (int i = 0; i < 4; i++) {
        pipe_msg_t ca = {0}, cb = {0};
        ca.type = cb.type = PIPEMSG_TYPE_SCALAR;
        ca.tag_id = cb.tag_id = 1;
        ca.payload.val.f = cb.payload.val.f = currents[i];
        ca.ts = cb.ts = (uint64_t)(2 * i + 1) * (uint64_t)1000000000;
        assert_int_equal(legacy->process(legacy, &ca), caller->process(caller, &cb));
        pipe_msg_t va = {0}, vb = {0};
        va.type = vb.type = PIPEMSG_TYPE_SCALAR;
        va.tag_id = vb.tag_id = 2;
        va.payload.val.f = vb.payload.val.f = volts[i];
        va.ts = vb.ts = (uint64_t)(2 * i + 2) * (uint64_t)1000000000;
        stage_ret_t ra = legacy->process(legacy, &va);
        stage_ret_t rb = caller->process(caller, &vb);
        assert_int_equal(ra, rb);
        assert_int_equal(va.tag_id, vb.tag_id);
        assert_float_equal(va.payload.val.f, vb.payload.val.f, 1e-12);
    }
    free(legacy);
}

static void test_create_in_batch3_mpc_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_mpc_dispatcher_create(1001, 2001, 1.0, 100.0, 50.0);
    pipeline_stage_t *caller =
        stage_mpc_dispatcher_create_in(&storage, 1001, 2001, 1.0, 100.0, 50.0);
    assert_non_null(legacy);
    assert_non_null(caller);
    const double inputs[] = {50.0, 40.0, 60.0, 55.0};
    _assert_scalar_sequence_equivalent(legacy, caller, inputs, 4);
    free(legacy);
}

static void test_create_in_batch3_sensor_fusion_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_sensor_fusion_create(100, 200, 300);
    pipeline_stage_t *caller = stage_sensor_fusion_create_in(&storage, 100, 200, 300);
    assert_non_null(legacy);
    assert_non_null(caller);

    for (int i = 1; i <= 6; i++) {
        double a[1] = {1.0}, b[1] = {1.0};
        local_batch_t ba = {.values = a, .count = 1, .capacity = 4096};
        local_batch_t bb = {.values = b, .count = 1, .capacity = 4096};
        pipe_msg_t ma = {0}, mb = {0};
        ma.type = mb.type = PIPEMSG_TYPE_BATCH;
        ma.tag_id = mb.tag_id = 100;
        ma.payload.batch.local = &ba;
        mb.payload.batch.local = &bb;
        ma.ts = mb.ts = (uint64_t)i * (uint64_t)100000000;
        assert_int_equal(legacy->process(legacy, &ma), caller->process(caller, &mb));
        assert_float_equal(a[0], b[0], 1e-12);
    }
    for (int i = 0; i < 3; i++) {
        double a[2] = {0.55 + 0.1 * i, 0.0}, b[2] = {0.55 + 0.1 * i, 0.0};
        local_batch_t ba = {.values = a, .count = 2, .capacity = 4096};
        local_batch_t bb = {.values = b, .count = 2, .capacity = 4096};
        pipe_msg_t ma = {0}, mb = {0};
        ma.type = mb.type = PIPEMSG_TYPE_BATCH;
        ma.tag_id = mb.tag_id = 200;
        ma.payload.batch.local = &ba;
        mb.payload.batch.local = &bb;
        ma.ts = mb.ts = (uint64_t)(7 + i) * (uint64_t)100000000;
        stage_ret_t ra = legacy->process(legacy, &ma);
        stage_ret_t rb = caller->process(caller, &mb);
        assert_int_equal(ra, rb);
        assert_int_equal(ma.tag_id, mb.tag_id);
        assert_int_equal(ba.count, bb.count);
        assert_float_equal(a[0], b[0], 1e-12);
        assert_float_equal(a[1], b[1], 1e-12);
    }
    free(legacy);
}

static void test_create_in_batch3_vibration_equivalence(void **state) {
    (void)state;
    assert_non_null(g_aux_engine);
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_vibration_features_create(4, 2001, 2002, 2003);
    pipeline_stage_t *caller = stage_vibration_features_create_in(&storage, 4, 2001, 2002, 2003);
    assert_non_null(legacy);
    assert_non_null(caller);

    pipeline_t *p_legacy = stream_engine_add_pipeline(g_aux_engine, "vib_legacy", 3101);
    pipeline_t *p_caller = stream_engine_add_pipeline(g_aux_engine, "vib_caller", 3102);
    assert_non_null(p_legacy);
    assert_non_null(p_caller);
    assert_non_null(pipeline_add_stage_node(p_legacy, legacy));
    assert_non_null(pipeline_add_stage_node(p_caller, caller));

    const double inputs[8] = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0};
    pub_capture_t cap_legacy, cap_caller;
    g_pub.count = 0;
    for (int i = 0; i < 8; i++) {
        pipe_msg_t m = {0};
        m.type = PIPEMSG_TYPE_SCALAR;
        m.tag_id = 3101;
        m.payload.val.f = inputs[i];
        m.ts = (uint64_t)(i + 1) * (uint64_t)1000000;
        stream_engine_push(g_aux_engine, &m);
    }
    cap_legacy = g_pub;
    g_pub.count = 0;
    for (int i = 0; i < 8; i++) {
        pipe_msg_t m = {0};
        m.type = PIPEMSG_TYPE_SCALAR;
        m.tag_id = 3102;
        m.payload.val.f = inputs[i];
        m.ts = (uint64_t)(i + 1) * (uint64_t)1000000;
        stream_engine_push(g_aux_engine, &m);
    }
    cap_caller = g_pub;

    assert_int_equal(cap_legacy.count, 6);
    assert_int_equal(cap_caller.count, cap_legacy.count);
    for (int i = 0; i < cap_legacy.count; i++) {
        assert_int_equal(cap_caller.tags[i], cap_legacy.tags[i]);
        assert_float_equal(cap_caller.vals[i], cap_legacy.vals[i], 1e-12);
    }
    /* Independent expected RMS for {1,2,3,4}: sqrt(30/4). */
    assert_int_equal(cap_caller.tags[0], 2001);
    assert_float_equal(cap_caller.vals[0], sqrt(30.0 / 4.0), 1e-12);
    assert_int_equal(cap_caller.tags[1], 2002);
    assert_int_equal(cap_caller.tags[2], 2003);
}

static void test_create_in_batch3_wavelet_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_wavelet_anomaly_create(g_engine, 9999, 5.0, 8, 1);
    pipeline_stage_t *caller = stage_wavelet_anomaly_create_in(&storage, 9999, 5.0, 8, 1);
    assert_non_null(legacy);
    assert_non_null(caller);

    int alarms = 0;
    for (int i = 0; i < 40; i++) {
        double v = (i % 4 < 2) ? 1.0 : -1.0;
        if (i == 13) v += 50.0;
        pipe_msg_t ma = {0}, mb = {0};
        ma.type = mb.type = PIPEMSG_TYPE_SCALAR;
        ma.tag_id = mb.tag_id = 1001;
        ma.payload.val.f = mb.payload.val.f = v;
        ma.ts = mb.ts = (uint64_t)(i + 1) * (uint64_t)1000000;
        stage_ret_t ra = legacy->process(legacy, &ma);
        stage_ret_t rb = caller->process(caller, &mb);
        assert_int_equal(ra, rb);
        if (ra == STAGE_OK) {
            alarms++;
            assert_int_equal(ma.type, mb.type);
            assert_int_equal(ma.tag_id, mb.tag_id);
            assert_int_equal(ma.payload.event.event_id, mb.payload.event.event_id);
            assert_int_equal(ma.payload.event.param, mb.payload.event.param);
        }
    }
    assert_true(alarms > 0);
    /* legacy node is arena-owned; cleanup frees only its heap buffer. */
    if (legacy->cleanup_state) legacy->cleanup_state(legacy->priv_state);
}

typedef struct {
    int batches;
    int counts[4];
    double values[32];
    int total;
} batch_capture_t;

static stage_ret_t _batch_capture_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    batch_capture_t *cap = (batch_capture_t *)s->priv_state;
    if (ev->type != PIPEMSG_TYPE_BATCH || cap->batches >= 4) return STAGE_DROP;
    local_batch_t *b = ev->payload.batch.local;
    if (!b || !b->values) return STAGE_DROP;
    cap->counts[cap->batches] = b->count;
    for (int i = 0; i < b->count && cap->total < 32; i++) {
        cap->values[cap->total++] = b->values[i];
    }
    cap->batches++;
    return STAGE_OK;
}

static void test_create_in_batch3_compactor_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    assert_non_null(g_aux_engine);

    /* legacy path (g_engine arena) */
    pipeline_stage_t *legacy = stage_compactor_create(g_engine, 4001, 4, 5001);
    assert_non_null(legacy);
    pipeline_t *pl = stream_engine_add_pipeline(g_engine, "comp_legacy", 4001);
    pipeline_t *cl = stream_engine_add_pipeline(g_engine, "comp_legacy_cap", 5001);
    assert_non_null(pl);
    assert_non_null(cl);
    batch_capture_t cap_legacy = {0};
    assert_non_null(pipeline_add_stage_node(pl, legacy));
    assert_non_null(pipeline_add_stage(cl, "cap", _batch_capture_proc, &cap_legacy, NULL, NULL,
                                       NULL));

    /* create_in path (aux engine) */
    pipeline_stage_t *caller = stage_compactor_create_in(&storage, 4002, 4, 5002);
    assert_non_null(caller);
    pipeline_t *pc = stream_engine_add_pipeline(g_aux_engine, "comp_caller", 4002);
    pipeline_t *cc = stream_engine_add_pipeline(g_aux_engine, "comp_caller_cap", 5002);
    assert_non_null(pc);
    assert_non_null(cc);
    batch_capture_t cap_caller = {0};
    assert_non_null(pipeline_add_stage_node(pc, caller));
    assert_non_null(pipeline_add_stage(cc, "cap", _batch_capture_proc, &cap_caller, NULL, NULL,
                                       NULL));

    for (int i = 1; i <= 8; i++) {
        pipe_msg_t m = {0};
        m.type = PIPEMSG_TYPE_SCALAR;
        m.tag_id = 4001;
        m.payload.val.f = (double)i;
        m.ts = (uint64_t)i * (uint64_t)1000000;
        stream_engine_push(g_engine, &m);
        pipe_msg_t m2 = m;
        m2.tag_id = 4002;
        stream_engine_push(g_aux_engine, &m2);
    }

    assert_int_equal(cap_legacy.batches, 2);
    assert_int_equal(cap_caller.batches, 2);
    assert_int_equal(cap_caller.batches, cap_legacy.batches);
    assert_int_equal(cap_caller.total, cap_legacy.total);
    for (int i = 0; i < cap_legacy.batches; i++) {
        assert_int_equal(cap_caller.counts[i], cap_legacy.counts[i]);
    }
    for (int i = 0; i < cap_legacy.total; i++) {
        assert_float_equal(cap_caller.values[i], cap_legacy.values[i], 1e-12);
    }
    assert_float_equal(cap_caller.values[0], 1.0, 1e-12);
    assert_float_equal(cap_caller.values[7], 8.0, 1e-12);
}

static void test_create_in_batch3_vpp_logger_equivalence(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    pipeline_stage_t *legacy = stage_vpp_logger_create("secret123", true);
    pipeline_stage_t *caller = stage_vpp_logger_create_in(&storage, "secret123", true);
    assert_non_null(legacy);
    assert_non_null(caller);
    assert_string_equal((const char *)caller->storage_cfg, "secret123");

    pipe_msg_t ea = {0}, eb = {0};
    ea.type = eb.type = PIPEMSG_TYPE_EVENT;
    ea.tag_id = eb.tag_id = 7;
    ea.ts = eb.ts = 12345;
    ea.payload.event.event_id = eb.payload.event.event_id = 7;
    ea.payload.event.param = eb.payload.event.param = 9;
    assert_int_equal(legacy->process(legacy, &ea), caller->process(caller, &eb));
    assert_int_equal(legacy->process(legacy, &ea), STAGE_OK);
    assert_int_equal(caller->process(caller, &eb), STAGE_OK);

    pipe_msg_t sa = {0}, sb = {0};
    sa.type = sb.type = PIPEMSG_TYPE_SCALAR;
    assert_int_equal(legacy->process(legacy, &sa), caller->process(caller, &sb));
    assert_int_equal(caller->process(caller, &sb), STAGE_DROP);
    free(legacy);
}

static void test_create_in_batch3_radar_equivalence(void **state) {
    (void)state;
    static stage_radar_tracker_storage_t radar_storage;
    pipeline_stage_t *legacy = stage_radar_tracker_create(5001);
    pipeline_stage_t *caller = stage_radar_tracker_create_in(&radar_storage, 5001);
    assert_non_null(legacy);
    assert_non_null(caller);
    assert_ptr_equal((void *)caller, (void *)&radar_storage);

    const double frames[2][4] = {
        {10.0, 20.0, -5.0, -10.0},
        {10.5, 20.5, -5.5, -10.5},
    };
    for (int i = 0; i < 2; i++) {
        double a[4], b[4];
        memcpy(a, frames[i], sizeof(a));
        memcpy(b, frames[i], sizeof(b));
        local_batch_t ba = {.values = a, .count = 4, .capacity = 4096};
        local_batch_t bb = {.values = b, .count = 4, .capacity = 4096};
        pipe_msg_t ma = {0}, mb = {0};
        ma.type = mb.type = PIPEMSG_TYPE_BATCH;
        ma.tag_id = mb.tag_id = 1001;
        ma.payload.batch.local = &ba;
        mb.payload.batch.local = &bb;
        ma.ts = mb.ts = (uint64_t)(i + 1) * (uint64_t)1000000000;
        stage_ret_t ra = legacy->process(legacy, &ma);
        stage_ret_t rb = caller->process(caller, &mb);
        assert_int_equal(ra, rb);
        assert_int_equal(ma.tag_id, mb.tag_id);
        assert_int_equal(ba.count, bb.count);
        for (int k = 0; k < ba.count; k++) assert_float_equal(a[k], b[k], 1e-12);
    }
    free(legacy);
}

typedef struct {
    int calls;
    char sql[8][256];
} fake_db_t;

static int _fake_sqlite_exec(void *ctx, const char *sql) {
    fake_db_t *db = (fake_db_t *)ctx;
    if (db->calls < 8) {
        strncpy(db->sql[db->calls], sql, sizeof(db->sql[0]) - 1);
        db->sql[db->calls][sizeof(db->sql[0]) - 1] = '\0';
    }
    db->calls++;
    return 0;
}

static void test_create_in_batch3_sqlite_sink(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    fake_db_t fake = {0};
    stream_sqlite_port_t db = {.ctx = &fake, .exec = _fake_sqlite_exec};

    pipeline_stage_t *s = stage_sqlite_sink_create_in(&storage, &db, "telemetry");
    assert_non_null(s);
    assert_ptr_equal((void *)s, (void *)&storage);
    assert_true(s->node_pooled);
    assert_string_equal(s->name, "sqlite_sink");
    assert_int_equal(fake.calls, 1);
    assert_non_null(strstr(fake.sql[0], "CREATE TABLE IF NOT EXISTS telemetry"));

    /* invalid table never reaches exec or storage */
    _fill_sentinel(&storage, sizeof(storage), 0x77);
    fake.calls = 0;
    assert_null(stage_sqlite_sink_create_in(&storage, &db, "bad;drop"));
    assert_int_equal(fake.calls, 0);
    _assert_sentinel(&storage, sizeof(storage), 0x77);

    /* legacy arena path executes the same SQL */
    fake_db_t fake_legacy = {0};
    stream_sqlite_port_t db_legacy = {.ctx = &fake_legacy, .exec = _fake_sqlite_exec};
    pipeline_stage_t *legacy = stage_sqlite_sink_create(g_engine, &db_legacy, "telemetry");
    assert_non_null(legacy);
    assert_int_equal(fake_legacy.calls, 1);
    assert_string_equal(fake_legacy.sql[0], fake.sql[0]);
}

static void test_create_in_batch3_js_rule(void **state) {
    (void)state;
    static pipeline_stage_storage_t storage;
    size_t engine_size = js_engine_storage_size();
    void *engine_mem = malloc(engine_size);
    assert_non_null(engine_mem);
    js_engine_t *engine = js_engine_create_in(engine_mem, engine_size, NULL, NULL, NULL,
                                              1024 * 1024);
    assert_non_null(engine);

    char path[128];
    snprintf(path, sizeof(path), "/tmp/edgec_412_js_rule_%ld.js", (long)getpid());
    FILE *f = fopen(path, "w");
    assert_non_null(f);
    fputs("function on_event(ev) { return { val: ev.val + 1.5 }; }\n", f);
    fclose(f);

    _fill_sentinel(&storage, sizeof(storage), 0x4D);
    assert_null(stage_js_rule_create_in(&storage, NULL, path, false));
    _assert_sentinel(&storage, sizeof(storage), 0x4D);
    _fill_sentinel(&storage, sizeof(storage), 0x4D);
    assert_null(stage_js_rule_create_in(&storage, engine, NULL, false));
    _assert_sentinel(&storage, sizeof(storage), 0x4D);
    assert_null(stage_js_rule_create_in(NULL, engine, path, false));
    assert_null(stage_js_rule_create(g_engine, NULL, path, false));
    assert_null(stage_js_rule_create(g_engine, engine, NULL, false));

    pipeline_stage_t *legacy = stage_js_rule_create(g_engine, engine, path, false);
    pipeline_stage_t *caller = stage_js_rule_create_in(&storage, engine, path, false);
    assert_non_null(legacy);
    assert_non_null(caller);
    assert_ptr_equal((void *)caller, (void *)&storage);
    assert_true(caller->node_pooled);
    assert_string_equal(caller->name, "js_rule");
    assert_null(caller->cleanup_state);
    assert_non_null(caller->cleanup_cfg);

    pipe_msg_t ma = {0}, mb = {0};
    ma.type = mb.type = PIPEMSG_TYPE_SCALAR;
    ma.tag_id = mb.tag_id = 1001;
    ma.payload.val.f = mb.payload.val.f = 2.0;
    assert_int_equal(legacy->process(legacy, &ma), caller->process(caller, &mb));
    assert_float_equal(ma.payload.val.f, 3.5, 1e-9);
    assert_float_equal(mb.payload.val.f, ma.payload.val.f, 1e-12);

    legacy->cleanup_cfg(legacy->priv_cfg);
    caller->cleanup_cfg(caller->priv_cfg);
    js_engine_destroy(engine);
    free(engine_mem);
    unlink(path);
}

static void test_create_in_batch3_dcu_event_stages(void **state) {
    (void)state;
    static stage_event_monitor_storage_t monitor_storage;
    static pipeline_stage_storage_t logger_storage;

    pipeline_stage_t *mon_legacy = stage_event_monitor_create(NULL, NULL, NULL);
    pipeline_stage_t *mon_caller = stage_event_monitor_create_in(&monitor_storage, NULL, NULL, NULL);
    assert_non_null(mon_legacy);
    assert_non_null(mon_caller);
    assert_ptr_equal((void *)mon_caller, (void *)&monitor_storage);
    assert_true(mon_caller->node_pooled);
    assert_string_equal(mon_caller->name, "EVT_MONITOR");
    assert_null(mon_caller->cleanup_state);

    pipe_msg_t ma = {0}, mb = {0};
    ma.type = mb.type = PIPEMSG_TYPE_EVENT; /* non-scalar: proc returns STAGE_OK */
    assert_int_equal(mon_legacy->process(mon_legacy, &ma),
                     mon_caller->process(mon_caller, &mb));
    assert_int_equal(mon_caller->process(mon_caller, &mb), STAGE_OK);
    free(mon_legacy);

    pipeline_stage_t *log_legacy =
        stage_event_logger_create(NULL, NULL, NULL, NULL, (event_sink_ops_t){0});
    pipeline_stage_t *log_caller = stage_event_logger_create_in(
        &logger_storage, NULL, NULL, NULL, NULL, (event_sink_ops_t){0});
    assert_non_null(log_legacy);
    assert_non_null(log_caller);
    assert_ptr_not_equal((void *)log_legacy, (void *)&logger_storage);
    assert_ptr_equal((void *)log_caller, (void *)&logger_storage);
    assert_true(log_caller->node_pooled);
    assert_string_equal(log_caller->name, "EVT_LOGGER");
    assert_null(log_caller->cleanup_state);

    pipe_msg_t sa = {0}, sb = {0};
    sa.type = sb.type = PIPEMSG_TYPE_SCALAR;
    assert_int_equal(log_legacy->process(log_legacy, &sa),
                     log_caller->process(log_caller, &sb));
    assert_int_equal(log_caller->process(log_caller, &sb), STAGE_OK);
    free(log_legacy);
}

static void test_create_in_batch3_script_loader(void **state) {
    (void)state;
    static script_loader_storage_t sl_storage;
    size_t engine_size = js_engine_storage_size();
    void *engine_mem = malloc(engine_size);
    assert_non_null(engine_mem);
    js_engine_t *engine = js_engine_create_in(engine_mem, engine_size, NULL, NULL, NULL,
                                              1024 * 1024);
    assert_non_null(engine);
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    _fill_sentinel(&sl_storage, sizeof(sl_storage), 0x2E);
    assert_null(script_loader_create_in(&sl_storage, NULL, engine, "/tmp", 1000));
    _assert_sentinel(&sl_storage, sizeof(sl_storage), 0x2E);
    _fill_sentinel(&sl_storage, sizeof(sl_storage), 0x2E);
    assert_null(script_loader_create_in(&sl_storage, &loop, NULL, "/tmp", 1000));
    _assert_sentinel(&sl_storage, sizeof(sl_storage), 0x2E);
    _fill_sentinel(&sl_storage, sizeof(sl_storage), 0x2E);
    assert_null(script_loader_create_in(&sl_storage, &loop, engine, NULL, 1000));
    _assert_sentinel(&sl_storage, sizeof(sl_storage), 0x2E);
    assert_null(script_loader_create_in(NULL, &loop, engine, "/tmp", 1000));

    script_loader_t *caller =
        script_loader_create_in(&sl_storage, &loop, engine, "/tmp", 1000);
    assert_non_null(caller);
    assert_ptr_equal((void *)caller, (void *)&sl_storage);
    script_loader_destroy(caller);
    /* caller-owned storage survives destroy; storage bytes remain usable. */
    sl_storage.raw[0] = 0x11;
    assert_int_equal(sl_storage.raw[0], 0x11);

    script_loader_t *legacy = script_loader_create(&loop, engine, "/tmp", 1000);
    assert_non_null(legacy);
    script_loader_destroy(legacy);

    uv_run(&loop, UV_RUN_DEFAULT);
    assert_int_equal(uv_loop_close(&loop), 0);
    js_engine_destroy(engine);
    free(engine_mem);
}

int main(void) {
    g_engine = stream_engine_create_in(&g_engine_storage, NULL, NULL, NULL, NULL);
    if (!g_engine) return 1;
    g_aux_engine = stream_engine_create_in(&g_aux_engine_storage, &g_aux_bus, NULL, NULL, NULL);
    if (!g_aux_engine) return 1;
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
        cmocka_unit_test(test_edge_matrix_init_in),
        cmocka_unit_test(test_create_in_batch3_constructs),
        cmocka_unit_test(test_create_in_batch3_null_storage),
        cmocka_unit_test(test_create_in_batch3_rejects_invalid_params),
        cmocka_unit_test(test_create_in_batch3_ahrs_equivalence),
        cmocka_unit_test(test_create_in_batch3_ekf_soc_equivalence),
        cmocka_unit_test(test_create_in_batch3_mpc_equivalence),
        cmocka_unit_test(test_create_in_batch3_sensor_fusion_equivalence),
        cmocka_unit_test(test_create_in_batch3_vibration_equivalence),
        cmocka_unit_test(test_create_in_batch3_wavelet_equivalence),
        cmocka_unit_test(test_create_in_batch3_compactor_equivalence),
        cmocka_unit_test(test_create_in_batch3_vpp_logger_equivalence),
        cmocka_unit_test(test_create_in_batch3_radar_equivalence),
        cmocka_unit_test(test_create_in_batch3_sqlite_sink),
        cmocka_unit_test(test_create_in_batch3_js_rule),
        cmocka_unit_test(test_create_in_batch3_dcu_event_stages),
        cmocka_unit_test(test_create_in_batch3_script_loader),
    };
    int rc = cmocka_run_group_tests(tests, NULL, NULL);
    stream_engine_destroy(g_aux_engine);
    stream_engine_destroy(g_engine);
    return rc;
}
