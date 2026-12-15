/*
 * Two concurrent notch-filter stages (50Hz vs 60Hz) and two concurrent FIR
 * stages keep independent filter state: no shared default DSP storage.
 */
#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream_engine.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

pipeline_stage_t* stage_notch_filter_create(double f0, double fs, double q_factor,
                                            uint32_t output_tag);
pipeline_stage_t* stage_fir_filter_create_v2(const edge_stage_def_t* def,
                                             pipeline_loader_ctx_t* ctx);

static void _destroy_notch(pipeline_stage_t* stage) {
    if (!stage) return;
    if (stage->cleanup_state) stage->cleanup_state(stage->priv_state);
    free(stage);
}

static void test_notch_filters_keep_independent_state(void** state) {
    (void)state;
    const double fs = 1000.0;
    pipeline_stage_t* n50 = stage_notch_filter_create(50.0, fs, 30.0, 2001);
    pipeline_stage_t* n60 = stage_notch_filter_create(60.0, fs, 30.0, 2002);
    assert_non_null(n50);
    assert_non_null(n60);
    assert_ptr_not_equal(n50->priv_state, n60->priv_state);

    double max_err50 = 0.0;
    double max_err60 = 0.0;
    /* Q=30 at 50Hz needs ~1s to settle below the 5% residual bound. */
    const int samples = 4000;
    for (int i = 0; i < samples; i++) {
        double t = (double)i / fs;
        double sig = sin(2.0 * M_PI * 1.0 * t);
        double noise50 = sin(2.0 * M_PI * 50.0 * t);
        double noise60 = sin(2.0 * M_PI * 60.0 * t);

        pipe_msg_t ev50 = {0};
        ev50.type = PIPEMSG_TYPE_SCALAR;
        ev50.tag_id = 1001;
        ev50.payload.val.f = sig + noise50;
        assert_int_equal(n50->process(n50, &ev50), STAGE_OK);
        assert_int_equal(ev50.tag_id, 2001);

        pipe_msg_t ev60 = {0};
        ev60.type = PIPEMSG_TYPE_SCALAR;
        ev60.tag_id = 1001;
        ev60.payload.val.f = sig + noise60;
        assert_int_equal(n60->process(n60, &ev60), STAGE_OK);
        assert_int_equal(ev60.tag_id, 2002);

        if (i > 2000) {
            double e50 = fabs(ev50.payload.val.f - sig);
            double e60 = fabs(ev60.payload.val.f - sig);
            if (e50 > max_err50) max_err50 = e50;
            if (e60 > max_err60) max_err60 = e60;
        }
    }

    /* Shared static IIR storage would let the 60Hz stage overwrite the 50Hz
     * coefficients, leaving the 50Hz noise near full amplitude. */
    assert_true(max_err50 < 0.05);
    assert_true(max_err60 < 0.05);
    _destroy_notch(n50);
    _destroy_notch(n60);
}

static stream_engine_storage_t g_engine_storage;

static void test_fir_filters_keep_independent_state(void** state) {
    (void)state;
    stream_engine_t* engine =
        stream_engine_create_in(&g_engine_storage, NULL, NULL, NULL, NULL);
    assert_non_null(engine);
    edge_stage_def_t def = {0};
    pipeline_loader_ctx_t lctx = {.engine = engine};
    pipeline_stage_t* fa = stage_fir_filter_create_v2(&def, &lctx);
    pipeline_stage_t* fb = stage_fir_filter_create_v2(&def, &lctx);
    assert_non_null(fa);
    assert_non_null(fb);
    assert_ptr_not_equal(fa->priv_state, fb->priv_state);

    double ring_a[5] = {0};
    double ring_b[5] = {0};
    for (int i = 0; i < 64; i++) {
        double ina = (double)(i % 5) + 1.0;
        double inb = (i % 2 == 0) ? 10.0 : -4.0;
        ring_a[i % 5] = ina;
        ring_b[i % 5] = inb;
        double sum_a = 0.0;
        double sum_b = 0.0;
        for (int k = 0; k < 5; k++) {
            sum_a += ring_a[k];
            sum_b += ring_b[k];
        }
        double expect_a = 0.2 * sum_a;
        double expect_b = 0.2 * sum_b;

        pipe_msg_t eva = {0};
        eva.type = PIPEMSG_TYPE_SCALAR;
        eva.payload.val.f = ina;
        assert_int_equal(fa->process(fa, &eva), STAGE_OK);
        pipe_msg_t evb = {0};
        evb.type = PIPEMSG_TYPE_SCALAR;
        evb.payload.val.f = inb;
        assert_int_equal(fb->process(fb, &evb), STAGE_OK);

        assert_true(fabs(eva.payload.val.f - expect_a) < 1e-9);
        assert_true(fabs(evb.payload.val.f - expect_b) < 1e-9);
    }
    stream_engine_destroy(engine);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_notch_filters_keep_independent_state),
        cmocka_unit_test(test_fir_filters_keep_independent_state),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
