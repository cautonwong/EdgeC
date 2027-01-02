/**
 * @file test_calibration_pipeline.c
 * @brief Calibration pipeline: polynomial clamp, deadband, hysteresis alarms,
 *        debounce, rejection, isolation. Expectations are hand-calculated from
 *        the specification, not derived from the implementation.
 */
#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "edge_calibration.h"

static edge_calib_cfg_t identity_cfg(void) {
    edge_calib_cfg_t cfg = {
        .a = 0.0,
        .b = 0.0,
        .c = 1.0,
        .d = 0.0,
        .deadband_abs = 0.0,
        .deadband_ratio = 0.0,
        .high_alarm_val = 80.0,
        .low_alarm_val = 20.0,
        .hysteresis_band = 5.0,
        .min_clamp = -1e6,
        .max_clamp = 1e6,
        .debounce_ms = 0u,
        .enable_high = false,
        .enable_low = false,
    };
    return cfg;
}

static edge_calib_t *new_instance(const edge_calib_cfg_t *cfg, void **storage) {
    size_t size = edge_calib_storage_size();
    void *mem = malloc(size);
    assert_non_null(mem);
    edge_calib_t *st = edge_calib_init_in(mem, size, cfg);
    assert_non_null(st);
    *storage = mem;
    return st;
}

static void assert_cfg_rejected(const edge_calib_cfg_t *cfg) {
    assert_int_equal(edge_calib_validate_cfg(cfg), -1);
    size_t size = edge_calib_storage_size();
    void *mem = malloc(size);
    assert_non_null(mem);
    assert_null(edge_calib_init_in(mem, size, cfg));
    free(mem);
}

static void assert_cfg_accepted(const edge_calib_cfg_t *cfg) {
    assert_int_equal(edge_calib_validate_cfg(cfg), 0);
    size_t size = edge_calib_storage_size();
    void *mem = malloc(size);
    assert_non_null(mem);
    assert_non_null(edge_calib_init_in(mem, size, cfg));
    free(mem);
}

static void test_cfg_validation(void **state) {
    (void)state;
    edge_calib_cfg_t base = identity_cfg();
    base.min_clamp = -1000.0;
    base.max_clamp = 1000.0;
    assert_cfg_accepted(&base);

    edge_calib_cfg_t bad = base;
    bad.a = NAN;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.b = INFINITY;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.deadband_abs = -0.1;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.deadband_ratio = -0.01;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.deadband_ratio = 1.01;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.hysteresis_band = -1.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.min_clamp = 1000.0;
    bad.max_clamp = 1000.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.min_clamp = 1001.0;
    bad.max_clamp = 1000.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = true;
    bad.enable_low = true;
    bad.low_alarm_val = 80.0;
    bad.high_alarm_val = 80.0;
    bad.hysteresis_band = 0.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = true;
    bad.enable_low = true;
    bad.low_alarm_val = 90.0;
    bad.high_alarm_val = 80.0;
    bad.hysteresis_band = 0.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = true;
    bad.high_alarm_val = 1001.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_low = true;
    bad.low_alarm_val = -1001.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = true;
    bad.enable_low = true;
    bad.high_alarm_val = 80.0;
    bad.low_alarm_val = 20.0;
    bad.hysteresis_band = 60.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = true;
    bad.enable_low = true;
    bad.high_alarm_val = 80.0;
    bad.low_alarm_val = 20.0;
    bad.hysteresis_band = 61.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = true;
    bad.enable_low = false;
    bad.high_alarm_val = 80.0;
    bad.hysteresis_band = 5.0;
    bad.min_clamp = 78.0;
    bad.max_clamp = 1000.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = false;
    bad.enable_low = true;
    bad.low_alarm_val = 20.0;
    bad.hysteresis_band = 5.0;
    bad.min_clamp = -1000.0;
    bad.max_clamp = 22.0;
    assert_cfg_rejected(&bad);

    bad = base;
    bad.enable_high = true;
    bad.high_alarm_val = NAN;
    assert_cfg_rejected(&bad);

    /* Valid controls: both disabled, single high, single low, ratio 1/0, hysteresis 0. */
    assert_cfg_accepted(&base);

    edge_calib_cfg_t ok = base;
    ok.enable_high = true;
    assert_cfg_accepted(&ok);

    ok = base;
    ok.enable_low = true;
    assert_cfg_accepted(&ok);

    ok = base;
    ok.deadband_ratio = 1.0;
    assert_cfg_accepted(&ok);

    ok = base;
    ok.deadband_ratio = 0.0;
    assert_cfg_accepted(&ok);

    ok = base;
    ok.enable_high = true;
    ok.enable_low = true;
    ok.hysteresis_band = 0.0;
    assert_cfg_accepted(&ok);
}

static void test_poly_calibration_accuracy(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.a = 0.001;
    cfg.b = -0.02;
    cfg.c = 0.5;
    cfg.d = 1.0;
    cfg.min_clamp = -1000.0;
    cfg.max_clamp = 1000.0;

    const struct {
        double x;
        double expected;
    } cases[] = {
        {10.0, 5.0},
        {0.0, 1.0},
        {-10.0, -7.0},
        {20.0, 11.0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        double y = 0.0;
        bool clamped = true;
        assert_int_equal(edge_calib_calibrate(&cfg, cases[i].x, &y, &clamped), 0);
        assert_true(fabs(y - cases[i].expected) < 1e-9);
        assert_false(clamped);
    }

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    edge_calib_result_t r;
    assert_int_equal(edge_calib_push(st, 20.0, 0u, &r), 0);
    assert_true(fabs(r.value - 11.0) < 1e-9);
    assert_true(r.published);
    assert_false(r.clamped);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_NONE);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_NONE);
    free(storage);
}

static void test_poly_calibration_clamp_overflow(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.a = 1.0;
    cfg.b = 0.0;
    cfg.c = 0.0;
    cfg.d = 0.0;
    cfg.min_clamp = -1000.0;
    cfg.max_clamp = 1000.0;

    const struct {
        double x;
        double expected;
        bool clamped;
    } cases[] = {
        {10.0, 1000.0, false},
        {11.0, 1000.0, true},
        {1e200, 1000.0, true},
        {-1e200, -1000.0, true},
        {-10.0, -1000.0, false},
        {-11.0, -1000.0, true},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        double y = 0.0;
        bool clamped = false;
        assert_int_equal(edge_calib_calibrate(&cfg, cases[i].x, &y, &clamped), 0);
        assert_true(y == cases[i].expected);
        assert_true(clamped == cases[i].clamped);
    }

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    edge_calib_result_t r;
    assert_int_equal(edge_calib_push(st, 11.0, 0u, &r), 0);
    assert_true(r.value == 1000.0);
    assert_true(r.clamped);
    assert_true(r.published);
    free(storage);
}

static void test_deadband_absolute_strict(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.5;
    cfg.deadband_ratio = 0.0;
    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);

    const struct {
        double raw;
        bool published;
    } steps[] = {
        {10.0, true},
        {10.4, false},
        {10.5, false},
        {10.51, true},
        {11.0, false},
        {11.02, true},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].raw, (uint64_t)i, &r), 0);
        assert_true(r.published == steps[i].published);
        assert_true(r.value == steps[i].raw);
        assert_false(r.clamped);
        assert_int_equal(r.alarm, EDGE_CALIB_ALARM_NONE);
        assert_int_equal(r.event, EDGE_CALIB_EVENT_NONE);
    }
    free(storage);
}

static void test_deadband_relative(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.deadband_ratio = 0.01;
    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);

    const struct {
        double raw;
        bool published;
    } positive[] = {
        {200.0, true},
        {201.9, false},
        {202.0, false},
        {202.1, true},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(positive) / sizeof(positive[0]); i++) {
        assert_int_equal(edge_calib_push(st, positive[i].raw, (uint64_t)i, &r), 0);
        assert_true(r.published == positive[i].published);
    }

    edge_calib_reset(st);
    const struct {
        double raw;
        bool published;
    } negative[] = {
        {-200.0, true},
        {-201.9, false},
        {-202.1, true},
    };
    for (size_t i = 0; i < sizeof(negative) / sizeof(negative[0]); i++) {
        assert_int_equal(edge_calib_push(st, negative[i].raw, (uint64_t)i, &r), 0);
        assert_true(r.published == negative[i].published);
    }
    free(storage);
}

static void test_deadband_max_of_abs_and_ratio(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 1.0;
    cfg.deadband_ratio = 0.01;
    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);

    const struct {
        double raw;
        bool published;
    } steps[] = {
        {50.0, true},
        {50.9, false},
        {51.1, true},
        {52.0, false},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].raw, (uint64_t)i, &r), 0);
        assert_true(r.published == steps[i].published);
    }
    free(storage);
}

static void test_deadband_zero_straight_through(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.deadband_ratio = 0.0;
    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);

    edge_calib_result_t r;
    for (uint64_t i = 0; i < 3u; i++) {
        assert_int_equal(edge_calib_push(st, 5.0, i, &r), 0);
        assert_true(r.published);
        assert_true(r.value == 5.0);
    }
    free(storage);
}

static void test_deadband_filtering_reduction(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 1.0;
    cfg.deadband_ratio = 0.0;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    edge_calib_result_t r;
    int published_count = 0;
    assert_int_equal(edge_calib_push(st, 100.0, 0u, &r), 0);
    assert_true(r.published);
    published_count++;
    for (int i = 1; i <= 999; i++) {
        double raw = 100.0 + (double)(((i * 37) % 7) - 3) * 0.1;
        assert_int_equal(edge_calib_push(st, raw, (uint64_t)i, &r), 0);
        assert_false(r.published);
        if (r.published) published_count++;
    }
    assert_int_equal(published_count, 1);
    free(storage);
}

static void test_hysteresis_alarm_chatter_prevention(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = false;
    cfg.debounce_ms = 0u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    edge_calib_result_t r;
    int events = 0;
    edge_calib_event_t first_event = EDGE_CALIB_EVENT_NONE;
    for (int i = 0; i < 100; i++) {
        double raw = (i % 2 == 0) ? 82.0 : 78.0;
        assert_int_equal(edge_calib_push(st, raw, (uint64_t)i, &r), 0);
        if (r.event != EDGE_CALIB_EVENT_NONE) {
            if (events == 0) first_event = r.event;
            events++;
        }
    }
    assert_int_equal(events, 1);
    assert_int_equal(first_event, EDGE_CALIB_EVENT_HIGH_RAISED);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_HIGH);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_NONE);
    free(storage);
}

static void test_alarm_hysteresis_boundaries(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = true;
    cfg.high_alarm_val = 80.0;
    cfg.low_alarm_val = 20.0;
    cfg.hysteresis_band = 5.0;
    cfg.debounce_ms = 0u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);

    const struct {
        double y;
        edge_calib_alarm_t alarm;
        edge_calib_event_t event;
    } steps[] = {
        {79.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {80.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_HIGH_RAISED},
        {79.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_NONE},
        {76.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_NONE},
        {75.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_HIGH_CLEARED},
        {20.0, EDGE_CALIB_ALARM_LOW, EDGE_CALIB_EVENT_LOW_RAISED},
        {24.0, EDGE_CALIB_ALARM_LOW, EDGE_CALIB_EVENT_NONE},
        {25.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_LOW_CLEARED},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].y, (uint64_t)i, &r), 0);
        assert_true(r.value == steps[i].y);
        assert_int_equal(r.alarm, steps[i].alarm);
        assert_int_equal(r.event, steps[i].event);
    }
    free(storage);
}

static void test_alarm_debounce_raise(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = false;
    cfg.debounce_ms = 100u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    const struct {
        uint64_t now;
        double y;
        edge_calib_alarm_t alarm;
        edge_calib_event_t event;
    } steps[] = {
        {0u, 85.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {50u, 85.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {99u, 85.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {100u, 85.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_HIGH_RAISED},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].y, steps[i].now, &r), 0);
        assert_int_equal(r.alarm, steps[i].alarm);
        assert_int_equal(r.event, steps[i].event);
    }
    free(storage);
}

static void test_alarm_debounce_interrupt_resets(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = false;
    cfg.debounce_ms = 100u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    const struct {
        uint64_t now;
        double y;
        edge_calib_alarm_t alarm;
        edge_calib_event_t event;
    } steps[] = {
        {0u, 85.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {50u, 70.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {60u, 85.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {159u, 85.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {160u, 85.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_HIGH_RAISED},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].y, steps[i].now, &r), 0);
        assert_int_equal(r.alarm, steps[i].alarm);
        assert_int_equal(r.event, steps[i].event);
    }
    free(storage);
}

static void test_alarm_debounce_clear(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = false;
    cfg.debounce_ms = 100u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    const struct {
        uint64_t now;
        double y;
        edge_calib_alarm_t alarm;
        edge_calib_event_t event;
    } steps[] = {
        {0u, 85.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_NONE},
        {100u, 85.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_HIGH_RAISED},
        {200u, 70.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_NONE},
        {299u, 70.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_NONE},
        {300u, 70.0, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_HIGH_CLEARED},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].y, steps[i].now, &r), 0);
        assert_int_equal(r.alarm, steps[i].alarm);
        assert_int_equal(r.event, steps[i].event);
    }
    free(storage);
}

static void test_alarm_debounce_zero_direct_jump(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = true;
    cfg.high_alarm_val = 80.0;
    cfg.low_alarm_val = 20.0;
    cfg.hysteresis_band = 5.0;
    cfg.debounce_ms = 0u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    const struct {
        double y;
        edge_calib_alarm_t alarm;
        edge_calib_event_t event;
    } steps[] = {
        {85.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_HIGH_RAISED},
        {10.0, EDGE_CALIB_ALARM_LOW, EDGE_CALIB_EVENT_LOW_RAISED},
        {90.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_HIGH_RAISED},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].y, (uint64_t)i, &r), 0);
        assert_int_equal(r.alarm, steps[i].alarm);
        assert_int_equal(r.event, steps[i].event);
    }
    free(storage);
}

static void test_alarm_not_blocked_by_deadband(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 1000.0;
    cfg.deadband_ratio = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = false;
    cfg.debounce_ms = 0u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    edge_calib_result_t r;
    assert_int_equal(edge_calib_push(st, 50.0, 0u, &r), 0);
    assert_true(r.published);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_NONE);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_NONE);

    assert_int_equal(edge_calib_push(st, 85.0, 1u, &r), 0);
    assert_false(r.published);
    assert_true(r.value == 85.0);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_HIGH);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_HIGH_RAISED);
    free(storage);
}

static void test_alarm_enable_gating(void **state) {
    (void)state;
    edge_calib_cfg_t high_only = identity_cfg();
    high_only.enable_high = true;
    high_only.enable_low = false;
    void *storage = NULL;
    edge_calib_t *st = new_instance(&high_only, &storage);
    edge_calib_result_t r;
    assert_int_equal(edge_calib_push(st, 10.0, 0u, &r), 0);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_NONE);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_NONE);
    assert_int_equal(edge_calib_push(st, 85.0, 1u, &r), 0);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_HIGH);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_HIGH_RAISED);
    free(storage);

    edge_calib_cfg_t low_only = identity_cfg();
    low_only.enable_high = false;
    low_only.enable_low = true;
    st = new_instance(&low_only, &storage);
    assert_int_equal(edge_calib_push(st, 85.0, 0u, &r), 0);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_NONE);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_NONE);
    assert_int_equal(edge_calib_push(st, 10.0, 1u, &r), 0);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_LOW);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_LOW_RAISED);
    free(storage);
}

static void test_rejected_samples_leave_state_untouched(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.5;
    cfg.enable_high = true;
    cfg.enable_low = false;
    cfg.high_alarm_val = 80.0;
    cfg.hysteresis_band = 5.0;
    cfg.debounce_ms = 0u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    edge_calib_result_t r;
    assert_int_equal(edge_calib_push(st, 85.0, 0u, &r), 0);
    assert_true(r.published);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_HIGH);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_HIGH_RAISED);

    edge_calib_result_t sentinel = {
        .value = -99.0,
        .published = true,
        .clamped = true,
        .alarm = EDGE_CALIB_ALARM_LOW,
        .event = EDGE_CALIB_EVENT_LOW_RAISED,
    };
    const double bad_raw[3] = {NAN, INFINITY, -INFINITY};
    const uint64_t bad_now[3] = {100u, 200u, 300u};
    for (size_t i = 0; i < 3; i++) {
        r = sentinel;
        assert_int_equal(edge_calib_push(st, bad_raw[i], bad_now[i], &r), -1);
        assert_true(r.value == sentinel.value);
        assert_true(r.published == sentinel.published);
        assert_true(r.clamped == sentinel.clamped);
        assert_int_equal(r.alarm, sentinel.alarm);
        assert_int_equal(r.event, sentinel.event);
    }

    /* Rejected samples never advanced last_now: t=50 < rejected 100/200/300 is accepted. */
    r = sentinel;
    assert_int_equal(edge_calib_push(st, 10.4, 50u, &r), 0);
    assert_true(r.value == 10.4);
    assert_true(r.published);
    assert_int_equal(r.alarm, EDGE_CALIB_ALARM_NONE);
    assert_int_equal(r.event, EDGE_CALIB_EVENT_HIGH_CLEARED);

    /* Clock rollback is rejected with state and output untouched. */
    r = sentinel;
    assert_int_equal(edge_calib_push(st, 20.0, 49u, &r), -1);
    assert_true(r.value == sentinel.value);
    assert_true(r.published == sentinel.published);
    assert_true(r.clamped == sentinel.clamped);
    assert_int_equal(r.alarm, sentinel.alarm);
    assert_int_equal(r.event, sentinel.event);

    /* Equal time is allowed (monotonic non-decreasing). */
    assert_int_equal(edge_calib_push(st, 20.0, 50u, &r), 0);
    assert_true(r.value == 20.0);
    free(storage);
}

static void test_null_arguments(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    assert_int_equal(edge_calib_validate_cfg(NULL), -1);

    size_t size = edge_calib_storage_size();
    void *storage = malloc(size);
    assert_non_null(storage);
    assert_null(edge_calib_init_in(NULL, size, &cfg));
    assert_null(edge_calib_init_in(storage, size - 1u, &cfg));
    assert_null(edge_calib_init_in(storage, size, NULL));
    edge_calib_t *st = edge_calib_init_in(storage, size, &cfg);
    assert_non_null(st);

    double y = 123.0;
    bool clamped = true;
    assert_int_equal(edge_calib_calibrate(NULL, 1.0, &y, &clamped), -1);
    assert_int_equal(edge_calib_calibrate(&cfg, 1.0, NULL, &clamped), -1);
    assert_int_equal(edge_calib_calibrate(&cfg, 1.0, &y, NULL), -1);
    assert_int_equal(edge_calib_calibrate(&cfg, NAN, &y, &clamped), -1);
    assert_int_equal(edge_calib_calibrate(&cfg, INFINITY, &y, &clamped), -1);
    assert_int_equal(edge_calib_calibrate(&cfg, -INFINITY, &y, &clamped), -1);
    assert_true(y == 123.0);
    assert_true(clamped);

    edge_calib_result_t out;
    assert_int_equal(edge_calib_push(NULL, 1.0, 0u, &out), -1);
    assert_int_equal(edge_calib_push(st, 1.0, 0u, NULL), -1);
    edge_calib_reset(NULL);
    free(storage);
}

static void test_hysteresis_zero_band_high_no_chatter(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = true;
    cfg.enable_low = false;
    cfg.hysteresis_band = 0.0;
    cfg.debounce_ms = 0u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    const struct {
        double y;
        edge_calib_alarm_t alarm;
        edge_calib_event_t event;
    } steps[] = {
        {80.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_HIGH_RAISED},
        {80.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_NONE},
        {80.0, EDGE_CALIB_ALARM_HIGH, EDGE_CALIB_EVENT_NONE},
        {79.999, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_HIGH_CLEARED},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].y, (uint64_t)i, &r), 0);
        assert_int_equal(r.alarm, steps[i].alarm);
        assert_int_equal(r.event, steps[i].event);
    }
    free(storage);
}

static void test_hysteresis_zero_band_low_no_chatter(void **state) {
    (void)state;
    edge_calib_cfg_t cfg = identity_cfg();
    cfg.deadband_abs = 0.0;
    cfg.enable_high = false;
    cfg.enable_low = true;
    cfg.hysteresis_band = 0.0;
    cfg.debounce_ms = 0u;

    void *storage = NULL;
    edge_calib_t *st = new_instance(&cfg, &storage);
    const struct {
        double y;
        edge_calib_alarm_t alarm;
        edge_calib_event_t event;
    } steps[] = {
        {20.0, EDGE_CALIB_ALARM_LOW, EDGE_CALIB_EVENT_LOW_RAISED},
        {20.0, EDGE_CALIB_ALARM_LOW, EDGE_CALIB_EVENT_NONE},
        {20.0, EDGE_CALIB_ALARM_LOW, EDGE_CALIB_EVENT_NONE},
        {20.001, EDGE_CALIB_ALARM_NONE, EDGE_CALIB_EVENT_LOW_CLEARED},
    };
    edge_calib_result_t r;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        assert_int_equal(edge_calib_push(st, steps[i].y, (uint64_t)i, &r), 0);
        assert_int_equal(r.alarm, steps[i].alarm);
        assert_int_equal(r.event, steps[i].event);
    }
    free(storage);
}

static void test_storage_alignment_contract(void **state) {
    (void)state;
    size_t align = edge_calib_storage_alignment();
    assert_true(align > 0u);
    assert_int_equal(align & (align - 1u), 0u);

    edge_calib_cfg_t cfg = identity_cfg();
    size_t size = edge_calib_storage_size();
    unsigned char *raw = malloc(size + align + 1u);
    assert_non_null(raw);
    uintptr_t aligned = ((uintptr_t)raw + align - 1u) & ~(uintptr_t)(align - 1u);
    assert_int_equal(aligned % align, 0u);
    assert_non_null(edge_calib_init_in((void *)aligned, size, &cfg));
    assert_null(edge_calib_init_in((void *)(aligned + 1u), size, &cfg));
    free(raw);
}

static void test_instance_isolation_and_reset(void **state) {
    (void)state;
    edge_calib_cfg_t cfg_a = identity_cfg();
    cfg_a.deadband_abs = 0.5;
    cfg_a.enable_high = true;
    cfg_a.enable_low = false;
    edge_calib_cfg_t cfg_b = identity_cfg();
    cfg_b.a = 0.001;
    cfg_b.b = -0.02;
    cfg_b.c = 0.5;
    cfg_b.d = 1.0;
    cfg_b.deadband_abs = 1.0;
    cfg_b.min_clamp = -1000.0;
    cfg_b.max_clamp = 1000.0;

    void *storage_a = NULL;
    void *storage_b = NULL;
    edge_calib_t *a = new_instance(&cfg_a, &storage_a);
    edge_calib_t *b = new_instance(&cfg_b, &storage_b);
    edge_calib_result_t ra;
    edge_calib_result_t rb;

    assert_int_equal(edge_calib_push(a, 10.0, 0u, &ra), 0);
    assert_true(ra.published);
    assert_true(ra.value == 10.0);
    assert_int_equal(edge_calib_push(b, 10.0, 0u, &rb), 0);
    assert_true(rb.published);
    assert_true(fabs(rb.value - 5.0) < 1e-9);

    assert_int_equal(edge_calib_push(a, 10.2, 1u, &ra), 0);
    assert_false(ra.published);
    assert_int_equal(edge_calib_push(b, 20.0, 1u, &rb), 0);
    assert_true(rb.published);
    assert_true(fabs(rb.value - 11.0) < 1e-9);

    assert_int_equal(edge_calib_push(a, 85.0, 2u, &ra), 0);
    assert_true(ra.published);
    assert_int_equal(ra.alarm, EDGE_CALIB_ALARM_HIGH);
    assert_int_equal(ra.event, EDGE_CALIB_EVENT_HIGH_RAISED);

    assert_int_equal(edge_calib_push(b, 20.0, 2u, &rb), 0);
    assert_false(rb.published);
    assert_true(fabs(rb.value - 11.0) < 1e-9);

    edge_calib_reset(a);
    /* Reset clears last_published, alarm and last_now but keeps cfg. */
    assert_int_equal(edge_calib_push(a, 10.2, 1u, &ra), 0);
    assert_true(ra.published);
    assert_true(ra.value == 10.2);
    assert_int_equal(ra.alarm, EDGE_CALIB_ALARM_NONE);
    assert_int_equal(ra.event, EDGE_CALIB_EVENT_NONE);

    assert_int_equal(edge_calib_push(a, 10.6, 2u, &ra), 0);
    assert_false(ra.published); /* retained deadband_abs = 0.5 */
    free(storage_a);
    free(storage_b);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_cfg_validation),
        cmocka_unit_test(test_poly_calibration_accuracy),
        cmocka_unit_test(test_poly_calibration_clamp_overflow),
        cmocka_unit_test(test_deadband_absolute_strict),
        cmocka_unit_test(test_deadband_relative),
        cmocka_unit_test(test_deadband_max_of_abs_and_ratio),
        cmocka_unit_test(test_deadband_zero_straight_through),
        cmocka_unit_test(test_deadband_filtering_reduction),
        cmocka_unit_test(test_hysteresis_alarm_chatter_prevention),
        cmocka_unit_test(test_alarm_hysteresis_boundaries),
        cmocka_unit_test(test_alarm_debounce_raise),
        cmocka_unit_test(test_alarm_debounce_interrupt_resets),
        cmocka_unit_test(test_alarm_debounce_clear),
        cmocka_unit_test(test_alarm_debounce_zero_direct_jump),
        cmocka_unit_test(test_alarm_not_blocked_by_deadband),
        cmocka_unit_test(test_alarm_enable_gating),
        cmocka_unit_test(test_rejected_samples_leave_state_untouched),
        cmocka_unit_test(test_null_arguments),
        cmocka_unit_test(test_hysteresis_zero_band_high_no_chatter),
        cmocka_unit_test(test_hysteresis_zero_band_low_no_chatter),
        cmocka_unit_test(test_storage_alignment_contract),
        cmocka_unit_test(test_instance_isolation_and_reset),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
