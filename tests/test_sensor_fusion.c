#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream_engine.h"

static local_batch_t s_test_batch;

// Forward declaration
pipeline_stage_t* stage_sensor_fusion_create(uint32_t imu_tag, uint32_t gps_tag, uint32_t out_tag);

typedef struct {
    pipeline_stage_t* stage;
} test_ctx_t;

static int setup(void** state) {
    test_ctx_t* ctx = calloc(1, sizeof(test_ctx_t));
    ctx->stage = stage_sensor_fusion_create(100, 200, 300);
    *state = ctx;
    return 0;
}

static int teardown(void** state) {
    test_ctx_t* ctx = *state;
    if (ctx->stage->cleanup_state) ctx->stage->cleanup_state(ctx->stage->priv_state);
    free(ctx->stage);
    free(ctx);
    return 0;
}

static void test_sensor_fusion_imu_gps(void** state) {
    test_ctx_t* ctx = *state;
    pipeline_stage_t* stage = ctx->stage;

    pipe_msg_t ev = {0};
    double vec_data[5];

    // 1. Initial State: Pos=0, Vel=0
    // Push IMU: Accel = 1.0 m/s^2 for 1 second (10 steps of 0.1s)
    for (int i = 1; i <= 10; i++) {
        ev.type = PIPEMSG_TYPE_BATCH;
        ev.tag_id = 100;  // IMU
        s_test_batch.count = 1;
        ev.payload.batch.local = &s_test_batch; s_test_batch.values = vec_data; s_test_batch.capacity = 4096;
        vec_data[0] = 1.0;  // 1 m/s^2
        ev.ts = (uint64_t)i * (uint64_t)100000000;

        stage->process(stage, &ev);
    }

    // 2. Push GPS: Observed Pos = 0.55m
    ev.type = PIPEMSG_TYPE_BATCH;
    ev.tag_id = 200;  // GPS
    s_test_batch.count = 2;
    ev.payload.batch.local = &s_test_batch; s_test_batch.values = vec_data; s_test_batch.capacity = 4096;
    vec_data[0] = 0.55;
    ev.ts = 1000000000ULL;

    assert_int_equal(stage->process(stage, &ev), STAGE_OK);

    double fused_pos = vec_data[0];
    double fused_vel = vec_data[1];
    printf("Fused State after 1s: Pos=%.3f, Vel=%.2f\n", fused_pos, fused_vel);

    // Range check (Relaxed for EKF convergence)
    assert_true(fused_pos > 0.3 && fused_pos < 0.8);
    assert_true(fused_vel > 0.5 && fused_vel < 1.5);

    // 3. Loss of GPS: Continue IMU for another 1s
    for (int i = 11; i <= 20; i++) {
        ev.tag_id = 100;
        vec_data[0] = 1.0;
        ev.ts = (uint64_t)i * (uint64_t)100000000;
        stage->process(stage, &ev);
    }

    // Trigger correction with mock GPS to read state
    ev.tag_id = 200;
    s_test_batch.count = 2;
    vec_data[0] = 2.0;
    stage->process(stage, &ev);

    fused_pos = vec_data[0];
    printf("Fused State after another 1s (Constant Accel): Pos=%.3f\n", fused_pos);

    // Expected around 2.0m. Predicted (no GPS) should be roughly 0.5 + 1.0*1 + 0.5*1*1 = 2.0
    assert_true(fused_pos > 1.5 && fused_pos < 2.5);
}

static void test_sensor_fusion_rejects_bad_batch(void** state) {
    test_ctx_t* ctx = *state;
    pipeline_stage_t* stage = ctx->stage;

    pipe_msg_t ev = {0};
    double vec_data[2] = {0};
    ev.type = PIPEMSG_TYPE_BATCH;

    ev.tag_id = 100;
    ev.payload.batch.local = &s_test_batch; s_test_batch.values = NULL; s_test_batch.capacity = 4096;
    s_test_batch.count = 1;
    assert_int_equal(stage->process(stage, &ev), STAGE_ERROR);

    // 输出 [位置, 速度] 需要 2 个 double 的容量
    ev.tag_id = 200;
    ev.payload.batch.local = &s_test_batch; s_test_batch.values = vec_data; s_test_batch.capacity = 4096;
    s_test_batch.count = 1;
    assert_int_equal(stage->process(stage, &ev), STAGE_ERROR);
}

static void test_sensor_fusion_out_of_order_timestamp(void** state) {
    test_ctx_t* ctx = *state;
    pipeline_stage_t* stage = ctx->stage;
    pipe_msg_t ev = {0};
    double vec_data[2] = {0};
    ev.type = PIPEMSG_TYPE_BATCH;
    ev.payload.batch.local = &s_test_batch;
    s_test_batch.values = vec_data;
    s_test_batch.capacity = 4096;
    s_test_batch.count = 1;

    ev.tag_id = 100;
    vec_data[0] = 1.0;
    ev.ts = 1000;
    assert_int_equal(stage->process(stage, &ev), STAGE_DROP);
    vec_data[0] = 1.0;
    ev.ts = 500;
    assert_int_equal(stage->process(stage, &ev), STAGE_DROP);

    ev.tag_id = 200;
    s_test_batch.count = 2;
    vec_data[0] = 0.0;
    ev.ts = 500;
    assert_int_equal(stage->process(stage, &ev), STAGE_OK);
    assert_true(isfinite(vec_data[0]) && fabs(vec_data[0]) < 1.0);
    assert_true(isfinite(vec_data[1]) && fabs(vec_data[1]) < 1.0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_sensor_fusion_imu_gps, setup, teardown),
        cmocka_unit_test_setup_teardown(test_sensor_fusion_rejects_bad_batch, setup, teardown),
        cmocka_unit_test_setup_teardown(test_sensor_fusion_out_of_order_timestamp, setup,
                                        teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
