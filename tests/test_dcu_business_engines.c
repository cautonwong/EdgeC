/**
 * @file test_dcu_business_engines.c
 * @brief Production Unit Tests for DCU Substation Grid Outage & SOE Alarms
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "dcu_outage_detector.h"
#include "dcu_soe_event_engine.h"

static void test_dcu_outage_detector_and_last_gasp(void** state) {
    (void)state;

    dcu_outage_detector_t detector;
    dcu_outage_detector_init(&detector);

    uint64_t t0 = 1750000000000ULL;

    // Normal supply
    dcu_outage_status_t st =
        dcu_outage_detector_evaluate(&detector, 220.0, 220.0, 220.0, 220.0, 5200, t0);
    assert_int_equal(st, OUTAGE_STATUS_NORMAL);
    assert_int_equal(detector.total_outage_events, 0);

    // Single phase loss
    st = dcu_outage_detector_evaluate(&detector, 5.0, 220.0, 220.0, 220.0, 5100, t0 + 1000);
    assert_int_equal(st, OUTAGE_STATUS_SINGLE_PHASE);
    assert_int_equal(detector.total_outage_events, 1);

    // Full blackout
    st = dcu_outage_detector_evaluate(&detector, 2.0, 3.0, 1.5, 220.0, 4800, t0 + 2000);
    assert_int_equal(st, OUTAGE_STATUS_FULL_BLACKOUT);
    assert_int_equal(detector.supercap_voltage_mv, 4800);
    assert_int_equal(detector.outage_start_timestamp_ms, t0 + 2000);

    // Power restoration
    st = dcu_outage_detector_evaluate(&detector, 220.0, 220.0, 220.0, 220.0, 5000, t0 + 15000);
    assert_int_equal(st, OUTAGE_STATUS_NORMAL);
    assert_int_equal(detector.last_restoration_timestamp_ms, t0 + 15000);
}

static void test_dcu_soe_event_engine(void** state) {
    (void)state;

    dcu_soe_event_engine_t soe;
    dcu_soe_init(&soe);

    uint64_t t0 = 1750000000000ULL;

    // Trigger Overvoltage Alarm (3000)
    int rc = dcu_soe_record_event(&soe, OAD_EVT_OVERVOLTAGE, "10000001", 1, EVT_STATE_TRIGGERED,
                                  265.5, t0, "Phase A Overvoltage 265.5V");
    assert_int_equal(rc, 0);
    assert_int_equal(dcu_soe_get_active_alarms(&soe), 1);
    assert_int_equal(soe.records[0].oad_event_code, 0x3000);
    assert_true(fabs(soe.records[0].trigger_value - 265.5) < 0.001);

    // Trigger Overtemperature Alarm (3015)
    rc = dcu_soe_record_event(&soe, OAD_EVT_TEMP_EXCEEDED, "10000001", 1, EVT_STATE_TRIGGERED, 95.0,
                              t0 + 500, "Terminal Temp 95C Exceeded");
    assert_int_equal(rc, 0);
    assert_int_equal(dcu_soe_get_active_alarms(&soe), 2);

    // Restore Overvoltage
    rc = dcu_soe_record_event(&soe, OAD_EVT_OVERVOLTAGE, "10000001", 1, EVT_STATE_RESTORED, 220.0,
                              t0 + 2000, "Voltage Restored to 220V");
    assert_int_equal(rc, 0);
    assert_int_equal(dcu_soe_get_active_alarms(&soe), 1);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_dcu_outage_detector_and_last_gasp),
        cmocka_unit_test(test_dcu_soe_event_engine),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
