/**
 * @file test_iems_fire_interlock_tick.c
 * @brief D-51 tick wiring: v3 boolean fire inputs, fail-safe, 30s release.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_fire_safety_interlock.h"

#define STEP_MS 100u

static void tick_normal(iems_fire_safety_interlock_t *fire, uint64_t *now_ms) {
    iems_fire_inputs_t in = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL, .active_mask = 0};
    *now_ms += STEP_MS;
    assert_int_equal(iems_fire_interlock_tick(fire, &in, *now_ms), 0);
}

static void tick_fire(iems_fire_safety_interlock_t *fire, uint64_t *now_ms, uint32_t active) {
    iems_fire_inputs_t in = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL, .active_mask = active};
    *now_ms += STEP_MS;
    assert_int_equal(iems_fire_interlock_tick(fire, &in, *now_ms), 0);
}

static void test_tick_rejects_null_and_zero_time(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_inputs_t in = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL, .active_mask = 0};
    iems_fire_interlock_init(&fire);

    assert_int_equal(iems_fire_interlock_tick(NULL, &in, 100), -1);
    assert_int_equal(iems_fire_interlock_tick(&fire, NULL, 100), -1);
    assert_int_equal(iems_fire_interlock_tick(&fire, &in, 0), -1);
    assert_int_equal(fire.tick_count, 0u);
}

static void test_tick_all_inputs_unavailable_never_releases(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;
    /* Missing and stale points both arrive as valid=0 at the tick boundary. */
    iems_fire_inputs_t in = {.valid_mask = 0, .active_mask = 0};

    for (int i = 0; i < 400; i++) {
        now += STEP_MS;
        assert_int_equal(iems_fire_interlock_tick(&fire, &in, now), 0);
        assert_int_equal(fire.current_stage, FIRE_STAGE_NORMAL);
        assert_false(fire.is_gas_released);
        assert_false(fire.is_pcs_emergency_stop);
        assert_false(fire.is_hv_breaker_tripped);
    }
    assert_int_equal(fire.tick_count, 400u);
    assert_int_equal(fire.unavailable_ticks, 400u);
    assert_int_equal(fire.releases, 0u);
}

static void test_tick_stale_active_bits_cannot_release(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;
    /* A stale true reading is not evidence: the valid bit is clear. */
    iems_fire_inputs_t in = {.valid_mask = 0, .active_mask = IEMS_FIRE_INPUT_MASK_ALL};

    for (int i = 0; i < 400; i++) {
        now += STEP_MS;
        assert_int_equal(iems_fire_interlock_tick(&fire, &in, now), 0);
        assert_int_equal(fire.current_stage, FIRE_STAGE_NORMAL);
        assert_false(fire.is_gas_released);
    }
    assert_int_equal(fire.unavailable_ticks, 400u);
    assert_int_equal(fire.releases, 0u);
}

static void test_tick_all_valid_false_stays_normal(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (int i = 0; i < 400; i++) {
        tick_normal(&fire, &now);
        assert_int_equal(fire.current_stage, FIRE_STAGE_NORMAL);
        assert_false(fire.is_sound_light_alarm);
        assert_false(fire.is_ventilation_fan_on);
        assert_false(fire.is_fire_damper_closed);
        assert_false(fire.is_pcs_emergency_stop);
        assert_false(fire.is_hv_breaker_tripped);
        assert_false(fire.is_gas_released);
        assert_int_equal(fire.unavailable_ticks, 0u);
    }
    assert_int_equal(fire.tick_count, 400u);
}

static void test_tick_fire_entry_sets_stage3_without_release(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_normal(&fire, &now);
    tick_fire(&fire, &now, 1u);

    assert_int_equal(fire.current_stage, FIRE_STAGE_3_RELEASE);
    assert_true(fire.is_sound_light_alarm);
    assert_true(fire.is_pcs_emergency_stop);
    assert_true(fire.is_hv_breaker_tripped);
    assert_true(fire.is_fire_damper_closed);
    assert_false(fire.is_ventilation_fan_on);
    assert_false(fire.is_gas_released);
    assert_true(fabs(fire.release_countdown_s - 30.0) < 1e-9);
    assert_int_equal(fire.releases, 0u);
}

static void test_tick_releases_only_after_30s(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_normal(&fire, &now);
    tick_fire(&fire, &now, 1u);

    for (int i = 1; i <= 299; i++) {
        tick_fire(&fire, &now, 1u);
        assert_false(fire.is_gas_released);
        assert_int_equal(fire.current_stage, FIRE_STAGE_3_RELEASE);
    }
    assert_true(fabs(fire.release_countdown_s - 0.1) < 1e-9);

    tick_fire(&fire, &now, 1u);
    assert_true(fire.is_gas_released);
    assert_true(fabs(fire.release_countdown_s) < 1e-9);
    assert_int_equal(fire.releases, 1u);
}

static void test_tick_interruption_resets_countdown(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_normal(&fire, &now);
    tick_fire(&fire, &now, 1u);
    for (int i = 0; i < 100; i++) {
        tick_fire(&fire, &now, 1u);
    }
    assert_true(fabs(fire.release_countdown_s - 20.0) < 1e-9);

    tick_normal(&fire, &now);
    assert_int_equal(fire.current_stage, FIRE_STAGE_NORMAL);
    assert_false(fire.is_gas_released);
    assert_true(fabs(fire.release_countdown_s - 30.0) < 1e-9);

    tick_fire(&fire, &now, 1u);
    assert_int_equal(fire.current_stage, FIRE_STAGE_3_RELEASE);
    assert_false(fire.is_gas_released);
    assert_true(fabs(fire.release_countdown_s - 30.0) < 1e-9);

    for (int i = 1; i <= 299; i++) {
        tick_fire(&fire, &now, 1u);
        assert_false(fire.is_gas_released);
    }
    tick_fire(&fire, &now, 1u);
    assert_true(fire.is_gas_released);
    assert_int_equal(fire.releases, 1u);
}

static void test_tick_clock_regression_skips_without_countdown_change(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_normal(&fire, &now);
    tick_fire(&fire, &now, 1u);
    const uint64_t last = now;
    const uint64_t ticks_before = fire.tick_count;

    iems_fire_inputs_t in = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL, .active_mask = 1u};
    assert_int_equal(iems_fire_interlock_tick(&fire, &in, last), 0);
    assert_int_equal(iems_fire_interlock_tick(&fire, &in, last - STEP_MS), 0);

    assert_int_equal(fire.clock_regressions, 2u);
    assert_int_equal(fire.tick_count, ticks_before);
    assert_true(fabs(fire.release_countdown_s - 30.0) < 1e-9);
    assert_false(fire.is_gas_released);
}

static void test_tick_large_gap_clamps_dt(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_normal(&fire, &now);
    tick_fire(&fire, &now, 1u);

    now += 10500;
    iems_fire_inputs_t in = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL, .active_mask = 1u};
    assert_int_equal(iems_fire_interlock_tick(&fire, &in, now), 0);

    assert_int_equal(fire.dt_clamped, 1u);
    assert_true(fabs(fire.release_countdown_s - 29.0) < 1e-9);
    assert_false(fire.is_gas_released);
}

static void test_tick_valid_danger_wins_over_missing_inputs(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    iems_fire_inputs_t in = {.valid_mask = 0x1u, .active_mask = 0x1u};
    now += STEP_MS;
    assert_int_equal(iems_fire_interlock_tick(&fire, &in, now), 0);
    assert_int_equal(fire.current_stage, FIRE_STAGE_3_RELEASE);
    assert_false(fire.is_gas_released);
    assert_int_equal(fire.unavailable_ticks, 1u);

    in.valid_mask = 0;
    in.active_mask = 0;
    now += STEP_MS;
    assert_int_equal(iems_fire_interlock_tick(&fire, &in, now), 0);
    assert_int_equal(fire.current_stage, FIRE_STAGE_NORMAL);
    assert_false(fire.is_gas_released);
    assert_int_equal(fire.unavailable_ticks, 2u);
}

static void test_tick_release_latches_while_evidence_holds(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_normal(&fire, &now);
    tick_fire(&fire, &now, 1u);
    for (int i = 1; i <= 300; i++) {
        tick_fire(&fire, &now, 1u);
    }
    assert_true(fire.is_gas_released);
    assert_int_equal(fire.releases, 1u);

    for (int i = 0; i < 10; i++) {
        tick_fire(&fire, &now, 1u);
        assert_true(fire.is_gas_released);
    }
    assert_int_equal(fire.releases, 1u);
}

static void test_tick_normal_clears_all_outputs(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_normal(&fire, &now);
    tick_fire(&fire, &now, 1u);
    assert_true(fire.is_pcs_emergency_stop);
    assert_true(fire.is_hv_breaker_tripped);

    tick_normal(&fire, &now);
    assert_int_equal(fire.current_stage, FIRE_STAGE_NORMAL);
    assert_false(fire.is_sound_light_alarm);
    assert_false(fire.is_ventilation_fan_on);
    assert_false(fire.is_fire_damper_closed);
    assert_false(fire.is_pcs_emergency_stop);
    assert_false(fire.is_hv_breaker_tripped);
    assert_false(fire.is_gas_released);
    assert_true(fabs(fire.release_countdown_s - 30.0) < 1e-9);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_tick_rejects_null_and_zero_time),
        cmocka_unit_test(test_tick_all_inputs_unavailable_never_releases),
        cmocka_unit_test(test_tick_stale_active_bits_cannot_release),
        cmocka_unit_test(test_tick_all_valid_false_stays_normal),
        cmocka_unit_test(test_tick_fire_entry_sets_stage3_without_release),
        cmocka_unit_test(test_tick_releases_only_after_30s),
        cmocka_unit_test(test_tick_interruption_resets_countdown),
        cmocka_unit_test(test_tick_clock_regression_skips_without_countdown_change),
        cmocka_unit_test(test_tick_large_gap_clamps_dt),
        cmocka_unit_test(test_tick_valid_danger_wins_over_missing_inputs),
        cmocka_unit_test(test_tick_release_latches_while_evidence_holds),
        cmocka_unit_test(test_tick_normal_clears_all_outputs),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
