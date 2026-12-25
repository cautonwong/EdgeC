#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "radar_algo.h"
#include "stream_engine.h"

static local_batch_t s_test_batch;

// Forward declaration
pipeline_stage_t* stage_radar_tracker_create(uint32_t output_tag);

static void test_radar_tracker_basic(void** state) {
    (void)state;

    // Create stage: Output Tag 5001
    pipeline_stage_t* stage = stage_radar_tracker_create(5001);
    assert_non_null(stage);

    pipe_msg_t ev = {0};
    double detections[4];  // 2 targets: (x1, y1), (x2, y2)
    ev.type = PIPEMSG_TYPE_BATCH;
    ev.tag_id = 1001;
    ev.payload.batch.local = &s_test_batch; s_test_batch.values = detections; s_test_batch.capacity = 4096;
    s_test_batch.count = 4;

    // Frame 1: 2 detections
    detections[0] = 10.0;
    detections[1] = 20.0;
    detections[2] = -5.0;
    detections[3] = -10.0;
    ev.ts = 1000000000ULL;

    // First frame should return STAGE_DROP as we need 2 hits for a stable track
    assert_int_equal(stage->process(stage, &ev), STAGE_DROP);

    // Frame 2: Same targets slightly moved
    detections[0] = 10.5;
    detections[1] = 20.5;
    detections[2] = -5.5;
    detections[3] = -10.5;
    ev.ts = 1100000000ULL;
    s_test_batch.count = 4;

    assert_int_equal(stage->process(stage, &ev), STAGE_OK);
    assert_int_equal(s_test_batch.count, 4);  // 2 targets * 2

    double* out = (double*)s_test_batch.values;
    printf("Target 1: x=%.2f, y=%.2f\n", out[0], out[1]);
    printf("Target 2: x=%.2f, y=%.2f\n", out[2], out[3]);

    // Target 1 was (10.0, -5.0) -> (10.5, -5.5)
    assert_true(fabs(out[0] - 10.25) < 0.5);
    assert_true(fabs(out[1] + 5.25) < 0.5);

    // Target 2 was (20.0, -10.0) -> (20.5, -10.5)
    assert_true(fabs(out[2] - 20.25) < 0.5);
    assert_true(fabs(out[3] + 10.25) < 0.5);

    // Cleanup
    if (stage->cleanup_state) stage->cleanup_state(stage->priv_state);
    free(stage);
}

static void test_radar_tracker_rejects_oversized_frame(void** state) {
    (void)state;

    pipeline_stage_t* stage = stage_radar_tracker_create(5001);
    assert_non_null(stage);

    // 257 detections, one past the stage's 256-detection scratch capacity.
    static double detections[2 * 257];
    pipe_msg_t ev = {0};
    ev.type = PIPEMSG_TYPE_BATCH;
    ev.tag_id = 1001;
    ev.payload.batch.local = &s_test_batch; s_test_batch.values = detections; s_test_batch.capacity = 4096;
    s_test_batch.count = 2 * 257;
    ev.ts = 1000000000ULL;

    assert_int_equal(stage->process(stage, &ev), STAGE_DROP);

    if (stage->cleanup_state) stage->cleanup_state(stage->priv_state);
    free(stage);
}

static void test_radar_tracker_clamps_output_to_buffer(void** state) {
    (void)state;

    pipeline_stage_t* stage = stage_radar_tracker_create(5001);
    assert_non_null(stage);

    // 两帧相同点迹，建立两个稳定航迹
    double detections[4] = {10.0, 20.0, -5.0, -10.0};
    pipe_msg_t ev = {0};
    ev.type = PIPEMSG_TYPE_BATCH;
    ev.tag_id = 1001;
    ev.payload.batch.local = &s_test_batch; s_test_batch.values = detections; s_test_batch.capacity = 4096;
    s_test_batch.count = 4;

    ev.ts = 1000000000ULL;
    stage->process(stage, &ev);
    ev.ts = 1100000000ULL;
    s_test_batch.count = 4;  // 第一帧输出 0 个目标，重置输入长度
    assert_int_equal(stage->process(stage, &ev), STAGE_OK);

    // 单检测帧的缓冲只有 2 个 double，输出必须截断而不是越界写入
    struct {
        double data[2];
        double canary;
    } small = {{12.0, 22.0}, 12345.0};
    ev.payload.batch.local = &s_test_batch; s_test_batch.values = small.data; s_test_batch.capacity = 4096;
    s_test_batch.count = 2;
    ev.ts = 1200000000ULL;

    assert_int_equal(stage->process(stage, &ev), STAGE_OK);
    assert_int_equal(s_test_batch.count, 2);
    assert_true(small.canary == 12345.0);

    ev.payload.batch.local = &s_test_batch; s_test_batch.values = NULL; s_test_batch.capacity = 4096;
    s_test_batch.count = 2;
    assert_int_equal(stage->process(stage, &ev), STAGE_ERROR);

    if (stage->cleanup_state) stage->cleanup_state(stage->priv_state);
    free(stage);
}

static void test_radar_tracker_out_of_order_timestamp(void** state) {
    (void)state;
    pipeline_stage_t* stage = stage_radar_tracker_create(5001);
    assert_non_null(stage);

    double detections[2] = {10.0, -5.0};
    pipe_msg_t ev = {0};
    ev.type = PIPEMSG_TYPE_BATCH;
    ev.tag_id = 1001;
    ev.payload.batch.local = &s_test_batch;
    s_test_batch.values = detections;
    s_test_batch.capacity = 4096;
    s_test_batch.count = 2;
    ev.ts = 1000000000ULL;
    assert_int_equal(stage->process(stage, &ev), STAGE_DROP);

    detections[0] = 10.5;
    detections[1] = -5.5;
    s_test_batch.count = 2;
    ev.ts = 1100000000ULL;
    assert_int_equal(stage->process(stage, &ev), STAGE_OK);

    detections[0] = 10.5;
    detections[1] = -5.5;
    s_test_batch.count = 2;
    ev.ts = 1050000000ULL;
    assert_int_equal(stage->process(stage, &ev), STAGE_OK);
    double* out = (double*)s_test_batch.values;
    assert_true(out[0] > 9.0 && out[0] < 12.0);
    assert_true(out[1] > -8.0 && out[1] < -4.0);

    if (stage->cleanup_state) stage->cleanup_state(stage->priv_state);
    free(stage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_radar_tracker_basic),
        cmocka_unit_test(test_radar_tracker_rejects_oversized_frame),
        cmocka_unit_test(test_radar_tracker_clamps_output_to_buffer),
        cmocka_unit_test(test_radar_tracker_out_of_order_timestamp),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
