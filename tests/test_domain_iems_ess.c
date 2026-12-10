#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_fire_safety_interlock.h"
#include "iems_tou_demand.h"

static void test_tou_period_lookup(void **state) {
    (void)state;
    iems_td_period_t periods[2] = {
        {.start_sec = 0u, .end_sec = 8u * 3600u},
        {.start_sec = 8u * 3600u, .end_sec = 24u * 3600u},
    };
    assert_int_equal(iems_td_find_period(periods, 2u, 3600u), 0);
    assert_int_equal(iems_td_find_period(periods, 2u, 9u * 3600u), 1);
    assert_int_equal(iems_td_find_period(periods, 2u, 23u * 3600u), 1);
}

static void test_fire_interlock_tick_trips_on_active_input(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);

    iems_fire_inputs_t inputs = {.valid_mask = 0x3u, .active_mask = 0x1u};
    assert_int_equal(iems_fire_interlock_tick(&fire, &inputs, 1000u), 0);
    assert_true(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.current_stage, FIRE_STAGE_NORMAL);

    iems_fire_inputs_t clear = {.valid_mask = 0x3u, .active_mask = 0x0u};
    assert_int_equal(iems_fire_interlock_tick(&fire, &clear, 1100u), 0);
    /* A partial-valid clear is not a confirmed all-clear sample. */
    assert_true(fire.is_pcs_emergency_stop);

    iems_fire_inputs_t full_clear = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL,
                                     .active_mask = 0x0u};
    assert_int_equal(iems_fire_interlock_tick(&fire, &full_clear, 1200u), 0);
    assert_false(fire.is_pcs_emergency_stop);
}

static void test_fire_interlock_rejects_clock_regression(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    iems_fire_inputs_t inputs = {.valid_mask = 0x3u, .active_mask = 0x1u};
    assert_int_equal(iems_fire_interlock_tick(&fire, &inputs, 2000u), 0);
    assert_int_equal(iems_fire_interlock_tick(&fire, &inputs, 1000u), 0);
    assert_int_equal(fire.clock_regressions, 1u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_tou_period_lookup),
        cmocka_unit_test(test_fire_interlock_tick_trips_on_active_input),
        cmocka_unit_test(test_fire_interlock_rejects_clock_regression),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
