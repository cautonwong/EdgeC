/**
 * @file test_iems_pf_safety_loop.c
 * @brief Behavior tests for the pure RUNNING safety order composer (P5-03c).
 *
 * Expected values come from the ticket five-column spec
 * (/home/edge/migration/p5-03c-pf-safety-loop-2026-11-27.md) and iems_v3
 * strategy_pf_ctrl.c:749-752,774-792,805-817, never from a run of the
 * implementation:
 *
 *   order  INACTIVE -> HOLD -> FAULT -> BACKOFF -> NORMAL
 *   hold   hold_s != 0 && timer != 0 && now >= timer && now-timer < hold_s
 *   noresp dm > 0.50 && dq < 0.50*dm*0.30 -> count++ (5th -> fault, count 0)
 *          else id_updated || dm <= 0.50 -> count 0
 *   over   |pf| > |pf_target| + pf_deadband            (strict >)
 *   back   over && |q_cmd_model| > 0.50
 *   apply  q*factor; |q*factor| < 0.50 -> 0
 *
 * Hand-computed goldens:
 *   0.95 > 0.90 + 0.02 = 0.92                        (A4)
 *   8 * 0.75 = 6.0                                   (A4)
 *   dm = 1.0, dq = 0 < 0.15; counts 1..4 then fault  (A3)
 *   hold: now 102 - timer 100 = 2 < 3, count 3 stays 3 (A2)
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_pf_safety_loop.h"

#define EPS 1e-12
/* cmocka assert_float_equal casts to float; these are double formulas. */
#define assert_double_near(actual, expected, eps) \
    assert_true(fabs((double)(actual) - (double)(expected)) <= (double)(eps))

static const char *action_name(iems_pf_safety_action_t action) {
    switch (action) {
    case IEMS_PF_SAFETY_INACTIVE: return "INACTIVE";
    case IEMS_PF_SAFETY_NORMAL: return "NORMAL";
    case IEMS_PF_SAFETY_HOLD: return "HOLD";
    case IEMS_PF_SAFETY_BACKOFF: return "BACKOFF";
    case IEMS_PF_SAFETY_FAULT: return "FAULT";
    case IEMS_PF_SAFETY_BAD_CONFIG: return "BAD_CONFIG";
    }
    return "?";
}

static iems_pf_safety_decision_t step(const char *tag, iems_pf_safety_state_t *st,
                                      const iems_pf_safety_cfg_t *cfg,
                                      const iems_pf_safety_sample_t *in) {
    iems_pf_safety_decision_t d = iems_pf_safety_step(st, cfg, in);
    printf("[%s] running=%d now=%llu timer=%llu pf=%.17g cmd=%.17g prev=%.17g"
           " pcc=%.17g pcc_prev=%.17g id=%d -> action=%s q_next=%.17g count=%u"
           " flags{fault=%d backoff=%d hold=%d} state_count=%u\n",
           tag, in ? in->running : -1,
           (unsigned long long)(in ? in->now_s : 0),
           (unsigned long long)(in ? in->last_dispatch_s : 0), in ? in->pf : 0.0,
           in ? in->q_cmd_model : 0.0, in ? in->q_cmd_model_prev : 0.0,
           in ? in->q_pcc : 0.0, in ? in->q_pcc_prev : 0.0, in ? in->id_updated : -1,
           action_name(d.action), d.q_cmd_next, d.noresp_count, d.fault, d.backoff,
           d.hold, st ? st->noresp_count : 0);
    return d;
}

static void check(const char *tag, const iems_pf_safety_decision_t *d,
                  iems_pf_safety_action_t action, double q_next, uint32_t count) {
    (void)tag;
    printf("    expect action=%s q_next=%.17g count=%u flags{fault=%d backoff=%d hold=%d}\n",
           action_name(action), q_next, count, action == IEMS_PF_SAFETY_FAULT,
           action == IEMS_PF_SAFETY_BACKOFF, action == IEMS_PF_SAFETY_HOLD);
    assert_int_equal(d->action, action);
    assert_double_near(d->q_cmd_next, q_next, EPS);
    assert_int_equal(d->noresp_count, count);
    assert_int_equal(d->fault, action == IEMS_PF_SAFETY_FAULT);
    assert_int_equal(d->backoff, action == IEMS_PF_SAFETY_BACKOFF);
    assert_int_equal(d->hold, action == IEMS_PF_SAFETY_HOLD);
}

static iems_pf_safety_cfg_t base_cfg(void) {
    return (iems_pf_safety_cfg_t){
        .pf_target = 0.90,
        .pf_deadband = 0.02,
        .hold_s = 3,
        .backoff_factor = IEMS_PF_BACKOFF,
    };
}

static iems_pf_safety_sample_t base_sample(void) {
    return (iems_pf_safety_sample_t){
        .running = true,
        .pf = 0.90,
        .q_cmd_model = 0.0,
        .q_cmd_model_prev = 0.0,
        .q_pcc = 0.0,
        .q_pcc_prev = 0.0,
        .id_updated = false,
        .now_s = 100,
        .last_dispatch_s = 0,
    };
}

/* A1: running == false wins over every other condition, q_next 0, frozen. */
static void test_inactive(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {.noresp_count = 3};
    iems_pf_safety_cfg_t cfg = base_cfg();
    iems_pf_safety_sample_t in = base_sample();
    in.running = false;
    in.now_s = 102;
    in.last_dispatch_s = 100; /* hold active */
    in.pf = 0.95;             /* over-compensated */
    in.q_cmd_model = 1.0;     /* no-response conditions */
    iems_pf_safety_decision_t d = step("A1", &st, &cfg, &in);
    check("A1", &d, IEMS_PF_SAFETY_INACTIVE, 0.0, 3);
    assert_int_equal(st.noresp_count, 3);
}

/* A2: hold is checked before no-response; the count is frozen, q_next = cmd. */
static void test_hold_priority(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {.noresp_count = 3};
    iems_pf_safety_cfg_t cfg = base_cfg();
    iems_pf_safety_sample_t in = base_sample();
    in.now_s = 102;
    in.last_dispatch_s = 100;
    in.pf = 0.95;
    in.q_cmd_model = 1.0; /* dm 1.0, dq 0 would increment if reached */
    iems_pf_safety_decision_t d = step("A2", &st, &cfg, &in);
    check("A2", &d, IEMS_PF_SAFETY_HOLD, 1.0, 3);
    assert_int_equal(st.noresp_count, 3);

    /* now - timer == hold means not holding, so no-response runs. */
    iems_pf_safety_state_t edge = {0};
    in.now_s = 103;
    in.pf = 0.90;
    d = step("A2-edge", &edge, &cfg, &in);
    check("A2-edge", &d, IEMS_PF_SAFETY_NORMAL, 1.0, 1);
    assert_int_equal(edge.noresp_count, 1);
}

/* A3: five consecutive no-response ticks; the fifth faults and resets 0. */
static void test_noresp_fault(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {0};
    iems_pf_safety_cfg_t cfg = base_cfg();
    iems_pf_safety_sample_t in = base_sample();
    in.q_cmd_model = 1.0;
    in.q_cmd_model_prev = 0.0;
    in.q_pcc = 0.0;
    in.q_pcc_prev = 0.0;
    for (uint32_t i = 1; i <= IEMS_PF_NORESP_MAX; i++) {
        bool fault = i == IEMS_PF_NORESP_MAX;
        uint32_t expected = fault ? 0 : i;
        iems_pf_safety_decision_t d = step("A3", &st, &cfg, &in);
        check("A3", &d, fault ? IEMS_PF_SAFETY_FAULT : IEMS_PF_SAFETY_NORMAL,
              fault ? 0.0 : 1.0, expected);
        assert_int_equal(st.noresp_count, expected);
    }
    /* The fault cleared the count, so the next tick counts 1 again. */
    iems_pf_safety_decision_t d = step("A3-next", &st, &cfg, &in);
    check("A3-next", &d, IEMS_PF_SAFETY_NORMAL, 1.0, 1);
    assert_int_equal(st.noresp_count, 1);
}

/* A4: over-compensated and |cmd| > 0.50 backs off by 0.75 -> 6.0. */
static void test_backoff(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {0};
    iems_pf_safety_cfg_t cfg = base_cfg();
    iems_pf_safety_sample_t in = base_sample();
    in.pf = 0.95;
    in.q_cmd_model = 8.0;
    in.q_cmd_model_prev = 8.0;
    iems_pf_safety_decision_t d = step("A4", &st, &cfg, &in);
    check("A4", &d, IEMS_PF_SAFETY_BACKOFF, 6.0, 0);
    assert_int_equal(st.noresp_count, 0);
}

/* A5: |cmd| <= 0.50 never backs off; the strict > boundary and the apply-
 * factor zeroing are pinned. */
static void test_backoff_threshold(void **state) {
    (void)state;
    const struct {
        double cmd;
        iems_pf_safety_action_t action;
        double q_next;
        const char *why;
    } cases[] = {
        {0.4, IEMS_PF_SAFETY_NORMAL, 0.4, "|0.4| <= 0.50 -> NORMAL, not 0.3"},
        {0.5, IEMS_PF_SAFETY_NORMAL, 0.5, "|0.5| == 0.50 -> NORMAL (strict >)"},
        {-0.5, IEMS_PF_SAFETY_NORMAL, -0.5, "|-0.5| == 0.50 -> NORMAL"},
        {0.51, IEMS_PF_SAFETY_BACKOFF, 0.0, "BACKOFF, 0.51*0.75 < 0.50 -> apply 0"},
        {4.0, IEMS_PF_SAFETY_BACKOFF, 3.0, "4*0.75 = 3"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_pf_safety_state_t st = {0};
        iems_pf_safety_cfg_t cfg = base_cfg();
        iems_pf_safety_sample_t in = base_sample();
        in.pf = 0.95;
        in.q_cmd_model = cases[i].cmd;
        in.q_cmd_model_prev = cases[i].cmd;
        printf("    case %zu: %s\n", i, cases[i].why);
        iems_pf_safety_decision_t d = step("A5", &st, &cfg, &in);
        check("A5", &d, cases[i].action, cases[i].q_next, 0);
    }

    /* |pf| == target+deadband is not over-compensated (strict >). */
    iems_pf_safety_state_t st = {0};
    iems_pf_safety_cfg_t cfg = base_cfg();
    iems_pf_safety_sample_t in = base_sample();
    in.pf = 0.92;
    in.q_cmd_model = 8.0;
    in.q_cmd_model_prev = 8.0;
    iems_pf_safety_decision_t d = step("A5-band", &st, &cfg, &in);
    check("A5-band", &d, IEMS_PF_SAFETY_NORMAL, 8.0, 0);
}

/* A6: no hold, no fault, in band -> NORMAL passes the command through. */
static void test_normal(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {0};
    iems_pf_safety_cfg_t cfg = base_cfg();
    iems_pf_safety_sample_t in = base_sample();
    in.q_cmd_model = 2.0;
    in.q_cmd_model_prev = 2.0;
    iems_pf_safety_decision_t d = step("A6", &st, &cfg, &in);
    check("A6", &d, IEMS_PF_SAFETY_NORMAL, 2.0, 0);

    in.q_cmd_model = -2.0;
    in.q_cmd_model_prev = -2.0;
    d = step("A6-neg", &st, &cfg, &in);
    check("A6-neg", &d, IEMS_PF_SAFETY_NORMAL, -2.0, 0);
}

static void expect_bad(const char *tag, iems_pf_safety_state_t *st,
                       const iems_pf_safety_cfg_t *cfg,
                       const iems_pf_safety_sample_t *in, uint32_t count) {
    iems_pf_safety_decision_t d = step(tag, st, cfg, in);
    check(tag, &d, IEMS_PF_SAFETY_BAD_CONFIG, 0.0, count);
    if (st) assert_int_equal(st->noresp_count, count);
}

/* A7: NULL, non-finite and out-of-range config -> BAD_CONFIG, q_next 0, state
 * untouched; validation precedes the running == false check. */
static void test_bad_config(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {.noresp_count = 2};
    iems_pf_safety_cfg_t cfg = base_cfg();
    iems_pf_safety_sample_t in = base_sample();

    expect_bad("A7-null-state", NULL, &cfg, &in, 0);
    expect_bad("A7-null-cfg", &st, NULL, &in, 2);
    expect_bad("A7-null-in", &st, &cfg, NULL, 2);

    const double bad[] = {NAN, INFINITY, -INFINITY};
    for (size_t b = 0; b < sizeof(bad) / sizeof(bad[0]); b++) {
        iems_pf_safety_sample_t si = in;
        si.pf = bad[b];
        expect_bad("A7-pf", &st, &cfg, &si, 2);
        si = in;
        si.q_cmd_model = bad[b];
        expect_bad("A7-cmd", &st, &cfg, &si, 2);
        si = in;
        si.q_cmd_model_prev = bad[b];
        expect_bad("A7-cmd-prev", &st, &cfg, &si, 2);
        si = in;
        si.q_pcc = bad[b];
        expect_bad("A7-pcc", &st, &cfg, &si, 2);
        si = in;
        si.q_pcc_prev = bad[b];
        expect_bad("A7-pcc-prev", &st, &cfg, &si, 2);

        iems_pf_safety_cfg_t ci = cfg;
        ci.pf_target = bad[b];
        expect_bad("A7-target", &st, &ci, &in, 2);
        ci = cfg;
        ci.pf_deadband = bad[b];
        expect_bad("A7-deadband", &st, &ci, &in, 2);
    }

    iems_pf_safety_cfg_t ci = cfg;
    ci.backoff_factor = 0.0;
    expect_bad("A7-factor-0", &st, &ci, &in, 2);
    ci.backoff_factor = -0.75;
    expect_bad("A7-factor-neg", &st, &ci, &in, 2);
    ci.backoff_factor = NAN;
    expect_bad("A7-factor-nan", &st, &ci, &in, 2);
    ci.backoff_factor = INFINITY;
    expect_bad("A7-factor-inf", &st, &ci, &in, 2);

    ci = cfg;
    ci.hold_s = IEMS_PF_SAFETY_HOLD_MAX_S + 1;
    expect_bad("A7-hold-s", &st, &ci, &in, 2);

    /* Bad config wins over running == false. */
    iems_pf_safety_sample_t dead = in;
    dead.running = false;
    dead.pf = NAN;
    expect_bad("A7-precedence", &st, &cfg, &dead, 2);

    /* The valid hold_s boundary (30 s) is accepted. */
    ci = cfg;
    ci.hold_s = IEMS_PF_SAFETY_HOLD_MAX_S;
    iems_pf_safety_sample_t edge = base_sample();
    edge.now_s = 129;
    edge.last_dispatch_s = 100; /* 129 - 100 = 29 < 30 */
    iems_pf_safety_decision_t d = step("A7-hold-max", &st, &ci, &edge);
    check("A7-hold-max", &d, IEMS_PF_SAFETY_HOLD, 0.0, 2);
}

static uint32_t lcg_next(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

/* The LCG low bits repeat with a short period; draw from the high bits. */
static uint32_t lcg_range(uint32_t *seed, uint32_t n) {
    return (lcg_next(seed) >> 16) % n;
}

/* Spec model of the order, evaluated directly from the five-column rule. */
static iems_pf_safety_decision_t ref_step(uint32_t *ref_count,
                                          const iems_pf_safety_cfg_t *cfg,
                                          const iems_pf_safety_sample_t *in) {
    iems_pf_safety_decision_t d = {.action = IEMS_PF_SAFETY_INACTIVE,
                                   .noresp_count = *ref_count};
    if (!in->running) return d;

    if (iems_pf_dispatch_hold_active(in->now_s, in->last_dispatch_s, cfg->hold_s)) {
        d.action = IEMS_PF_SAFETY_HOLD;
        d.hold = true;
        d.q_cmd_next = in->q_cmd_model;
        return d;
    }

    double dm = fabs(in->q_cmd_model - in->q_cmd_model_prev);
    double dq = fabs(in->q_pcc - in->q_pcc_prev);
    bool fault = false;
    if (dm > IEMS_PF_STEP_MIN_Q && dq < IEMS_PF_STEP_MIN_Q * dm * IEMS_PF_NORESP_DQ_RATIO) {
        (*ref_count)++;
        if (*ref_count >= IEMS_PF_NORESP_MAX) {
            *ref_count = 0;
            fault = true;
        }
    } else if (in->id_updated || dm <= IEMS_PF_STEP_MIN_Q) {
        *ref_count = 0;
    }
    d.noresp_count = *ref_count;
    if (fault) {
        d.action = IEMS_PF_SAFETY_FAULT;
        d.fault = true;
        return d;
    }

    if (iems_pf_over_compensated(in->pf, cfg->pf_target, cfg->pf_deadband) &&
        fabs(in->q_cmd_model) > IEMS_PF_MIN_ABS_Q) {
        d.action = IEMS_PF_SAFETY_BACKOFF;
        d.backoff = true;
        double r = in->q_cmd_model * cfg->backoff_factor;
        d.q_cmd_next = fabs(r) < IEMS_PF_MIN_ABS_Q ? 0.0 : r;
        return d;
    }

    d.action = IEMS_PF_SAFETY_NORMAL;
    d.q_cmd_next = in->q_cmd_model;
    return d;
}

/* A8: 10k deterministic ticks over running/hold/over-compensation/no-response
 * combinations, plus injected invalid ticks. Every tick is compared with the
 * spec model; classes must all be exercised. */
static void test_property_10k(void **state) {
    (void)state;
    static const double pf_values[] = {0.0, 0.80, 0.90, 0.92, 0.95, 1.0, -0.90, -0.95};
    static const double cmd_values[] = {0.0, 0.25, 0.4, 0.5, 0.5001, 1.0, 2.0, 8.0};
    static const double targets[] = {0.85, 0.90, 0.97};
    static const double deadbands[] = {0.0, 0.02, 0.05};
    static const uint32_t holds[] = {0, 1, 3, IEMS_PF_SAFETY_HOLD_MAX_S};
    static const double factors[] = {0.25, 0.5, 0.75, 1.0};
    static const char *const names[] = {"INACTIVE", "NORMAL", "HOLD",
                                        "BACKOFF", "FAULT", "BAD_CONFIG"};

    iems_pf_safety_state_t st = {0};
    uint32_t ref_count = 0;
    uint32_t seed = 20261127u;
    uint32_t classes[6] = {0};
    int violations = 0;

    for (int i = 0; i < 10000; i++) {
        iems_pf_safety_cfg_t cfg;
        iems_pf_safety_sample_t in = {0};
        /* Every 50th block: five consecutive no-response ticks so a fault is
         * guaranteed at least once per block. */
        bool scripted = (i % 50) < 5;
        if (scripted) {
            cfg = base_cfg();
            in.running = true;
            in.pf = 0.90;
            in.q_cmd_model = (i % 2) ? 1.0 : 2.0;
            in.q_cmd_model_prev = in.q_cmd_model - 1.0; /* dm = 1.0 */
            in.now_s = 100;
            in.last_dispatch_s = 0;
        } else {
            cfg = (iems_pf_safety_cfg_t){
                .pf_target = targets[lcg_range(&seed, 3)],
                .pf_deadband = deadbands[lcg_range(&seed, 3)],
                .hold_s = holds[lcg_range(&seed, 4)],
                .backoff_factor = factors[lcg_range(&seed, 4)],
            };
            in.running = lcg_range(&seed, 10) != 0;
            in.pf = pf_values[lcg_range(&seed, 8)];
            in.q_cmd_model = cmd_values[lcg_range(&seed, 8)];
            if (lcg_range(&seed, 2)) in.q_cmd_model = -in.q_cmd_model;
            in.q_cmd_model_prev = cmd_values[lcg_range(&seed, 8)];
            if (lcg_range(&seed, 2)) in.q_cmd_model_prev = -in.q_cmd_model_prev;
            in.q_pcc = 0.0;
            in.q_pcc_prev = (lcg_range(&seed, 3) == 0) ? 0.0 : 10.0;
            in.id_updated = lcg_range(&seed, 2) != 0;
            in.now_s = 95u + lcg_range(&seed, 16);
            in.last_dispatch_s = (lcg_range(&seed, 4) == 0) ? 0 : 100u + lcg_range(&seed, 5);
            if (lcg_range(&seed, 3) == 0) in.id_updated = true;
        }

        bool invalid = !scripted && (i % 97 == 96);
        if (invalid) in.q_pcc = NAN;

        uint32_t before = ref_count;
        iems_pf_safety_decision_t want;
        if (invalid) {
            want = (iems_pf_safety_decision_t){.action = IEMS_PF_SAFETY_BAD_CONFIG,
                                               .noresp_count = before};
        } else {
            want = ref_step(&ref_count, &cfg, &in);
        }

        iems_pf_safety_decision_t got = iems_pf_safety_step(&st, &cfg, &in);

        bool mismatch = got.action != want.action || got.fault != want.fault ||
                        got.backoff != want.backoff || got.hold != want.hold ||
                        fabs(got.q_cmd_next - want.q_cmd_next) > EPS ||
                        got.noresp_count != want.noresp_count ||
                        st.noresp_count != ref_count;
        bool flags_bad = got.fault != (got.action == IEMS_PF_SAFETY_FAULT) ||
                         got.backoff != (got.action == IEMS_PF_SAFETY_BACKOFF) ||
                         got.hold != (got.action == IEMS_PF_SAFETY_HOLD);
        if (got.action == IEMS_PF_SAFETY_FAULT &&
            (got.noresp_count != 0 || st.noresp_count != 0))
            flags_bad = true;
        if (st.noresp_count >= IEMS_PF_NORESP_MAX) flags_bad = true;
        if (mismatch || flags_bad) {
            if (violations < 5) {
                printf("[A8] counterexample tick %d: running=%d now=%llu timer=%llu"
                       " pf=%.17g cmd=%.17g prev=%.17g pcc=%.17g pcc_prev=%.17g id=%d"
                       " target=%.17g deadband=%.17g hold_s=%u factor=%.17g\n"
                       "     got  action=%s q_next=%.17g count=%u state=%u"
                       " flags{%d,%d,%d}\n"
                       "     want action=%s q_next=%.17g count=%u state=%u"
                       " flags{%d,%d,%d}\n",
                       i, in.running, (unsigned long long)in.now_s,
                       (unsigned long long)in.last_dispatch_s, in.pf, in.q_cmd_model,
                       in.q_cmd_model_prev, in.q_pcc, in.q_pcc_prev, in.id_updated,
                       cfg.pf_target, cfg.pf_deadband, cfg.hold_s,
                       cfg.backoff_factor, action_name(got.action), got.q_cmd_next,
                       got.noresp_count, st.noresp_count, got.fault, got.backoff,
                       got.hold, action_name(want.action), want.q_cmd_next,
                       want.noresp_count, ref_count, want.fault, want.backoff,
                       want.hold);
            }
            violations++;
        }
        classes[got.action]++;
    }

    printf("[A8] property 10k: classes INACTIVE=%u NORMAL=%u HOLD=%u BACKOFF=%u"
           " FAULT=%u BAD_CONFIG=%u counterexamples=%d"
           " | expect 0 counterexamples, every class exercised\n",
           classes[0], classes[1], classes[2], classes[3], classes[4], classes[5],
           violations);
    assert_int_equal(violations, 0);
    for (int k = 0; k < 6; k++) {
        if (classes[k] == 0) printf("[A8] class %s was never exercised\n", names[k]);
        assert_true(classes[k] > 0);
    }
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_inactive),
        cmocka_unit_test(test_hold_priority),
        cmocka_unit_test(test_noresp_fault),
        cmocka_unit_test(test_backoff),
        cmocka_unit_test(test_backoff_threshold),
        cmocka_unit_test(test_normal),
        cmocka_unit_test(test_bad_config),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
