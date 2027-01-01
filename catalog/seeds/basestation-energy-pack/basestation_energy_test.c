/* basestation-energy-pack hand-checked host test.
 *
 * Every expected value below is derived by hand from the package spec (see
 * README) and independent of the implementation output; each case comment
 * shows the arithmetic. Default config used unless stated:
 *   capacity 100 kWh, reserve 20 %, genset start 30 %, stop 80 %,
 *   min_run 1800 s, min_off 300 s, max_charge 3 kW, max_discharge 4 kW,
 *   valley target 80 %, peak 18..22, valley 0..6, warn 6 h, critical 2 h,
 *   max_age 60 s, fuel warn 20 %.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror basestation_energy.c \
 *       basestation_energy_test.c -lm -o /tmp/bs_energy_test && \
 *       /tmp/bs_energy_test
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>

#include "basestation_energy.h"

#define TOL 1e-6

/* 2025-01-01 00:00 UTC as a multiple of 86400 s (hour-of-day = 0). */
#define DAY_BASE 1728000000.0
#define AT_HOUR(h) (DAY_BASE + (double)(h) * 3600.0)

static int failures;

static basestation_energy_config_t base_cfg(void) {
    basestation_energy_config_t cfg = {
        .battery_capacity_kwh = 100.0,
        .soc_reserve_pct = 20.0,
        .soc_genset_start_pct = 30.0,
        .soc_genset_stop_pct = 80.0,
        .min_genset_run_s = 1800.0,
        .min_genset_off_s = 300.0,
        .battery_max_charge_kw = 3.0,
        .battery_max_discharge_kw = 4.0,
        .valley_charge_target_soc_pct = 80.0,
        .peak_start_hour = 18u,
        .peak_end_hour = 22u,
        .valley_start_hour = 0u,
        .valley_end_hour = 6u,
        .backup_warn_hours = 6.0,
        .backup_critical_hours = 2.0,
        .max_age_s = 60.0,
        .fuel_warn_pct = 20.0,
    };
    return cfg;
}

static basestation_energy_input_t make_input(
    bool grid, double load, double pv, double soc, double fuel, bool genset,
    double now_s, double age_s) {
    basestation_energy_input_t in;
    in.grid_available = grid;
    in.load_kw = load;
    in.pv_kw = pv;
    in.battery_soc_pct = soc;
    in.fuel_pct = fuel;
    in.genset_running = genset;
    in.now_s = now_s;
    in.age_s = age_s;
    in.quality_good = true;
    return in;
}

static basestation_energy_state_t state_stopped(double now_s, double off_s) {
    basestation_energy_state_t st;
    st.initialized = true;
    st.genset_running = false;
    st.state_since_s = now_s - off_s;
    return st;
}

static basestation_energy_state_t state_running(double now_s, double run_s) {
    basestation_energy_state_t st;
    st.initialized = true;
    st.genset_running = true;
    st.state_since_s = now_s - run_s;
    return st;
}

static bool near(double got, double want) {
    return isfinite(got) && fabs(got - want) <= TOL;
}

static void expect_decision(const char *name,
                            basestation_energy_decision_t d, bool valid,
                            basestation_energy_mode_t mode, double backup,
                            double usable, double net, double battery,
                            double grid_import,
                            basestation_energy_genset_cmd_t cmd,
                            basestation_energy_alarm_t alarm) {
    int bad = 0;
    if (d.valid != valid) bad = 1;
    if (d.mode != mode) bad = 1;
    if (!near(d.backup_hours, backup)) bad = 1;
    if (!near(d.usable_kwh, usable)) bad = 1;
    if (!near(d.net_load_kw, net)) bad = 1;
    if (!near(d.battery_power_kw, battery)) bad = 1;
    if (!near(d.grid_import_kw, grid_import)) bad = 1;
    if (d.genset_cmd != cmd) bad = 1;
    if (d.alarm != alarm) bad = 1;
    if (!isfinite(d.backup_hours)) bad = 1;
    if (!bad) return;
    fprintf(stderr,
            "FAIL %s: got valid=%d mode=%s backup=%.6f usable=%.6f "
            "net=%.6f battery=%.6f grid=%.6f cmd=%s alarm=%s; want "
            "valid=%d mode=%s backup=%.6f usable=%.6f net=%.6f "
            "battery=%.6f grid=%.6f cmd=%s alarm=%s\n",
            name, d.valid ? 1 : 0,
            basestation_energy_mode_name(d.mode), d.backup_hours,
            d.usable_kwh, d.net_load_kw, d.battery_power_kw,
            d.grid_import_kw,
            basestation_energy_genset_cmd_name(d.genset_cmd),
            basestation_energy_alarm_name(d.alarm), valid ? 1 : 0,
            basestation_energy_mode_name(mode), backup, usable, net, battery,
            grid_import, basestation_energy_genset_cmd_name(cmd),
            basestation_energy_alarm_name(alarm));
    failures++;
}

static void expect_invalid(const char *name,
                           basestation_energy_decision_t d) {
    expect_decision(name, d, false, BASESTATION_MODE_INVALID,
                    BASESTATION_ENERGY_BACKUP_HOURS_INVALID, 0.0, 0.0, 0.0,
                    0.0, BASESTATION_GENSET_HOLD,
                    BASESTATION_ALARM_DATA_INVALID);
}

static void expect_config_invalid(const char *name,
                                  basestation_energy_config_t cfg) {
    basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
    basestation_energy_input_t in =
        make_input(true, 5.0, 0.0, 50.0, 80.0, false, AT_HOUR(12), 1.0);
    if (basestation_energy_config_valid(&cfg)) {
        fprintf(stderr, "FAIL %s: config must be rejected\n", name);
        failures++;
    }
    expect_invalid(name, basestation_energy_evaluate(&cfg, &st, &in));
}

static void test_config_validation(const basestation_energy_config_t cfg) {
    /* ------------------------------------------------------------------ */
    /* A. Config validation: every invalid config must be rejected and     */
    /*    evaluate() must return the fail-closed invalid decision.         */
    /* ------------------------------------------------------------------ */
    {
        basestation_energy_config_t c = cfg;
        c.battery_capacity_kwh = 0.0;
        expect_config_invalid("A-capacity-zero", c);
        c = cfg;
        c.battery_capacity_kwh = -100.0;
        expect_config_invalid("A-capacity-negative", c);
        c = cfg;
        c.soc_genset_start_pct = 50.0;
        c.soc_genset_stop_pct = 50.0;
        expect_config_invalid("A-start-eq-stop", c);
        c = cfg;
        c.soc_genset_start_pct = 80.0;
        c.soc_genset_stop_pct = 50.0;
        expect_config_invalid("A-start-gt-stop", c);
        c = cfg;
        c.soc_reserve_pct = 30.0;
        c.soc_genset_start_pct = 30.0;
        expect_config_invalid("A-reserve-eq-start", c);
        c = cfg;
        c.soc_reserve_pct = 35.0;
        expect_config_invalid("A-reserve-gt-start", c);
        c = cfg;
        c.min_genset_run_s = -1.0;
        expect_config_invalid("A-min-run-negative", c);
        c = cfg;
        c.min_genset_off_s = -1.0;
        expect_config_invalid("A-min-off-negative", c);
        c = cfg;
        c.battery_max_charge_kw = 0.0;
        expect_config_invalid("A-max-charge-zero", c);
        c = cfg;
        c.battery_max_discharge_kw = -1.0;
        expect_config_invalid("A-max-discharge-negative", c);
        c = cfg;
        c.peak_start_hour = 24u;
        expect_config_invalid("A-peak-hour-24", c);
        c = cfg;
        c.peak_end_hour = 18u;
        expect_config_invalid("A-peak-empty-window", c);
        c = cfg;
        c.valley_start_hour = 17u;
        c.valley_end_hour = 20u; /* overlaps peak 18..22 at 18,19 */
        expect_config_invalid("A-peak-valley-overlap", c);
        c = cfg;
        c.valley_charge_target_soc_pct = 101.0;
        expect_config_invalid("A-valley-target-101", c);
        c = cfg;
        c.backup_warn_hours = 1.0;
        c.backup_critical_hours = 2.0;
        expect_config_invalid("A-critical-gt-warn", c);
        c = cfg;
        c.max_age_s = 0.0;
        expect_config_invalid("A-max-age-zero", c);
        c = cfg;
        c.fuel_warn_pct = 101.0;
        expect_config_invalid("A-fuel-warn-101", c);
    }
}

/* NULL arguments to evaluate() and init() semantics (reset / default /
 * bad-config rejection) stay fail-closed. */
static void test_null_and_init_semantics(
    const basestation_energy_config_t cfg) {
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        basestation_energy_input_t in =
            make_input(true, 5.0, 0.0, 50.0, 80.0, false, AT_HOUR(12), 1.0);
        expect_invalid("A-null-config",
                       basestation_energy_evaluate(NULL, &st, &in));
        expect_invalid("A-null-state",
                       basestation_energy_evaluate(&cfg, NULL, &in));
        expect_invalid("A-null-input",
                       basestation_energy_evaluate(&cfg, &st, NULL));
        if (basestation_energy_init(NULL, &cfg)) {
            fprintf(stderr, "FAIL init(NULL) must fail\n");
            failures++;
        }
        basestation_energy_state_t fresh;
        fresh.initialized = true;
        fresh.genset_running = true;
        fresh.state_since_s = 123.0;
        if (!basestation_energy_init(&fresh, &cfg) || fresh.initialized ||
            fresh.genset_running || fresh.state_since_s != 0.0) {
            fprintf(stderr, "FAIL init must reset state\n");
            failures++;
        }
        basestation_energy_config_t bad_init = cfg;
        bad_init.battery_capacity_kwh = 0.0;
        if (basestation_energy_init(&fresh, &bad_init) ||
            fresh.initialized || fresh.genset_running ||
            fresh.state_since_s != 0.0) {
            fprintf(stderr, "FAIL init must reject bad config and reset\n");
            failures++;
        }
        if (!basestation_energy_init(&fresh, NULL)) {
            fprintf(stderr, "FAIL init(NULL cfg) must use default config\n");
            failures++;
        }
    }

}

static void test_backup_hours(const basestation_energy_config_t cfg) {
    /* ------------------------------------------------------------------ */
    /* B. Rule 1: backup-hours hand arithmetic.                            */
    /* ------------------------------------------------------------------ */
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* usable = (60-20)/100*100 = 40 kWh; net = max(5-1,0) = 4 kW;
         * backup = 40/4 = 10.0 h. Flat grid -> no battery action. */
        basestation_energy_input_t in =
            make_input(true, 5.0, 1.0, 60.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("B1-backup-10h", d, true, BASESTATION_MODE_GRID,
                        10.0, 40.0, 4.0, 0.0, 4.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* soc 15 <= reserve 20 -> usable 0, net max(5-1,0)=4, backup 0.
         * Off elapsed 60 < min_off 300 -> no START (would otherwise start
         * because 15 <= 30). backup 0 < critical 2 -> CRITICAL. */
        basestation_energy_input_t in =
            make_input(false, 5.0, 1.0, 15.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("B2-soc-at-reserve", d, true,
                        BASESTATION_MODE_BATTERY, 0.0, 0.0, 4.0, 0.0, 0.0,
                        BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_CRITICAL);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* pv 3 >= load 3 -> net 0, surplus 0, backup sentinel 999.0
         * (no division by zero, never inf/nan). usable = (50-20)/100*100
         * = 30 kWh. PV_SURPLUS mode, zero charge because surplus = 0. */
        basestation_energy_input_t in =
            make_input(true, 3.0, 3.0, 50.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("B3-pv-covers-load-sentinel", d, true,
                        BASESTATION_MODE_PV_SURPLUS,
                        BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED, 30.0, 0.0,
                        0.0, 0.0, BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_OK);
    }

}

static void test_genset_start_stop(const basestation_energy_config_t cfg) {
    /* ------------------------------------------------------------------ */
    /* C. Rule 2: genset start/stop with min run/off anti-cycling.         */
    /* ------------------------------------------------------------------ */
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 600.0);
        /* Grid absent, soc 28 <= start 30, off 600 >= min_off 300 -> START.
         * usable=(28-20)/100*100=8; net=4; backup=8/4=2.0 h -> exactly
         * critical, so not < critical, < warn 6 -> WARN. Battery
         * discharge = min(net 4, max_discharge 4) = 4 (soc > reserve). */
        basestation_energy_input_t in =
            make_input(false, 4.0, 0.0, 28.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C1-start-allowed", d, true,
                        BASESTATION_MODE_BATTERY, 2.0, 8.0, 4.0, 4.0, 0.0,
                        BASESTATION_GENSET_START, BASESTATION_ALARM_WARN);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Same as C1 but off 60 < min_off 300 -> HOLD. */
        basestation_energy_input_t in =
            make_input(false, 4.0, 0.0, 28.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C2-start-blocked-min-off", d, true,
                        BASESTATION_MODE_BATTERY, 2.0, 8.0, 4.0, 4.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_WARN);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 600.0);
        /* soc 45 > start 30 -> HOLD even with min_off met.
         * usable=(45-20)=25; net=4; backup=25/4=6.25 >= warn 6 -> OK. */
        basestation_energy_input_t in =
            make_input(false, 4.0, 0.0, 45.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C3-start-blocked-soc", d, true,
                        BASESTATION_MODE_BATTERY, 6.25, 25.0, 4.0, 4.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_running(AT_HOUR(12), 3600.0);
        /* Genset running, soc 85 >= stop 80, run 3600 >= min_run 1800 ->
         * STOP. GENSET mode: battery 0, grid 0. usable=(85-20)=65;
         * net=4; backup=65/4=16.25 h -> OK. */
        basestation_energy_input_t in =
            make_input(false, 4.0, 0.0, 85.0, 80.0, true, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C4-stop-allowed", d, true,
                        BASESTATION_MODE_GENSET, 16.25, 65.0, 4.0, 0.0, 0.0,
                        BASESTATION_GENSET_STOP, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_running(AT_HOUR(12), 600.0);
        /* Same as C4 but run 600 < min_run 1800 -> HOLD. */
        basestation_energy_input_t in =
            make_input(false, 4.0, 0.0, 85.0, 80.0, true, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C5-stop-blocked-min-run", d, true,
                        BASESTATION_MODE_GENSET, 16.25, 65.0, 4.0, 0.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_running(AT_HOUR(12), 3600.0);
        /* soc 79 < stop 80 -> HOLD. usable=59; net=4; backup=14.75. */
        basestation_energy_input_t in =
            make_input(false, 4.0, 0.0, 79.0, 80.0, true, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C6-stop-blocked-soc", d, true,
                        BASESTATION_MODE_GENSET, 14.75, 59.0, 4.0, 0.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_running(AT_HOUR(12), 3600.0);
        /* Grid restored, genset running 3600 >= min_run 1800 -> STOP.
         * Flat grid: battery 0, grid_import = net = 4; backup 16.25. */
        basestation_energy_input_t in =
            make_input(true, 4.0, 0.0, 85.0, 80.0, true, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C7-grid-restored-stop", d, true,
                        BASESTATION_MODE_GRID, 16.25, 65.0, 4.0, 0.0, 4.0,
                        BASESTATION_GENSET_STOP, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_running(AT_HOUR(12), 600.0);
        /* Grid restored but run 600 < min_run 1800 -> HOLD. */
        basestation_energy_input_t in =
            make_input(true, 4.0, 0.0, 85.0, 80.0, true, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C8-grid-restored-hold", d, true,
                        BASESTATION_MODE_GRID, 16.25, 65.0, 4.0, 0.0, 4.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 600.0);
        /* Grid present, genset not running, low soc: never issue START on
         * grid. flat -> battery 0, grid_import 2; usable 0; backup 0;
         * soc<=reserve -> WARN. */
        basestation_energy_input_t in =
            make_input(true, 2.0, 0.0, 15.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C9-no-start-on-grid", d, true,
                        BASESTATION_MODE_GRID, 0.0, 0.0, 2.0, 0.0, 2.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_WARN);
    }
    {
        /* First valid tick with uninitialised state: elapsed is 0, so no
         * premature START even though soc 25 <= start 30 and conditions
         * would otherwise allow it. usable=5; net=4; backup=5/4=1.25 <2
         * -> CRITICAL. Battery discharge = min(4,4) = 4. */
        basestation_energy_state_t st;
        if (!basestation_energy_init(&st, &cfg)) {
            fprintf(stderr, "FAIL C10 init must succeed\n");
            failures++;
        }
        basestation_energy_input_t in =
            make_input(false, 4.0, 0.0, 25.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("C10-init-conservative", d, true,
                        BASESTATION_MODE_BATTERY, 1.25, 5.0, 4.0, 4.0, 0.0,
                        BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_CRITICAL);
        if (!d.next_state.initialized || d.next_state.genset_running ||
            !near(d.next_state.state_since_s, AT_HOUR(12))) {
            fprintf(stderr, "FAIL C10 next_state init\n");
            failures++;
        }
        /* 300 s later off_elapsed = 300 >= min_off 300 -> START. */
        in.now_s = AT_HOUR(12) + 300.0;
        basestation_energy_decision_t d2 = basestation_energy_evaluate(
            &cfg, &d.next_state, &in);
        expect_decision("C10-second-tick-start", d2, true,
                        BASESTATION_MODE_BATTERY, 1.25, 5.0, 4.0, 4.0, 0.0,
                        BASESTATION_GENSET_START,
                        BASESTATION_ALARM_CRITICAL);
        if (!near(d2.next_state.state_since_s, AT_HOUR(12))) {
            fprintf(stderr, "FAIL C10 state_since must not advance\n");
            failures++;
        }
    }

}

static void test_peak_valley_pv(const basestation_energy_config_t cfg) {
    /* ------------------------------------------------------------------ */
    /* D. Rule 3: peak shaving / valley charging / PV surplus charging.   */
    /* ------------------------------------------------------------------ */
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(18), 60.0);
        /* Peak (18:00), grid present, load 6, pv 1 -> net 5; soc 70 >
         * reserve 20; discharge = min(net 5, max_discharge 4) = 4;
         * grid_import = 5-4 = 1. usable=(70-20)=50; backup=50/5=10.0. */
        basestation_energy_input_t in =
            make_input(true, 6.0, 1.0, 70.0, 80.0, false, AT_HOUR(18), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D1-peak-shave", d, true, BASESTATION_MODE_GRID,
                        10.0, 50.0, 5.0, 4.0, 1.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(2), 60.0);
        /* Valley (02:00), grid present, load 3, pv 0 -> net 3; soc 40 <
         * target 80 -> charge = max_charge 3; battery = -3;
         * grid_import = net + charge = 3+3 = 6. usable=(40-20)=20;
         * backup=20/3=6.6666667. */
        basestation_energy_input_t in =
            make_input(true, 3.0, 0.0, 40.0, 80.0, false, AT_HOUR(2), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D2-valley-charge", d, true, BASESTATION_MODE_GRID,
                        20.0 / 3.0, 20.0, 3.0, -3.0, 6.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Flat (12:00), grid present, load 3, pv 1 -> net 2; battery 0;
         * grid_import 2. usable=(50-20)=30; backup=30/2=15.0. */
        basestation_energy_input_t in =
            make_input(true, 3.0, 1.0, 50.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D3-flat-grid-only", d, true, BASESTATION_MODE_GRID,
                        15.0, 30.0, 2.0, 0.0, 2.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Flat PV surplus: load 2, pv 4 -> net 0, surplus 2; soc 50 < 100
         * -> charge = min(max_charge 3, surplus 2) = 2; battery -2;
         * grid_import 0; backup sentinel 999.0. usable=(50-20)=30. */
        basestation_energy_input_t in =
            make_input(true, 2.0, 4.0, 50.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D4-flat-pv-surplus", d, true,
                        BASESTATION_MODE_PV_SURPLUS,
                        BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED, 30.0, 0.0,
                        -2.0, 0.0, BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Flat PV surplus capped by max_charge: load 2, pv 10 -> surplus
         * 8; charge = min(3, 8) = 3; battery -3; grid_import 0. */
        basestation_energy_input_t in =
            make_input(true, 2.0, 10.0, 50.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D5-pv-surplus-capped", d, true,
                        BASESTATION_MODE_PV_SURPLUS,
                        BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED, 30.0, 0.0,
                        -3.0, 0.0, BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Flat PV surplus at soc 100 -> charge 0, battery 0, grid 0.
         * usable=(100-20)=80; backup sentinel. */
        basestation_energy_input_t in =
            make_input(true, 2.0, 10.0, 100.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D6-pv-surplus-soc-full", d, true,
                        BASESTATION_MODE_PV_SURPLUS,
                        BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED, 80.0, 0.0,
                        0.0, 0.0, BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(2), 60.0);
        /* Valley (02:00) at target soc 80: no charging, battery 0,
         * grid_import = net 3. usable=(80-20)=60; backup=60/3=20.0. */
        basestation_energy_input_t in =
            make_input(true, 3.0, 0.0, 80.0, 80.0, false, AT_HOUR(2), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D7-valley-target-reached", d, true,
                        BASESTATION_MODE_GRID, 20.0, 60.0, 3.0, 0.0, 3.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(18), 60.0);
        /* Peak but soc 20 == reserve -> no discharge, battery 0,
         * grid_import = net 5; usable 0; backup 0; grid present with
         * soc<=reserve -> WARN (not CRITICAL because grid is present). */
        basestation_energy_input_t in =
            make_input(true, 6.0, 1.0, 20.0, 80.0, false, AT_HOUR(18), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D8-peak-at-reserve", d, true,
                        BASESTATION_MODE_GRID, 0.0, 0.0, 5.0, 0.0, 5.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_WARN);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(18), 60.0);
        /* Peak discharge limited by net not max_discharge: load 3, pv 1
         * -> net 2; discharge = min(2, 4) = 2; battery +2; grid_import 0.
         * usable=(70-20)=50; backup=50/2=25.0. */
        basestation_energy_input_t in =
            make_input(true, 3.0, 1.0, 70.0, 80.0, false, AT_HOUR(18), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D9-peak-discharge-net-limited", d, true,
                        BASESTATION_MODE_GRID, 25.0, 50.0, 2.0, 2.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(2), 60.0);
        /* Valley with PV surplus and soc 40 < target 80: target charge is
         * max_charge 3; PV surplus 1 supplies first, grid tops up 2;
         * battery -3, grid_import 2, net 0, PV_SURPLUS mode. usable 20;
         * backup sentinel. */
        basestation_energy_input_t in =
            make_input(true, 2.0, 3.0, 40.0, 80.0, false, AT_HOUR(2), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("D10-valley-surplus-topup", d, true,
                        BASESTATION_MODE_PV_SURPLUS,
                        BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED, 20.0, 0.0,
                        -3.0, 2.0, BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_OK);
    }

}

static void test_outage_alarms(const basestation_energy_config_t cfg) {
    /* ------------------------------------------------------------------ */
    /* E. Rule 4: outage risk alarms.                                      */
    /* ------------------------------------------------------------------ */
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Spec example: grid absent, capacity 100, soc 25, reserve 20,
         * load 10, pv 0 -> usable=(25-20)=5; net=10; backup=5/10=0.5 h
         * < critical 2 -> CRITICAL. Battery discharge = min(10,4)=4. */
        basestation_energy_input_t in =
            make_input(false, 10.0, 0.0, 25.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("E1-critical-backup", d, true,
                        BASESTATION_MODE_BATTERY, 0.5, 5.0, 10.0, 4.0, 0.0,
                        BASESTATION_GENSET_HOLD,
                        BASESTATION_ALARM_CRITICAL);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Grid absent, capacity 100, soc 60, reserve 20 -> usable 40;
         * load 10, pv 0 -> net 10; backup=40/10=4.0 h; 2 <= 4 < 6 ->
         * WARN. Battery discharge = min(10,4)=4. */
        basestation_energy_input_t in =
            make_input(false, 10.0, 0.0, 60.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("E2-warn-band", d, true, BASESTATION_MODE_BATTERY,
                        4.0, 40.0, 10.0, 4.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_WARN);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Boundary at warn: soc 80 -> usable 60; load 10 -> net 10;
         * backup=6.0 h; rule critical<=backup<warn is false at 6.0 -> OK.
         * soc 80 > start 30; battery discharge min(10,4)=4. */
        basestation_energy_input_t in =
            make_input(false, 10.0, 0.0, 80.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("E3-warn-boundary-ok", d, true,
                        BASESTATION_MODE_BATTERY, 6.0, 60.0, 10.0, 4.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Grid present, soc 20 <= reserve -> at least WARN. flat -> battery
         * 0, grid_import 2; usable 0; backup 0. */
        basestation_energy_input_t in =
            make_input(true, 2.0, 0.0, 20.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("E4-grid-soc-reserve-warn", d, true,
                        BASESTATION_MODE_GRID, 0.0, 0.0, 2.0, 0.0, 2.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_WARN);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Grid present, fuel 15 <= fuel_warn 20 -> WARN. soc 50, load 2,
         * pv 0 -> usable 30, net 2, backup 15.0, battery 0, grid_import 2. */
        basestation_energy_input_t in =
            make_input(true, 2.0, 0.0, 50.0, 15.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("E5-fuel-low-warn", d, true, BASESTATION_MODE_GRID,
                        15.0, 30.0, 2.0, 0.0, 2.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_WARN);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Grid absent, backup healthy (usable 60, net 2 -> 30 h -> OK) but
         * fuel 10 <= 20 -> at least WARN. Battery discharge min(2,4)=2. */
        basestation_energy_input_t in =
            make_input(false, 2.0, 0.0, 80.0, 10.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("E6-fuel-low-outage-warn", d, true,
                        BASESTATION_MODE_BATTERY, 30.0, 60.0, 2.0, 2.0, 0.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_WARN);
    }
    {
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 60.0);
        /* Normal grid-present flat: load 4, pv 0, soc 50, fuel 80 ->
         * usable 30, net 4, backup 7.5 >= 6, OK. */
        basestation_energy_input_t in =
            make_input(true, 4.0, 0.0, 50.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_decision("E7-normal-ok", d, true, BASESTATION_MODE_GRID,
                        7.5, 30.0, 4.0, 0.0, 4.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
    }

}

static void test_negative_paths(const basestation_energy_config_t cfg) {
    /* ------------------------------------------------------------------ */
    /* F. Negative paths: bad data / out-of-range / stale / fail-closed.   */
    /* ------------------------------------------------------------------ */
    {
        /* Base input that would legitimately START (grid absent, soc 28 <=
         * 30, off 600 >= 300); every single bad-data mutation must yield
         * the invalid decision with genset_cmd=HOLD and no fake backup. */
        basestation_energy_state_t st = state_stopped(AT_HOUR(12), 600.0);
        basestation_energy_input_t good =
            make_input(false, 4.0, 0.0, 28.0, 80.0, false, AT_HOUR(12), 1.0);
        basestation_energy_decision_t sanity =
            basestation_energy_evaluate(&cfg, &st, &good);
        if (!sanity.valid || sanity.genset_cmd != BASESTATION_GENSET_START) {
            fprintf(stderr, "FAIL F base input must START\n");
            failures++;
        }

        basestation_energy_input_t in = good;
        in.battery_soc_pct = NAN;
        expect_invalid("F1a-soc-nan",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.load_kw = NAN;
        expect_invalid("F1b-load-nan",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.pv_kw = NAN;
        expect_invalid("F1c-pv-nan",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.fuel_pct = NAN;
        expect_invalid("F1d-fuel-nan",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.now_s = NAN;
        expect_invalid("F1e-now-nan",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.age_s = NAN;
        expect_invalid("F1f-age-nan",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.quality_good = false;
        basestation_energy_decision_t bad_quality =
            basestation_energy_evaluate(&cfg, &st, &in);
        expect_invalid("F1g-bad-quality", bad_quality);
        /* Invalid tick must not advance the genset timer state. */
        if (!bad_quality.next_state.initialized ||
            bad_quality.next_state.genset_running ||
            !near(bad_quality.next_state.state_since_s, st.state_since_s)) {
            fprintf(stderr, "FAIL F1 bad-quality must preserve state\n");
            failures++;
        }

        /* Out-of-range numeric inputs. */
        in = good;
        in.battery_soc_pct = 101.0;
        expect_invalid("F2a-soc-101",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.battery_soc_pct = -0.1;
        expect_invalid("F2b-soc-negative",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.load_kw = -0.1;
        expect_invalid("F2c-load-negative",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.pv_kw = -0.1;
        expect_invalid("F2d-pv-negative",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.fuel_pct = 101.0;
        expect_invalid("F2e-fuel-101",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.fuel_pct = -0.1;
        expect_invalid("F2f-fuel-negative",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.age_s = -0.1;
        expect_invalid("F2g-age-negative",
                       basestation_energy_evaluate(&cfg, &st, &in));
        in = good;
        in.now_s = -0.1;
        expect_invalid("F2h-now-negative",
                       basestation_energy_evaluate(&cfg, &st, &in));

        /* Stale data boundary: age == max_age_s 60 is accepted (flat grid
         * healthy), age > 60 is DATA_INVALID/HOLD. */
        basestation_energy_input_t healthy =
            make_input(true, 4.0, 0.0, 50.0, 80.0, false, AT_HOUR(12), 60.0);
        basestation_energy_decision_t d =
            basestation_energy_evaluate(&cfg, &st, &healthy);
        expect_decision("F3a-age-at-limit", d, true, BASESTATION_MODE_GRID,
                        7.5, 30.0, 4.0, 0.0, 4.0,
                        BASESTATION_GENSET_HOLD, BASESTATION_ALARM_OK);
        healthy.age_s = 60.0001;
        expect_invalid("F3b-stale",
                       basestation_energy_evaluate(&cfg, &st, &healthy));
    }

}

int main(void) {
    const basestation_energy_config_t cfg_default =
        basestation_energy_default_config;
    if (!basestation_energy_config_valid(&cfg_default)) {
        fprintf(stderr, "FAIL default config must be valid\n");
        failures++;
    }
    const basestation_energy_config_t cfg = base_cfg();

    test_config_validation(cfg);
    test_null_and_init_semantics(cfg);
    test_backup_hours(cfg);
    test_genset_start_stop(cfg);
    test_peak_valley_pv(cfg);
    test_outage_alarms(cfg);
    test_negative_paths(cfg);

    if (failures) {
        fprintf(stderr, "basestation-energy-pack host test: %d failures\n",
                failures);
        return 1;
    }
    printf("basestation-energy-pack host test PASS (backup / genset "
           "start-stop / peak-valley / pv surplus / alarms / bad data / "
           "out-of-range / stale / config)\n");
    return 0;
}
