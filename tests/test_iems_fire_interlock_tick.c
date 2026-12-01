/**
 * @file test_iems_fire_interlock_tick.c
 * @brief D-51 tick wiring: v3 boolean fire inputs, immediate trip, fail-safe.
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_fire_safety_interlock.h"

#define STEP_MS 100u

static void tick_masks(iems_fire_safety_interlock_t *fire, uint64_t *now_ms, uint32_t valid,
                       uint32_t active) {
    iems_fire_inputs_t in = {.valid_mask = valid, .active_mask = active};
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

static void test_tick_all_inputs_unavailable_never_trips(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (int i = 0; i < 400; i++) {
        tick_masks(&fire, &now, 0, 0);
        assert_false(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
    }
    assert_int_equal(fire.tick_count, 400u);
    assert_int_equal(fire.unavailable_ticks, 400u);
}

static void test_tick_stale_active_bits_cannot_trip(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    /* A stale true reading is not evidence: the valid bit is clear. */
    for (int i = 0; i < 400; i++) {
        tick_masks(&fire, &now, 0, IEMS_FIRE_INPUT_MASK_ALL);
        assert_false(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
    }
    assert_int_equal(fire.unavailable_ticks, 400u);
}

static void test_tick_all_valid_false_no_trip(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (int i = 0; i < 400; i++) {
        tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
        assert_false(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
    }
    assert_int_equal(fire.unavailable_ticks, 0u);
}

static void test_tick_any_valid_danger_trips_same_tick(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    /* LC10 temp, the highest input bit, is enough on its own. */
    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u << 19);
    assert_true(fire.is_pcs_emergency_stop);
    assert_false(fire.is_gas_released);
    assert_false(fire.is_hv_breaker_tripped);
    assert_false(fire.is_fire_damper_closed);
    assert_false(fire.is_ventilation_fan_on);
    assert_false(fire.is_sound_light_alarm);
    assert_int_equal(fire.unavailable_ticks, 0u);
}

static void test_tick_danger_gone_resets_trip(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
    assert_true(fire.is_pcs_emergency_stop);

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    assert_false(fire.is_pcs_emergency_stop);
    assert_false(fire.is_gas_released);
}

static void test_tick_never_sets_gas_released(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (int i = 0; i < 400; i++) {
        tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
        assert_true(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
        assert_false(fire.is_hv_breaker_tripped);
        assert_false(fire.is_fire_damper_closed);
        assert_false(fire.is_ventilation_fan_on);
        assert_false(fire.is_sound_light_alarm);
    }
}

static void test_tick_clock_regression_skips_without_trip_change(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    const uint64_t last = now;

    /* A regression carrying danger must not be evaluated. */
    iems_fire_inputs_t danger = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL,
                                 .active_mask = IEMS_FIRE_INPUT_MASK_ALL};
    assert_int_equal(iems_fire_interlock_tick(&fire, &danger, last), 0);
    assert_false(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.clock_regressions, 1u);

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
    assert_true(fire.is_pcs_emergency_stop);

    /* A regression while tripped leaves the trip unchanged. */
    const uint64_t tripped_at = now;
    assert_int_equal(iems_fire_interlock_tick(&fire, &danger, tripped_at - STEP_MS), 0);
    assert_true(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.clock_regressions, 2u);

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    assert_false(fire.is_pcs_emergency_stop);
}

static void test_tick_valid_danger_wins_over_missing_inputs(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, 0x1u, 0x1u);
    assert_true(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.unavailable_ticks, 1u);

    tick_masks(&fire, &now, 0, 0);
    assert_false(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.unavailable_ticks, 2u);
}

static void test_tick_unavailable_resets_trip(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
    assert_true(fire.is_pcs_emergency_stop);

    tick_masks(&fire, &now, 0, IEMS_FIRE_INPUT_MASK_ALL);
    assert_false(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.unavailable_ticks, 1u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_tick_rejects_null_and_zero_time),
        cmocka_unit_test(test_tick_all_inputs_unavailable_never_trips),
        cmocka_unit_test(test_tick_stale_active_bits_cannot_trip),
        cmocka_unit_test(test_tick_all_valid_false_no_trip),
        cmocka_unit_test(test_tick_any_valid_danger_trips_same_tick),
        cmocka_unit_test(test_tick_danger_gone_resets_trip),
        cmocka_unit_test(test_tick_never_sets_gas_released),
        cmocka_unit_test(test_tick_clock_regression_skips_without_trip_change),
        cmocka_unit_test(test_tick_valid_danger_wins_over_missing_inputs),
        cmocka_unit_test(test_tick_unavailable_resets_trip),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
