/**
 * @file test_iems_business_engines.c
 * @brief Production Unit Tests for IEMS Renewable Energy Microgrid Coordinator, PCS VSG & BMS
 * Cluster Engine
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

#include "iems_bms_cluster_engine.h"
#include "iems_microgrid_coordinator.h"
#include "iems_pcs_controller.h"

static void test_iems_microgrid_zero_export_and_tou(void** state) {
    (void)state;

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);  // 630kVA Transformer, 500kW Demand Limit

    iems_tou_planner_t planner;
    iems_coordinator_setup_default_tou(&planner);

    // Scenario 1: Normal 02:00 (Valley Hour) -> TOU Charge 100kW
    int rc = iems_coordinator_evaluate_cycle(&coord, 150.0, 0.0, 50.0, 0.0, 50.0, 2, 0, &planner);
    assert_int_equal(rc, 0);
    assert_true(fabs(coord.target_pcs_power_kw - (-100.0)) < 0.001);  // -100 kW charging
    assert_false(coord.is_anti_reverse_active);
    assert_false(coord.is_demand_shaving_active);

    // Scenario 2: Peak Shaving (09:00, factory load spikes to 650 kW > 500 kW limit)
    rc = iems_coordinator_evaluate_cycle(&coord, 500.0, 50.0, 650.0, 0.0, 80.0, 9, 0, &planner);
    assert_int_equal(rc, 0);
    assert_true(coord.is_demand_shaving_active);
    // Net load = 650 - 50 = 600 kW -> Required shaving = 600 - 500 = 100 kW
    assert_true(fabs(coord.target_pcs_power_kw - 100.0) < 0.001);

    // Scenario 3: Anti-Reverse Power Flow (Zero Export)
    // Strong solar 200kW, factory load only 30kW -> Net generation surplus, grid power drops to
    // -20kW (< 5kW deadband)
    rc = iems_coordinator_evaluate_cycle(&coord, -20.0, 200.0, 30.0, 0.0, 60.0, 12, 0, &planner);
    assert_int_equal(rc, 0);
    assert_true(coord.is_anti_reverse_active);
    // Surplus = 5 - (-20) = 25 kW -> PCS commanded to absorb additional 25 kW
    assert_true(coord.target_pcs_power_kw < -80.0);

    // Scenario 4: Anti-Reverse with Battery Full (SOC=96% > 95%) -> Solar Derating
    rc = iems_coordinator_evaluate_cycle(&coord, -20.0, 200.0, 30.0, 0.0, 96.0, 12, 0, &planner);
    assert_int_equal(rc, 0);
    assert_true(coord.is_anti_reverse_active);
    // PV output must be curtailed by surplus (25kW) -> target PV = 200 - 25 = 175 kW
    assert_true(fabs(coord.target_pv_limit_kw - 175.0) < 0.001);
}

static void test_iems_pcs_vsg_and_droop(void** state) {
    (void)state;

    iems_pcs_controller_t pcs;
    iems_pcs_init(&pcs, 250.0);  // 250 kW PCS

    assert_int_equal(pcs.mode, PCS_MODE_STANDBY);

    // 1. Switch to PQ mode and dispatch 150 kW discharge
    assert_int_equal(iems_pcs_set_mode(&pcs, PCS_MODE_GRID_PQ), 0);
    int rc = iems_pcs_exec_pq_control(&pcs, 150.0, 0.0);
    assert_int_equal(rc, 0);
    assert_true(fabs(pcs.current_active_kw - 150.0) < 0.001);

    // 2. Switch to VSG mode
    assert_int_equal(iems_pcs_set_mode(&pcs, PCS_MODE_VSG), 0);

    // Grid frequency drops to 49.80 Hz (-0.20 Hz drop), df/dt = -0.5 Hz/s, voltage drops to 390V
    // (-10V drop) Delta_P = -20 * (-0.20) - 5 * (-0.5) = +4.0 + 2.5 = +6.5 kW Delta_Q = -2.5 *
    // (-10.0) = +25.0 kVAR
    rc = iems_pcs_exec_vsg_cycle(&pcs, 390.0, 49.80, -0.5, 100.0, 0.0);
    assert_int_equal(rc, 0);
    assert_true(fabs(pcs.current_active_kw - 106.5) < 0.01);
    assert_true(fabs(pcs.current_reactive_kvar - 25.0) < 0.01);

    // 3. Switch to VF Islanding Black Start Mode
    assert_int_equal(iems_pcs_set_mode(&pcs, PCS_MODE_ISLAND_VF), 0);
    rc = iems_pcs_exec_black_start(&pcs, 400.0, 50.0);
    assert_int_equal(rc, 0);
    assert_true(pcs.is_black_start_ready);
    assert_false(pcs.is_grid_connected);
}

static void test_iems_bms_cluster_16_racks(void** state) {
    (void)state;

    iems_bms_cluster_engine_t cluster;
    iems_bms_cluster_init(&cluster);

    // Rack 1: Normal (768V, 50A, SOC 85%, SOH 98%, Vmax 3.45V, Vmin 3.38V -> Diff 70mV > 50mV
    // balancing, Temp 32C, dT 0.1C/min, R_iso 500k)
    assert_int_equal(iems_bms_update_rack(&cluster, 1, "RACK_01", 768.0, 50.0, 85.0, 98.0, 3.450,
                                          3.380, 32.0, 28.0, 0.1, 500.0),
                     0);
    assert_true(cluster.racks[0].is_balancing_active);
    assert_int_equal(cluster.racks[0].alarm_level, BMS_ALARM_LEVEL_1);

    // Rack 2: Voltage Mismatch for Circulating Current Check (750V vs 768V -> Diff 18V > 10V)
    assert_int_equal(iems_bms_update_rack(&cluster, 2, "RACK_02", 750.0, 48.0, 82.0, 97.0, 3.400,
                                          3.390, 30.0, 29.0, 0.05, 600.0),
                     0);

    // Evaluate cluster metrics
    int rc = iems_bms_evaluate_cluster_safety(&cluster);
    assert_int_equal(rc, 0);
    assert_int_equal(cluster.active_rack_count, 2);
    assert_true(cluster.is_circulating_risk);  // Circulating current risk flagged!
    assert_false(cluster.is_emergency_trip);

    // Rack 3: Thermal Runaway Simulation (dT/dt = 1.5 C/min > 1.0 C/min)
    assert_int_equal(iems_bms_update_rack(&cluster, 3, "RACK_03", 765.0, 50.0, 80.0, 95.0, 3.420,
                                          3.400, 56.0, 48.0, 1.5, 30.0),
                     0);
    assert_int_equal(cluster.racks[2].alarm_level, BMS_ALARM_LEVEL_3);

    iems_bms_evaluate_cluster_safety(&cluster);
    assert_true(cluster.is_emergency_trip);  // Emergency Level 3 Trip activated!
}

/* c17 A5: the PCS controller keeps its hardware rating and accepts the
 * configured charge/discharge limits from the site envelope. A limit above
 * the rating is clamped explicitly and counted, never silently. */
static void test_iems_pcs_power_limits(void** state) {
    (void)state;

    iems_pcs_controller_t pcs;
    iems_pcs_init(&pcs, 250.0);
    assert_float_equal(pcs.hardware_max_charge_kw, 250.0, 0.001);
    assert_float_equal(pcs.hardware_max_discharge_kw, 250.0, 0.001);
    assert_float_equal(pcs.max_charge_kw, 250.0, 0.001);
    assert_float_equal(pcs.max_discharge_kw, 250.0, 0.001);
    assert_int_equal(pcs.hardware_clamp_count, 0u);

    /* Within the rating: no clamp, no counter. */
    assert_int_equal(iems_pcs_set_power_limits(&pcs, 200.0, 220.0), 0);
    assert_float_equal(pcs.max_charge_kw, 200.0, 0.001);
    assert_float_equal(pcs.max_discharge_kw, 220.0, 0.001);
    assert_int_equal(pcs.hardware_clamp_count, 0u);
    assert_int_equal(iems_pcs_set_mode(&pcs, PCS_MODE_GRID_PQ), 0);
    assert_int_equal(iems_pcs_exec_pq_control(&pcs, 1000.0, 0.0), 0);
    assert_float_equal(pcs.current_active_kw, 220.0, 0.001);
    assert_int_equal(iems_pcs_exec_pq_control(&pcs, -1000.0, 0.0), 0);
    assert_float_equal(pcs.current_active_kw, -200.0, 0.001);

    /* One direction above the rating: explicit clamp plus one count. */
    assert_int_equal(iems_pcs_set_power_limits(&pcs, 300.0, 100.0), 0);
    assert_float_equal(pcs.max_charge_kw, 250.0, 0.001);
    assert_float_equal(pcs.max_discharge_kw, 100.0, 0.001);
    assert_int_equal(pcs.hardware_clamp_count, 1u);
    printf("c17 pcs limits 300/100 -> %.1f/%.1f clamps=%u\n", pcs.max_charge_kw,
           pcs.max_discharge_kw, (unsigned)pcs.hardware_clamp_count);

    /* Both directions above the rating: two more counted clamps. */
    assert_int_equal(iems_pcs_set_power_limits(&pcs, 251.0, 251.0), 0);
    assert_float_equal(pcs.max_charge_kw, 250.0, 0.001);
    assert_float_equal(pcs.max_discharge_kw, 250.0, 0.001);
    assert_int_equal(pcs.hardware_clamp_count, 3u);

    /* Explicit zero disables a direction without touching the counter. */
    assert_int_equal(iems_pcs_set_power_limits(&pcs, 0.0, 0.0), 0);
    assert_float_equal(pcs.max_charge_kw, 0.0, 0.001);
    assert_float_equal(pcs.max_discharge_kw, 0.0, 0.001);
    assert_int_equal(pcs.hardware_clamp_count, 3u);
    assert_int_equal(iems_pcs_exec_pq_control(&pcs, 100.0, 0.0), 0);
    assert_float_equal(pcs.current_active_kw, 0.0, 0.001);

    /* Invalid requests are rejected without changing the limits or counter. */
    assert_int_equal(iems_pcs_set_power_limits(&pcs, 200.0, 220.0), 0);
    assert_int_equal(iems_pcs_set_power_limits(&pcs, -1.0, 220.0), -1);
    assert_int_equal(iems_pcs_set_power_limits(&pcs, NAN, 220.0), -1);
    assert_int_equal(iems_pcs_set_power_limits(&pcs, 220.0, NAN), -1);
    assert_int_equal(iems_pcs_set_power_limits(&pcs, INFINITY, 220.0), -1);
    assert_int_equal(iems_pcs_set_power_limits(&pcs, 220.0, -INFINITY), -1);
    assert_float_equal(pcs.max_charge_kw, 200.0, 0.001);
    assert_float_equal(pcs.max_discharge_kw, 220.0, 0.001);
    assert_int_equal(pcs.hardware_clamp_count, 3u);
    assert_int_equal(iems_pcs_set_power_limits(NULL, 1.0, 1.0), -1);
}

/* Defense: an invalid rack sample (SOC 150 / NaN) is latched as the highest
 * alarm but excluded from the aggregate mean and active rack count. */
static void test_iems_bms_invalid_sample_excluded_from_aggregate(void** state) {
    (void)state;
    iems_bms_cluster_engine_t cluster;
    iems_bms_cluster_init(&cluster);
    assert_int_equal(iems_bms_update_rack(&cluster, 1, "R1", 750.0, 10.0, 60.0, 98.0, 3.40, 3.39,
                                          28.0, 27.0, 0.1, 500.0),
                     0);
    assert_int_equal(iems_bms_update_rack(&cluster, 2, "R2", 750.0, 10.0, 150.0, 98.0, 3.40, 3.39,
                                          28.0, 27.0, 0.1, 500.0),
                     0);
    assert_int_equal(cluster.racks[1].alarm_level, BMS_ALARM_LEVEL_3);
    assert_false(cluster.racks[1].sample_valid);
    assert_int_equal(iems_bms_evaluate_cluster_safety(&cluster), 0);
    assert_int_equal(cluster.active_rack_count, 1u);
    assert_float_equal(cluster.sys_avg_soc_pct, 60.0, 1e-6);
    assert_true(cluster.is_emergency_trip);

    /* NaN sample is likewise excluded instead of poisoning the mean. */
    assert_int_equal(iems_bms_update_rack(&cluster, 2, "R2", 750.0, 10.0, NAN, 98.0, 3.40, 3.39,
                                          28.0, 27.0, 0.1, 500.0),
                     0);
    assert_false(cluster.racks[1].sample_valid);
    assert_int_equal(iems_bms_evaluate_cluster_safety(&cluster), 0);
    assert_int_equal(cluster.active_rack_count, 1u);
    assert_float_equal(cluster.sys_avg_soc_pct, 60.0, 1e-6);
    assert_true(cluster.is_emergency_trip);

    /* All racks invalid: no active rack or aggregate mean remains. */
    assert_int_equal(iems_bms_update_rack(&cluster, 1, "R1", 750.0, 10.0, NAN, 98.0, 3.40, 3.39,
                                          28.0, 27.0, 0.1, 500.0),
                     0);
    assert_int_equal(iems_bms_evaluate_cluster_safety(&cluster), 0);
    assert_int_equal(cluster.active_rack_count, 0u);
    assert_float_equal(cluster.sys_avg_soc_pct, 0.0, 1e-9);
    assert_true(cluster.is_emergency_trip);
}

/* P2-3: NaN/Inf telemetry is the highest alarm, never NONE; when every rack
 * goes offline the aggregate outputs are cleared and circulating risk resets. */
static void test_iems_bms_nan_and_all_offline(void** state) {
    (void)state;
    iems_bms_cluster_engine_t cluster;
    iems_bms_cluster_init(&cluster);

    assert_int_equal(iems_bms_update_rack(&cluster, 1, "R1", 750.0, 10.0, NAN, 98.0, 3.40, 3.38,
                                          28.0, 26.0, 0.1, 500.0),
                     0);
    assert_int_equal(cluster.racks[0].alarm_level, BMS_ALARM_LEVEL_3);
    assert_false(cluster.racks[0].sample_valid);
    assert_int_equal(iems_bms_evaluate_cluster_safety(&cluster), 0);
    assert_true(cluster.is_emergency_trip);

    /* Non-finite temperature/voltage/current also fail closed. */
    const double bad[] = {INFINITY, NAN, -INFINITY};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        assert_int_equal(iems_bms_update_rack(&cluster, 1, "R1", 750.0, 10.0, 50.0, 98.0, 3.40,
                                              3.38, bad[i], 26.0, 0.1, 500.0),
                         0);
        assert_int_equal(cluster.racks[0].alarm_level, BMS_ALARM_LEVEL_3);
        assert_int_equal(iems_bms_update_rack(&cluster, 1, "R1", 750.0, 10.0, 50.0, 98.0, 3.40,
                                              3.38, 28.0, 26.0, 0.1, bad[i]),
                         0);
        assert_int_equal(cluster.racks[0].alarm_level, BMS_ALARM_LEVEL_3);
        assert_int_equal(iems_bms_update_rack(&cluster, 1, "R1", bad[i], 10.0, 50.0, 98.0, 3.40,
                                              3.38, 28.0, 26.0, 0.1, 500.0),
                         0);
        assert_int_equal(cluster.racks[0].alarm_level, BMS_ALARM_LEVEL_3);
    }

    /* Healthy two-rack cluster populates the aggregate + circulating risk. */
    iems_bms_cluster_init(&cluster);
    assert_int_equal(iems_bms_update_rack(&cluster, 1, "R1", 780.0, 20.0, 60.0, 98.0, 3.40, 3.39,
                                          28.0, 27.0, 0.1, 500.0),
                     0);
    assert_int_equal(iems_bms_update_rack(&cluster, 2, "R2", 760.0, 20.0, 40.0, 98.0, 3.40, 3.39,
                                          28.0, 27.0, 0.1, 500.0),
                     0);
    assert_int_equal(iems_bms_evaluate_cluster_safety(&cluster), 0);
    assert_int_equal(cluster.active_rack_count, 2u);
    assert_true(cluster.is_circulating_risk);
    assert_true(cluster.sys_avg_soc_pct > 0.0);
    assert_true(cluster.sys_total_power_kw > 0.0);
    assert_true(cluster.sys_max_cell_v > 0.0);

    /* All racks offline: outputs cleared, no stale values, risk reset. */
    cluster.racks[0].is_online = false;
    cluster.racks[1].is_online = false;
    assert_int_equal(iems_bms_evaluate_cluster_safety(&cluster), 0);
    assert_int_equal(cluster.active_rack_count, 0u);
    assert_false(cluster.is_circulating_risk);
    assert_false(cluster.is_emergency_trip);
    assert_float_equal(cluster.sys_total_voltage_v, 0.0, 1e-9);
    assert_float_equal(cluster.sys_total_current_a, 0.0, 1e-9);
    assert_float_equal(cluster.sys_total_power_kw, 0.0, 1e-9);
    assert_float_equal(cluster.sys_avg_soc_pct, 0.0, 1e-9);
    assert_float_equal(cluster.sys_avg_soh_pct, 0.0, 1e-9);
    assert_float_equal(cluster.sys_max_cell_v, 0.0, 1e-9);
    assert_float_equal(cluster.sys_min_cell_v, 0.0, 1e-9);
    assert_float_equal(cluster.sys_max_cell_t, 0.0, 1e-9);
}

/* P2-4: non-finite PCS controller inputs are rejected without state change. */
static void test_iems_pcs_nonfinite_rejected(void** state) {
    (void)state;
    iems_pcs_controller_t pcs;
    iems_pcs_init(&pcs, 250.0);
    assert_int_equal(iems_pcs_set_mode(&pcs, PCS_MODE_GRID_PQ), 0);
    assert_int_equal(iems_pcs_exec_pq_control(&pcs, 120.0, 30.0), 0);
    assert_float_equal(pcs.current_active_kw, 120.0, 1e-6);
    assert_float_equal(pcs.current_reactive_kvar, 30.0, 1e-6);

    assert_int_equal(iems_pcs_exec_pq_control(&pcs, NAN, 10.0), -1);
    assert_int_equal(iems_pcs_exec_pq_control(&pcs, 10.0, INFINITY), -1);
    assert_float_equal(pcs.current_active_kw, 120.0, 1e-6);
    assert_float_equal(pcs.current_reactive_kvar, 30.0, 1e-6);

    assert_int_equal(iems_pcs_set_reactive_kvar(&pcs, NAN), -1);
    assert_int_equal(iems_pcs_set_reactive_kvar(&pcs, INFINITY), -1);
    assert_int_equal(iems_pcs_set_reactive_kvar(&pcs, -INFINITY), -1);
    assert_float_equal(pcs.current_reactive_kvar, 30.0, 1e-6);

    assert_int_equal(iems_pcs_set_mode(&pcs, PCS_MODE_VSG), 0);
    assert_int_equal(iems_pcs_exec_vsg_cycle(&pcs, 390.0, 49.8, -0.5, 100.0, 0.0), 0);
    const double p_before = pcs.current_active_kw;
    const double q_before = pcs.current_reactive_kvar;
    const double v_before = pcs.measured_voltage_v;
    const double f_before = pcs.measured_freq_hz;
    assert_int_equal(iems_pcs_exec_vsg_cycle(&pcs, NAN, 49.8, -0.5, 100.0, 0.0), -1);
    assert_int_equal(iems_pcs_exec_vsg_cycle(&pcs, 390.0, INFINITY, -0.5, 100.0, 0.0), -1);
    assert_int_equal(iems_pcs_exec_vsg_cycle(&pcs, 390.0, 49.8, NAN, 100.0, 0.0), -1);
    assert_int_equal(iems_pcs_exec_vsg_cycle(&pcs, 390.0, 49.8, -0.5, INFINITY, 0.0), -1);
    assert_int_equal(iems_pcs_exec_vsg_cycle(&pcs, 390.0, 49.8, -0.5, 100.0, NAN), -1);
    assert_float_equal(pcs.current_active_kw, p_before, 1e-6);
    assert_float_equal(pcs.current_reactive_kvar, q_before, 1e-6);
    assert_float_equal(pcs.measured_voltage_v, v_before, 1e-6);
    assert_float_equal(pcs.measured_freq_hz, f_before, 1e-6);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_iems_microgrid_zero_export_and_tou),
        cmocka_unit_test(test_iems_pcs_vsg_and_droop),
        cmocka_unit_test(test_iems_pcs_power_limits),
        cmocka_unit_test(test_iems_bms_cluster_16_racks),
        cmocka_unit_test(test_iems_bms_nan_and_all_offline),
        cmocka_unit_test(test_iems_bms_invalid_sample_excluded_from_aggregate),
        cmocka_unit_test(test_iems_pcs_nonfinite_rejected),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
