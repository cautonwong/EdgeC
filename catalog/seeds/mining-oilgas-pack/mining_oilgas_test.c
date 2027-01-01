/* mining-oilgas-pack host test (gcc-run, no heap).
 *
 * All expected values below are hand-derived from the task spec, never copied
 * from implementation output.  Default config: demand_cap_kw=120,
 * ch4 warn/alarm=20/40 %LEL, h2s warn/alarm=10/20 ppm, stale_limit_ms=5000.
 *
 * Hand checks:
 *   Vector 1: 30+50+20=100 kW, dt=360 s -> 100*360/3600 = 10.0 kWh,
 *             peak=100, headroom=120-100=20, advisory=0, ch4=10 -> 0,
 *             h2s=5 -> 0, overall 0, reason ok.
 *   Vector 2: next 40+60+30=130 kW, dt=180 s -> 130*180/3600 = 6.5 kWh,
 *             cumulative 10.0+6.5=16.5, peak=130, headroom=120-130=-10,
 *             advisory=10, ch4=25 -> 1, h2s=5 -> 0, overall 1.
 *   Vector 3: ch4=45 -> 2, h2s=15 -> 1, overall 2; boundaries (inclusive)
 *             ch4=20 -> 1, ch4=40 -> 2, h2s=10 -> 1, h2s=20 -> 2.
 *   Vector 4: fan offline (999 kW excluded) 30+50=80 kW, degraded=true,
 *             reason degraded_offline, dt=360 -> 80*360/3600 = 8.0 kWh.
 * Negatives: bad data (NaN load, negative ch4, inputs_valid=false, negative
 *   load, infinite h2s), stale/offline (age 6000 > 5000, gas_online=false),
 *   config error (ch4_warn>=ch4_alarm, cap=0, h2s warn>=alarm, alarm>100,
 *   stale<=0, non-finite), dt 0/7200 invalid, overrange ch4=120 / h2s=150
 *   -> level 2 + overrange, still valid.  Energy/peak frozen on every
 *   invalid/config_error tick.
 */
#include <math.h> /* NAN / INFINITY macros only; no libm calls */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "mining_oilgas.h"

static int g_checks;
static int g_failures;

static bool near(double got, double want) {
    double d = got - want;
    if (d < 0.0) d = -d;
    return d <= 1e-9;
}

static void check_true(const char *label, bool cond) {
    g_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", label);
        g_failures++;
    }
}

static void check_num(const char *label, double got, double want) {
    g_checks++;
    if (!near(got, want)) {
        fprintf(stderr, "FAIL %s: got %.9f want %.9f\n", label, got, want);
        g_failures++;
    }
}

static void check_int(const char *label, int got, int want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %d want %d\n", label, got, want);
        g_failures++;
    }
}

static void check_str(const char *label, const char *got, const char *want) {
    g_checks++;
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL %s: got %s want %s\n", label, got, want);
        g_failures++;
    }
}

static mining_oilgas_input_t base_input(void) {
    mining_oilgas_input_t in = {0};
    in.pumpjack_online = true;
    in.compressor_online = true;
    in.vent_fan_online = true;
    in.gas_online = true;
    in.inputs_valid = true;
    in.age_ms = 100.0;
    in.dt_s = 360.0;
    return in;
}

static void check_fail_closed(const char *label, mining_oilgas_output_t out,
                              const char *want_reason, double frozen_energy,
                              double frozen_peak) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s valid=false", label);
    check_true(buf, !out.valid);
    snprintf(buf, sizeof(buf), "%s reason", label);
    check_str(buf, mining_oilgas_reason_name(out.reason), want_reason);
    snprintf(buf, sizeof(buf), "%s gas level unknown", label);
    check_int(buf, out.gas_alarm_level, 3);
    snprintf(buf, sizeof(buf), "%s ch4 level unknown", label);
    check_int(buf, out.ch4_level, 3);
    snprintf(buf, sizeof(buf), "%s h2s level unknown", label);
    check_int(buf, out.h2s_level, 3);
    snprintf(buf, sizeof(buf), "%s total zero", label);
    check_num(buf, out.total_kw, 0.0);
    snprintf(buf, sizeof(buf), "%s headroom zero", label);
    check_num(buf, out.headroom_kw, 0.0);
    snprintf(buf, sizeof(buf), "%s advisory zero", label);
    check_num(buf, out.shed_advisory_kw, 0.0);
    snprintf(buf, sizeof(buf), "%s energy frozen", label);
    check_num(buf, out.energy_kwh, frozen_energy);
    snprintf(buf, sizeof(buf), "%s peak frozen", label);
    check_num(buf, out.peak_kw, frozen_peak);
}

/* Defaults are the documented placeholder values. */
static void test_defaults(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    check_num("default demand cap", cfg->demand_cap_kw, 120.0);
    check_num("default ch4 warn", cfg->ch4_warn_pct_lel, 20.0);
    check_num("default ch4 alarm", cfg->ch4_alarm_pct_lel, 40.0);
    check_num("default h2s warn", cfg->h2s_warn_ppm, 10.0);
    check_num("default h2s alarm", cfg->h2s_alarm_ppm, 20.0);
    check_num("default stale limit", cfg->stale_limit_ms, 5000.0);
    check_true("default config valid", mining_oilgas_config_valid(cfg));
}

/* Vector 1: 30+50+20=100 kW, dt=360 -> +10 kWh, peak 100, headroom 20.
 * Vector 2: 40+60+30=130 kW, dt=180 -> +6.5 kWh (16.5 total), peak 130,
 * headroom -10, advisory 10, ch4=25 -> 1, h2s=5 -> 0, overall 1. */
static void test_load_accumulation(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    mining_oilgas_state_t st = {0.0, 0.0};
    mining_oilgas_input_t in;
    mining_oilgas_output_t out;

    in = base_input();
    in.pumpjack_kw = 30.0;
    in.compressor_kw = 50.0;
    in.vent_fan_kw = 20.0;
    in.ch4_pct_lel = 10.0;
    in.h2s_ppm = 5.0;
    in.dt_s = 360.0;
    out = mining_oilgas_evaluate(cfg, &in, &st);
    check_true("v1 valid", out.valid);
    check_num("v1 total", out.total_kw, 100.0);
    check_num("v1 energy +10", out.energy_kwh, 10.0);
    check_num("v1 peak", out.peak_kw, 100.0);
    check_num("v1 headroom", out.headroom_kw, 20.0);
    check_num("v1 advisory", out.shed_advisory_kw, 0.0);
    check_int("v1 ch4 level", out.ch4_level, 0);
    check_int("v1 h2s level", out.h2s_level, 0);
    check_int("v1 gas level", out.gas_alarm_level, 0);
    check_str("v1 reason", mining_oilgas_reason_name(out.reason), "ok");
    check_true("v1 not degraded", !out.degraded);
    check_true("v1 not overrange", !out.overrange);
    check_num("v1 state energy", st.energy_kwh, 10.0);
    check_num("v1 state peak", st.peak_kw, 100.0);

    in = base_input();
    in.pumpjack_kw = 40.0;
    in.compressor_kw = 60.0;
    in.vent_fan_kw = 30.0;
    in.ch4_pct_lel = 25.0;
    in.h2s_ppm = 5.0;
    in.dt_s = 180.0;
    out = mining_oilgas_evaluate(cfg, &in, &st);
    check_true("v2 valid", out.valid);
    check_num("v2 total", out.total_kw, 130.0);
    check_num("v2 energy 16.5", out.energy_kwh, 16.5);
    check_num("v2 peak 130", out.peak_kw, 130.0);
    check_num("v2 headroom -10", out.headroom_kw, -10.0);
    check_num("v2 advisory 10", out.shed_advisory_kw, 10.0);
    check_int("v2 ch4 level", out.ch4_level, 1);
    check_int("v2 h2s level", out.h2s_level, 0);
    check_int("v2 gas level", out.gas_alarm_level, 1);
    check_str("v2 reason", mining_oilgas_reason_name(out.reason), "ok");
    check_true("v2 not degraded", !out.degraded);
    check_num("v2 state energy", st.energy_kwh, 16.5);
    check_num("v2 state peak", st.peak_kw, 130.0);
}

/* Vector 3: threshold classification and inclusive boundaries. */
static void test_gas_threshold_table(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    static const struct {
        const char *label;
        double ch4;
        double h2s;
        int ch4_level;
        int h2s_level;
        int gas_level;
    } cases[] = {
        {"v3 ch4=45 h2s=15", 45.0, 15.0, 2, 1, 2},
        {"v3 ch4=20 boundary", 20.0, 0.0, 1, 0, 1},
        {"v3 ch4=40 boundary", 40.0, 0.0, 2, 0, 2},
        {"v3 h2s=10 boundary", 0.0, 10.0, 0, 1, 1},
        {"v3 h2s=20 boundary", 0.0, 20.0, 0, 2, 2},
        {"v3 below warn", 19.999, 9.999, 0, 0, 0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        mining_oilgas_state_t gst = {0.0, 0.0};
        mining_oilgas_input_t gin = base_input();
        gin.pumpjack_kw = 10.0;
        gin.compressor_kw = 10.0;
        gin.vent_fan_kw = 10.0;
        gin.ch4_pct_lel = cases[i].ch4;
        gin.h2s_ppm = cases[i].h2s;
        gin.dt_s = 60.0;
        mining_oilgas_output_t gout =
            mining_oilgas_evaluate(cfg, &gin, &gst);
        check_true(cases[i].label, gout.valid);
        check_int("v3 ch4 level", gout.ch4_level, cases[i].ch4_level);
        check_int("v3 h2s level", gout.h2s_level, cases[i].h2s_level);
        check_int("v3 gas level", gout.gas_alarm_level,
                  cases[i].gas_level);
        check_true("v3 not overrange", !gout.overrange);
    }
}

/* Vector 4: fan offline excludes 999 kW, degraded_offline, 80 kW only. */
static void test_offline_degraded(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    mining_oilgas_state_t dst = {0.0, 0.0};
    mining_oilgas_input_t din = base_input();
    din.pumpjack_kw = 30.0;
    din.compressor_kw = 50.0;
    din.vent_fan_kw = 999.0;
    din.vent_fan_online = false;
    din.ch4_pct_lel = 5.0;
    din.h2s_ppm = 5.0;
    din.dt_s = 360.0;
    mining_oilgas_output_t dout =
        mining_oilgas_evaluate(cfg, &din, &dst);
    check_true("v4 valid", dout.valid);
    check_num("v4 total 80", dout.total_kw, 80.0);
    check_true("v4 degraded", dout.degraded);
    check_str("v4 reason", mining_oilgas_reason_name(dout.reason),
              "degraded_offline");
    check_num("v4 energy 8", dout.energy_kwh, 8.0);
    check_num("v4 peak 80", dout.peak_kw, 80.0);
    check_num("v4 headroom 40", dout.headroom_kw, 40.0);
    check_num("v4 advisory 0", dout.shed_advisory_kw, 0.0);
    check_int("v4 gas 0", dout.gas_alarm_level, 0);
    check_num("v4 state energy", dst.energy_kwh, 8.0);
}

/* Negative class 1: bad data -> invalid, fail-closed, energy/peak frozen. */
static void test_bad_data_fail_closed(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    mining_oilgas_state_t bst = {16.5, 130.0};
    mining_oilgas_input_t in;
    mining_oilgas_output_t out;

    in = base_input();
    in.compressor_kw = 50.0;
    in.pumpjack_kw = NAN;
    out = mining_oilgas_evaluate(cfg, &in, &bst);
    check_fail_closed("bad NaN load", out, "invalid", 16.5, 130.0);

    in = base_input();
    in.pumpjack_kw = 10.0;
    in.ch4_pct_lel = -1.0;
    out = mining_oilgas_evaluate(cfg, &in, &bst);
    check_fail_closed("bad negative ch4", out, "invalid", 16.5, 130.0);

    in = base_input();
    in.pumpjack_kw = 10.0;
    in.h2s_ppm = -0.5;
    out = mining_oilgas_evaluate(cfg, &in, &bst);
    check_fail_closed("bad negative h2s", out, "invalid", 16.5, 130.0);

    in = base_input();
    in.pumpjack_kw = 10.0;
    in.inputs_valid = false;
    out = mining_oilgas_evaluate(cfg, &in, &bst);
    check_fail_closed("bad inputs_valid false", out, "invalid", 16.5,
                      130.0);

    in = base_input();
    in.vent_fan_kw = -0.5;
    out = mining_oilgas_evaluate(cfg, &in, &bst);
    check_fail_closed("bad negative load", out, "invalid", 16.5, 130.0);

    in = base_input();
    in.h2s_ppm = INFINITY;
    out = mining_oilgas_evaluate(cfg, &in, &bst);
    check_fail_closed("bad infinite h2s", out, "invalid", 16.5, 130.0);

    check_num("bad state energy unchanged", bst.energy_kwh, 16.5);
    check_num("bad state peak unchanged", bst.peak_kw, 130.0);
}

/* Negative class 2: stale / gas offline -> level 3 and frozen. */
static void test_stale_and_offline(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    mining_oilgas_state_t sst = {16.5, 130.0};
    mining_oilgas_input_t in;
    mining_oilgas_output_t out;

    in = base_input();
    in.pumpjack_kw = 10.0;
    in.age_ms = 6000.0;
    out = mining_oilgas_evaluate(cfg, &in, &sst);
    check_fail_closed("stale age 6000", out, "invalid", 16.5, 130.0);

    in = base_input();
    in.pumpjack_kw = 10.0;
    in.gas_online = false;
    out = mining_oilgas_evaluate(cfg, &in, &sst);
    check_fail_closed("gas offline", out, "invalid", 16.5, 130.0);

    check_num("stale state energy unchanged", sst.energy_kwh, 16.5);
    check_num("stale state peak unchanged", sst.peak_kw, 130.0);

    /* Boundary: age_ms == stale_limit_ms is still fresh. */
    mining_oilgas_state_t edge = {0.0, 0.0};
    in = base_input();
    in.pumpjack_kw = 30.0;
    in.compressor_kw = 50.0;
    in.vent_fan_kw = 20.0;
    in.age_ms = 5000.0;
    out = mining_oilgas_evaluate(cfg, &in, &edge);
    check_true("age 5000 boundary valid", out.valid);
    check_num("age 5000 total", out.total_kw, 100.0);
}

/* Negative class 3: invalid config -> config_error, fail-closed. */
static void test_invalid_config(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    mining_oilgas_state_t cst = {16.5, 130.0};
    mining_oilgas_input_t cin = base_input();
    cin.pumpjack_kw = 30.0;
    cin.compressor_kw = 50.0;
    cin.vent_fan_kw = 20.0;
    mining_oilgas_output_t out;

    mining_oilgas_config_t bad;

    bad = *cfg;
    bad.ch4_warn_pct_lel = 40.0;
    bad.ch4_alarm_pct_lel = 40.0;
    check_true("cfg ch4 warn==alarm invalid",
               !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg ch4 warn==alarm", out, "config_error", 16.5,
                      130.0);

    bad = *cfg;
    bad.demand_cap_kw = 0.0;
    check_true("cfg cap 0 invalid", !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg cap 0", out, "config_error", 16.5, 130.0);

    bad = *cfg;
    bad.ch4_warn_pct_lel = 50.0;
    bad.ch4_alarm_pct_lel = 40.0;
    check_true("cfg ch4 warn>alarm invalid",
               !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg ch4 warn>alarm", out, "config_error", 16.5,
                      130.0);

    bad = *cfg;
    bad.h2s_warn_ppm = 10.0;
    bad.h2s_alarm_ppm = 10.0;
    check_true("cfg h2s warn==alarm invalid",
               !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg h2s warn==alarm", out, "config_error", 16.5,
                      130.0);

    bad = *cfg;
    bad.ch4_alarm_pct_lel = 101.0;
    check_true("cfg ch4 alarm>100 invalid",
               !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg ch4 alarm>100", out, "config_error", 16.5,
                      130.0);

    bad = *cfg;
    bad.h2s_alarm_ppm = 100.0;
    check_true("cfg h2s alarm 100 valid (warn<100)",
               mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, NULL);
    check_true("cfg h2s alarm 100 evaluate valid", out.valid);

    bad = *cfg;
    bad.h2s_alarm_ppm = 100.0001;
    check_true("cfg h2s alarm 100.0001 invalid",
               !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg h2s alarm 100.0001", out, "config_error", 16.5,
                      130.0);

    bad = *cfg;
    bad.h2s_alarm_ppm = 200.0;
    check_true("cfg h2s alarm 200 invalid",
               !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg h2s alarm 200", out, "config_error", 16.5,
                      130.0);

    bad = *cfg;
    bad.stale_limit_ms = 0.0;
    check_true("cfg stale 0 invalid", !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg stale 0", out, "config_error", 16.5, 130.0);

    bad = *cfg;
    bad.demand_cap_kw = NAN;
    check_true("cfg non-finite invalid", !mining_oilgas_config_valid(&bad));
    out = mining_oilgas_evaluate(&bad, &cin, &cst);
    check_fail_closed("cfg non-finite", out, "config_error", 16.5, 130.0);

    check_num("cfg state energy unchanged", cst.energy_kwh, 16.5);
    check_num("cfg state peak unchanged", cst.peak_kw, 130.0);
}

/* Negative class 4: dt bounds and gas overrange. */
static void test_dt_bounds_and_overrange(void) {
    const mining_oilgas_config_t *cfg = &mining_oilgas_default_config;
    mining_oilgas_state_t tst = {16.5, 130.0};
    mining_oilgas_input_t in;
    mining_oilgas_output_t out;

    in = base_input();
    in.pumpjack_kw = 10.0;
    in.dt_s = 0.0;
    out = mining_oilgas_evaluate(cfg, &in, &tst);
    check_fail_closed("dt 0 invalid", out, "invalid", 16.5, 130.0);

    in = base_input();
    in.pumpjack_kw = 10.0;
    in.dt_s = 7200.0;
    out = mining_oilgas_evaluate(cfg, &in, &tst);
    check_fail_closed("dt 7200 invalid", out, "invalid", 16.5, 130.0);

    check_num("dt state energy unchanged", tst.energy_kwh, 16.5);
    check_num("dt state peak unchanged", tst.peak_kw, 130.0);

    /* dt_s == 3600 boundary is accepted: 10 kW * 1 h = 10 kWh. */
    mining_oilgas_state_t one_hour = {0.0, 0.0};
    in = base_input();
    in.pumpjack_kw = 10.0;
    in.dt_s = 3600.0;
    out = mining_oilgas_evaluate(cfg, &in, &one_hour);
    check_true("dt 3600 boundary valid", out.valid);
    check_num("dt 3600 energy 10", out.energy_kwh, 10.0);

    /* Overrange ch4 = 120 %LEL -> level 2 + overrange, still valid. */
    mining_oilgas_state_t ost = {0.0, 0.0};
    in = base_input();
    in.pumpjack_kw = 10.0;
    in.compressor_kw = 10.0;
    in.vent_fan_kw = 10.0;
    in.ch4_pct_lel = 120.0;
    in.h2s_ppm = 5.0;
    in.dt_s = 360.0;
    out = mining_oilgas_evaluate(cfg, &in, &ost);
    check_true("ch4 overrange still valid", out.valid);
    check_true("ch4 overrange flag", out.overrange);
    check_int("ch4 overrange level 2", out.ch4_level, 2);
    check_int("ch4 overrange h2s 0", out.h2s_level, 0);
    check_int("ch4 overrange overall 2", out.gas_alarm_level, 2);
    check_num("ch4 overrange total", out.total_kw, 30.0);
    check_num("ch4 overrange energy 3", out.energy_kwh, 3.0);
    check_str("ch4 overrange reason", mining_oilgas_reason_name(out.reason),
              "ok");

    /* Overrange h2s = 150 ppm -> level 2 + overrange, still valid. */
    ost.energy_kwh = 0.0;
    ost.peak_kw = 0.0;
    in = base_input();
    in.pumpjack_kw = 10.0;
    in.compressor_kw = 10.0;
    in.vent_fan_kw = 10.0;
    in.ch4_pct_lel = 5.0;
    in.h2s_ppm = 150.0;
    in.dt_s = 360.0;
    out = mining_oilgas_evaluate(cfg, &in, &ost);
    check_true("h2s overrange still valid", out.valid);
    check_true("h2s overrange flag", out.overrange);
    check_int("h2s overrange ch4 0", out.ch4_level, 0);
    check_int("h2s overrange level 2", out.h2s_level, 2);
    check_int("h2s overrange overall 2", out.gas_alarm_level, 2);
    check_num("h2s overrange total", out.total_kw, 30.0);
    check_num("h2s overrange energy 3", out.energy_kwh, 3.0);
}

int main(void) {
    test_defaults();
    test_load_accumulation();
    test_gas_threshold_table();
    test_offline_degraded();
    test_bad_data_fail_closed();
    test_stale_and_offline();
    test_invalid_config();
    test_dt_bounds_and_overrange();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures != 0) {
        printf("mining-oilgas-pack core test FAIL\n");
        return 1;
    }
    printf("mining-oilgas-pack core test PASS (aggregation/energy/peak/"
           "headroom/advisory/gas thresholds/overrange/degraded/invalid/"
           "config_error)\n");
    return 0;
}
