/**
 * @file test_iems_pf_command.c
 * @brief Behavior tests for the pure PF command math (P5-03c slice).
 *
 * Expected values come from the ticket five-column spec and iems_v3
 * strategy_pf_ctrl.c:167-204,819-880, not from a run of the implementation:
 *
 *   gain_eff = clip(1.5*sqrt(acos(|pf|)/acos(|pf_target|)), 0.3, 1.0)
 *   ff = q_load_estimate - q_target
 *   q_fb = gain_eff * (q_pcc - q_target) * feedback_derate
 *          (v3 PID(setpoint=q_pcc, measurement=q_target): error = setpoint -
 *          measurement, pid.c)
 *   g_use = effective(gain) (2.0 while unidentified or gain NULL)
 *   m = (ff + q_fb) / g_use
 *   q_avail > 0.1: clip m to +/-q_avail, then ramp |delta| <= q_avail*ramp_ratio
 *   noresp_count > 0: freeze the ramped command when |q_cmd| > |prev|
 *
 * Hand-computed goldens:
 *   acos(0.99)=0.1415394733, acos(0.9)=0.4510268118,
 *   1.5*sqrt(0.3138160961) = 0.8402893646
 *   (10 - 0.3*10*0.3) / 2 = 4.55
 *   (10 - 0.9) / 0.9 = 10.1111111111
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_pf_command.h"

#define EPS 1e-12

static void assert_double_near(double actual, double expected, double eps) {
    assert_true(fabs(actual - expected) <= eps);
}

static iems_pf_command_cfg_t default_cfg(void) {
    iems_pf_command_cfg_t cfg = {0};
    cfg.ramp_ratio = 0.03;
    cfg.feedback_derate = 0.3;
    return cfg;
}

static iems_pf_command_input_t input(double load, double target, double pcc, double pf,
                                     double pf_target, double prev, double q_avail,
                                     uint32_t noresp) {
    iems_pf_command_input_t in = {0};
    in.q_load_estimate = load;
    in.q_target = target;
    in.q_pcc = pcc;
    in.pf_pcc = pf;
    in.pf_target = pf_target;
    in.q_cmd_model_prev = prev;
    in.q_avail_kvar = q_avail;
    in.noresp_count = noresp;
    return in;
}

/* Spec intermediates for the logs, so a mutant shows its actual ff/q_fb/m. */
static void intermediates(const iems_pf_command_cfg_t *cfg, const iems_pf_command_input_t *in,
                          double g_use, double *ff, double *q_fb, double *m) {
    *ff = in->q_load_estimate - in->q_target;
    *q_fb = iems_pf_gain_eff(in->pf_pcc, in->pf_target) * (in->q_pcc - in->q_target) *
            cfg->feedback_derate;
    *m = (*ff + *q_fb) / g_use;
}

/* A1: v3 pf_calculate_target gain (:198-204). */
static void test_gain_eff(void **state) {
    (void)state;
    static const struct {
        double pf, target, expected;
        const char *why;
    } cases[] = {
        {0.9, 0.9, 1.0, "ratio 1 -> 1.5 -> clamp 1.0"},
        {0.99, 0.9, 0.8402893646092156, "1.5*sqrt(0.14153947/0.45102681)"},
        {0.5, 0.9, 1.0, "raw 2.28562 -> clamp 1.0"},
        {0.9999, 0.9, 0.3, "raw 0.265613 -> clamp 0.3"},
        {1.0, 0.9, 0.3, "theta_cur 0 -> ratio 0 -> clamp 0.3"},
        {0.95, 1.0, 1.0, "theta_target 0 -> ratio 1 -> clamp 1.0"},
        {-0.99, -0.9, 0.8402893646092156, "abs of both"},
        {NAN, 0.9, 0.3, "non-finite -> 0.3"},
        {0.9, NAN, 0.3, "non-finite -> 0.3"},
        {INFINITY, 0.9, 0.3, "non-finite -> 0.3"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        double g = iems_pf_gain_eff(cases[i].pf, cases[i].target);
        printf("[A1] gain_eff(pf=%.17g,target=%.17g)=%.17g | expect %.17g (%s)\n", cases[i].pf,
               cases[i].target, g, cases[i].expected, cases[i].why);
        assert_double_near(g, cases[i].expected, EPS);
    }
}

/* A2: ff=100, q_fb=0, g_use=2, m=50; prev=50 keeps the ramp quiet. */
static void test_feedforward(void **state) {
    (void)state;
    iems_pf_command_cfg_t cfg = default_cfg();
    iems_pf_command_input_t in = input(100.0, 0.0, 0.0, 1.0, 0.9, 50.0, 1000.0, 0);
    iems_pf_command_t r = iems_pf_command_plan(&cfg, NULL, &in);
    double ff, q_fb, m;
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A2] ff=%.17g q_fb=%.17g g_use=2 m=%.17g prev=50 ramp_max=%.17g"
           " -> q=%.17g gain_eff=%.17g clipped=%d ramped=%d frozen=%d | expect 50, 0.3, no flags\n",
           ff, q_fb, m, in.q_avail_kvar * cfg.ramp_ratio, r.q_cmd, r.gain_eff, r.clipped,
           r.ramped, r.frozen);
    assert_true(r.valid);
    assert_double_near(r.q_cmd, 50.0, EPS);
    assert_double_near(r.gain_eff, 0.3, EPS);
    assert_false(r.clipped);
    assert_false(r.ramped);
    assert_false(r.frozen);
}

/* A3/A4: derated feedback and the identified plant gain change g_use. */
static void test_derate_and_identified_gain(void **state) {
    (void)state;
    iems_pf_command_cfg_t cfg = default_cfg();
    iems_pf_command_input_t in = input(20.0, 10.0, 0.0, 1.0, 0.9, 0.0, 0.0, 0);

    iems_pf_command_t r = iems_pf_command_plan(&cfg, NULL, &in);
    double ff, q_fb, m;
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A3] ff=%.17g q_fb=%.17g g_use=2 m=%.17g -> q=%.17g | expect 4.55\n", ff, q_fb, m,
           r.q_cmd);
    assert_true(r.valid);
    assert_double_near(r.q_cmd, 4.55, EPS);

    iems_pf_gain_state_t gain = iems_pf_gain_state_init();
    gain.gain_ever_id = true;
    gain.plant_gain_id = 0.9;
    r = iems_pf_command_plan(&cfg, &gain, &in);
    intermediates(&cfg, &in, 0.9, &ff, &q_fb, &m);
    printf("[A4] g_use=0.9 m=%.17g -> q=%.17g | expect 10.11111111111111\n", m, r.q_cmd);
    assert_true(r.valid);
    assert_double_near(r.q_cmd, 9.1 / 0.9, EPS);
}

/* A5: clip to +/-q_avail; prev already at the bound keeps the ramp quiet. */
static void test_clip(void **state) {
    (void)state;
    iems_pf_command_cfg_t cfg = default_cfg();
    iems_pf_command_input_t in = input(100.0, 0.0, 0.0, 1.0, 0.9, 4.0, 4.0, 0);
    iems_pf_command_t r = iems_pf_command_plan(&cfg, NULL, &in);
    double ff, q_fb, m;
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A5] m=%.17g q_avail=4 prev=4 -> q=%.17g clipped=%d ramped=%d | expect 4, clipped\n", m,
           r.q_cmd, r.clipped, r.ramped);
    assert_true(r.valid);
    assert_double_near(r.q_cmd, 4.0, EPS);
    assert_true(r.clipped);
    assert_false(r.ramped);

    in = input(-100.0, 0.0, 0.0, 1.0, 0.9, -4.0, 4.0, 0);
    r = iems_pf_command_plan(&cfg, NULL, &in);
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A5] m=%.17g q_avail=4 prev=-4 -> q=%.17g clipped=%d | expect -4, clipped\n", m,
           r.q_cmd, r.clipped);
    assert_double_near(r.q_cmd, -4.0, EPS);
    assert_true(r.clipped);
}

/* A6: 3% ramp; |delta| == ramp_max is not ramped (strict >). */
static void test_ramp(void **state) {
    (void)state;
    iems_pf_command_cfg_t cfg = default_cfg();
    iems_pf_command_input_t in = input(100.0, 0.0, 0.0, 1.0, 0.9, 0.0, 1000.0, 0);
    iems_pf_command_t r = iems_pf_command_plan(&cfg, NULL, &in);
    double ff, q_fb, m;
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A6] m=%.17g prev=0 ramp_max=%.17g -> q=%.17g ramped=%d | expect 30, ramped\n", m,
           in.q_avail_kvar * cfg.ramp_ratio, r.q_cmd, r.ramped);
    assert_true(r.valid);
    assert_double_near(r.q_cmd, 30.0, EPS);
    assert_true(r.ramped);

    in = input(-100.0, 0.0, 0.0, 1.0, 0.9, 0.0, 1000.0, 0);
    r = iems_pf_command_plan(&cfg, NULL, &in);
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A6] m=%.17g prev=0 -> q=%.17g ramped=%d | expect -30, ramped\n", m, r.q_cmd,
           r.ramped);
    assert_double_near(r.q_cmd, -30.0, EPS);
    assert_true(r.ramped);

    in = input(60.0, 0.0, 0.0, 1.0, 0.9, 0.0, 1000.0, 0);
    r = iems_pf_command_plan(&cfg, NULL, &in);
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A6] m=%.17g prev=0 delta=%.17g ramp_max=%.17g -> q=%.17g ramped=%d"
           " | expect 30, not ramped\n",
           m, m - in.q_cmd_model_prev, in.q_avail_kvar * cfg.ramp_ratio, r.q_cmd, r.ramped);
    assert_double_near(r.q_cmd, 30.0, EPS);
    assert_false(r.ramped);

    /* IEEE boundary: |10 - 9.7| = 0.3000000000000007 > ramp_max = 0.3, yet
     * 9.7 + 0.3 rounds back to 10, so the ramp changes nothing. */
    in = input(1000.0, 0.0, 0.0, 1.0, 0.9, 9.7, 10.0, 0);
    r = iems_pf_command_plan(&cfg, NULL, &in);
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A6] m=%.17g clip->10 prev=9.7 ramp_max=%.17g -> q=%.17g ramped=%d"
           " | expect 10, not ramped (ramp result equals post-clip)\n",
           m, in.q_avail_kvar * cfg.ramp_ratio, r.q_cmd, r.ramped);
    assert_double_near(r.q_cmd, 10.0, EPS);
    assert_false(r.ramped);
}

/* A7: no-response freeze; q_avail <= 0.1 isolates clip/ramp in the first case. */
static void test_freeze(void **state) {
    (void)state;
    iems_pf_command_cfg_t cfg = default_cfg();
    iems_pf_command_input_t in = input(100.0, 0.0, 0.0, 1.0, 0.9, 10.0, 0.0, 1);
    iems_pf_command_t r = iems_pf_command_plan(&cfg, NULL, &in);
    double ff, q_fb, m;
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A7] m=%.17g prev=10 noresp=1 -> q=%.17g frozen=%d | expect 10, frozen\n", m, r.q_cmd,
           r.frozen);
    assert_true(r.valid);
    assert_double_near(r.q_cmd, 10.0, EPS);
    assert_true(r.frozen);
    assert_false(r.ramped);

    in.noresp_count = 0;
    r = iems_pf_command_plan(&cfg, NULL, &in);
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A7] m=%.17g noresp=0 -> q=%.17g frozen=%d | expect 50, not frozen\n", m, r.q_cmd,
           r.frozen);
    assert_double_near(r.q_cmd, 50.0, EPS);
    assert_false(r.frozen);

    in = input(100.0, 0.0, 0.0, 1.0, 0.9, 100.0, 0.0, 1);
    r = iems_pf_command_plan(&cfg, NULL, &in);
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    printf("[A7] m=%.17g prev=100 noresp=1 -> q=%.17g frozen=%d | expect 50, not frozen\n", m,
           r.q_cmd, r.frozen);
    assert_double_near(r.q_cmd, 50.0, EPS);
    assert_false(r.frozen);

    in = input(100.0, 0.0, 0.0, 1.0, 0.9, 10.0, 1000.0, 1);
    r = iems_pf_command_plan(&cfg, NULL, &in);
    intermediates(&cfg, &in, 2.0, &ff, &q_fb, &m);
    double ramp_q = in.q_cmd_model_prev + (m > in.q_cmd_model_prev ? 1.0 : -1.0) *
                                                in.q_avail_kvar * cfg.ramp_ratio;
    printf("[A7] clip/ramp then freeze: m=%.17g ramp->%.17g prev=10 noresp=1 -> q=%.17g"
           " ramped=%d frozen=%d | expect 10, both flags\n",
           m, ramp_q, r.q_cmd, r.ramped, r.frozen);
    assert_double_near(r.q_cmd, 10.0, EPS);
    assert_true(r.ramped);
    assert_true(r.frozen);
}

static void expect_invalid(const char *label, const iems_pf_command_cfg_t *cfg,
                           const iems_pf_command_input_t *in) {
    iems_pf_command_t r = iems_pf_command_plan(cfg, NULL, in);
    printf("[A8] %s -> valid=%d q=%.17g clipped=%d ramped=%d frozen=%d"
           " | expect invalid, q=0, no flags\n",
           label, r.valid, r.q_cmd, r.clipped, r.ramped, r.frozen);
    assert_false(r.valid);
    assert_true(r.q_cmd == 0.0);
    assert_false(r.clipped);
    assert_false(r.ramped);
    assert_false(r.frozen);
}

/* A8: NULL pointers, non-finite numbers and out-of-range cfg are invalid. */
static void test_invalid(void **state) {
    (void)state;
    iems_pf_command_cfg_t cfg = default_cfg();
    iems_pf_command_input_t in = input(20.0, 10.0, 0.0, 1.0, 0.9, 0.0, 1000.0, 0);

    expect_invalid("NULL cfg", NULL, &in);
    expect_invalid("NULL input", &cfg, NULL);

    iems_pf_command_input_t bad = in;
    bad.q_load_estimate = NAN;
    expect_invalid("NaN q_load_estimate", &cfg, &bad);
    bad = in;
    bad.q_target = INFINITY;
    expect_invalid("Inf q_target", &cfg, &bad);
    bad = in;
    bad.q_pcc = NAN;
    expect_invalid("NaN q_pcc", &cfg, &bad);
    bad = in;
    bad.pf_pcc = NAN;
    expect_invalid("NaN pf_pcc", &cfg, &bad);
    bad = in;
    bad.pf_target = NAN;
    expect_invalid("NaN pf_target", &cfg, &bad);
    bad = in;
    bad.q_cmd_model_prev = INFINITY;
    expect_invalid("Inf q_cmd_model_prev", &cfg, &bad);
    bad = in;
    bad.q_avail_kvar = NAN;
    expect_invalid("NaN q_avail_kvar", &cfg, &bad);

    iems_pf_command_cfg_t bad_cfg = cfg;
    bad_cfg.ramp_ratio = 0.0;
    expect_invalid("ramp_ratio=0", &bad_cfg, &in);
    bad_cfg = cfg;
    bad_cfg.ramp_ratio = 1.5;
    expect_invalid("ramp_ratio=1.5", &bad_cfg, &in);
    bad_cfg = cfg;
    bad_cfg.ramp_ratio = NAN;
    expect_invalid("ramp_ratio=NaN", &bad_cfg, &in);
    bad_cfg = cfg;
    bad_cfg.feedback_derate = -0.1;
    expect_invalid("feedback_derate=-0.1", &bad_cfg, &in);
    bad_cfg = cfg;
    bad_cfg.feedback_derate = 1.5;
    expect_invalid("feedback_derate=1.5", &bad_cfg, &in);
    bad_cfg = cfg;
    bad_cfg.feedback_derate = NAN;
    expect_invalid("feedback_derate=NaN", &bad_cfg, &in);

    /* The closed edges ramp_ratio=1 and feedback_derate=1 are valid. */
    iems_pf_command_cfg_t edge = {0};
    edge.ramp_ratio = 1.0;
    edge.feedback_derate = 1.0;
    iems_pf_command_input_t edge_in = input(20.0, 10.0, 0.0, 1.0, 0.9, 0.0, 1000.0, 0);
    iems_pf_command_t r = iems_pf_command_plan(&edge, NULL, &edge_in);
    double ff, q_fb, m;
    intermediates(&edge, &edge_in, 2.0, &ff, &q_fb, &m);
    printf("[A8] ramp_ratio=1, derate=1: ff=%.17g q_fb=%.17g m=%.17g -> q=%.17g"
           " | expect valid 3.5\n",
           ff, q_fb, m, r.q_cmd);
    assert_true(r.valid);
    assert_double_near(r.q_cmd, 3.5, EPS);
}

static double ref_clip(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double ref_gain_eff(double pf, double target) {
    double theta_t = acos(ref_clip(fabs(target), 0.01, 1.0));
    double theta_c = acos(ref_clip(fabs(pf), 0.01, 1.0));
    double ratio = theta_t > 0.01 ? theta_c / theta_t : 1.0;
    return ref_clip(1.5 * sqrt(ratio), 0.3, 1.0);
}

static double ref_effective(const iems_pf_gain_state_t *gain) {
    if (!gain || !gain->gain_ever_id) return 2.0;
    if (!isfinite(gain->plant_gain_id)) return 0.5;
    return gain->plant_gain_id > 0.5 ? gain->plant_gain_id : 0.5;
}

static iems_pf_command_t ref_plan(const iems_pf_command_cfg_t *cfg,
                                  const iems_pf_gain_state_t *gain,
                                  const iems_pf_command_input_t *in) {
    iems_pf_command_t r = {0};
    double g_use = ref_effective(gain);
    double eff = ref_gain_eff(in->pf_pcc, in->pf_target);
    double ff = in->q_load_estimate - in->q_target;
    double m = (ff + eff * (in->q_pcc - in->q_target) * cfg->feedback_derate) / g_use;
    double q = m;
    if (in->q_avail_kvar > 0.1) {
        q = ref_clip(m, -in->q_avail_kvar, in->q_avail_kvar);
        r.clipped = q != m;
        double ramp_max = in->q_avail_kvar * cfg->ramp_ratio;
        double delta = q - in->q_cmd_model_prev;
        if (fabs(delta) > ramp_max) {
            double ramp_q = in->q_cmd_model_prev + (delta > 0.0 ? ramp_max : -ramp_max);
            r.ramped = ramp_q != q;
            q = ramp_q;
        }
    }
    if (in->noresp_count > 0 && fabs(q) > fabs(in->q_cmd_model_prev)) {
        q = in->q_cmd_model_prev;
        r.frozen = true;
    }
    r.valid = true;
    r.q_cmd = q;
    r.gain_eff = eff;
    return r;
}

static uint32_t lcg_next(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

/* A9: 10k random ticks against the spec reference; flag semantics, freeze
 * amplitude, gain_eff range, 0 counterexamples. */
static void test_property_10k(void **state) {
    (void)state;
    static const double ramps[] = {0.03, 0.1, 1.0};
    static const double derates[] = {0.0, 0.3, 1.0};
    uint32_t seed = 20261127u;
    uint32_t clipped = 0, ramped = 0, frozen = 0;
    int violations = 0;

    for (int i = 0; i < 10000; i++) {
        iems_pf_command_cfg_t cfg;
        cfg.ramp_ratio = ramps[lcg_next(&seed) % 3u];
        cfg.feedback_derate = derates[lcg_next(&seed) % 3u];

        iems_pf_command_input_t in;
        in.q_load_estimate = ((int32_t)(lcg_next(&seed) % 20001u) - 10000) / 20.0;
        in.q_target = ((int32_t)(lcg_next(&seed) % 20001u) - 10000) / 20.0;
        in.q_pcc = ((int32_t)(lcg_next(&seed) % 20001u) - 10000) / 20.0;
        in.pf_pcc = ((int32_t)(lcg_next(&seed) % 2001u) - 1000) / 1000.0;
        in.pf_target =
            ((lcg_next(&seed) & 1u) ? 1.0 : -1.0) * (0.8 + (lcg_next(&seed) % 201u) / 1000.0);
        in.q_cmd_model_prev = ((int32_t)(lcg_next(&seed) % 20001u) - 10000) / 20.0;
        in.q_avail_kvar =
            (i % 7 == 0) ? 0.0 : (i % 11 == 0) ? 0.05 : (lcg_next(&seed) % 4001u) / 4.0;
        in.noresp_count = lcg_next(&seed) % 3u;

        iems_pf_gain_state_t gain = iems_pf_gain_state_init();
        const iems_pf_gain_state_t *gp = NULL;
        if (i % 5 == 0) {
            gain.gain_ever_id = true;
            gain.plant_gain_id = 0.5 + (lcg_next(&seed) % 1501u) / 1000.0;
            gp = &gain;
        }

        iems_pf_command_t r = iems_pf_command_plan(&cfg, gp, &in);
        iems_pf_command_t ref = ref_plan(&cfg, gp, &in);
        bool ok = r.valid == ref.valid &&
                  fabs(r.q_cmd - ref.q_cmd) <= 1e-9 * (1.0 + fabs(ref.q_cmd)) &&
                  fabs(r.gain_eff - ref.gain_eff) <= EPS && r.clipped == ref.clipped &&
                  r.ramped == ref.ramped && r.frozen == ref.frozen && isfinite(r.q_cmd) &&
                  r.gain_eff >= 0.3 - EPS && r.gain_eff <= 1.0 + EPS &&
                  (!r.frozen || fabs(r.q_cmd) <= fabs(in.q_cmd_model_prev) + EPS) &&
                  (!r.clipped || in.q_avail_kvar > 0.1) &&
                  (!r.ramped || in.q_avail_kvar > 0.1);
        if (!ok) {
            if (violations < 5) {
                printf("[A9] counterexample tick %d: q=%.17g ref=%.17g eff=%.17g flags=%d%d%d"
                       " ref_flags=%d%d%d prev=%.17g q_avail=%.17g noresp=%u\n",
                       i, r.q_cmd, ref.q_cmd, r.gain_eff, r.clipped, r.ramped, r.frozen,
                       ref.clipped, ref.ramped, ref.frozen, in.q_cmd_model_prev,
                       in.q_avail_kvar, in.noresp_count);
            }
            violations++;
        }
        clipped += r.clipped;
        ramped += r.ramped;
        frozen += r.frozen;
    }

    printf("[A9] property 10k: clipped=%u ramped=%u frozen=%u counterexamples=%d"
           " | expect 0 counterexamples, each flag exercised\n",
           clipped, ramped, frozen, violations);
    assert_int_equal(violations, 0);
    assert_true(clipped > 0);
    assert_true(ramped > 0);
    assert_true(frozen > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_gain_eff),
        cmocka_unit_test(test_feedforward),
        cmocka_unit_test(test_derate_and_identified_gain),
        cmocka_unit_test(test_clip),
        cmocka_unit_test(test_ramp),
        cmocka_unit_test(test_freeze),
        cmocka_unit_test(test_invalid),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
