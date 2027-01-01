/* datacenter-pack host test (gcc-run, no SDK, no heap).
 *
 * Every expected value is derived by hand from datacenter_pack.h (the spec)
 * and shown in a comment; none is copied from implementation output.
 *
 * Coverage:
 *   positive: default config, clean snapshot (PUE 1.5, runtime 20 min,
 *             max branch load 625 permille), exact PUE alarm boundary,
 *             branch overload threshold/rounding, unbalance formula
 *             boundary, UPS runtime approximation formula + floor + alarm
 *             boundary, combined multi-branch maxima, stateless re-eval;
 *   negative: 5+ classes -- bad/NaN/negative/over-range power & current
 *             data, physically inconsistent or outage data (IT load 0,
 *             total facility < IT, UPS output 0), configuration errors
 *             (rated current, permille ranges, battery, DoD/efficiency/
 *             aging, runtime alarm), NULL pointers, output zeroed on error.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "datacenter_pack.h"

static int g_checks;
static int g_failures;

static void check_true(const char *name, int cond) {
    g_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", name);
        g_failures++;
    }
}

static void check_status(const char *name, dcp_status_t got,
                         dcp_status_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %d want %d\n", name, (int)got,
                (int)want);
        g_failures++;
    }
}

static void check_i32(const char *name, int32_t got, int32_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %d want %d\n", name, (int)got,
                (int)want);
        g_failures++;
    }
}

static void check_u32(const char *name, uint32_t got, uint32_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got 0x%x want 0x%x\n", name,
                (unsigned)got, (unsigned)want);
        g_failures++;
    }
}

static void check_near(const char *name, double got, double want) {
    g_checks++;
    if (!(fabs(got - want) <= 1e-6)) {
        fprintf(stderr, "FAIL %s: got %.12f want %.12f\n", name, got, want);
        g_failures++;
    }
}

static dcp_config_t default_cfg(void) {
    dcp_config_t cfg;
    dcp_config_default(&cfg);
    return cfg;
}

static dcp_input_t base_input(void) {
    dcp_input_t in;
    memset(&in, 0, sizeof(in));
    in.feed_a_w = 2400.0;
    in.feed_b_w = 600.0;
    in.ups_input_w = 3000.0;
    in.ups_output_w = 2000.0;
    in.it_load_w = 2000.0;
    /* b0 rated 32 A: 20/20/20 -> 625 permille, balanced */
    in.branch_phase_a[0][0] = 20.0;
    in.branch_phase_a[0][1] = 20.0;
    in.branch_phase_a[0][2] = 20.0;
    /* b1 rated 32 A: 10/10/10 -> 312.5 -> 313 permille, balanced */
    in.branch_phase_a[1][0] = 10.0;
    in.branch_phase_a[1][1] = 10.0;
    in.branch_phase_a[1][2] = 10.0;
    /* b2 rated 16 A: 5/5/5 -> 312.5 -> 313 permille, balanced */
    in.branch_phase_a[2][0] = 5.0;
    in.branch_phase_a[2][1] = 5.0;
    in.branch_phase_a[2][2] = 5.0;
    /* b3: all zero */
    return in;
}

static void poison_output(dcp_output_t *out) {
    out->pue = 123.0;
    out->ups_runtime_min = 456.0;
    out->max_branch_load_permille = 789;
    out->max_unbalance_permille = 321;
    out->alarm_flags = 0xFFFFFFFFu;
}

static void check_zeroed(const char *name, const dcp_output_t *out) {
    check_true(name, out->pue == 0.0 && out->ups_runtime_min == 0.0 &&
                         out->max_branch_load_permille == 0 &&
                         out->max_unbalance_permille == 0 &&
                         out->alarm_flags == 0u);
}

/* ---- 1. defaults ----------------------------------------------------- */

static void test_defaults(void) {
    dcp_config_t cfg = default_cfg();
    check_near("def rated0", cfg.branch_rated_a[0], 32.0);
    check_near("def rated1", cfg.branch_rated_a[1], 32.0);
    check_near("def rated2", cfg.branch_rated_a[2], 16.0);
    check_near("def rated3", cfg.branch_rated_a[3], 16.0);
    check_i32("def overload", cfg.overload_permille, 1000);
    check_i32("def unbalance", cfg.unbalance_limit_permille, 200);
    check_i32("def pue alarm", cfg.pue_alarm_permille, 1500);
    check_near("def battery", cfg.ups_battery_wh, 1000.0);
    check_i32("def dod", cfg.ups_dod_permille, 800);
    check_i32("def eff", cfg.ups_efficiency_permille, 950);
    check_i32("def aging", cfg.ups_aging_permille, 900);
    check_i32("def runtime alarm", cfg.runtime_alarm_min, 10);
    dcp_config_default(NULL); /* must be a no-op */
    check_true("def NULL noop", 1);
}

/* ---- 2. clean snapshot: PUE / runtime / branch metrics ---------------- */

static void test_clean_snapshot(void) {
    dcp_config_t cfg = default_cfg();
    dcp_input_t in = base_input();
    dcp_output_t out;
    dcp_status_t st = dcp_evaluate(&cfg, &in, &out);
    /* total facility = 2400 + 600 = 3000 W; IT = 2000 W
     * PUE = 3000 / 2000 = 1.5.
     * Runtime: 1000 Wh * 0.8 DoD * 0.9 aging = 720 Wh usable;
     *          720 * 0.95 eff = 684 Wh AC; 684 * 60 / 2000 = 20.52 min
     *          -> floor 20 min.
     * Max load: b0 20/32*1000 = 625; b1/b2 312.5 -> 313; b3 0.
     * All phases balanced in every branch -> 0 permille. */
    check_status("clean status", st, DCP_OK);
    check_near("clean pue", out.pue, 1.5);
    check_near("clean runtime", out.ups_runtime_min, 20.0);
    check_i32("clean max load", out.max_branch_load_permille, 625);
    check_i32("clean max unbal", out.max_unbalance_permille, 0);
    check_u32("clean alarms", out.alarm_flags, 0u);
    printf("1 clean snapshot: pue=%.4f runtime_min=%.0f "
           "max_branch_permille=%d max_unbalance_permille=%d alarms=0x%x\n",
           out.pue, out.ups_runtime_min, (int)out.max_branch_load_permille,
           (int)out.max_unbalance_permille, (unsigned)out.alarm_flags);

    /* UPS input reading 0 is a valid battery-mode measurement; runtime is
     * driven by ups_output_w and the config, so the snapshot is unchanged. */
    in.ups_input_w = 0.0;
    st = dcp_evaluate(&cfg, &in, &out);
    check_status("battery-mode status", st, DCP_OK);
    check_near("battery-mode pue", out.pue, 1.5);
    check_near("battery-mode runtime", out.ups_runtime_min, 20.0);
    check_u32("battery-mode alarms", out.alarm_flags, 0u);

    /* Exact consistency boundary: feed total == IT load -> PUE 1.0. */
    in = base_input();
    in.feed_a_w = 2000.0;
    in.feed_b_w = 0.0;
    st = dcp_evaluate(&cfg, &in, &out);
    check_status("pue 1.0 status", st, DCP_OK);
    check_near("pue 1.0 pue", out.pue, 1.0);
    check_u32("pue 1.0 alarms", out.alarm_flags, 0u);
}

/* ---- 3. PUE alarm threshold (strict >) -------------------------------- */

static void test_pue_alarm(void) {
    dcp_config_t cfg = default_cfg();
    dcp_input_t in = base_input();
    dcp_output_t out;
    /* 3000/2000 = 1.5 exactly equals alarm threshold 1500 permille:
     * condition is (total*1000 > it*1500) -> 3,000,000 > 3,000,000 false. */
    check_status("pue threshold status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_u32("pue threshold no alarm", out.alarm_flags, 0u);

    /* 3001/2000 = 1.5005 > 1.5 -> PUE alarm only. */
    in.feed_a_w = 3001.0;
    in.feed_b_w = 0.0;
    check_status("pue high status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_near("pue high value", out.pue, 1.5005);
    check_u32("pue high alarm", out.alarm_flags, DCP_ALARM_PUE_HIGH);

    /* Configurable threshold: 1400 permille -> 1.5 > 1.4 alarms. */
    cfg.pue_alarm_permille = 1400;
    in = base_input();
    check_status("pue cfg threshold status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_u32("pue cfg threshold alarm", out.alarm_flags,
              DCP_ALARM_PUE_HIGH);

    /* 4800/2000 = 2.4 with UPS output 2400 W:
     * runtime = 41040 / 2400 = 17.1 -> 17 min (>= 10, no runtime alarm). */
    cfg = default_cfg();
    in = base_input();
    in.feed_a_w = 3600.0;
    in.feed_b_w = 1200.0;
    in.ups_output_w = 2400.0;
    check_status("pue 2.4 status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_near("pue 2.4", out.pue, 2.4);
    check_near("runtime 17", out.ups_runtime_min, 17.0);
    check_u32("pue 2.4 alarms", out.alarm_flags, DCP_ALARM_PUE_HIGH);
}

/* ---- 4. branch overload threshold and rounding ------------------------ */

static void test_branch_overload(void) {
    dcp_config_t cfg = default_cfg();
    dcp_input_t in = base_input();
    dcp_output_t out;
    /* b0 35/30/30 A rated 32 A: max 35/32*1000 = 1093.75 -> 1094 > 1000.
     * Unbalance: sum=95, dev=max(|90-95|,|90-95|,|105-95|)=10,
     * 10*1000/95 = 105.263 -> 105 <= 200 (no unbalance alarm). */
    in.branch_phase_a[0][0] = 35.0;
    in.branch_phase_a[0][1] = 30.0;
    in.branch_phase_a[0][2] = 30.0;
    check_status("overload status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_i32("overload max load", out.max_branch_load_permille, 1094);
    check_i32("overload unbal", out.max_unbalance_permille, 105);
    check_u32("overload alarm", out.alarm_flags, DCP_ALARM_OVERLOAD);

    /* Threshold 800 permille with 26/26/26 A on 32 A:
     * 26/32*1000 = 812.5 -> 813 (half away from zero).
     * 813 > 800 alarms; 813 > 813 is false (strict >). */
    cfg.overload_permille = 800;
    in = base_input();
    in.branch_phase_a[0][0] = 26.0;
    in.branch_phase_a[0][1] = 26.0;
    in.branch_phase_a[0][2] = 26.0;
    check_status("overload 800 status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_i32("overload 800 load", out.max_branch_load_permille, 813);
    check_u32("overload 800 alarm", out.alarm_flags, DCP_ALARM_OVERLOAD);
    cfg.overload_permille = 813;
    check_status("overload 813 status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_i32("overload 813 load", out.max_branch_load_permille, 813);
    check_u32("overload 813 no alarm", out.alarm_flags, 0u);
}

/* ---- 5. three-phase unbalance formula and boundary -------------------- */

static void test_unbalance(void) {
    dcp_config_t cfg = default_cfg();
    dcp_input_t in = base_input();
    dcp_output_t out;
    /* 12/9/9 A: sum=30, dev=max(|36-30|,|27-30|,|27-30|)=6,
     * 6*1000/30 = 200 permille. Limit 200: 200 > 200 false -> no alarm.
     * b0 load = 12/32*1000 = 375 (others 313) -> max load 375. */
    in.branch_phase_a[0][0] = 12.0;
    in.branch_phase_a[0][1] = 9.0;
    in.branch_phase_a[0][2] = 9.0;
    check_status("unbal boundary status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_i32("unbal boundary value", out.max_unbalance_permille, 200);
    check_i32("unbal boundary load", out.max_branch_load_permille, 375);
    check_u32("unbal boundary no alarm", out.alarm_flags, 0u);

    /* 12.5/9/8.5 A: sum=30, dev=|37.5-30|=7.5,
     * 7.5*1000/30 = 250 > 200 -> unbalance alarm.
     * b0 load = 12.5/32*1000 = 390.625 -> 391. */
    in.branch_phase_a[0][0] = 12.5;
    in.branch_phase_a[0][1] = 9.0;
    in.branch_phase_a[0][2] = 8.5;
    check_status("unbal 250 status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_i32("unbal 250 value", out.max_unbalance_permille, 250);
    check_i32("unbal 250 load", out.max_branch_load_permille, 391);
    check_u32("unbal 250 alarm", out.alarm_flags, DCP_ALARM_UNBALANCE);

    /* 30/20/10 A: sum=60, dev=max(|90-60|,|60-60|,|30-60|)=30,
     * 30*1000/60 = 500 > 200; load 30/32*1000=937.5 -> 938 (< 1000). */
    in = base_input();
    in.branch_phase_a[0][0] = 30.0;
    in.branch_phase_a[0][1] = 20.0;
    in.branch_phase_a[0][2] = 10.0;
    check_status("unbal 500 status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_i32("unbal 500 value", out.max_unbalance_permille, 500);
    check_i32("unbal 500 load", out.max_branch_load_permille, 938);
    check_u32("unbal 500 alarm", out.alarm_flags, DCP_ALARM_UNBALANCE);

    /* Custom limit 500: strict > means 500 does not alarm, 499 does. */
    cfg.unbalance_limit_permille = 500;
    check_status("unbal limit 500 status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_u32("unbal limit 500 no alarm", out.alarm_flags, 0u);
    cfg.unbalance_limit_permille = 499;
    check_status("unbal limit 499 status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_u32("unbal limit 499 alarm", out.alarm_flags,
              DCP_ALARM_UNBALANCE);

    /* All zero currents: sum == 0 -> unbalance 0, no alarm. */
    cfg = default_cfg();
    in = base_input();
    memset(in.branch_phase_a, 0, sizeof(in.branch_phase_a));
    check_status("unbal zero status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_i32("unbal zero value", out.max_unbalance_permille, 0);
    check_i32("unbal zero load", out.max_branch_load_permille, 0);
    check_u32("unbal zero alarms", out.alarm_flags, 0u);
}

/* ---- 6. UPS runtime approximation, floor and low-runtime alarm -------- */

static void test_ups_runtime(void) {
    dcp_config_t cfg = default_cfg();
    dcp_input_t in = base_input();
    dcp_output_t out;
    /* Load 1000 W: 41040 / 1000 = 41.04 -> 41 min. */
    in.ups_output_w = 1000.0;
    check_status("runtime 1000W status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_near("runtime 1000W", out.ups_runtime_min, 41.0);

    /* battery 500 Wh, DoD 1000, eff 1000, aging 1000, load 700 W:
     * 500 * 60 / 700 = 42.857 -> floor 42 min. */
    cfg.ups_battery_wh = 500.0;
    cfg.ups_dod_permille = 1000;
    cfg.ups_efficiency_permille = 1000;
    cfg.ups_aging_permille = 1000;
    in.ups_output_w = 700.0;
    check_status("runtime 42 status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_near("runtime 42", out.ups_runtime_min, 42.0);

    /* battery 750 Wh, DoD 800 -> 600; aging 500 -> 300; eff 800 -> 240 Wh;
     * load 600 W -> 240*60/600 = 24.0 min exactly. */
    cfg = default_cfg();
    cfg.ups_battery_wh = 750.0;
    cfg.ups_dod_permille = 800;
    cfg.ups_aging_permille = 500;
    cfg.ups_efficiency_permille = 800;
    in.ups_output_w = 600.0;
    check_status("runtime 24 status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_near("runtime 24", out.ups_runtime_min, 24.0);

    /* Low-runtime alarm boundary (default 10 min, strict <):
     * load 4000 W -> 41040/4000 = 10.26 -> 10, 10 < 10 false;
     * load 4200 W -> 41040/4200 = 9.771 -> 9, 9 < 10 true. */
    cfg = default_cfg();
    in = base_input();
    in.ups_output_w = 4000.0;
    check_status("runtime 10 status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_near("runtime 10 value", out.ups_runtime_min, 10.0);
    check_u32("runtime 10 no alarm", out.alarm_flags, 0u);
    in.ups_output_w = 4200.0;
    check_status("runtime 9 status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_near("runtime 9 value", out.ups_runtime_min, 9.0);
    check_u32("runtime 9 alarm", out.alarm_flags, DCP_ALARM_LOW_RUNTIME);

    /* runtime_alarm_min = 0 disables the alarm even when runtime floors 0. */
    cfg.runtime_alarm_min = 0;
    in.ups_output_w = 1.0e9;
    check_status("runtime disabled status", dcp_evaluate(&cfg, &in, &out),
                 DCP_OK);
    check_near("runtime disabled value", out.ups_runtime_min, 0.0);
    check_u32("runtime disabled no alarm", out.alarm_flags, 0u);
}

/* ---- 7. combined multi-branch maxima + stateless re-evaluation -------- */

static void test_combined(void) {
    dcp_config_t cfg = default_cfg();
    dcp_input_t in = base_input();
    dcp_output_t out;
    /* b0 35/35/35 A: max load 35/32*1000 = 1094, unbalance 0.
     * b1 12/6/12 A: sum=30, dev=max(|36-30|,|18-30|,|36-30|)=12,
     *   12*1000/30 = 400 permille > 200; load 12/32*1000=375.
     * b2 8/8/8 A rated 16: load 500, unbalance 0.
     * Maxima come from different branches: load 1094, unbalance 400. */
    in.branch_phase_a[0][0] = 35.0;
    in.branch_phase_a[0][1] = 35.0;
    in.branch_phase_a[0][2] = 35.0;
    in.branch_phase_a[1][0] = 12.0;
    in.branch_phase_a[1][1] = 6.0;
    in.branch_phase_a[1][2] = 12.0;
    in.branch_phase_a[2][0] = 8.0;
    in.branch_phase_a[2][1] = 8.0;
    in.branch_phase_a[2][2] = 8.0;
    check_status("combined status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_i32("combined max load", out.max_branch_load_permille, 1094);
    check_i32("combined max unbal", out.max_unbalance_permille, 400);
    check_u32("combined alarms", out.alarm_flags,
              DCP_ALARM_OVERLOAD | DCP_ALARM_UNBALANCE);
    check_near("combined pue", out.pue, 1.5);
    check_near("combined runtime", out.ups_runtime_min, 20.0);

    /* Stateless: the next clean evaluation has no carried alarm state. */
    in = base_input();
    check_status("stateless status", dcp_evaluate(&cfg, &in, &out), DCP_OK);
    check_u32("stateless alarms", out.alarm_flags, 0u);
    check_i32("stateless load", out.max_branch_load_permille, 625);
}

/* ---- 8. negative: bad data / inconsistent measurements ---------------- */

static void test_input_errors(void) {
    dcp_config_t cfg = default_cfg();
    dcp_output_t out;

#define EXPECT_RANGE(label, mutation)                                          \
    do {                                                                       \
        dcp_input_t in = base_input();                                         \
        mutation;                                                              \
        poison_output(&out);                                                   \
        check_status(label " status", dcp_evaluate(&cfg, &in, &out),           \
                     DCP_ERR_RANGE);                                           \
        check_zeroed(label " zeroed", &out);                                   \
    } while (0)

    EXPECT_RANGE("feed_a NaN", in.feed_a_w = NAN);
    EXPECT_RANGE("feed_b inf", in.feed_b_w = INFINITY);
    EXPECT_RANGE("feed_a negative", in.feed_a_w = -1.0);
    EXPECT_RANGE("feed_b over range", in.feed_b_w = 1.0e9 + 1.0);
    EXPECT_RANGE("ups_input negative", in.ups_input_w = -0.01);
    EXPECT_RANGE("ups_input over range", in.ups_input_w = 1.0e9 + 1.0);
    EXPECT_RANGE("ups_output zero", in.ups_output_w = 0.0);
    EXPECT_RANGE("ups_output negative", in.ups_output_w = -10.0);
    EXPECT_RANGE("ups_output NaN", in.ups_output_w = NAN);
    EXPECT_RANGE("it_load zero", in.it_load_w = 0.0);
    EXPECT_RANGE("it_load negative", in.it_load_w = -1.0);
    EXPECT_RANGE("it_load over range", in.it_load_w = 1.0e9 + 1.0);
    EXPECT_RANGE("branch negative", in.branch_phase_a[2][1] = -0.1);
    EXPECT_RANGE("branch over current", in.branch_phase_a[0][0] = 2000.1);
    EXPECT_RANGE("branch NaN", in.branch_phase_a[3][2] = NAN);
    EXPECT_RANGE("branch inf", in.branch_phase_a[1][0] = INFINITY);
    EXPECT_RANGE("facility below IT", {
        in.feed_a_w = 500.0;
        in.feed_b_w = 500.0;
        in.it_load_w = 2000.0;
    });
    EXPECT_RANGE("grid outage PUE", {
        in.feed_a_w = 0.0;
        in.feed_b_w = 0.0;
        in.it_load_w = 2000.0;
    });
#undef EXPECT_RANGE
}

/* ---- 9. negative: configuration errors -------------------------------- */

static void test_config_errors(void) {
    dcp_input_t in = base_input();
    dcp_output_t out;

#define EXPECT_CONFIG(label, mutation)                                         \
    do {                                                                       \
        dcp_config_t cfg = default_cfg();                                      \
        mutation;                                                              \
        poison_output(&out);                                                   \
        check_status(label " status", dcp_evaluate(&cfg, &in, &out),           \
                     DCP_ERR_CONFIG);                                          \
        check_zeroed(label " zeroed", &out);                                   \
    } while (0)

    EXPECT_CONFIG("rated zero", cfg.branch_rated_a[0] = 0.0);
    EXPECT_CONFIG("rated negative", cfg.branch_rated_a[1] = -1.0);
    EXPECT_CONFIG("rated below min", cfg.branch_rated_a[2] = 0.099);
    EXPECT_CONFIG("rated over max", cfg.branch_rated_a[3] = 2000.1);
    EXPECT_CONFIG("rated NaN", cfg.branch_rated_a[0] = NAN);
    EXPECT_CONFIG("overload 0", cfg.overload_permille = 0);
    EXPECT_CONFIG("overload 2001", cfg.overload_permille = 2001);
    EXPECT_CONFIG("unbal limit 0", cfg.unbalance_limit_permille = 0);
    EXPECT_CONFIG("unbal limit 1001", cfg.unbalance_limit_permille = 1001);
    EXPECT_CONFIG("pue alarm 999", cfg.pue_alarm_permille = 999);
    EXPECT_CONFIG("pue alarm 10001", cfg.pue_alarm_permille = 10001);
    EXPECT_CONFIG("battery zero", cfg.ups_battery_wh = 0.0);
    EXPECT_CONFIG("battery negative", cfg.ups_battery_wh = -5.0);
    EXPECT_CONFIG("battery over max", cfg.ups_battery_wh = 1000000.1);
    EXPECT_CONFIG("battery NaN", cfg.ups_battery_wh = NAN);
    EXPECT_CONFIG("dod 0", cfg.ups_dod_permille = 0);
    EXPECT_CONFIG("dod 1001", cfg.ups_dod_permille = 1001);
    EXPECT_CONFIG("eff 0", cfg.ups_efficiency_permille = 0);
    EXPECT_CONFIG("eff 1001", cfg.ups_efficiency_permille = 1001);
    EXPECT_CONFIG("aging 0", cfg.ups_aging_permille = 0);
    EXPECT_CONFIG("aging 1001", cfg.ups_aging_permille = 1001);
    EXPECT_CONFIG("runtime alarm -1", cfg.runtime_alarm_min = -1);
    EXPECT_CONFIG("runtime alarm 1441", cfg.runtime_alarm_min = 1441);
#undef EXPECT_CONFIG

    /* Inclusive boundary config must still evaluate OK. */
    dcp_config_t cfg = default_cfg();
    cfg.branch_rated_a[0] = 0.1;
    cfg.overload_permille = 1;
    cfg.unbalance_limit_permille = 1;
    cfg.pue_alarm_permille = 1000;
    cfg.ups_battery_wh = DCP_MAX_BATTERY_WH;
    cfg.ups_dod_permille = 1000;
    cfg.ups_efficiency_permille = 1000;
    cfg.ups_aging_permille = 1000;
    cfg.runtime_alarm_min = 0;
    check_status("boundary config", dcp_evaluate(&cfg, &in, &out), DCP_OK);
}

/* ---- 10. negative: NULL pointers -------------------------------------- */

static void test_null_args(void) {
    dcp_config_t cfg = default_cfg();
    dcp_input_t in = base_input();
    dcp_output_t out;
    check_status("null cfg", dcp_evaluate(NULL, &in, &out), DCP_ERR_NULL);
    check_status("null input", dcp_evaluate(&cfg, NULL, &out), DCP_ERR_NULL);
    check_status("null output", dcp_evaluate(&cfg, &in, NULL), DCP_ERR_NULL);
}

int main(void) {
    test_defaults();
    test_clean_snapshot();
    test_pue_alarm();
    test_branch_overload();
    test_unbalance();
    test_ups_runtime();
    test_combined();
    test_input_errors();
    test_config_errors();
    test_null_args();

    if (g_failures) {
        fprintf(stderr, "datacenter-pack host test FAIL: %d/%d checks failed\n",
                g_failures, g_checks);
        return 1;
    }
    printf("datacenter-pack host test PASS: %d checks\n", g_checks);
    return 0;
}
