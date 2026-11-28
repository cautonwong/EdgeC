/**
 * @file test_dcu_698_outage_bridge.c
 * @brief DCU-D3-07b: outage detector -> SOE 3011/3106 bridge
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dcu_698_outage_bridge.h"

static dcu_outage_detector_t g_det;
static dcu_soe_event_engine_t g_soe;
static dcu_698_outage_bridge_t g_br;

static int setup(void** s) {
    (void)s;
    dcu_outage_detector_init(&g_det);
    dcu_soe_init(&g_soe);
    dcu_698_outage_bridge_init(&g_br);
    return 0;
}

static dcu_outage_status_t ev(double u, uint32_t cap, uint64_t t) {
    return dcu_698_outage_bridge_evaluate(&g_br, &g_det, &g_soe, u, u, u, 220.0, cap, t);
}

static void test_blackout_restore_cycle(void** s) {
    (void)s;
    assert_int_equal(ev(220.0, 5200, 1000), OUTAGE_STATUS_NORMAL);
    assert_int_equal(g_soe.total_events_logged, 0);

    assert_int_equal(ev(0.0, 5200, 2000), OUTAGE_STATUS_FULL_BLACKOUT);
    assert_int_equal(g_soe.total_events_logged, 2);
    assert_int_equal(g_soe.records[0].oad_event_code, 0x3011);
    assert_int_equal(g_soe.records[1].oad_event_code, 0x3106);
    assert_int_equal(g_soe.records[0].state, EVT_STATE_TRIGGERED);
    assert_int_equal(g_soe.records[1].state, EVT_STATE_TRIGGERED);
    assert_true(g_soe.records[0].soe_timestamp_ms == 2000);
    assert_int_equal(dcu_soe_get_active_alarms(&g_soe), 2);

    /* steady state: no duplicates */
    assert_int_equal(ev(0.0, 5100, 3000), OUTAGE_STATUS_FULL_BLACKOUT);
    assert_int_equal(ev(0.0, 5000, 4000), OUTAGE_STATUS_FULL_BLACKOUT);
    assert_int_equal(g_soe.total_events_logged, 2);

    assert_int_equal(ev(220.0, 5200, 5000), OUTAGE_STATUS_NORMAL);
    assert_int_equal(g_soe.total_events_logged, 4);
    assert_int_equal(g_soe.records[2].oad_event_code, 0x3011);
    assert_int_equal(g_soe.records[3].oad_event_code, 0x3106);
    assert_int_equal(g_soe.records[2].state, EVT_STATE_RESTORED);
    assert_int_equal(g_soe.records[3].state, EVT_STATE_RESTORED);
    assert_true(g_soe.records[2].soe_timestamp_ms == 5000);
    assert_int_equal(dcu_soe_get_active_alarms(&g_soe), 0);

    assert_int_equal(ev(220.0, 5200, 6000), OUTAGE_STATUS_NORMAL);
    assert_int_equal(g_soe.total_events_logged, 4);

    /* second outage re-arms */
    assert_int_equal(ev(0.0, 5200, 7000), OUTAGE_STATUS_FULL_BLACKOUT);
    assert_int_equal(g_soe.total_events_logged, 6);
}

static void test_single_phase_no_records(void** s) {
    (void)s;
    dcu_outage_status_t st = dcu_698_outage_bridge_evaluate(&g_br, &g_det, &g_soe, 0.0, 220.0,
                                                            220.0, 220.0, 5200, 1000);
    assert_int_not_equal(st, OUTAGE_STATUS_FULL_BLACKOUT);
    assert_int_equal(g_soe.total_events_logged, 0);
}

static void test_null_args(void** s) {
    (void)s;
    assert_int_equal(dcu_698_outage_bridge_evaluate(NULL, &g_det, &g_soe, 0, 0, 0, 220, 0, 0),
                     OUTAGE_STATUS_NORMAL);
    assert_int_equal(dcu_698_outage_bridge_evaluate(&g_br, NULL, &g_soe, 0, 0, 0, 220, 0, 0),
                     OUTAGE_STATUS_NORMAL);
    assert_int_equal(dcu_698_outage_bridge_evaluate(&g_br, &g_det, NULL, 0, 0, 0, 220, 0, 0),
                     OUTAGE_STATUS_NORMAL);
    dcu_698_outage_bridge_init(NULL);
    assert_int_equal(g_soe.total_events_logged, 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup(test_blackout_restore_cycle, setup),
        cmocka_unit_test_setup(test_single_phase_no_records, setup),
        cmocka_unit_test_setup(test_null_args, setup),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
