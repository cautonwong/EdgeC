#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "dcu_outage_detector.h"
#include "dcu_relay_control.h"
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

static void test_relay_control_plan_maps_methods(void** state);
int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_outage_three_phase_normal),
        cmocka_unit_test(test_outage_single_phase),
        cmocka_unit_test(test_outage_full_blackout),
        cmocka_unit_test(test_topology_line_loss_nonnegative),
        cmocka_unit_test(test_relay_control_plan_maps_methods),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}

/* OI 8000 M129/130/131：领域只做方法语义归一，目标解析由产品点位表给。 */
static void test_relay_control_plan_maps_methods(void** state) {
    (void)state;
    edge_relay_command_t cmd;
    assert_int_equal(dcu_relay_control_plan(129, 0x20000400u, "202610180001", 5, &cmd), 0);
    assert_int_equal(cmd.action, EDGE_RELAY_TRIP);
    assert_int_equal(cmd.control_oi, 0x8000);
    assert_int_equal(cmd.method, 129);
    assert_int_equal(cmd.do_channel, 5);
    assert_string_equal(cmd.meter_addr, "202610180001");
    assert_int_equal(dcu_relay_control_plan(130, 0x20000400u, "202610180001", 5, &cmd), 0);
    assert_int_equal(cmd.action, EDGE_RELAY_CLOSE);
    assert_int_equal(dcu_relay_control_plan(131, 0x20000400u, "202610180001", 5, &cmd), 0);
    assert_int_equal(cmd.action, EDGE_RELAY_CLOSE);
    /* 127/128 是告警方法，产品无告警输出。 */
    assert_int_equal(dcu_relay_control_plan(127, 0x20000400u, "202610180001", 5, &cmd),
                     DCU_RELAY_UNSUPPORTED);
    assert_int_equal(dcu_relay_control_plan(128, 0x20000400u, "202610180001", 5, &cmd),
                     DCU_RELAY_UNSUPPORTED);
    /* 未解析到目标 -> HW_GATED。 */
    assert_int_equal(dcu_relay_control_plan(129, 0x20000400u, NULL, 5, &cmd),
                     DCU_RELAY_HW_GATED);
    assert_int_equal(dcu_relay_control_plan(129, 0x20000400u, "", 5, &cmd),
                     DCU_RELAY_HW_GATED);
}
