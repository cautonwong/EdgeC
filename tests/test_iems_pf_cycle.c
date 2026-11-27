/**
 * @file test_iems_pf_cycle.c
 * @brief Behavior tests for the pure PF RUNNING cycle composer (P5-03c).
 *
 * Expected values come from the ticket five-column spec
 * (/home/edge/migration/p5-03c-pf-cycle-2026-11-28.md), iems_v3
 * strategy_pf_ctrl.c:582-600,726-890 and
 * /home/edge/migration/pf-composition-audit-2026-11-28.md, never from a run
 * of the implementation. Independent arithmetic is logged in
 * verify.md; A5/A6/A7 hand calculations are repeated there.
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_pf_cycle.h"

#define EPS 1e-9
#define NEAR 1e-6
#define MAX_UNITS IEMS_PF_ALLOC_MAX_UNITS
#define OUT_PCT_SENTINEL 777.0
#define OUT_Q_SENTINEL 888.0

typedef struct {
    iems_pf_cycle_input_t in;
    iems_pf_alloc_unit_t units[MAX_UNITS];
    iems_pf_alloc_out_t out[MAX_UNITS];
} fixture_t;

static void assert_double_near(double actual, double expected, double eps) {
    if (!(fabs(actual - expected) <= eps)) {
        printf("    got %.17g want %.17g (eps %.3g)\n", actual, expected, eps);
    }
    assert_true(fabs(actual - expected) <= eps);
}

static const char *verdict_name(iems_pf_cycle_verdict_t v) {
    switch (v) {
        case IEMS_PF_CYCLE_INACTIVE:
            return "INACTIVE";
        case IEMS_PF_CYCLE_HOLD:
            return "HOLD";
        case IEMS_PF_CYCLE_WAIT:
            return "WAIT";
        case IEMS_PF_CYCLE_STANDBY:
            return "STANDBY";
        case IEMS_PF_CYCLE_FAULT:
            return "FAULT";
        case IEMS_PF_CYCLE_BACKOFF:
            return "BACKOFF";
        case IEMS_PF_CYCLE_DISPATCH:
            return "DISPATCH";
        case IEMS_PF_CYCLE_NO_DISPATCH:
            return "NO_DISPATCH";
        case IEMS_PF_CYCLE_BAD_CONFIG:
            return "BAD_CONFIG";
    }
    return "?";
}

static const char *alloc_name(iems_pf_alloc_status_t s) {
    switch (s) {
        case IEMS_PF_ALLOC_OK:
            return "OK";
        case IEMS_PF_ALLOC_NO_CAPACITY:
            return "NO_CAPACITY";
        case IEMS_PF_ALLOC_NO_DISPATCH:
            return "NO_DISPATCH";
        case IEMS_PF_ALLOC_BAD_CONFIG:
            return "BAD_CONFIG";
    }
    return "?";
}

static const char *safety_name(iems_pf_safety_action_t a) {
    switch (a) {
        case IEMS_PF_SAFETY_INACTIVE:
            return "INACTIVE";
        case IEMS_PF_SAFETY_NORMAL:
            return "NORMAL";
        case IEMS_PF_SAFETY_HOLD:
            return "HOLD";
        case IEMS_PF_SAFETY_BACKOFF:
            return "BACKOFF";
        case IEMS_PF_SAFETY_FAULT:
            return "FAULT";
        case IEMS_PF_SAFETY_BAD_CONFIG:
            return "BAD_CONFIG";
    }
    return "?";
}

static void print_target(const iems_pf_target_t *t) {
    if (!t->valid) {
        printf("{invalid}");
        return;
    }
    printf(
        "{valid sigma=%.17g qt=%.17g tol=%.17g band=[%.17g,%.17g] ref=%.17g"
        " target=%.17g need=%.17g}",
        t->sigma, t->qt, t->q_tol, t->q_band_lo, t->q_band_hi, t->q_ref, t->q_target, t->q_need);
}

static void print_state(const iems_pf_cycle_state_t *s) {
    printf(
        "state{gain=%.17g ever=%d still=%u prev_q=%.17g have_prev=%d safety=%u"
        " overshoot={%u,%.17g} gate={%" PRIu64 ",%" PRIu64
        "}"
        " q={model=%.17g last=%.17g prev=%.17g pcc_prev=%.17g load=%.17g}"
        " ready=%d skip=%d}",
        s->gain.plant_gain_id, s->gain.gain_ever_id, s->gain.still_count, s->gain.prev_q,
        s->gain.have_prev, s->safety.noresp_count, s->overshoot.cross_count,
        s->overshoot.q_need_prev, s->gate.hold_since_s, s->gate.settle_since_s, s->q_cmd_model,
        s->q_last_cmd, s->q_cmd_model_prev, s->q_pcc_prev_eval, s->q_load_estimate,
        s->gain_id_ready, s->skip_overshoot);
}

static iems_pf_cycle_decision_t run_step(const char *tag, iems_pf_cycle_state_t *st,
                                         const iems_pf_cycle_cfg_t *cfg,
                                         const iems_pf_cycle_input_t *in) {
    iems_pf_cycle_decision_t d = iems_pf_cycle_step(st, cfg, in);
    printf("[%s] verdict=%s committed=%d q_cmd_model=%.17g q_last=%.17g alloc=%s safety=%s ", tag,
           verdict_name(d.verdict), d.committed, d.q_cmd_model, d.q_last_cmd,
           alloc_name(d.alloc_status), safety_name(d.safety_action));
    printf("target=");
    print_target(&d.target);
    printf(" next=");
    print_state(&d.next_state);
    printf("\n");
    return d;
}

static void check_verdict(const char *tag, const iems_pf_cycle_decision_t *d,
                          iems_pf_cycle_verdict_t want) {
    (void)tag;
    printf("    expect verdict=%s\n", verdict_name(want));
    assert_int_equal(d->verdict, want);
}

static void check_no_commit(const char *tag, const iems_pf_cycle_decision_t *d, double old_model,
                            double old_last) {
    (void)tag;
    printf("    expect no commit q=%.17g/%.17g\n", old_model, old_last);
    assert_false(d->committed);
    assert_double_near(d->q_cmd_model, old_model, EPS);
    assert_double_near(d->q_last_cmd, old_last, EPS);
    assert_double_near(d->next_state.q_cmd_model, old_model, EPS);
    assert_double_near(d->next_state.q_last_cmd, old_last, EPS);
}

static bool state_equal(const iems_pf_cycle_state_t *a, const iems_pf_cycle_state_t *b) {
    return a->gain.plant_gain_id == b->gain.plant_gain_id &&
           a->gain.gain_ever_id == b->gain.gain_ever_id &&
           a->gain.still_count == b->gain.still_count && a->gain.prev_q == b->gain.prev_q &&
           a->gain.have_prev == b->gain.have_prev &&
           a->safety.noresp_count == b->safety.noresp_count &&
           a->overshoot.cross_count == b->overshoot.cross_count &&
           a->overshoot.q_need_prev == b->overshoot.q_need_prev &&
           a->gate.hold_since_s == b->gate.hold_since_s &&
           a->gate.settle_since_s == b->gate.settle_since_s && a->q_cmd_model == b->q_cmd_model &&
           a->q_last_cmd == b->q_last_cmd && a->q_cmd_model_prev == b->q_cmd_model_prev &&
           a->q_pcc_prev_eval == b->q_pcc_prev_eval && a->q_load_estimate == b->q_load_estimate &&
           a->gain_id_ready == b->gain_id_ready && a->skip_overshoot == b->skip_overshoot;
}

static void out_fill(fixture_t *f) {
    for (size_t i = 0; i < MAX_UNITS; i++) {
        f->out[i].pct = OUT_PCT_SENTINEL;
        f->out[i].actual_q = OUT_Q_SENTINEL;
    }
}

static bool out_untouched(const fixture_t *f) {
    for (size_t i = 0; i < MAX_UNITS; i++) {
        if (f->out[i].pct != OUT_PCT_SENTINEL || f->out[i].actual_q != OUT_Q_SENTINEL) {
            return false;
        }
    }
    return true;
}

static bool out_tail_untouched(const fixture_t *f, size_t count) {
    for (size_t i = count; i < MAX_UNITS; i++) {
        if (f->out[i].pct != OUT_PCT_SENTINEL || f->out[i].actual_q != OUT_Q_SENTINEL) {
            return false;
        }
    }
    return true;
}

static void fixture_init(fixture_t *f) {
    memset(f, 0, sizeof(*f));
    f->in.running = true;
    f->in.now_s = 100;
    f->in.p_kw = 100.0;
    f->in.q_kvar = 0.0;
    f->in.pf = 0.97;
    f->in.q_pcc = 0.0;
    f->in.q_avail_kvar = 1000.0;
    f->in.units = f->units;
    f->in.out_units = f->out;
    f->in.unit_count = 1;
    f->units[0] = (iems_pf_alloc_unit_t){
        .weight = 1.0, .p_max_kw = 1000.0, .p_cur_kw = 0.0, .eligible = true, .failed = false};
    out_fill(f);
}

static iems_pf_cycle_cfg_t base_cfg(void) {
    iems_pf_cycle_cfg_t cfg = {0};
    cfg.safety.pf_target = 0.97;
    cfg.safety.pf_deadband = 0.02;
    cfg.safety.hold_s = 3;
    cfg.safety.backoff_factor = IEMS_PF_BACKOFF;
    cfg.command.ramp_ratio = IEMS_PF_COMMAND_RAMP_RATIO_DEFAULT;
    cfg.command.feedback_derate = IEMS_PF_COMMAND_FB_DERATE_DEFAULT;
    cfg.gate.hold_s = 3;
    cfg.gate.settle_max_s = IEMS_PF_GATE_SETTLE_MAX_S;
    return cfg;
}

static iems_pf_cycle_state_t base_state(void) {
    iems_pf_cycle_state_t st = {0};
    st.gain = iems_pf_gain_state_init();
    return st;
}

static void settle_at(iems_pf_cycle_state_t *st, double q_pcc) {
    st->gain.still_count = IEMS_PF_GAIN_SETTLE_N;
    st->gain.prev_q = q_pcc;
    st->gain.have_prev = true;
}

/* A1: running == false wins over everything; no sub-module, no units needed. */
static void test_inactive(void **state) {
    (void)state;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    st.q_cmd_model = 3.0;
    st.q_last_cmd = 4.0;
    st.gain.plant_gain_id = 1.5;
    st.safety.noresp_count = 2;
    const iems_pf_cycle_state_t before = st;

    iems_pf_cycle_input_t in = {0};
    in.running = false;
    in.now_s = 0;
    in.p_kw = NAN;
    iems_pf_cycle_decision_t d = run_step("A1", &st, &cfg, &in);
    check_verdict("A1", &d, IEMS_PF_CYCLE_INACTIVE);
    check_no_commit("A1", &d, 3.0, 4.0);
    assert_false(d.target.valid);
    assert_int_equal(d.alloc_status, 0);
    assert_true(state_equal(&st, &before));

    fixture_t f;
    fixture_init(&f);
    f.in.running = false;
    f.in.units = NULL;
    f.in.out_units = NULL;
    st = before;
    d = run_step("A1-null-units", &st, &cfg, &f.in);
    check_verdict("A1-null-units", &d, IEMS_PF_CYCLE_INACTIVE);
    assert_true(state_equal(&st, &before));

    fixture_init(&f);
    f.in.running = false;
    st = before;
    d = run_step("A1-out", &st, &cfg, &f.in);
    check_verdict("A1-out", &d, IEMS_PF_CYCLE_INACTIVE);
    assert_true(out_untouched(&f));
}

/* A2: entering RUNNING resets skip/overshoot/gate/q_load and keeps gain/safety. */
static void test_on_enter(void **state) {
    (void)state;
    iems_pf_cycle_state_t st = base_state();
    st.gain.plant_gain_id = 1.7;
    st.gain.gain_ever_id = true;
    st.gain.still_count = 2;
    st.gain.prev_q = 3.0;
    st.gain.have_prev = true;
    st.safety.noresp_count = 3;
    st.overshoot.cross_count = 2;
    st.overshoot.q_need_prev = 9.0;
    st.gate.hold_since_s = 7;
    st.gate.settle_since_s = 8;
    st.q_cmd_model = 11.0;
    st.q_last_cmd = 12.0;
    st.q_cmd_model_prev = 13.0;
    st.q_pcc_prev_eval = 14.0;
    st.q_load_estimate = 0.0;
    st.gain_id_ready = true;
    st.skip_overshoot = false;

    printf("[A2] on_enter(q_pcc=10, q_last=5)\n");
    iems_pf_cycle_on_enter(&st, 10.0, 5.0);
    print_state(&st);
    printf("\n");
    assert_true(st.skip_overshoot);
    assert_int_equal(st.overshoot.cross_count, 0);
    assert_double_near(st.overshoot.q_need_prev, 0.0, EPS);
    assert_int_equal(st.gate.hold_since_s, 0);
    assert_int_equal(st.gate.settle_since_s, 0);
    assert_double_near(st.q_load_estimate, 15.0, EPS);
    assert_double_near(st.gain.plant_gain_id, 1.7, EPS);
    assert_true(st.gain.gain_ever_id);
    assert_int_equal(st.gain.still_count, 2);
    assert_int_equal(st.safety.noresp_count, 3);
    assert_double_near(st.q_cmd_model, 11.0, EPS);
    assert_double_near(st.q_last_cmd, 12.0, EPS);
    assert_true(st.gain_id_ready);

    iems_pf_cycle_on_enter(NULL, 1.0, 2.0); /* documented no-op */
}

/* A3: in band, not over, settled, landing in band -> STANDBY, no dispatch. */
static void test_convergence_exit(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    settle_at(&st, 0.0);
    st.q_cmd_model = 10.0;
    st.q_last_cmd = 10.0;
    st.gate.hold_since_s = 5;
    st.gate.settle_since_s = 6;
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A3", &st, &cfg, &f.in);
    check_verdict("A3", &d, IEMS_PF_CYCLE_STANDBY);
    assert_false(d.standby_overshoot); /* gate convergence is not an overshoot */
    check_no_commit("A3", &d, 10.0, 10.0);
    assert_true(d.target.valid);
    assert_double_near(d.target.sigma, 1.0, EPS);
    assert_double_near(d.target.qt, 25.062362435346852, EPS);
    assert_double_near(d.target.q_tol, 0.30, EPS);
    assert_double_near(d.target.q_band_lo, -25.062362435346852, EPS);
    assert_double_near(d.target.q_band_hi, 25.062362435346852, EPS);
    assert_double_near(d.target.q_target, 0.0, EPS);
    assert_double_near(d.target.q_need, 0.0, EPS);
    assert_int_equal(d.next_state.gate.hold_since_s, 0);
    assert_int_equal(d.next_state.gate.settle_since_s, 0);
    assert_double_near(d.next_state.q_load_estimate, 10.0, EPS); /* v3 :734 */
    assert_true(out_untouched(&f));
}

/* A4: an open gate hold window returns HOLD without dispatch. */
static void test_hold(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    st.gain.have_prev = true;
    st.gain.prev_q = 1.0; /* q_pcc 0 -> not settled */
    st.q_cmd_model = 10.0;
    st.q_last_cmd = 10.0;
    st.gate.hold_since_s = 99; /* 100 - 99 = 1 < hold_s 3 */

    iems_pf_cycle_decision_t d = run_step("A4", &st, &cfg, &f.in);
    check_verdict("A4", &d, IEMS_PF_CYCLE_HOLD);
    check_no_commit("A4", &d, 10.0, 10.0);
    assert_int_equal(d.next_state.gate.hold_since_s, 99);
    assert_true(out_untouched(&f));
}

/* A4b: cfg.gate.hold_s is the single hold source. A stale safety.hold_s = 31
 * must not turn a reachable safety step into BAD_CONFIG, and the gate window
 * still holds. */
static void test_hold_single_source(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    iems_pf_cycle_cfg_t cfg = base_cfg();
    cfg.safety.hold_s = 31;
    cfg.gate.hold_s = 3;

    /* No gate hold: the step reaches safety; the override feeds hold_s=3. */
    iems_pf_cycle_state_t st = base_state();
    st.q_last_cmd = 100.0;
    st.skip_overshoot = true;
    iems_pf_cycle_decision_t d = run_step("A4b-config", &st, &cfg, &f.in);
    check_verdict("A4b-config", &d, IEMS_PF_CYCLE_DISPATCH);
    assert_int_equal(d.safety_action, IEMS_PF_SAFETY_NORMAL);

    /* Gate hold open: the gate still wins before safety is consulted. */
    fixture_init(&f);
    st = base_state();
    st.gain.have_prev = true;
    st.gain.prev_q = 1.0;
    st.q_cmd_model = 10.0;
    st.q_last_cmd = 10.0;
    st.gate.hold_since_s = 99;
    d = run_step("A4b-hold", &st, &cfg, &f.in);
    check_verdict("A4b-hold", &d, IEMS_PF_CYCLE_HOLD);
    assert_int_equal(d.next_state.gate.hold_since_s, 99);
    assert_true(out_untouched(&f));
}

/* A5: first normal dispatch; ff 100 / g_use 2 -> m 50, ramp 1000*0.03 = 30. */
static void test_normal_dispatch(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    st.q_last_cmd = 100.0; /* q_load = q_pcc 0 + 100 */
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A5", &st, &cfg, &f.in);
    check_verdict("A5", &d, IEMS_PF_CYCLE_DISPATCH);
    assert_true(d.committed);
    assert_double_near(d.q_cmd_model, 30.0, EPS);
    assert_double_near(d.q_last_cmd, 30.0, EPS);
    assert_double_near(d.next_state.q_cmd_model, 30.0, EPS);
    assert_double_near(d.next_state.q_last_cmd, 30.0, EPS);
    assert_double_near(d.target.q_target, 0.0, EPS);
    assert_int_equal(d.alloc_status, IEMS_PF_ALLOC_OK);
    assert_int_equal(d.safety_action, IEMS_PF_SAFETY_NORMAL);
    assert_false(d.next_state.skip_overshoot);
    assert_int_equal(d.next_state.gate.hold_since_s, 100);
    assert_true(d.next_state.gain_id_ready);
    assert_double_near(d.next_state.q_load_estimate, 100.0, EPS);
    assert_double_near(d.next_state.gain.plant_gain_id, 1.0, EPS);
    assert_false(d.next_state.gain.gain_ever_id);
    assert_double_near(d.next_state.q_pcc_prev_eval, 0.0, EPS);
    assert_double_near(f.out[0].pct, 3.0, NEAR);
    assert_double_near(f.out[0].actual_q, 30.0, NEAR);
    assert_true(out_tail_untouched(&f, 1));
}

/* A5b: same command with a wider cap does not ramp: m 50 lands as 50. */
static void test_normal_no_ramp(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    f.in.q_avail_kvar = 10000.0;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    st.q_last_cmd = 100.0;
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A5b", &st, &cfg, &f.in);
    check_verdict("A5b", &d, IEMS_PF_CYCLE_DISPATCH);
    assert_true(d.committed);
    assert_double_near(d.q_cmd_model, 50.0, EPS);
    assert_double_near(d.q_last_cmd, 50.0, EPS);
    assert_double_near(f.out[0].pct, 5.0, NEAR);
    assert_double_near(f.out[0].actual_q, 50.0, NEAR);
}

/* A5c: the ramp anchor is the delivered model command (10), not the pair
 * sample (0): 50 - 10 > 30 gives 40, while the pair value would give 30. */
static void test_command_prev_is_model(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    f.in.q_kvar = 2.0;
    f.in.q_pcc = 2.0;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    settle_at(&st, 2.0);
    st.q_cmd_model = 10.0;
    st.q_last_cmd = 100.0;
    st.q_cmd_model_prev = 0.0;
    st.q_pcc_prev_eval = 0.0;
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A5c", &st, &cfg, &f.in);
    check_verdict("A5c", &d, IEMS_PF_CYCLE_DISPATCH);
    assert_true(d.committed);
    assert_double_near(d.q_cmd_model, 40.0, EPS);
    assert_double_near(d.q_last_cmd, 40.0, EPS);
    assert_double_near(f.out[0].pct, 4.0, NEAR);
    assert_double_near(f.out[0].actual_q, 40.0, NEAR);
    assert_double_near(d.next_state.q_load_estimate, 102.0, EPS);
}

/* A6: the second sign flip in q_need exits to STANDBY with no dispatch. */
static void test_overshoot_standby(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    f.in.q_kvar = -40.0;
    f.in.q_pcc = -40.0;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    settle_at(&st, -40.0);
    st.overshoot.cross_count = 1;
    st.overshoot.q_need_prev = 2.0;
    st.q_cmd_model = 0.0;
    st.q_last_cmd = 0.0;
    st.skip_overshoot = false;

    iems_pf_cycle_decision_t d = run_step("A6", &st, &cfg, &f.in);
    check_verdict("A6", &d, IEMS_PF_CYCLE_STANDBY);
    assert_true(d.standby_overshoot); /* second sign flip */
    check_no_commit("A6", &d, 0.0, 0.0);
    assert_false(d.committed);
    assert_double_near(d.target.q_target, -24.76236243534685, EPS);
    assert_double_near(d.target.q_need, -15.237637564653149, EPS);
    assert_int_equal(d.next_state.overshoot.cross_count, 0);
    assert_double_near(d.next_state.overshoot.q_need_prev, -15.237637564653149, EPS);
    assert_int_equal(d.next_state.gate.hold_since_s, 0);
    assert_int_equal(d.next_state.gate.settle_since_s, 0);
    assert_true(out_untouched(&f));
}

/* A7: over-compensated soft backoff 10*0.75 = 7.5 dispatches and commits;
 * an all-failed dispatch is NO_DISPATCH, never FAULT, and commits nothing. */
static void test_backoff(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    f.units[0].p_max_kw = 1500.0; /* 7.5 kvar = 0.5% exactly, no pct rounding */
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    settle_at(&st, 0.0);
    st.q_cmd_model = 10.0;
    st.q_last_cmd = 10.0;
    st.q_cmd_model_prev = 10.0; /* dm 0 keeps the no-response counter quiet */
    st.skip_overshoot = true;
    f.in.pf = 1.0; /* over-compensated */

    iems_pf_cycle_decision_t d = run_step("A7", &st, &cfg, &f.in);
    check_verdict("A7", &d, IEMS_PF_CYCLE_BACKOFF);
    assert_false(d.standby_overshoot);
    assert_true(d.committed);
    assert_int_equal(d.safety_action, IEMS_PF_SAFETY_BACKOFF);
    assert_int_equal(d.alloc_status, IEMS_PF_ALLOC_OK);
    assert_double_near(d.q_cmd_model, 7.5, EPS);
    assert_double_near(d.q_last_cmd, 7.5, EPS);
    assert_int_equal(d.next_state.gate.hold_since_s, 100);
    assert_true(d.next_state.skip_overshoot); /* backoff does not clear skip */
    assert_double_near(f.out[0].pct, 0.5, NEAR);
    assert_double_near(f.out[0].actual_q, 7.5, NEAR);

    fixture_init(&f);
    f.in.pf = 1.0;
    f.units[0].failed = true;
    iems_pf_cycle_state_t st2 = base_state();
    settle_at(&st2, 0.0);
    st2.q_cmd_model = 10.0;
    st2.q_last_cmd = 10.0;
    st2.q_cmd_model_prev = 10.0;
    st2.skip_overshoot = true;
    d = run_step("A7-failed", &st2, &cfg, &f.in);
    check_verdict("A7-failed", &d, IEMS_PF_CYCLE_NO_DISPATCH);
    check_no_commit("A7-failed", &d, 10.0, 10.0);
    assert_int_equal(d.alloc_status, IEMS_PF_ALLOC_NO_DISPATCH);
    assert_int_equal(d.next_state.gate.hold_since_s, 0);
    assert_true(d.next_state.safety.noresp_count == 0);
    assert_true(out_tail_untouched(&f, 1));
}

/* A8: a normal-path dispatch failure is FAULT and keeps the old feedback. */
static void test_normal_fault(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    f.units[0].failed = true;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    st.q_last_cmd = 100.0;
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A8", &st, &cfg, &f.in);
    check_verdict("A8", &d, IEMS_PF_CYCLE_FAULT);
    check_no_commit("A8", &d, 0.0, 100.0);
    assert_int_equal(d.alloc_status, IEMS_PF_ALLOC_NO_DISPATCH);
    assert_int_equal(d.safety_action, IEMS_PF_SAFETY_NORMAL);
    assert_true(out_tail_untouched(&f, 1));

    fixture_init(&f);
    f.units[0].p_max_kw = 0.0; /* weight_sum 0 -> NO_CAPACITY */
    iems_pf_cycle_state_t st2 = base_state();
    st2.q_last_cmd = 100.0;
    st2.skip_overshoot = true;
    d = run_step("A8-capacity", &st2, &cfg, &f.in);
    check_verdict("A8-capacity", &d, IEMS_PF_CYCLE_FAULT);
    check_no_commit("A8-capacity", &d, 0.0, 100.0);
    assert_int_equal(d.alloc_status, IEMS_PF_ALLOC_NO_CAPACITY);
}

/* A9: the fifth no-response sample faults before the pair refresh and the
 * command/dispatch stages; q_load was refreshed, the counter is reset. */
static void test_noresp_fault(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    settle_at(&st, 0.0);
    st.safety.noresp_count = 4;
    st.q_cmd_model = 10.0;
    st.q_last_cmd = 100.0;
    st.q_cmd_model_prev = 0.0;
    st.q_pcc_prev_eval = 0.0;
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A9", &st, &cfg, &f.in);
    check_verdict("A9", &d, IEMS_PF_CYCLE_FAULT);
    check_no_commit("A9", &d, 10.0, 100.0);
    assert_int_equal(d.safety_action, IEMS_PF_SAFETY_FAULT);
    assert_int_equal(d.next_state.safety.noresp_count, 0);
    assert_false(d.next_state.gain_id_ready); /* v3 break at :788 precedes :802 */
    assert_double_near(d.next_state.q_load_estimate, 100.0, EPS);
    assert_int_equal(d.next_state.overshoot.cross_count, 0);
    assert_double_near(d.next_state.overshoot.q_need_prev, 0.0, EPS);
    assert_true(out_untouched(&f));
}

/* A9b: an accepted identification (g_raw 0.6, plant 0.92) must reach safety
 * as id_updated=true: the no-response count 3 resets to 0 and the pair
 * samples refresh. */
static void test_id_updated_wiring(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    f.in.q_kvar = -6.0;
    f.in.q_pcc = -6.0;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    settle_at(&st, -6.0);
    st.safety.noresp_count = 3;
    st.q_cmd_model = 10.0;
    st.q_last_cmd = 0.0;
    st.q_cmd_model_prev = 0.0;
    st.q_pcc_prev_eval = 0.0;
    st.gain_id_ready = true;
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A9b", &st, &cfg, &f.in);
    check_verdict("A9b", &d, IEMS_PF_CYCLE_DISPATCH);
    assert_int_equal(d.safety_action, IEMS_PF_SAFETY_NORMAL);
    assert_int_equal(d.next_state.safety.noresp_count, 0); /* id_updated clears it */
    assert_double_near(d.next_state.gain.plant_gain_id, 0.92, EPS);
    assert_true(d.next_state.gain.gain_ever_id);
    assert_double_near(d.next_state.q_cmd_model_prev, 10.0, EPS);
    assert_double_near(d.next_state.q_pcc_prev_eval, -6.0, EPS);
}

/* A12e: the first tick (gain_id_ready false) must not identify the gain even
 * when dm/dq would satisfy the delta method (g_raw 0.5 -> 0.9). */
static void test_first_tick_no_identify(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f);
    f.in.q_kvar = 90.0;
    f.in.q_pcc = 90.0;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    iems_pf_cycle_state_t st = base_state();
    settle_at(&st, 90.0);
    st.q_cmd_model = 10.0;
    st.q_cmd_model_prev = 0.0;
    st.q_pcc_prev_eval = 95.0;
    st.skip_overshoot = true;

    iems_pf_cycle_decision_t d = run_step("A12e", &st, &cfg, &f.in);
    check_verdict("A12e", &d, IEMS_PF_CYCLE_DISPATCH);
    assert_true(d.committed);
    assert_double_near(d.next_state.gain.plant_gain_id, 1.0, EPS);
    assert_false(d.next_state.gain.gain_ever_id);
    assert_true(d.next_state.gain_id_ready);
}

static void expect_bad_config(const char *tag, iems_pf_cycle_state_t *st,
                              const iems_pf_cycle_state_t *before, const iems_pf_cycle_cfg_t *cfg,
                              const iems_pf_cycle_input_t *in, fixture_t *f) {
    iems_pf_cycle_decision_t d = run_step(tag, st, cfg, in);
    check_verdict(tag, &d, IEMS_PF_CYCLE_BAD_CONFIG);
    assert_false(d.committed);
    assert_false(d.target.valid);
    assert_int_equal(d.alloc_status, 0);
    assert_true(state_equal(st, before));
    if (f) assert_true(out_untouched(f));
}

/* A10: invalid running input is BAD_CONFIG and leaves the state untouched;
 * NULL pointers are BAD_CONFIG; a rejected sub-module config rolls back the
 * sub-state that had already advanced. */
static void test_bad_config(void **state) {
    (void)state;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    fixture_t f;
    fixture_init(&f);
    iems_pf_cycle_state_t st = base_state();
    const iems_pf_cycle_state_t before = st;

    iems_pf_cycle_decision_t d = iems_pf_cycle_step(NULL, &cfg, &f.in);
    printf("[A10-null-st] verdict=%s committed=%d\n", verdict_name(d.verdict), d.committed);
    check_verdict("A10-null-st", &d, IEMS_PF_CYCLE_BAD_CONFIG);
    d = iems_pf_cycle_step(&st, NULL, &f.in);
    printf("[A10-null-cfg] verdict=%s committed=%d\n", verdict_name(d.verdict), d.committed);
    check_verdict("A10-null-cfg", &d, IEMS_PF_CYCLE_BAD_CONFIG);
    d = iems_pf_cycle_step(&st, &cfg, NULL);
    printf("[A10-null-in] verdict=%s committed=%d\n", verdict_name(d.verdict), d.committed);
    check_verdict("A10-null-in", &d, IEMS_PF_CYCLE_BAD_CONFIG);
    assert_true(state_equal(&st, &before));

    for (int variant = 0; variant < 10; variant++) {
        fixture_init(&f);
        st = before;
        switch (variant) {
            case 0:
                f.in.now_s = 0;
                break;
            case 1:
                f.in.unit_count = 0;
                break;
            case 2:
                f.in.unit_count = MAX_UNITS + 1;
                break;
            case 3:
                f.in.units = NULL;
                break;
            case 4:
                f.in.out_units = NULL;
                break;
            case 5:
                f.in.p_kw = NAN;
                break;
            case 6:
                f.in.q_kvar = INFINITY;
                break;
            case 7:
                f.in.pf = NAN;
                break;
            case 8:
                f.in.q_pcc = -INFINITY;
                break;
            case 9:
                f.in.q_avail_kvar = NAN;
                break;
        }
        char tag[32];
        snprintf(tag, sizeof(tag), "A10-%d", variant);
        expect_bad_config(tag, &st, &before, &cfg, &f.in, &f);
    }

    /* Late BAD_CONFIG: the gate rejects settle_max_s 0 after settle_track. */
    fixture_init(&f);
    st = before;
    settle_at(&st, 0.0);
    st.gain.still_count = 2;
    st.gain.have_prev = true;
    st.gain.prev_q = 0.0;
    iems_pf_cycle_state_t late_before = st;
    cfg = base_cfg();
    cfg.gate.settle_max_s = 0;
    expect_bad_config("A10-gate", &st, &late_before, &cfg, &f.in, &f);

    /* Late BAD_CONFIG: the gate hold window rejects > 30 (it is the single
     * hold source); the gate has to proceed first (out-of-band), so the
     * rollback also covers q_load. */
    fixture_init(&f);
    f.in.q_kvar = 90.0;
    f.in.q_pcc = 90.0;
    st = base_state();
    settle_at(&st, 90.0);
    st.q_cmd_model = 10.0;
    late_before = st;
    cfg = base_cfg();
    cfg.safety.hold_s = 3;
    cfg.gate.hold_s = 31;
    expect_bad_config("A10-safety", &st, &late_before, &cfg, &f.in, &f);

    /* Late BAD_CONFIG: the command config rejects ramp_ratio 0; by then the
     * gain was identified, the pair refreshed and the no-response state lived. */
    fixture_init(&f);
    f.in.q_kvar = 90.0;
    f.in.q_pcc = 90.0;
    st = base_state();
    settle_at(&st, 90.0);
    st.gain_id_ready = true;
    st.q_cmd_model = 10.0;
    st.q_cmd_model_prev = 0.0;
    st.q_pcc_prev_eval = 95.0;
    late_before = st;
    cfg = base_cfg();
    cfg.command.ramp_ratio = 0.0;
    expect_bad_config("A10-command", &st, &late_before, &cfg, &f.in, &f);
}

/* ---------------------------- A11 property 10k ---------------------------- */

static uint64_t rng_state;

static uint32_t rnd(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(rng_state >> 33);
}

static double rnd_range(double lo, double hi) {
    return lo + (hi - lo) * (rnd() / (double)UINT32_MAX);
}

static int rnd_int(int lo, int hi) {
    return lo + (int)(rnd() % (uint32_t)(hi - lo + 1));
}

enum {
    SC_RANDOM = 0,
    SC_INACTIVE,
    SC_BAD_CONFIG,
    SC_STANDBY_GATE,
    SC_HOLD,
    SC_WAIT,
    SC_FAULT_NORESP,
    SC_BACKOFF,
    SC_NO_DISPATCH,
    SC_DISPATCH,
    SC_FAULT_DISPATCH,
};

static void random_unit(fixture_t *f, size_t i) {
    double p_max = rnd_range(0.0, 300.0);
    f->units[i] = (iems_pf_alloc_unit_t){
        .weight = rnd_range(-1.0, 2.0),
        .p_max_kw = p_max,
        .p_cur_kw = rnd_range(0.0, p_max),
        .eligible = rnd() % 5 != 0,
        .failed = rnd() % 7 == 0,
    };
}

static void random_state(iems_pf_cycle_state_t *st) {
    *st = base_state();
    st->gain.plant_gain_id = rnd_range(0.3, 2.2);
    st->gain.gain_ever_id = rnd() % 2 != 0;
    st->gain.still_count = (uint32_t)rnd_int(0, 5);
    st->gain.prev_q = rnd_range(-100.0, 100.0);
    st->gain.have_prev = rnd() % 2 != 0;
    st->safety.noresp_count = (uint32_t)rnd_int(0, 4);
    st->overshoot.cross_count = (uint32_t)rnd_int(0, 2);
    st->overshoot.q_need_prev = rnd_range(-10.0, 10.0);
    st->q_cmd_model = rnd_range(-50.0, 50.0);
    st->q_last_cmd = rnd_range(-100.0, 100.0);
    st->q_cmd_model_prev = rnd_range(-50.0, 50.0);
    st->q_pcc_prev_eval = rnd_range(-100.0, 100.0);
    st->q_load_estimate = rnd_range(-100.0, 100.0);
    st->gain_id_ready = rnd() % 2 != 0;
    st->skip_overshoot = rnd() % 2 != 0;
}

static bool decision_equal(const iems_pf_cycle_decision_t *a, const iems_pf_cycle_decision_t *b) {
    return a->verdict == b->verdict && a->target.valid == b->target.valid &&
           a->target.sigma == b->target.sigma && a->target.qt == b->target.qt &&
           a->target.q_tol == b->target.q_tol && a->target.q_band_lo == b->target.q_band_lo &&
           a->target.q_band_hi == b->target.q_band_hi && a->target.q_ref == b->target.q_ref &&
           a->target.q_target == b->target.q_target && a->target.q_need == b->target.q_need &&
           a->alloc_status == b->alloc_status && a->q_cmd_model == b->q_cmd_model &&
           a->q_last_cmd == b->q_last_cmd && a->safety_action == b->safety_action &&
           a->committed == b->committed && state_equal(&a->next_state, &b->next_state);
}

static void note_violation(int *violations, int i, const char *what) {
    if (*violations < 5) printf("[A11] counterexample tick %d: %s\n", i, what);
    (*violations)++;
}

static void test_property_10k(void **state) {
    (void)state;
    rng_state = 0x5eed03c0ffeeULL;
    iems_pf_cycle_cfg_t cfg = base_cfg();
    const int ticks = 10000;
    unsigned classes[9] = {0};
    int violations = 0;

    for (int i = 0; i < ticks; i++) {
        fixture_t f;
        fixture_init(&f);
        int count = rnd_int(1, 8);
        f.in.unit_count = (size_t)count;
        for (int u = 0; u < count; u++) random_unit(&f, (size_t)u);
        f.in.now_s = 1 + (uint64_t)rnd_int(1, 100000);
        f.in.p_kw = rnd_range(-300.0, 300.0);
        f.in.q_kvar = rnd_range(-100.0, 100.0);
        f.in.pf = rnd_range(-1.2, 1.2);
        f.in.q_pcc = rnd_range(-100.0, 100.0);
        f.in.q_avail_kvar = rnd_range(0.0, 200.0);

        iems_pf_cycle_state_t st;
        random_state(&st);
        st.gate.hold_since_s = rnd() % 3 == 0 ? (uint64_t)rnd_int(0, 3) : 0;
        st.gate.settle_since_s = rnd() % 3 == 0 ? (uint64_t)rnd_int(0, 20) : 0;
        cfg = base_cfg();

        int scenario = SC_RANDOM;
        int roll = rnd_int(0, 99);
        if (roll < 5)
            scenario = SC_INACTIVE;
        else if (roll < 8)
            scenario = SC_BAD_CONFIG;
        else if (roll < 16)
            scenario = SC_STANDBY_GATE;
        else if (roll < 24)
            scenario = SC_HOLD;
        else if (roll < 32)
            scenario = SC_WAIT;
        else if (roll < 38)
            scenario = SC_FAULT_NORESP;
        else if (roll < 46)
            scenario = SC_BACKOFF;
        else if (roll < 54)
            scenario = SC_NO_DISPATCH;
        else if (roll < 62)
            scenario = SC_DISPATCH;
        else if (roll < 67)
            scenario = SC_FAULT_DISPATCH;

        switch (scenario) {
            case SC_INACTIVE:
                f.in.running = false;
                break;
            case SC_BAD_CONFIG: {
                int which = rnd_int(0, 4);
                if (which == 0) f.in.now_s = 0;
                if (which == 1) f.in.unit_count = 0;
                if (which == 2) f.in.unit_count = MAX_UNITS + 1;
                if (which == 3) f.in.p_kw = NAN;
                if (which == 4) f.in.q_kvar = INFINITY;
                break;
            }
            case SC_STANDBY_GATE:
                settle_at(&st, 0.0);
                st.gain.gain_ever_id = true;
                st.gain.plant_gain_id = 1.0;
                f.in.q_kvar = 0.0;
                f.in.q_pcc = 0.0;
                f.in.pf = 0.97;
                f.in.p_kw = 100.0;
                st.gate.hold_since_s = 0;
                st.gate.settle_since_s = 0;
                st.q_last_cmd = st.q_cmd_model; /* landing 0 */
                break;
            case SC_HOLD:
                st.gain.still_count = 0;
                st.gain.have_prev = true;
                st.gain.prev_q = f.in.q_pcc + 10.0;
                st.gate.hold_since_s = f.in.now_s - 1;
                st.gate.settle_since_s = 0;
                break;
            case SC_WAIT:
                st.gain.still_count = 0;
                st.gain.have_prev = true;
                st.gain.prev_q = f.in.q_pcc + 10.0;
                st.gate.hold_since_s = 0;
                st.gate.settle_since_s = 0;
                st.q_cmd_model = 10.0;
                break;
            case SC_FAULT_NORESP:
                settle_at(&st, 0.0);
                st.gain.gain_ever_id = true;
                st.gain.plant_gain_id = 1.0;
                st.safety.noresp_count = 4;
                st.q_cmd_model = 10.0;
                st.q_cmd_model_prev = 0.0;
                st.q_pcc_prev_eval = 0.0;
                st.q_last_cmd = 100.0;
                st.gain_id_ready = false;
                f.in.q_kvar = 0.0;
                f.in.q_pcc = 0.0;
                f.in.pf = 0.97;
                f.in.p_kw = 100.0;
                f.in.q_avail_kvar = 1000.0;
                f.units[0].p_max_kw = 1000.0;
                f.units[0].eligible = true;
                f.units[0].failed = false;
                break;
            case SC_BACKOFF:
            case SC_NO_DISPATCH:
                settle_at(&st, 0.0);
                st.gain.gain_ever_id = true;
                st.gain.plant_gain_id = 1.0;
                st.safety.noresp_count = 0;
                st.q_cmd_model = 10.0;
                st.q_cmd_model_prev = 10.0;
                st.q_pcc_prev_eval = 0.0;
                st.q_last_cmd = 10.0;
                f.in.q_kvar = 0.0;
                f.in.q_pcc = 0.0;
                f.in.pf = 1.0;
                f.in.p_kw = 100.0;
                f.in.q_avail_kvar = 1000.0;
                f.units[0].p_max_kw = 1000.0;
                f.units[0].p_cur_kw = 0.0;
                f.units[0].weight = 1.0;
                f.units[0].eligible = true;
                f.units[0].failed = scenario == SC_NO_DISPATCH;
                break;
            case SC_DISPATCH:
            case SC_FAULT_DISPATCH:
                st = base_state();
                st.q_last_cmd = 100.0;
                st.skip_overshoot = true;
                f.in.q_kvar = 0.0;
                f.in.q_pcc = 0.0;
                f.in.pf = 1.0;
                f.in.p_kw = 100.0;
                f.in.q_avail_kvar = 1000.0;
                f.units[0].p_max_kw = 1000.0;
                f.units[0].p_cur_kw = 0.0;
                f.units[0].weight = 1.0;
                f.units[0].eligible = true;
                f.units[0].failed = scenario == SC_FAULT_DISPATCH;
                break;
        }

        if (scenario != SC_RANDOM && scenario != SC_INACTIVE && scenario != SC_BAD_CONFIG) {
            f.in.unit_count = 1; /* forced scenarios pin the first unit */
        }

        iems_pf_cycle_state_t old = st;
        iems_pf_cycle_decision_t d = run_step("A11", &st, &cfg, &f.in);

        printf("[A11] i=%d scenario=%d verdict=%s committed=%d q=%.17g/%.17g target=", i, scenario,
               verdict_name(d.verdict), d.committed, d.q_cmd_model, d.q_last_cmd);
        print_target(&d.target);
        printf("\n");

        if (d.verdict < IEMS_PF_CYCLE_INACTIVE || d.verdict > IEMS_PF_CYCLE_BAD_CONFIG) {
            note_violation(&violations, i, "verdict out of range");
        } else {
            classes[d.verdict]++;
        }

        bool expected_commit =
            d.verdict == IEMS_PF_CYCLE_DISPATCH || d.verdict == IEMS_PF_CYCLE_BACKOFF;
        if (d.committed != expected_commit) {
            note_violation(&violations, i, "committed only for DISPATCH/BACKOFF");
        }
        if (d.committed) {
            if (d.q_cmd_model != st.q_cmd_model || d.q_last_cmd != st.q_last_cmd) {
                note_violation(&violations, i, "committed decision disagrees with next_state");
            }
            if (!st.gain_id_ready) note_violation(&violations, i, "commit before pair refresh");
            if (st.gate.hold_since_s != f.in.now_s) {
                note_violation(&violations, i, "commit without hold stamp");
            }
            double scale = st.gain.gain_ever_id
                               ? (st.gain.plant_gain_id > IEMS_PF_GAIN_MIN
                                      ? st.gain.plant_gain_id
                                      : IEMS_PF_GAIN_MIN)
                               : IEMS_PF_GAIN_INIT;
            if (d.q_last_cmd != st.q_cmd_model * scale) {
                note_violation(&violations, i, "q_last is not model*dispatch_scale");
            }
            double sum = 0.0;
            for (size_t u = 0; u < f.in.unit_count; u++) sum += f.out[u].actual_q;
            if (sum != st.q_cmd_model) {
                note_violation(&violations, i, "alloc actual is not the sum of out units");
            }
            bool want_skip = d.verdict == IEMS_PF_CYCLE_BACKOFF ? old.skip_overshoot : false;
            if (st.skip_overshoot != want_skip) {
                note_violation(&violations, i, "skip_overshoot lifecycle");
            }
        } else {
            if (d.q_cmd_model != old.q_cmd_model || d.q_last_cmd != old.q_last_cmd ||
                st.q_cmd_model != old.q_cmd_model || st.q_last_cmd != old.q_last_cmd) {
                note_violation(&violations, i, "failure overwrote the feedback");
            }
        }

        if (d.verdict == IEMS_PF_CYCLE_BAD_CONFIG || d.verdict == IEMS_PF_CYCLE_INACTIVE) {
            if (!state_equal(&st, &old)) {
                note_violation(&violations, i, "BAD_CONFIG/INACTIVE changed the state");
            }
        }
        if (d.verdict != IEMS_PF_CYCLE_INACTIVE && d.verdict != IEMS_PF_CYCLE_BAD_CONFIG) {
            if (!d.target.valid || !isfinite(d.target.qt) || !isfinite(d.target.q_target)) {
                note_violation(&violations, i, "running verdict without a finite target");
            }
        }
        if (d.verdict == IEMS_PF_CYCLE_DISPATCH || d.verdict == IEMS_PF_CYCLE_BACKOFF ||
            d.verdict == IEMS_PF_CYCLE_NO_DISPATCH || d.verdict == IEMS_PF_CYCLE_FAULT ||
            d.verdict == IEMS_PF_CYCLE_STANDBY) {
            /* Every path past the gate refreshes q_load, including the
             * convergence exit (v3 :734). */
            if (st.q_load_estimate != f.in.q_pcc + old.q_last_cmd) {
                note_violation(&violations, i, "q_load is not q_pcc + old q_last_cmd");
            }
        }
        if (d.verdict == IEMS_PF_CYCLE_INACTIVE || d.verdict == IEMS_PF_CYCLE_HOLD ||
            d.verdict == IEMS_PF_CYCLE_WAIT || d.verdict == IEMS_PF_CYCLE_STANDBY ||
            d.verdict == IEMS_PF_CYCLE_BAD_CONFIG) {
            if (!out_untouched(&f)) {
                note_violation(&violations, i, "no-dispatch path wrote out_units");
            }
        } else if (!out_tail_untouched(&f, f.in.unit_count)) {
            note_violation(&violations, i, "dispatch wrote past unit_count");
        }
        if (st.safety.noresp_count > 4) {
            note_violation(&violations, i, "no-response counter above 4");
        }
        if (scenario == SC_DISPATCH && d.verdict != IEMS_PF_CYCLE_DISPATCH) {
            note_violation(&violations, i, "forced DISPATCH scenario did not dispatch");
        }
        if (scenario == SC_BACKOFF && d.verdict != IEMS_PF_CYCLE_BACKOFF) {
            note_violation(&violations, i, "forced BACKOFF scenario did not back off");
        }
        if (scenario == SC_NO_DISPATCH && d.verdict != IEMS_PF_CYCLE_NO_DISPATCH) {
            note_violation(&violations, i, "forced NO_DISPATCH scenario did not report it");
        }
        if (scenario == SC_FAULT_NORESP && d.verdict != IEMS_PF_CYCLE_FAULT) {
            note_violation(&violations, i, "forced no-response scenario did not fault");
        }
        if (scenario == SC_STANDBY_GATE && d.verdict != IEMS_PF_CYCLE_STANDBY) {
            note_violation(&violations, i, "forced convergence scenario did not stand by");
        }
        if (scenario == SC_HOLD && d.verdict != IEMS_PF_CYCLE_HOLD) {
            note_violation(&violations, i, "forced hold scenario did not hold");
        }
        if (scenario == SC_WAIT && d.verdict != IEMS_PF_CYCLE_WAIT) {
            note_violation(&violations, i, "forced wait scenario did not wait");
        }

        /* Determinism: the same state/cfg/input twice gives the same result. */
        iems_pf_cycle_state_t st2 = old;
        fixture_t f2 = f;
        f2.in.out_units = f2.out;
        iems_pf_cycle_decision_t d2 = iems_pf_cycle_step(&st2, &cfg, &f2.in);
        if (!decision_equal(&d, &d2) || !state_equal(&st, &st2)) {
            note_violation(&violations, i, "same input produced a different result");
        }
        bool outs_equal = true;
        for (size_t u = 0; u < MAX_UNITS; u++) {
            if (f.out[u].pct != f2.out[u].pct || f.out[u].actual_q != f2.out[u].actual_q) {
                outs_equal = false;
            }
        }
        if (!outs_equal)
            note_violation(&violations, i, "same input produced a different out array");
    }

    printf(
        "[A11] property 10k: INACTIVE=%u HOLD=%u WAIT=%u STANDBY=%u FAULT=%u BACKOFF=%u"
        " DISPATCH=%u NO_DISPATCH=%u BAD_CONFIG=%u counterexamples=%d"
        " | expect 0 counterexamples and every class exercised\n",
        classes[0], classes[1], classes[2], classes[3], classes[4], classes[5], classes[6],
        classes[7], classes[8], violations);
    assert_int_equal(violations, 0);
    for (int k = 0; k < 9; k++) assert_true(classes[k] > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_inactive),           cmocka_unit_test(test_on_enter),
        cmocka_unit_test(test_convergence_exit),   cmocka_unit_test(test_hold),
        cmocka_unit_test(test_hold_single_source), cmocka_unit_test(test_normal_dispatch),
        cmocka_unit_test(test_normal_no_ramp),     cmocka_unit_test(test_command_prev_is_model),
        cmocka_unit_test(test_overshoot_standby),  cmocka_unit_test(test_backoff),
        cmocka_unit_test(test_normal_fault),       cmocka_unit_test(test_noresp_fault),
        cmocka_unit_test(test_id_updated_wiring),  cmocka_unit_test(test_first_tick_no_identify),
        cmocka_unit_test(test_bad_config),         cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
