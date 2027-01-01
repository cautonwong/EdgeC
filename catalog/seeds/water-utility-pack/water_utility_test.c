/* water-utility-pack host test (gcc-run, no SDK, no heap).
 *
 * Every expected value below is derived by hand from the task brief / header
 * spec, never from implementation output.  The independent derivations are
 * written next to each case.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror \
 *       catalog/seeds/water-utility-pack/water_utility.c \
 *       catalog/seeds/water-utility-pack/water_utility_test.c -lm \
 *       -o /tmp/water_utility_test && /tmp/water_utility_test
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "water_utility.h"

static int checks;
static int failures;

static void check_true(const char *name, int cond) {
    checks++;
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", name);
        failures++;
    }
}

static void check_int(const char *name, long got, long want) {
    checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %ld want %ld\n", name, got, want);
        failures++;
    }
}

static void check_near(const char *name, double got, double want, double tol) {
    checks++;
    if (!(fabs(got - want) <= tol)) {
        fprintf(stderr, "FAIL %s: got %.12g want %.12g\n", name, got, want);
        failures++;
    }
}

static wu_input_t base_input(void) {
    wu_input_t in;
    memset(&in, 0, sizeof(in));
    in.flow_m3h = 120.0;
    in.pressure_kpa = 350.0;
    in.level_m = 2.5;
    in.turbidity_ntu = 0.5;
    in.residual_cl_mg_l = 1.0;
    in.ph = 7.2;
    for (int i = 0; i < WU_PUMPS; i++) {
        in.pump_running[i] = false;
        in.pump_runtime_h[i] = 100.0;
    }
    in.supply_m3 = 10000.0;
    in.billed_m3 = 8500.0;
    in.age_s = 5u;
    in.quality_good = true;
    return in;
}

static void test_start_pump_shortest_runtime(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    /* low threshold = 350 - 20 = 330 kPa; 300 < 330 => need one more pump.
     * running: pump0 (500h), pump3 (200h); stopped: pump1 80h, pump2 12h.
     * shortest stopped runtime = pump2 (12h), so pump2 must START (index 2),
     * not a fixed pump0/pump1. running=2, target = 2 + 1 = 3. */
    in.pressure_kpa = 300.0;
    in.pump_running[0] = true;
    in.pump_running[3] = true;
    in.pump_runtime_h[0] = 500.0;
    in.pump_runtime_h[1] = 80.0;
    in.pump_runtime_h[2] = 12.0;
    in.pump_runtime_h[3] = 200.0;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("start reason", d.reason, WU_REASON_START_PUMP);
    check_int("start cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
    check_int("start cmd1", d.pump_cmd[1], WU_PUMP_HOLD);
    check_int("start cmd2", d.pump_cmd[2], WU_PUMP_START);
    check_int("start cmd3", d.pump_cmd[3], WU_PUMP_HOLD);
    check_int("start target", d.target_running, 3);
    check_int("start dry_run", d.dry_run, false);
    check_int("start flags", d.flags, 0);
    check_int("start leak_valid", d.leak_valid, true);
    /* (10000 - 8500) / 10000 * 100 = 1500 / 10000 * 100 = 15.0 % */
    check_near("start leak", d.leak_rate_pct, 15.0, 1e-9);
    check_int("start alarms", d.alarm_mask, 0);
}

static void test_start_tie_uses_lowest_index(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    /* pressure 300 < 330; stopped pump1 and pump3 both 30h => tie -> pump1
     * (lowest index 1) starts. running: pump0, pump2 => target 2 + 1 = 3. */
    in.pressure_kpa = 300.0;
    in.pump_running[0] = true;
    in.pump_running[2] = true;
    in.pump_runtime_h[0] = 500.0;
    in.pump_runtime_h[1] = 30.0;
    in.pump_runtime_h[2] = 400.0;
    in.pump_runtime_h[3] = 30.0;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("tie-start reason", d.reason, WU_REASON_START_PUMP);
    check_int("tie-start cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
    check_int("tie-start cmd1", d.pump_cmd[1], WU_PUMP_START);
    check_int("tie-start cmd2", d.pump_cmd[2], WU_PUMP_HOLD);
    check_int("tie-start cmd3", d.pump_cmd[3], WU_PUMP_HOLD);
    check_int("tie-start target", d.target_running, 3);
}

static void test_stop_pump_longest_runtime(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    /* high threshold = 350 + 20 = 370 kPa; 400 > 370 => stop one running
     * pump. running: pump0 100h, pump1 900h, pump3 400h; longest = pump1
     * (900h) -> pump1 STOP (index 1). running=3, target = 3 - 1 = 2. */
    in.pressure_kpa = 400.0;
    in.pump_running[0] = true;
    in.pump_running[1] = true;
    in.pump_running[3] = true;
    in.pump_runtime_h[0] = 100.0;
    in.pump_runtime_h[1] = 900.0;
    in.pump_runtime_h[2] = 20.0;
    in.pump_runtime_h[3] = 400.0;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("stop reason", d.reason, WU_REASON_STOP_PUMP);
    check_int("stop cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
    check_int("stop cmd1", d.pump_cmd[1], WU_PUMP_STOP);
    check_int("stop cmd2", d.pump_cmd[2], WU_PUMP_HOLD);
    check_int("stop cmd3", d.pump_cmd[3], WU_PUMP_HOLD);
    check_int("stop target", d.target_running, 2);
    check_int("stop flags", d.flags, 0);
}

static void test_stop_tie_uses_lowest_index(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    /* pressure 400 > 370; running pump1 and pump2 both 60h (pump0 20h) =>
     * longest tie -> pump1 (lowest index 1) stops. running=3 -> target=2. */
    in.pressure_kpa = 400.0;
    in.pump_running[0] = true;
    in.pump_running[1] = true;
    in.pump_running[2] = true;
    in.pump_runtime_h[0] = 20.0;
    in.pump_runtime_h[1] = 60.0;
    in.pump_runtime_h[2] = 60.0;
    in.pump_runtime_h[3] = 0.0;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("tie-stop reason", d.reason, WU_REASON_STOP_PUMP);
    check_int("tie-stop cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
    check_int("tie-stop cmd1", d.pump_cmd[1], WU_PUMP_STOP);
    check_int("tie-stop cmd2", d.pump_cmd[2], WU_PUMP_HOLD);
    check_int("tie-stop cmd3", d.pump_cmd[3], WU_PUMP_HOLD);
    check_int("tie-stop target", d.target_running, 2);
}

static void test_deadband_hold(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    /* pressure 340 in [330, 370] => all HOLD, target = running count 2;
     * both boundaries (330, 370) are also inside the deadband (strict < / >). */
    in.pressure_kpa = 340.0;
    in.pump_running[0] = true;
    in.pump_running[2] = true;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("deadband reason", d.reason, WU_REASON_DEADBAND);
    check_int("deadband cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
    check_int("deadband cmd1", d.pump_cmd[1], WU_PUMP_HOLD);
    check_int("deadband cmd2", d.pump_cmd[2], WU_PUMP_HOLD);
    check_int("deadband cmd3", d.pump_cmd[3], WU_PUMP_HOLD);
    check_int("deadband target", d.target_running, 2);
    check_int("deadband flags", d.flags, 0);

    in.pressure_kpa = 330.0;
    d = wu_evaluate(cfg, &in);
    check_int("deadband-low-edge reason", d.reason, WU_REASON_DEADBAND);
    check_int("deadband-low-edge target", d.target_running, 2);
    check_int("deadband-low-edge cmd2", d.pump_cmd[2], WU_PUMP_HOLD);

    in.pressure_kpa = 370.0;
    d = wu_evaluate(cfg, &in);
    check_int("deadband-high-edge reason", d.reason, WU_REASON_DEADBAND);
    check_int("deadband-high-edge target", d.target_running, 2);
    check_int("deadband-high-edge cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
}

static void test_saturated_hold(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    /* pressure 300 < 330 but all four pumps running: no stopped pump to start
     * -> all HOLD, target = 4, reason pressure_low_saturated. */
    in.pressure_kpa = 300.0;
    for (int i = 0; i < WU_PUMPS; i++) in.pump_running[i] = true;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("sat-low reason", d.reason, WU_REASON_PRESSURE_LOW_SATURATED);
    check_int("sat-low target", d.target_running, 4);
    check_int("sat-low cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
    check_int("sat-low cmd3", d.pump_cmd[3], WU_PUMP_HOLD);

    /* pressure 400 > 370 but no pump running: all HOLD, target 0. */
    in.pressure_kpa = 400.0;
    for (int i = 0; i < WU_PUMPS; i++) in.pump_running[i] = false;
    d = wu_evaluate(cfg, &in);
    check_int("sat-high reason", d.reason, WU_REASON_PRESSURE_HIGH_SATURATED);
    check_int("sat-high target", d.target_running, 0);
    check_int("sat-high cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
}

static void test_dry_run_priority(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    /* level 0.5 < low-low 1.0 => dry-run protection outranks the low
     * pressure (300 < 330) that would otherwise start a pump:
     * all 4 STOP, target 0, dry_run=true, flags=WU_FLAG_DRY_RUN only
     * (leak still valid 15.0%, no alarms). */
    in.pressure_kpa = 300.0;
    in.level_m = 0.5;
    in.pump_running[0] = true;
    in.pump_running[3] = true;
    in.pump_runtime_h[0] = 500.0;
    in.pump_runtime_h[1] = 80.0;
    in.pump_runtime_h[2] = 12.0;
    in.pump_runtime_h[3] = 200.0;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("dry reason", d.reason, WU_REASON_DRY_RUN);
    for (int i = 0; i < WU_PUMPS; i++) {
        char name[32];
        snprintf(name, sizeof(name), "dry cmd%d", i);
        check_int(name, d.pump_cmd[i], WU_PUMP_STOP);
    }
    check_int("dry target", d.target_running, 0);
    check_int("dry flag field", d.dry_run, true);
    check_int("dry flags", d.flags, WU_FLAG_DRY_RUN);
    check_int("dry leak_valid", d.leak_valid, true);
    check_near("dry leak", d.leak_rate_pct, 15.0, 1e-9);
    check_int("dry alarms", d.alarm_mask, 0);

    /* Boundary: level == 1.0 is NOT below the low-low limit -> pressure
     * control applies and pump2 (12h) starts, target 3, dry_run false. */
    in.level_m = 1.0;
    d = wu_evaluate(cfg, &in);
    check_int("dry-edge reason", d.reason, WU_REASON_START_PUMP);
    check_int("dry-edge dry_run", d.dry_run, false);
    check_int("dry-edge cmd2", d.pump_cmd[2], WU_PUMP_START);
    check_int("dry-edge target", d.target_running, 3);
    check_int("dry-edge flags", d.flags, 0);
}

static void test_leak_rate_hand_calc(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();

    /* supply=10000, billed=8500 -> (10000-8500)/10000*100
     * = 1500/10000*100 = 0.15*100 = 15.0 % */
    in.supply_m3 = 10000.0;
    in.billed_m3 = 8500.0;
    wu_decision_t d = wu_evaluate(cfg, &in);
    check_int("leak-15 valid", d.leak_valid, true);
    check_near("leak-15 pct", d.leak_rate_pct, 15.0, 1e-9);
    check_int("leak-15 flags", d.flags, 0);

    /* supply=2000, billed=500 -> (2000-500)/2000*100 = 1500/2000*100
     * = 0.75*100 = 75.0 % */
    in.supply_m3 = 2000.0;
    in.billed_m3 = 500.0;
    d = wu_evaluate(cfg, &in);
    check_int("leak-75 valid", d.leak_valid, true);
    check_near("leak-75 pct", d.leak_rate_pct, 75.0, 1e-9);

    /* supply=2000, billed=2000 -> (2000-2000)/2000*100 = 0.0 % (valid) */
    in.billed_m3 = 2000.0;
    d = wu_evaluate(cfg, &in);
    check_int("leak-0 valid", d.leak_valid, true);
    check_near("leak-0 pct", d.leak_rate_pct, 0.0, 1e-9);
    check_int("leak-0 flags", d.flags, 0);
}

static void test_quality_alarms(void) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    wu_decision_t d;

    /* limits (default): turbidity [0.0,1.0] NTU, residual Cl [0.3,4.0] mg/L,
     * pH [6.5,8.5]; out-of-range sets the matching alarm bit only. */
    in.turbidity_ntu = 1.5; /* > 1.0 */
    d = wu_evaluate(cfg, &in);
    check_int("alarm-turb", d.alarm_mask, WU_ALARM_TURBIDITY);
    in = base_input();
    in.residual_cl_mg_l = 0.2; /* < 0.3 */
    d = wu_evaluate(cfg, &in);
    check_int("alarm-cl-low", d.alarm_mask, WU_ALARM_RESIDUAL_CL);
    in = base_input();
    in.residual_cl_mg_l = 4.5; /* > 4.0 */
    d = wu_evaluate(cfg, &in);
    check_int("alarm-cl-high", d.alarm_mask, WU_ALARM_RESIDUAL_CL);
    in = base_input();
    in.ph = 6.0; /* < 6.5 */
    d = wu_evaluate(cfg, &in);
    check_int("alarm-ph-low", d.alarm_mask, WU_ALARM_PH);
    in = base_input();
    in.ph = 9.0; /* > 8.5 */
    d = wu_evaluate(cfg, &in);
    check_int("alarm-ph-high", d.alarm_mask, WU_ALARM_PH);

    /* all three simultaneously: 0x01 | 0x02 | 0x04 = 0x07 */
    in = base_input();
    in.turbidity_ntu = 1.5;
    in.residual_cl_mg_l = 0.2;
    in.ph = 9.0;
    d = wu_evaluate(cfg, &in);
    check_int("alarm-combined", d.alarm_mask, 0x07);

    /* inclusive boundaries are not alarms: [0,1], [0.3,4], [6.5,8.5]. */
    in = base_input();
    in.turbidity_ntu = 1.0;
    in.residual_cl_mg_l = 0.3;
    in.ph = 6.5;
    d = wu_evaluate(cfg, &in);
    check_int("alarm-edges-low", d.alarm_mask, 0);
    in = base_input();
    in.turbidity_ntu = 0.0;
    in.residual_cl_mg_l = 4.0;
    in.ph = 8.5;
    d = wu_evaluate(cfg, &in);
    check_int("alarm-edges-high", d.alarm_mask, 0);

    /* alarms are advisory: pressure 340 (deadband) with all three alarms
     * still holds pumps, target unchanged (2 running), reason deadband. */
    in = base_input();
    in.pressure_kpa = 340.0;
    in.pump_running[0] = true;
    in.pump_running[1] = true;
    in.turbidity_ntu = 1.5;
    in.residual_cl_mg_l = 0.2;
    in.ph = 9.0;
    d = wu_evaluate(cfg, &in);
    check_int("alarm-no-control reason", d.reason, WU_REASON_DEADBAND);
    check_int("alarm-no-control target", d.target_running, 2);
    check_int("alarm-no-control cmd0", d.pump_cmd[0], WU_PUMP_HOLD);
    check_int("alarm-no-control cmd1", d.pump_cmd[1], WU_PUMP_HOLD);
    check_int("alarm-no-control mask", d.alarm_mask, 0x07);
}

static void expect_invalid(const char *name, const wu_input_t *in) {
    wu_decision_t d = wu_evaluate(&wu_default_config, in);
    char label[96];
    snprintf(label, sizeof(label), "%s flags", name);
    check_int(label, d.flags, WU_FLAG_INPUT_INVALID | WU_FLAG_LEAK_INVALID);
    snprintf(label, sizeof(label), "%s reason", name);
    check_int(label, d.reason, WU_REASON_INVALID);
    for (int i = 0; i < WU_PUMPS; i++) {
        snprintf(label, sizeof(label), "%s cmd%d", name, i);
        check_int(label, d.pump_cmd[i], WU_PUMP_STOP);
    }
    snprintf(label, sizeof(label), "%s target", name);
    check_int(label, d.target_running, 0);
    snprintf(label, sizeof(label), "%s dry", name);
    check_int(label, d.dry_run, false);
    snprintf(label, sizeof(label), "%s leak_valid", name);
    check_int(label, d.leak_valid, false);
    snprintf(label, sizeof(label), "%s leak_pct", name);
    check_near(label, d.leak_rate_pct, WU_LEAK_INVALID_PCT, 1e-12);
    snprintf(label, sizeof(label), "%s alarms", name);
    check_int(label, d.alarm_mask, 0);
}

static void test_bad_data_invalid(void) {
    wu_input_t in;

    in = base_input();
    in.flow_m3h = NAN;
    expect_invalid("bad-flow-nan", &in);

    in = base_input();
    in.flow_m3h = -2.0;
    expect_invalid("bad-flow-neg", &in);

    in = base_input();
    in.pressure_kpa = -5.0; /* < pressure_min_kpa 0.0 */
    expect_invalid("bad-pressure-low", &in);

    in = base_input();
    in.pressure_kpa = 1001.0; /* > pressure_max_kpa 1000.0 */
    expect_invalid("bad-pressure-high", &in);

    in = base_input();
    in.pressure_kpa = NAN;
    expect_invalid("bad-pressure-nan", &in);

    in = base_input();
    in.level_m = -0.1;
    expect_invalid("bad-level-neg", &in);

    in = base_input();
    in.turbidity_ntu = NAN;
    expect_invalid("bad-turbidity-nan", &in);

    in = base_input();
    in.residual_cl_mg_l = -0.5;
    expect_invalid("bad-residual-neg", &in);

    in = base_input();
    in.ph = 14.5; /* outside 0..14 */
    expect_invalid("bad-ph-range", &in);

    in = base_input();
    in.pump_runtime_h[2] = NAN;
    expect_invalid("bad-runtime-nan", &in);

    in = base_input();
    in.pump_runtime_h[0] = -1.0;
    expect_invalid("bad-runtime-neg", &in);

    in = base_input();
    in.supply_m3 = NAN;
    expect_invalid("bad-supply-nan", &in);

    in = base_input();
    in.billed_m3 = NAN;
    expect_invalid("bad-billed-nan", &in);

    /* NULL input: fail-closed invalid (no dereference). */
    wu_decision_t d = wu_evaluate(&wu_default_config, NULL);
    check_int("null-input flags", d.flags,
              WU_FLAG_INPUT_INVALID | WU_FLAG_LEAK_INVALID);
    check_int("null-input reason", d.reason, WU_REASON_INVALID);
    check_int("null-input target", d.target_running, 0);
    check_int("null-input cmd0", d.pump_cmd[0], WU_PUMP_STOP);
    check_int("null-input leak_valid", d.leak_valid, false);
    check_near("null-input leak_pct", d.leak_rate_pct, WU_LEAK_INVALID_PCT,
               1e-12);
}

static void expect_stale(const char *name, const wu_input_t *in) {
    wu_decision_t d = wu_evaluate(&wu_default_config, in);
    char label[96];
    snprintf(label, sizeof(label), "%s flags", name);
    check_int(label, d.flags, WU_FLAG_STALE | WU_FLAG_LEAK_INVALID);
    snprintf(label, sizeof(label), "%s reason", name);
    check_int(label, d.reason, WU_REASON_STALE);
    for (int i = 0; i < WU_PUMPS; i++) {
        snprintf(label, sizeof(label), "%s cmd%d", name, i);
        check_int(label, d.pump_cmd[i], WU_PUMP_STOP);
    }
    snprintf(label, sizeof(label), "%s target", name);
    check_int(label, d.target_running, 0);
    snprintf(label, sizeof(label), "%s dry", name);
    check_int(label, d.dry_run, false);
    snprintf(label, sizeof(label), "%s leak_valid", name);
    check_int(label, d.leak_valid, false);
    snprintf(label, sizeof(label), "%s leak_pct", name);
    check_near(label, d.leak_rate_pct, WU_LEAK_INVALID_PCT, 1e-12);
    snprintf(label, sizeof(label), "%s alarms", name);
    check_int(label, d.alarm_mask, 0);
}

static void test_stale_and_quality(void) {
    wu_input_t in = base_input();
    /* stale_limit_s default 60; age 61 > 60 => stale fail-closed. */
    in.age_s = 61u;
    expect_stale("stale-age", &in);

    in = base_input();
    in.quality_good = false;
    expect_stale("stale-quality", &in);

    /* Boundary: age 60 == stale_limit_s is still fresh => normal deadband. */
    in = base_input();
    in.age_s = 60u;
    wu_decision_t d = wu_evaluate(&wu_default_config, &in);
    check_int("fresh-edge reason", d.reason, WU_REASON_DEADBAND);
    check_int("fresh-edge flags", d.flags, 0);
    check_int("fresh-edge leak_valid", d.leak_valid, true);
}

static void expect_config_error(const char *name, const wu_config_t *cfg) {
    char label[96];
    snprintf(label, sizeof(label), "%s valid", name);
    check_true(label, !wu_config_valid(cfg));
    wu_input_t in = base_input();
    wu_decision_t d = wu_evaluate(cfg, &in);
    snprintf(label, sizeof(label), "%s flags", name);
    check_int(label, d.flags, WU_FLAG_CONFIG_ERROR | WU_FLAG_LEAK_INVALID);
    snprintf(label, sizeof(label), "%s reason", name);
    check_int(label, d.reason, WU_REASON_CONFIG_ERROR);
    for (int i = 0; i < WU_PUMPS; i++) {
        snprintf(label, sizeof(label), "%s cmd%d", name, i);
        check_int(label, d.pump_cmd[i], WU_PUMP_STOP);
    }
    snprintf(label, sizeof(label), "%s target", name);
    check_int(label, d.target_running, 0);
    snprintf(label, sizeof(label), "%s dry", name);
    check_int(label, d.dry_run, false);
    snprintf(label, sizeof(label), "%s leak_valid", name);
    check_int(label, d.leak_valid, false);
    snprintf(label, sizeof(label), "%s leak_pct", name);
    check_near(label, d.leak_rate_pct, WU_LEAK_INVALID_PCT, 1e-12);
    snprintf(label, sizeof(label), "%s alarms", name);
    check_int(label, d.alarm_mask, 0);
}

static void test_config_errors(void) {
    check_true("default config valid", wu_config_valid(&wu_default_config));
    wu_config_t bad = wu_default_config;

    /* setpoint <= 0 */
    bad = wu_default_config;
    bad.pressure_setpoint_kpa = 0.0;
    expect_config_error("cfg-setpoint-zero", &bad);
    bad = wu_default_config;
    bad.pressure_setpoint_kpa = -10.0;
    expect_config_error("cfg-setpoint-neg", &bad);

    /* deadband >= setpoint (350 - 20 = 330 valid default) */
    bad = wu_default_config;
    bad.pressure_deadband_kpa = 350.0;
    expect_config_error("cfg-deadband-eq", &bad);
    bad = wu_default_config;
    bad.pressure_deadband_kpa = 400.0;
    expect_config_error("cfg-deadband-gt", &bad);

    /* limits min >= max: turbidity, residual chlorine, pH, pressure input */
    bad = wu_default_config;
    bad.turbidity_min_ntu = 1.0;
    bad.turbidity_max_ntu = 1.0;
    expect_config_error("cfg-turbidity-minmax", &bad);
    bad = wu_default_config;
    bad.residual_cl_min_mg_l = 4.0;
    bad.residual_cl_max_mg_l = 4.0;
    expect_config_error("cfg-residual-minmax", &bad);
    bad = wu_default_config;
    bad.ph_min = 8.5;
    bad.ph_max = 8.5;
    expect_config_error("cfg-ph-minmax", &bad);
    bad = wu_default_config;
    bad.pressure_min_kpa = 1000.0;
    bad.pressure_max_kpa = 1000.0;
    expect_config_error("cfg-pressure-minmax", &bad);

    /* stale limit 0 and negative low-low level */
    bad = wu_default_config;
    bad.stale_limit_s = 0u;
    expect_config_error("cfg-stale-zero", &bad);
    bad = wu_default_config;
    bad.level_low_low_m = -0.1;
    expect_config_error("cfg-level-neg", &bad);

    /* NULL cfg: fail-closed config_error as well. */
    wu_input_t in = base_input();
    wu_decision_t d = wu_evaluate(NULL, &in);
    check_int("null-cfg flags", d.flags,
              WU_FLAG_CONFIG_ERROR | WU_FLAG_LEAK_INVALID);
    check_int("null-cfg reason", d.reason, WU_REASON_CONFIG_ERROR);
    check_int("null-cfg cmd0", d.pump_cmd[0], WU_PUMP_STOP);
    check_int("null-cfg target", d.target_running, 0);
    check_int("null-cfg leak_valid", d.leak_valid, false);
    check_near("null-cfg leak_pct", d.leak_rate_pct, WU_LEAK_INVALID_PCT,
               1e-12);
}

static void expect_leak_invalid(const char *name, double supply,
                                double billed) {
    const wu_config_t *cfg = &wu_default_config;
    wu_input_t in = base_input();
    in.supply_m3 = supply;
    in.billed_m3 = billed;
    /* pressure 340 -> deadband, 2 pumps running -> control path stays valid
     * (leak-domain errors only invalidate the leak estimate, not pump control). */
    in.pressure_kpa = 340.0;
    in.pump_running[0] = true;
    in.pump_running[1] = true;
    wu_decision_t d = wu_evaluate(cfg, &in);
    char label[96];
    snprintf(label, sizeof(label), "%s reason", name);
    check_int(label, d.reason, WU_REASON_DEADBAND);
    snprintf(label, sizeof(label), "%s target", name);
    check_int(label, d.target_running, 2);
    snprintf(label, sizeof(label), "%s flags", name);
    check_int(label, d.flags, WU_FLAG_LEAK_INVALID);
    snprintf(label, sizeof(label), "%s leak_valid", name);
    check_int(label, d.leak_valid, false);
    snprintf(label, sizeof(label), "%s leak_pct", name);
    check_near(label, d.leak_rate_pct, WU_LEAK_INVALID_PCT, 1e-12);
    snprintf(label, sizeof(label), "%s alarm", name);
    check_int(label, d.alarm_mask, 0);
    snprintf(label, sizeof(label), "%s cmd0", name);
    check_int(label, d.pump_cmd[0], WU_PUMP_HOLD);
    snprintf(label, sizeof(label), "%s cmd1", name);
    check_int(label, d.pump_cmd[1], WU_PUMP_HOLD);
}

static void test_leak_invalid_cases(void) {
    /* supply <= 0 */
    expect_leak_invalid("leak-supply-zero", 0.0, 0.0);
    expect_leak_invalid("leak-supply-neg", -100.0, 100.0);
    /* billed < 0 */
    expect_leak_invalid("leak-billed-neg", 10000.0, -1.0);
    /* billed > supply */
    expect_leak_invalid("leak-billed-gt", 10000.0, 12000.0);
    expect_leak_invalid("leak-billed-gt-by-one", 10000.0, 10000.5);
}

int main(void) {
    test_start_pump_shortest_runtime();
    test_start_tie_uses_lowest_index();
    test_stop_pump_longest_runtime();
    test_stop_tie_uses_lowest_index();
    test_deadband_hold();
    test_saturated_hold();
    test_dry_run_priority();
    test_leak_rate_hand_calc();
    test_quality_alarms();
    test_bad_data_invalid();
    test_stale_and_quality();
    test_config_errors();
    test_leak_invalid_cases();

    if (failures) {
        fprintf(stderr, "water-utility-pack host test: %d/%d checks failed\n",
                failures, checks);
        return 1;
    }
    printf("water-utility-pack host test PASS (%d checks: constant-pressure "
           "start/stop rotation, deadband, dry-run priority, leak rate, "
           "quality alarms, bad-data/stale/config fail-closed)\n",
           checks);
    return 0;
}
