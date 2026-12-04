#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "dcu_outage_detector.h"
#include "dcu_topology_lineloss.h"

static void test_outage_three_phase_normal(void **state) {
    (void)state;
    dcu_outage_detector_t detector;
    dcu_outage_detector_init(&detector);
    assert_int_equal(dcu_outage_detector_evaluate(&detector, 220.0, 221.0, 219.0, 220.0, 5200u, 1000u),
                     OUTAGE_STATUS_NORMAL);
}

static void test_outage_single_phase(void **state) {
    (void)state;
    dcu_outage_detector_t detector;
    dcu_outage_detector_init(&detector);
    assert_int_equal(dcu_outage_detector_evaluate(&detector, 0.0, 221.0, 219.0, 220.0, 5200u, 2000u),
                     OUTAGE_STATUS_SINGLE_PHASE);
}

static void test_outage_full_blackout(void **state) {
    (void)state;
    dcu_outage_detector_t detector;
    dcu_outage_detector_init(&detector);
    assert_int_equal(dcu_outage_detector_evaluate(&detector, 0.0, 0.0, 0.0, 220.0, 5200u, 3000u),
                     OUTAGE_STATUS_FULL_BLACKOUT);
}

static void test_topology_line_loss_nonnegative(void **state) {
    (void)state;
    dcu_topology_engine_t engine;
    dcu_topology_init(&engine);
    assert_int_equal(dcu_topology_update_meter(&engine, "000000000001", 1u, 0u, PHASE_A, 100.0,
                                               220.0, 1.0, 0.98, 20),
                     0);
    assert_int_equal(dcu_topology_compute_analytics(&engine, 110.0, 10.0, 10.0, 10.0, 220.0, 220.0,
                                                    220.0, 1000u),
                     0);
    assert_true(engine.analytics.line_loss_rate_pct >= 0.0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_outage_three_phase_normal),
        cmocka_unit_test(test_outage_single_phase),
        cmocka_unit_test(test_outage_full_blackout),
        cmocka_unit_test(test_topology_line_loss_nonnegative),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
