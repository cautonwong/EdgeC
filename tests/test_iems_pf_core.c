/**
 * @file test_iems_pf_core.c
 * @brief Behavior tests for the pure PF per-tick composition (P5-03c).
 *
 * Expected values come from the ticket five-column spec
 * (/home/edge/migration/p5-03c-pf-state-2026-11-28.md), iems_v3
 * strategy_pf_ctrl.c:582-930 and the sub-module contracts, never from a run
 * of the implementation. A3/A4/A6/A7 arithmetic is repeated in verify.md.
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

#include "iems_pf_core.h"
#include "iems_pf_decision.h"

#define NEAR 1e-9
#define MAX_UNITS IEMS_PF_ALLOC_MAX_UNITS
#define OUT_PCT_SENTINEL 777.0
#define OUT_Q_SENTINEL 888.0

/* Byte determinism is a semantic check, so ignore compiler padding. GCC 11+
 * provides __builtin_clear_padding; other compilers keep the raw memcmp. */
#if defined(__GNUC__) && !defined(__clang__) && (__GNUC__ >= 11)
#define TEST_CLEAR_PADDING(ptr) __builtin_clear_padding(ptr)
#else
#define TEST_CLEAR_PADDING(ptr) ((void)(ptr))
#endif

static int state_bytes_eq(const iems_pf_core_state_t *a, const iems_pf_core_state_t *b) {
    iems_pf_core_state_t ca = *a, cb = *b;
    TEST_CLEAR_PADDING(&ca);
    TEST_CLEAR_PADDING(&cb);
    return memcmp(&ca, &cb, sizeof ca) == 0;
}

static int decision_bytes_eq(const iems_pf_core_decision_t *a,
                             const iems_pf_core_decision_t *b) {
    iems_pf_core_decision_t ca = *a, cb = *b;
    TEST_CLEAR_PADDING(&ca);
    TEST_CLEAR_PADDING(&cb);
    return memcmp(&ca, &cb, sizeof ca) == 0;
}

static int cycle_bytes_eq(const iems_pf_cycle_state_t *a, const iems_pf_cycle_state_t *b) {
    iems_pf_cycle_state_t ca = *a, cb = *b;
    TEST_CLEAR_PADDING(&ca);
    TEST_CLEAR_PADDING(&cb);
    return memcmp(&ca, &cb, sizeof ca) == 0;
}

static int out_array_bytes_eq(const iems_pf_alloc_out_t *a, const iems_pf_alloc_out_t *b,
                              size_t count) {
    for (size_t i = 0; i < count; i++) {
        iems_pf_alloc_out_t ca = a[i], cb = b[i];
        TEST_CLEAR_PADDING(&ca);
        TEST_CLEAR_PADDING(&cb);
        if (memcmp(&ca, &cb, sizeof ca) != 0) return 0;
    }
    return 1;
}

static const iems_pf_core_cfg_t CFG = {
    .decision =
        {
            .en_pf_ctrl = 1,
            .reactive_mode = 1,
            .pf_target = 0.97,
            .pf_deadband = 0.02,
            .p_min_kw = 2.5,
            .start_delay_s = 0,
            .hold_s = 3,
            .control_cycle_s = 2,
        },
    .cycle =
        {
            .safety = {.pf_target = 0.97, .pf_deadband = 0.02, .hold_s = 0, .backoff_factor = 0.75},
            .command = {.ramp_ratio = 0.03, .feedback_derate = 0.30},
            .gate = {.hold_s = 0, .settle_max_s = 15},
        },
};

typedef struct {
    iems_pf_core_state_t st;
    iems_pf_core_input_t in;
    iems_pf_alloc_unit_t units[MAX_UNITS];
    iems_pf_alloc_out_t out[MAX_UNITS];
} fix_t;

static const char *status_name(iems_pf_status_t s) {
    switch (s) {
        case IEMS_PF_STATE_DISABLED:
            return "DISABLED";
        case IEMS_PF_STATE_STANDBY:
            return "STANDBY";
        case IEMS_PF_STATE_RUNNING:
            return "RUNNING";
        case IEMS_PF_STATE_FAULT:
            return "FAULT";
    }
    return "?";
}

static const char *reason_name(iems_pf_reason_t r) {
    switch (r) {
        case IEMS_PF_REASON_NONE:
            return "NONE";
        case IEMS_PF_REASON_BAD_CONFIG:
            return "BAD_CONFIG";
        case IEMS_PF_REASON_DISABLED:
            return "DISABLED";
        case IEMS_PF_REASON_NO_OUTPUT:
            return "NO_OUTPUT";
        case IEMS_PF_REASON_METER_OFFLINE:
            return "METER_OFFLINE";
        case IEMS_PF_REASON_PF_OUT_OF_RANGE:
            return "PF_OUT_OF_RANGE";
        case IEMS_PF_REASON_BAD_MEASUREMENT:
            return "BAD_MEASUREMENT";
        case IEMS_PF_REASON_LOW_POWER:
            return "LOW_POWER";
        case IEMS_PF_REASON_IN_BAND:
            return "IN_BAND";
        case IEMS_PF_REASON_WAITING_START:
            return "WAITING_START";
        case IEMS_PF_REASON_RUNNING:
            return "RUNNING";
        case IEMS_PF_REASON_ENABLED:
            return "ENABLED";
        case IEMS_PF_REASON_FAULT_HOLD:
            return "FAULT_HOLD";
        case IEMS_PF_REASON_FAULT_RECOVERED:
            return "FAULT_RECOVERED";
        case IEMS_PF_REASON_OVER_COMPENSATED:
            return "OVER_COMPENSATED";
        case IEMS_PF_REASON_WAITING_SETTLE:
            return "WAITING_SETTLE";
        case IEMS_PF_REASON_OVERSHOOT_STANDBY:
            return "OVERSHOOT_STANDBY";
    }
    return "?";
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

static void note_step(const char *tag, const iems_pf_core_state_t *before,
                      const iems_pf_core_decision_t *d) {
    printf(
        "[%s] %s -> %s reason=%s verdict=%s committed=%d out_count=%zu "
        "q_target=%.6f q_cmd=%.6f q_last=%.6f\n",
        tag, status_name(before->decision.state), status_name(d->status), reason_name(d->reason),
        verdict_name(d->verdict), (int)d->committed, d->out_count, d->q_target_kvar, d->q_cmd_model,
        d->q_last_cmd);
}

static void assert_near(double actual, double expected, const char *what) {
    if (!(fabs(actual - expected) <= NEAR)) {
        printf("    %s got %.17g want %.17g\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= NEAR);
}

static void fixture_init(fix_t *f) {
    memset(f, 0, sizeof *f);
    f->st.decision = iems_pf_state_init();
    f->st.cycle.gain = iems_pf_gain_state_init();
    f->in.now_ms = 1000;
    f->in.now_s = 1;
    f->in.p_kw = 100.0;
    f->in.q_kvar = 40.0;
    f->in.pf = 0.93;
    f->in.meter_online = true;
    f->in.pcs_online = true;
    f->in.q_avail_kvar = 1000.0;
    f->units[0] = (iems_pf_alloc_unit_t){
        .weight = 1.0, .p_max_kw = 50.0, .p_cur_kw = 0.0, .eligible = true, .failed = false};
    f->in.units = f->units;
    f->in.unit_count = 1;
    f->in.out_units = f->out;
    for (size_t i = 0; i < MAX_UNITS; i++) {
        f->out[i].pct = OUT_PCT_SENTINEL;
        f->out[i].actual_q = OUT_Q_SENTINEL;
    }
}

static void assert_q_zero(const iems_pf_core_decision_t *d) {
    assert_true(d->q_target_kvar == 0.0);
    assert_true(d->q_cmd_model == 0.0);
    assert_true(d->q_last_cmd == 0.0);
}

/* A1: disabled controller passes through with no output and clears the
 * carried model command (PF-fix-A rule 3). */
static void test_disabled(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.cycle.q_cmd_model = 7.0;
    f.st.cycle.q_last_cmd = 9.0;
    iems_pf_core_cfg_t cfg = CFG;
    cfg.decision.en_pf_ctrl = 0;

    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &cfg, &f.in);
    note_step("A1", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_DISABLED);
    assert_int_equal(d.reason, IEMS_PF_REASON_DISABLED);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_q_zero(&d);
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_DISABLED);
    assert_true(f.st.cycle.q_cmd_model == 0.0);
    assert_true(f.st.cycle.q_last_cmd == 0.0);
}

/* A2: STANDBY publishes the held model command, never the delivery estimate
 * q_last_cmd, and never dispatches or commits. */
static void test_standby_hold(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.decision.q_last = 24.0; /* ideal target from the decision */
    f.in.q_kvar = 0.0;           /* in band */
    f.in.pf = 0.98;
    f.st.cycle.q_cmd_model = 12.0; /* model command */
    f.st.cycle.q_last_cmd = 14.0;  /* delivery estimate only */
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A2", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_IN_BAND);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 12.0, "STANDBY holds cycle.q_cmd_model");
    assert_near(d.q_cmd_model, 12.0, "model command");
    assert_near(d.q_last_cmd, 14.0, "delivery estimate kept");
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_STANDBY);
    /* The STANDBY tick now advances the settle tracker; the command and gate
     * stay untouched. */
    assert_true(f.st.cycle.q_cmd_model == 12.0);
    assert_true(f.st.cycle.q_last_cmd == 14.0);
    assert_int_equal(f.st.cycle.gate.hold_since_s, before.cycle.gate.hold_since_s);
    assert_int_equal(f.st.cycle.gate.settle_since_s, before.cycle.gate.settle_since_s);
    assert_true(f.st.cycle.gain.have_prev);
    assert_near(f.st.cycle.gain.prev_q, 0.0, "settle seeds q_pcc");
    assert_int_equal(f.st.cycle.gain.still_count, 0);
    assert_near(f.st.cycle.gain.plant_gain_id, before.cycle.gain.plant_gain_id, "gain kept");
    assert_near(f.out[0].pct, OUT_PCT_SENTINEL, "no dispatch leaves out untouched");
}

/* A2b: the DISABLED -> STANDBY tick holds the cleaned model command (0 after
 * a disable tick), never a stale delivered Q. */
static void test_enable_standby_holds_command(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_DISABLED;
    f.st.cycle.q_cmd_model = 0.0;
    f.st.cycle.q_last_cmd = 0.0;
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A2b", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_ENABLED);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_true(d.q_target_kvar == 0.0);
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_STANDBY);
    /* The ENABLED tick also settles: firmware's 40 kvar seeds prev_q. */
    assert_true(f.st.cycle.q_cmd_model == 0.0);
    assert_true(f.st.cycle.q_last_cmd == 0.0);
    assert_int_equal(f.st.cycle.gate.hold_since_s, before.cycle.gate.hold_since_s);
    assert_int_equal(f.st.cycle.gate.settle_since_s, before.cycle.gate.settle_since_s);
    assert_true(f.st.cycle.gain.have_prev);
    assert_near(f.st.cycle.gain.prev_q, 40.0, "settle seeds the fixture q");
    assert_int_equal(f.st.cycle.gain.still_count, 0);
}

/* A3 part 1: STANDBY -> RUNNING calls on_enter exactly once. The gate WAITs
 * this tick, so on_enter's q_load_estimate and timer reset are observable. */
static void test_enter_running_on_enter(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.q_cmd_model = 5.0;
    f.st.cycle.q_last_cmd = 6.0;
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A3-on_enter", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_RUNNING);
    assert_int_equal(d.reason, IEMS_PF_REASON_RUNNING);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_WAIT);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 5.0, "WAIT holds the model command");
    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_RUNNING);
    /* on_enter: q_load = q_pcc + q_last_cmd, timers cleared, skip armed. */
    assert_near(f.st.cycle.q_load_estimate, 46.0, "on_enter q_load");
    assert_int_equal(f.st.cycle.gate.settle_since_s, 1);
    assert_int_equal(f.st.cycle.gate.hold_since_s, 0);
    assert_true(f.st.cycle.skip_overshoot);
    assert_int_equal(f.st.cycle.overshoot.cross_count, 0);
    assert_near(f.st.cycle.overshoot.q_need_prev, 0.0, "on_enter clears overshoot prev");
}

/* A3 part 2: the first RUNNING tick dispatches through the cycle.
 * Hand derivation (verify.md): qt = 25.062362435, q_edge = 24.762362435,
 * ff = 40 - 24.762362435 = 15.237637565, gain_eff = 1.0 (|pf| below target),
 * q_fb = 0.30 * 15.237637565 = 4.571291269, g_use = 2.0 (unidentified),
 * m = 9.904464417, no ramp/clip (q_avail 1000), pct = 19.8432 -> 19.8,
 * actual_q = 9.9. */
static void test_enter_running_dispatch(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A3-dispatch", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_RUNNING);
    assert_int_equal(d.reason, IEMS_PF_REASON_RUNNING);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_DISPATCH);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 1);
    assert_near(d.q_target_kvar, 9.9, "dispatch q_target is the model command");
    assert_near(d.q_cmd_model, 9.9, "q_cmd_model");
    assert_near(d.q_last_cmd, 9.9, "q_last_cmd");
    assert_near(f.out[0].pct, 19.8, "alloc pct");
    assert_near(f.out[0].actual_q, 9.9, "alloc actual_q");
    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_RUNNING);
    assert_int_equal(f.st.cycle.gate.hold_since_s, 1);
    assert_true(f.st.cycle.gain_id_ready);
    assert_false(f.st.cycle.skip_overshoot);
    assert_near(f.st.cycle.q_load_estimate, 40.0, "q_load refreshed in step g");
}

/* A4: decision says IN_BAND/STANDBY while RUNNING; the composition keeps
 * RUNNING and hands the tick to the cycle (WAIT here, unsettled output). */
static void test_in_band_ignored(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.st.decision.q_last = 7.0;
    f.st.cycle.q_cmd_model = 5.0;
    f.st.cycle.q_last_cmd = 7.0;
    f.in.q_kvar = 0.0; /* in band */
    f.in.pf = 0.98;
    iems_pf_core_state_t before = f.st;

    /* Premise from the decision module, not from the core output. */
    iems_pf_input_t din = {.now_ms = f.in.now_ms,
                           .p_kw = f.in.p_kw,
                           .q_kvar = f.in.q_kvar,
                           .pf = f.in.pf,
                           .meter_online = true};
    iems_pf_decision_t raw = iems_pf_evaluate(&CFG.decision, &before.decision, &din);
    assert_int_equal(raw.state, IEMS_PF_STATE_STANDBY);
    assert_int_equal(raw.reason, IEMS_PF_REASON_IN_BAND);

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A4", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_RUNNING);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_WAIT);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 5.0, "RUNNING carries the model command");
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_RUNNING);
    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_RUNNING);
    assert_int_equal(f.st.cycle.gate.settle_since_s, 1);
    assert_true(!f.st.cycle.skip_overshoot); /* not a re-entry */
}

/* A5: low P exits RUNNING and the STANDBY safe ramp dispatches 5 -> 2.5. */
static void test_low_power_exit(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.st.cycle.q_cmd_model = 5.0;
    f.st.cycle.q_last_cmd = 5.0;
    f.in.p_kw = 1.0;
    f.in.q_kvar = 0.0;
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A5", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_LOW_POWER);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 1);
    assert_near(d.q_target_kvar, 2.5, "low-P ramp target");
    assert_near(d.q_cmd_model, 2.5, "low-P ramp command");
    assert_near(d.q_last_cmd, 2.5, "low-P ramp feedback");
    assert_near(f.out[0].pct, 5.0, "low-P ramp pct");
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_STANDBY);
    assert_near(f.st.cycle.q_cmd_model, 2.5, "committed ramp command");
}

/* A5b: the LOW_POWER ramp halves each tick until zero. Unit capacity 6.25
 * keeps every alloc pct on an exact tenth (40, 20, 10, 0). */
static void test_low_power_ramp_sequence(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.q_cmd_model = 5.0;
    f.st.cycle.q_last_cmd = 5.0;
    f.units[0].p_max_kw = 6.25;
    f.in.p_kw = 1.0;
    f.in.q_kvar = 0.0;
    const double expected[4] = {2.5, 1.25, 0.625, 0.0};

    for (int k = 0; k < 4; k++) {
        iems_pf_core_state_t before = f.st;
        iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
        note_step("A5b", &before, &d);
        assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
        assert_int_equal(d.reason, IEMS_PF_REASON_LOW_POWER);
        assert_true(d.committed);
        assert_int_equal(d.out_count, 1);
        assert_near(d.q_target_kvar, expected[k], "ramp target");
        assert_near(d.q_cmd_model, expected[k], "ramp command");
        assert_near(f.st.cycle.q_cmd_model, expected[k], "committed ramp command");
    }

    /* q is zero now: the zero branch commits without a dispatch or units. */
    f.in.units = NULL;
    f.in.out_units = NULL;
    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A5b-zero", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_LOW_POWER);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_q_zero(&d);
}

/* A6: the tick that first enters FAULT does not ramp; v3 detects the fault
 * and breaks out of the state switch, so the next tick runs the ramp. The
 * entry tick publishes the held model command, not 0 (rule 5). */
static void test_fault_entry_tick(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_last_cmd = 12.0;
    f.in.pf = 1.2; /* decision FAULT/PF_OUT_OF_RANGE */
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A6-entry", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_FAULT);
    assert_int_equal(d.reason, IEMS_PF_REASON_PF_OUT_OF_RANGE);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 10.0, "entry tick publishes the held model command");
    assert_near(d.q_cmd_model, 10.0, "entry tick keeps the old command");
    assert_near(d.q_last_cmd, 12.0, "entry tick keeps the old delivery estimate");
    assert_near(f.out[0].pct, OUT_PCT_SENTINEL, "entry tick does not dispatch");
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_FAULT);
    assert_true(cycle_bytes_eq(&f.st.cycle, &before.cycle));

    /* The entry tick dispatches nothing, so it needs no unit array. */
    fix_t g;
    fixture_init(&g);
    g.st.decision.state = IEMS_PF_STATE_STANDBY;
    g.in.pf = 1.2;
    g.in.units = NULL;
    g.in.out_units = NULL;
    iems_pf_core_state_t gbefore = g.st;
    iems_pf_core_decision_t gd = iems_pf_core_step(&g.st, &CFG, &g.in);
    note_step("A6-entry-no-units", &gbefore, &gd);
    assert_int_equal(gd.status, IEMS_PF_STATE_FAULT);
    assert_false(gd.committed);
    assert_int_equal(gd.out_count, 0);
}

/* A6 zero branch: a carried FAULT at q = 0.2 takes the zero branch and
 * commits 0. pcs_online false keeps it FAULT (STAY) rather than RECOVERED. */
static void test_fault_zero_branch(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_FAULT;
    f.st.cycle.q_cmd_model = 0.2;
    f.st.cycle.q_last_cmd = 0.2;
    f.in.pf = 0.95;
    f.in.pcs_online = false;
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A6-zero", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_FAULT);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_q_zero(&d);
    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_FAULT);
    assert_true(f.st.cycle.q_cmd_model == 0.0);
    assert_true(f.st.cycle.q_last_cmd == 0.0);
}

/* A7: the sticky FAULT zero branch recovers to STANDBY once meter and PCS are
 * back; only fault_step's RECOVERED leaves FAULT. */
static void test_fault_recovered(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_FAULT;
    f.st.cycle.q_cmd_model = 0.0;
    f.st.cycle.q_last_cmd = 0.0;
    f.in.pf = 0.95; /* the decision would recover; stickiness keeps FAULT */
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A7", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_q_zero(&d);
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_STANDBY);
    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_STANDBY);
    assert_true(f.st.cycle.q_cmd_model == 0.0);
}

/* A8: a meter fault enters FAULT without stepping the cycle or the ramp; the
 * entry tick publishes the held model command. */
static void test_meter_fault(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_last_cmd = 12.0;
    f.in.meter_online = false;
    f.in.q_kvar = 0.0;
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A8", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_FAULT);
    assert_int_equal(d.reason, IEMS_PF_REASON_METER_OFFLINE);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 10.0, "FAULT entry publishes the model command");
    assert_near(d.q_cmd_model, 10.0, "FAULT entry keeps the model command");
    assert_near(d.q_last_cmd, 12.0, "FAULT entry keeps the delivery estimate");
    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_FAULT);
    assert_true(cycle_bytes_eq(&f.st.cycle, &before.cycle));
}

/* PF-fix-B rule 1: the target-change reset clears only the command, overshoot
 * and gate state and the gain pair readiness; the identified gain, the settle
 * tracker, the decision state and the safety state survive. */
static void test_core_reset_command(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_last_cmd = 12.0;
    f.st.cycle.q_cmd_model_prev = 9.0;
    f.st.cycle.q_pcc_prev_eval = 30.0;
    f.st.cycle.q_load_estimate = 7.5;
    f.st.cycle.overshoot = (iems_pf_overshoot_state_t){.cross_count = 1, .q_need_prev = 2.5};
    f.st.cycle.gate = (iems_pf_gate_state_t){.hold_since_s = 100, .settle_since_s = 101};
    f.st.cycle.gain_id_ready = true;
    f.st.cycle.skip_overshoot = true;
    f.st.cycle.gain.plant_gain_id = 1.2;
    f.st.cycle.gain.gain_ever_id = true;
    f.st.cycle.gain.still_count = 2;
    f.st.cycle.gain.prev_q = 3.0;
    f.st.cycle.gain.have_prev = true;
    f.st.cycle.safety.noresp_count = 4;
    f.st.decision.timer = 7;
    f.st.decision.standby_settle_ms = 100001;
    f.st.decision.q_last = 5.0;
    const double before_q_last = f.st.decision.q_last;
    const iems_pf_cycle_state_t before = f.st.cycle;

    iems_pf_core_reset_command(&f.st);

    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_RUNNING);
    assert_true(f.st.decision.q_last == before_q_last);
    assert_int_equal(f.st.decision.timer, 0);
    assert_int_equal(f.st.decision.standby_settle_ms, 0);
    assert_true(f.st.cycle.q_cmd_model == 0.0);
    assert_true(f.st.cycle.q_last_cmd == 0.0);
    assert_true(f.st.cycle.q_cmd_model_prev == 0.0);
    assert_true(f.st.cycle.q_pcc_prev_eval == 0.0);
    assert_int_equal(f.st.cycle.overshoot.cross_count, 0u);
    assert_true(f.st.cycle.overshoot.q_need_prev == 0.0);
    assert_true(f.st.cycle.gate.hold_since_s == 0);
    assert_true(f.st.cycle.gate.settle_since_s == 0);
    assert_false(f.st.cycle.gain_id_ready);
    assert_false(f.st.cycle.skip_overshoot);
    /* Kept: identified gain, settle tracker, load estimate, safety. */
    assert_near(f.st.cycle.gain.plant_gain_id, 1.2, "plant_gain_id kept");
    assert_true(f.st.cycle.gain.gain_ever_id);
    assert_int_equal(f.st.cycle.gain.still_count, before.gain.still_count);
    assert_near(f.st.cycle.gain.prev_q, before.gain.prev_q, "settle prev_q kept");
    assert_true(f.st.cycle.gain.have_prev);
    assert_near(f.st.cycle.q_load_estimate, 7.5, "q_load_estimate kept");
    assert_int_equal(f.st.cycle.safety.noresp_count, 4u);

    iems_pf_core_reset_command(NULL); /* documented no-op */
    printf("[B-reset] cleared command/overshoot/gate/pair flag and decision timers; "
           "kept gain/settle/state/safety\n");
}

/* A7b: a carried FAULT is sticky regardless of the decision's recovery; only
 * fault_step leaves it. q=10 with meter/PCS healthy ramps 10 -> 5 and
 * dispatches it. */
static void test_fault_sticky_ramp(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_FAULT;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_last_cmd = 10.0;
    f.in.pf = 0.95;
    iems_pf_core_state_t before = f.st;

    /* Premise from the decision module, not from the core output. */
    iems_pf_input_t din = {.now_ms = f.in.now_ms,
                           .p_kw = f.in.p_kw,
                           .q_kvar = f.in.q_kvar,
                           .pf = f.in.pf,
                           .meter_online = true};
    iems_pf_decision_t raw = iems_pf_evaluate(&CFG.decision, &before.decision, &din);
    assert_int_equal(raw.state, IEMS_PF_STATE_STANDBY);
    assert_int_equal(raw.reason, IEMS_PF_REASON_FAULT_RECOVERED);

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A7b", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_FAULT);
    assert_int_equal(d.reason, IEMS_PF_REASON_FAULT_RECOVERED);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_INACTIVE);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 1);
    assert_near(d.q_target_kvar, 5.0, "ramp q_target");
    assert_near(d.q_cmd_model, 5.0, "ramp q_cmd_model");
    assert_near(d.q_last_cmd, 5.0, "ramp q_last_cmd");
    assert_near(f.out[0].pct, 10.0, "ramp dispatch pct");
    assert_near(f.out[0].actual_q, 5.0, "ramp dispatch actual_q");
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_FAULT);
    assert_near(f.st.cycle.q_cmd_model, 5.0, "committed ramp command");
}

/* A5 (PF-fix-A rule 5): every dispatch publishes the model command, even when
 * the delivery estimate q_last_cmd differs. Low-P ramp 20 -> 10 through one
 * 50 kVA unit: pct 20, actual 10; gain 1.5 -> q_last 15. */
static void test_q_target_dispatch_model_command(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.q_cmd_model = 20.0;
    f.st.cycle.q_last_cmd = 30.0;
    f.st.cycle.gain.plant_gain_id = 1.5;
    f.st.cycle.gain.gain_ever_id = true;
    f.in.p_kw = 1.0;
    f.in.q_kvar = 0.0;
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A5-dispatch", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 1);
    assert_near(d.q_target_kvar, 10.0, "q_target is the model command");
    assert_near(d.q_cmd_model, 10.0, "model command");
    assert_near(d.q_last_cmd, 15.0, "delivery estimate 10*1.5");
    assert_near(f.out[0].pct, 20.0, "alloc pct");
    assert_near(f.out[0].actual_q, 10.0, "alloc actual_q");
}

/* A5 hold: a gate HOLD publishes the model command, not q_last_cmd. */
static void test_q_target_hold_model_command(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_last_cmd = 15.0;
    f.st.cycle.gain.plant_gain_id = 1.5;
    f.st.cycle.gain.gain_ever_id = true;
    f.st.cycle.gain.have_prev = true;
    f.st.cycle.gate.hold_since_s = 100;
    f.in.now_ms = 101000;
    f.in.now_s = 102; /* 102 - 100 = 2 s < 3 s gate window */
    f.in.q_kvar = 0.0;
    f.in.pf = 0.99;
    iems_pf_core_cfg_t cfg = CFG;
    cfg.cycle.gate.hold_s = 3; /* the base fixture disables the gate */
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &cfg, &f.in);
    note_step("A5-hold", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_RUNNING);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_HOLD);
    assert_false(d.committed);
    assert_near(d.q_target_kvar, 10.0, "HOLD publishes the model command");
    assert_near(d.q_cmd_model, 10.0, "model command");
    assert_near(d.q_last_cmd, 15.0, "delivery estimate kept");
}

/* A5 fault: the entry tick publishes the held model command; the next tick
 * ramps 10 -> 5 and publishes the ramp command. */
static void test_q_target_fault_entry_model_command(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_last_cmd = 15.0;
    f.st.cycle.gain.plant_gain_id = 1.5;
    f.st.cycle.gain.gain_ever_id = true;
    f.in.pf = 1.2; /* decision FAULT/PF_OUT_OF_RANGE */
    iems_pf_core_state_t before = f.st;

    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A5-fault-entry", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_FAULT);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 10.0, "FAULT entry publishes the held model command");
    assert_near(d.q_cmd_model, 10.0, "model command kept");
    assert_near(d.q_last_cmd, 15.0, "delivery estimate kept");

    f.in.now_ms = 2000;
    f.in.now_s = 2;
    f.in.pf = 0.95; /* measured value back in range; stickiness stays FAULT */
    before = f.st;
    d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A5-fault-ramp", &before, &d);

    assert_int_equal(d.status, IEMS_PF_STATE_FAULT);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 1);
    assert_near(d.q_target_kvar, 5.0, "ramp publishes the halved model command");
    assert_near(d.q_cmd_model, 5.0, "ramped model command");
    assert_near(d.q_last_cmd, 7.5, "ramped delivery estimate 5*1.5");
    assert_near(f.out[0].pct, 10.0, "ramp alloc pct");
    assert_near(f.out[0].actual_q, 5.0, "ramp alloc actual_q");
}

static void assert_bad_config_rollback(fix_t *f, const iems_pf_core_cfg_t *cfg, const char *what) {
    iems_pf_core_state_t before = f->st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f->st, cfg, &f->in);
    note_step(what, &before, &d);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_BAD_CONFIG);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_q_zero(&d);
    assert_true(state_bytes_eq(&f->st, &before));
    assert_true(state_bytes_eq(&d.next_state, &before));
}

/* A9: every BAD_CONFIG path restores the whole input state. */
static void test_bad_config_rollback(void **state) {
    (void)state;
    fix_t f;

    /* a. entry to RUNNING without units */
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.in.units = NULL;
    f.in.out_units = NULL;
    assert_bad_config_rollback(&f, &CFG, "A9-units-running");

    /* b. non-finite measurement */
    fixture_init(&f);
    f.in.p_kw = NAN;
    assert_bad_config_rollback(&f, &CFG, "A9-nan");

    /* c. now_s == 0 */
    fixture_init(&f);
    f.in.now_s = 0;
    assert_bad_config_rollback(&f, &CFG, "A9-now_s");

    /* d. FAULT tick without units */
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_FAULT;
    f.in.meter_online = false;
    f.in.units = NULL;
    f.in.out_units = NULL;
    assert_bad_config_rollback(&f, &CFG, "A9-units-fault");

    /* e. unit count above the fixed capacity */
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.in.unit_count = MAX_UNITS + 1;
    assert_bad_config_rollback(&f, &CFG, "A9-count-high");

    /* f. empty unit array */
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.in.unit_count = 0;
    assert_bad_config_rollback(&f, &CFG, "A9-count-zero");

    /* g. cycle-level BAD_CONFIG (safety hold window > 30) rolls back too */
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    iems_pf_core_cfg_t bad_hold = CFG;
    bad_hold.cycle.gate.hold_s = 31;
    assert_bad_config_rollback(&f, &bad_hold, "A9-cycle-bad-config");

    /* h. STANDBY LOW_POWER ramp without a unit array */
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.q_cmd_model = 5.0;
    f.st.cycle.q_last_cmd = 5.0;
    f.in.p_kw = 1.0;
    f.in.q_kvar = 0.0;
    f.in.units = NULL;
    f.in.out_units = NULL;
    assert_bad_config_rollback(&f, &CFG, "A9-low-p-units");
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;

static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

static uint32_t rng_u32(void) {
    return (uint32_t)(rng_next() >> 32);
}

static double rng_range(double lo, double hi) {
    return lo + (hi - lo) * ((double)(rng_next() >> 11) / (double)(1ull << 53));
}

static int count_violation(int iter, const char *what) {
    if (iter < 5) printf("    iter %d: %s\n", iter, what);
    return 1;
}

/* Invariants checked on every property tick; returns the violation count. */
static int check_invariants(int iter, const fix_t *before, const iems_pf_core_decision_t *d,
                            const fix_t *after) {
    int bad = 0;
    if (!isfinite(d->q_target_kvar) || !isfinite(d->q_cmd_model) || !isfinite(d->q_last_cmd)) {
        bad += count_violation(iter, "non-finite q output");
    }
    if (d->verdict == IEMS_PF_CYCLE_BAD_CONFIG) {
        if (!state_bytes_eq(&d->next_state, &before->st))
            bad += count_violation(iter, "BAD_CONFIG next_state != input state");
        if (!state_bytes_eq(&after->st, &before->st))
            bad += count_violation(iter, "BAD_CONFIG mutated *st");
        if (d->committed || d->out_count != 0)
            bad += count_violation(iter, "BAD_CONFIG committed or dispatched");
        if (d->q_target_kvar != 0.0 || d->q_cmd_model != 0.0 || d->q_last_cmd != 0.0)
            bad += count_violation(iter, "BAD_CONFIG not zero q");
        return bad;
    }

    if (!state_bytes_eq(&d->next_state, &after->st))
        bad += count_violation(iter, "next_state != carried state");
    if (d->status != d->next_state.decision.state)
        bad += count_violation(iter, "status != next decision state");
    /* Rule 3: armed lives only in a STANDBY next_state, and an armed tick
     * never commits. */
    if (d->next_state.decision.standby_settle_ms != 0 &&
        d->next_state.decision.state != IEMS_PF_STATE_STANDBY)
        bad += count_violation(iter, "armed outside STANDBY");
    if (before->st.decision.standby_settle_ms != 0 &&
        d->next_state.decision.standby_settle_ms != 0 &&
        (d->committed || d->out_count != 0))
        bad += count_violation(iter, "armed tick committed");
    if (d->reason == IEMS_PF_REASON_OVERSHOOT_STANDBY &&
        (d->status != IEMS_PF_STATE_STANDBY || d->verdict != IEMS_PF_CYCLE_STANDBY ||
         d->next_state.decision.timer != 0 ||
         d->next_state.decision.standby_settle_ms !=
             (before->in.now_ms == UINT64_MAX ? UINT64_MAX : before->in.now_ms + 1u)))
        bad += count_violation(iter, "overshoot exit arms the wrong stamp");
    /* Rule 5: the published Q is always the model command. */
    if (d->q_target_kvar != d->q_cmd_model)
        bad += count_violation(iter, "q_target != model command");

    if (before->st.decision.state == IEMS_PF_STATE_FAULT && d->status == IEMS_PF_STATE_RUNNING)
        bad += count_violation(iter, "FAULT stickiness broken");
    if (before->st.decision.state != IEMS_PF_STATE_FAULT && d->status == IEMS_PF_STATE_FAULT &&
        (d->committed || d->out_count != 0 ||
         d->q_target_kvar != before->st.cycle.q_cmd_model ||
         d->q_cmd_model != before->st.cycle.q_cmd_model ||
         d->q_last_cmd != before->st.cycle.q_last_cmd))
        bad += count_violation(iter, "FAULT entry ramped or dispatched");

    bool dispatched = d->verdict == IEMS_PF_CYCLE_DISPATCH || d->verdict == IEMS_PF_CYCLE_BACKOFF;
    if (dispatched) {
        if (d->status != IEMS_PF_STATE_RUNNING || !d->committed ||
            d->out_count != before->in.unit_count)
            bad += count_violation(iter, "DISPATCH/BACKOFF status/commit/out_count");
        if (d->q_target_kvar != d->q_cmd_model)
            bad += count_violation(iter, "DISPATCH/BACKOFF q_target != q_cmd_model");
    }
    if (d->status == IEMS_PF_STATE_RUNNING && d->committed && !dispatched)
        bad += count_violation(iter, "RUNNING commit without DISPATCH/BACKOFF");
    if (d->status == IEMS_PF_STATE_RUNNING && !d->committed &&
        !(d->verdict == IEMS_PF_CYCLE_HOLD || d->verdict == IEMS_PF_CYCLE_WAIT ||
          d->verdict == IEMS_PF_CYCLE_NO_DISPATCH))
        bad += count_violation(iter, "RUNNING non-commit verdict");
    if (d->status == IEMS_PF_STATE_DISABLED) {
        if (d->out_count != 0 || d->verdict != IEMS_PF_CYCLE_INACTIVE)
            bad += count_violation(iter, "DISABLED dispatched");
        if (d->q_target_kvar != 0.0) bad += count_violation(iter, "DISABLED target not zero");
        /* Rule 3: the carried model command is cleared on every DISABLED path. */
        if (d->q_cmd_model != 0.0 || d->q_last_cmd != 0.0 ||
            after->st.cycle.q_cmd_model != 0.0 || after->st.cycle.q_last_cmd != 0.0)
            bad += count_violation(iter, "DISABLED did not clear feedback");
    }
    if (d->status == IEMS_PF_STATE_STANDBY) {
        /* INACTIVE holds; the overshoot (or gate) exit from RUNNING reports the
         * cycle's STANDBY verdict on that one tick. */
        bool running_exit = before->st.decision.state == IEMS_PF_STATE_RUNNING &&
                            d->verdict == IEMS_PF_CYCLE_STANDBY;
        if (d->verdict != IEMS_PF_CYCLE_INACTIVE && !running_exit)
            bad += count_violation(iter, "STANDBY verdict not INACTIVE");
        if (!d->committed) {
            /* Hold, including a failed low-P ramp: publish the model command. */
            if (d->out_count != 0) bad += count_violation(iter, "STANDBY hold dispatched");
            if (d->q_target_kvar != before->st.cycle.q_cmd_model)
                bad += count_violation(iter, "STANDBY hold target != model command");
            if (d->q_cmd_model != before->st.cycle.q_cmd_model ||
                d->q_last_cmd != before->st.cycle.q_last_cmd)
                bad += count_violation(iter, "STANDBY hold overwrote feedback");
        } else if (d->out_count == 0) {
            /* LOW_POWER zero branch or the FAULT recovery zero branch. */
            if (d->q_target_kvar != 0.0 || d->q_cmd_model != 0.0 || d->q_last_cmd != 0.0)
                bad += count_violation(iter, "STANDBY zero commit not zero");
        } else {
            /* The LOW_POWER safe ramp is the one STANDBY dispatch. */
            if (d->out_count != before->in.unit_count || d->q_target_kvar != d->q_cmd_model)
                bad += count_violation(iter, "STANDBY ramp dispatch mismatch");
        }
    }
    if (d->status == IEMS_PF_STATE_FAULT) {
        if (d->verdict != IEMS_PF_CYCLE_INACTIVE)
            bad += count_violation(iter, "FAULT verdict not INACTIVE");
        if (!d->committed) {
            if (d->out_count != 0) bad += count_violation(iter, "FAULT failure dispatched");
            /* The cycle FAULT and a fault-step dispatch failure both publish
             * the held model command. */
            if (d->q_target_kvar != before->st.cycle.q_cmd_model)
                bad += count_violation(iter, "FAULT failure target");
            if (d->q_cmd_model != before->st.cycle.q_cmd_model ||
                d->q_last_cmd != before->st.cycle.q_last_cmd)
                bad += count_violation(iter, "FAULT failure overwrote feedback");
        } else if (d->out_count == 0) {
            if (d->q_target_kvar != 0.0 || d->q_cmd_model != 0.0 || d->q_last_cmd != 0.0)
                bad += count_violation(iter, "FAULT zero commit not zero");
        } else {
            if (d->out_count != before->in.unit_count || d->q_target_kvar != d->q_cmd_model)
                bad += count_violation(iter, "FAULT ramp dispatch mismatch");
        }
    }
    if (d->out_count != 0 && d->status != IEMS_PF_STATE_RUNNING &&
        d->status != IEMS_PF_STATE_FAULT && d->status != IEMS_PF_STATE_STANDBY)
        bad += count_violation(iter, "dispatch outside RUNNING/FAULT/STANDBY");
    if (d->out_count != 0 && d->out_count != before->in.unit_count)
        bad += count_violation(iter, "out_count != unit_count");
    return bad;
}

/* A10: 10k random ticks; every transition/commit/out_count/rollback invariant
 * holds, and the same state/cfg/input replays identically. */
static void test_property_10k(void **state) {
    (void)state;
    int violations = 0;
    unsigned status_count[4] = {0, 0, 0, 0};
    unsigned bad_config = 0;
    unsigned fault_dispatch = 0;
    unsigned committed_count = 0;

    for (int iter = 0; iter < 10000; iter++) {
        fix_t f;
        fixture_init(&f);
        iems_pf_core_cfg_t cfg = CFG;

        cfg.decision.en_pf_ctrl = (rng_u32() % 4 == 0) ? 0 : 1;
        cfg.decision.reactive_mode = (rng_u32() % 6 == 0) ? 0 : 1;
        static const double targets[4] = {0.97, -0.97, 0.9, 1.2};
        cfg.decision.pf_target = targets[rng_u32() % 4];
        cfg.decision.start_delay_s = (int)(rng_u32() % 3);
        cfg.cycle.gate.hold_s = (rng_u32() % 5 == 0) ? 31 : rng_u32() % 3;
        cfg.cycle.safety.pf_target = cfg.decision.pf_target;

        f.st.decision.state = (rng_u32() % 20 == 0) ? (iems_pf_status_t)(rng_u32() % 7)
                                                    : (iems_pf_status_t)(rng_u32() % 4);
        f.st.decision.timer = (rng_u32() % 3 == 0) ? 0 : (uint64_t)rng_u32();
        f.st.decision.standby_settle_ms = (rng_u32() % 3 == 0) ? 0 : (uint64_t)rng_u32();
        f.st.decision.q_last = rng_range(-50.0, 50.0);
        f.st.decision.last_ts = rng_u32();
        f.st.cycle.gain.plant_gain_id = rng_range(0.5, 2.0);
        f.st.cycle.gain.gain_ever_id = rng_u32() % 2;
        f.st.cycle.gain.still_count = rng_u32() % 4;
        f.st.cycle.gain.prev_q = rng_range(-50.0, 50.0);
        f.st.cycle.gain.have_prev = rng_u32() % 2;
        f.st.cycle.safety.noresp_count = rng_u32() % 5;
        f.st.cycle.overshoot.cross_count = rng_u32() % 3;
        f.st.cycle.overshoot.q_need_prev = rng_range(-10.0, 10.0);
        f.st.cycle.gate.hold_since_s = (rng_u32() % 3 == 0) ? 0 : 1 + rng_u32() % 50;
        f.st.cycle.gate.settle_since_s = (rng_u32() % 3 == 0) ? 0 : 1 + rng_u32() % 50;
        f.st.cycle.q_cmd_model = rng_range(-20.0, 20.0);
        f.st.cycle.q_last_cmd = rng_range(-20.0, 20.0);
        f.st.cycle.q_cmd_model_prev = rng_range(-20.0, 20.0);
        f.st.cycle.q_pcc_prev_eval = rng_range(-50.0, 50.0);
        f.st.cycle.q_load_estimate = rng_range(-50.0, 50.0);
        f.st.cycle.gain_id_ready = rng_u32() % 2;
        f.st.cycle.skip_overshoot = rng_u32() % 2;

        f.in.now_ms = rng_u32();
        f.in.now_s = (rng_u32() % 50 == 0) ? 0 : 1 + rng_u32() % 1000;
        f.in.p_kw = (rng_u32() % 20 == 0) ? 1.0 : rng_range(-200.0, 200.0);
        f.in.q_kvar = rng_range(-100.0, 100.0);
        f.in.pf = rng_range(-1.05, 1.05);
        f.in.meter_online = rng_u32() % 8 != 0;
        f.in.pcs_online = rng_u32() % 2;
        f.in.q_avail_kvar = (rng_u32() % 40 == 0) ? NAN : rng_range(0.0, 200.0);
        f.in.unit_count = 1 + rng_u32() % 3;
        for (size_t u = 0; u < f.in.unit_count; u++) {
            f.units[u].weight = rng_range(-1.0, 2.0);
            f.units[u].p_max_kw = rng_range(0.0, 80.0);
            f.units[u].p_cur_kw = rng_range(0.0, 80.0);
            f.units[u].eligible = rng_u32() % 6 != 0;
            f.units[u].failed = rng_u32() % 5 == 0;
        }
        if (rng_u32() % 10 == 0) {
            f.in.units = NULL;
            f.in.unit_count = 0;
        }
        if (rng_u32() % 10 == 0) f.in.out_units = NULL;

        fix_t before = f;
        iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &cfg, &f.in);
        violations += check_invariants(iter, &before, &d, &f);

        /* Determinism: the same input on a copy gives the same bytes. */
        bool had_units = before.in.units != NULL;
        bool had_out = before.in.out_units != NULL;
        fix_t replay = before;
        replay.in.units = had_units ? replay.units : NULL;
        replay.in.out_units = had_out ? replay.out : NULL;
        for (size_t u = 0; u < MAX_UNITS; u++) {
            replay.out[u].pct = OUT_PCT_SENTINEL;
            replay.out[u].actual_q = OUT_Q_SENTINEL;
        }
        iems_pf_core_decision_t d2 = iems_pf_core_step(&replay.st, &cfg, &replay.in);
        if (!decision_bytes_eq(&d, &d2) || !state_bytes_eq(&f.st, &replay.st) ||
            !out_array_bytes_eq(f.out, replay.out, MAX_UNITS)) {
            violations += count_violation(iter, "replay produced different bytes");
        }

        if (d.verdict == IEMS_PF_CYCLE_BAD_CONFIG) {
            bad_config++;
        } else {
            status_count[d.status]++;
            if (d.status == IEMS_PF_STATE_FAULT && d.out_count != 0) fault_dispatch++;
            if (d.committed) committed_count++;
        }
    }

    printf(
        "[A10] property 10k: DISABLED=%u STANDBY=%u RUNNING=%u FAULT=%u"
        " BAD_CONFIG=%u fault_dispatch=%u committed=%u counterexamples=%d\n",
        status_count[0], status_count[1], status_count[2], status_count[3], bad_config,
        fault_dispatch, committed_count, violations);
    assert_int_equal(violations, 0);
    for (int i = 0; i < 4; i++) assert_true(status_count[i] > 0);
    assert_true(bad_config > 0);
    assert_true(fault_dispatch > 0);
    assert_true(committed_count > 0);
}

/* A1: an in-band over-compensated STANDBY tick enters RUNNING and the cycle
 * soft-backoffs 10 -> 7.5 through one 50 kVA unit (pct 15, actual 7.5); the
 * same input again backoffs 7.5*0.75 = 5.625, quantized to 11.3% -> 5.65. */
static void test_a1_over_compensated_backoff(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    iems_pf_core_cfg_t cfg = CFG;
    cfg.decision.start_delay_s = 2;
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.decision.q_last = 10.0;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_last_cmd = 10.0;
    f.st.cycle.gain.still_count = IEMS_PF_GAIN_SETTLE_N;
    f.st.cycle.gain.have_prev = true;
    f.st.cycle.gain.prev_q = 10.0;
    f.st.cycle.gain.plant_gain_id = 1.0;
    f.st.cycle.gain.gain_ever_id = true;
    f.in.p_kw = 100.0;
    f.in.q_kvar = 10.0;
    f.in.pf = 0.99503719;
    f.units[0].p_max_kw = 50.0;

    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &cfg, &f.in);
    note_step("A1-over", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_RUNNING);
    assert_int_equal(d.reason, IEMS_PF_REASON_OVER_COMPENSATED);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_BACKOFF);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 1);
    assert_near(d.q_target_kvar, 7.5, "backoff q_target");
    assert_near(d.q_cmd_model, 7.5, "backoff model command");
    assert_near(d.q_last_cmd, 7.5, "backoff delivery estimate");
    assert_near(f.out[0].pct, 15.0, "backoff pct");
    assert_near(f.out[0].actual_q, 7.5, "backoff actual");
    assert_int_equal(d.next_state.decision.timer, 0);
    assert_int_equal(d.next_state.decision.standby_settle_ms, 0);

    before = f.st;
    d = iems_pf_core_step(&f.st, &cfg, &f.in);
    note_step("A1-over-again", &before, &d);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_BACKOFF);
    assert_near(d.q_cmd_model, 5.65, "second backoff after the 0.1 pct quantization");
    assert_near(f.out[0].pct, 11.3, "second backoff pct");

    /* Unsettled: the entry tick WAITs and holds 10 without dispatching. */
    fix_t g;
    fixture_init(&g);
    g.st.decision.state = IEMS_PF_STATE_STANDBY;
    g.st.decision.q_last = 10.0;
    g.st.cycle.q_cmd_model = 10.0;
    g.st.cycle.q_last_cmd = 10.0;
    g.in.p_kw = 100.0;
    g.in.q_kvar = 10.0;
    g.in.pf = 0.99503719;
    g.units[0].p_max_kw = 50.0;
    iems_pf_core_state_t gbefore = g.st;
    d = iems_pf_core_step(&g.st, &cfg, &g.in);
    note_step("A1-unsettled", &gbefore, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_RUNNING);
    assert_int_equal(d.reason, IEMS_PF_REASON_OVER_COMPENSATED);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_WAIT);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 10.0, "WAIT holds the model command");
}

/* A3: four STANDBY ticks advance the settle tracker once each, 0/1/2/3. */
static void test_a3_standby_settle_track(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.in.p_kw = 100.0;
    f.in.q_kvar = 20.0;
    f.in.pf = 0.98058;
    const uint32_t want[4] = {0u, 1u, 2u, 3u};

    for (int k = 0; k < 4; k++) {
        iems_pf_core_state_t before = f.st;
        iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
        note_step("A3", &before, &d);
        assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
        assert_int_equal(d.reason, IEMS_PF_REASON_IN_BAND);
        assert_false(d.committed);
        assert_int_equal(d.out_count, 0);
        assert_int_equal(d.next_state.cycle.gain.still_count, want[k]);
        assert_true(d.next_state.cycle.gain.have_prev);
        assert_near(d.next_state.cycle.gain.prev_q, 20.0, "settle prev_q");
        assert_int_equal(iems_pf_settled(&f.st.cycle.gain), k == 3);
    }
}

/* A4: a STANDBY tick identifies the gain when gain_id_ready; the pair and
 * q_load are not refreshed, so the second tick rejects with dq = 0. */
static void test_a4_standby_gain_update(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.gain_id_ready = true;
    f.st.cycle.q_cmd_model = 10.0;
    f.st.cycle.q_cmd_model_prev = 0.0;
    f.st.cycle.q_pcc_prev_eval = 0.0;
    f.st.cycle.gain.plant_gain_id = 1.0;
    f.st.cycle.gain.gain_ever_id = false;
    f.in.p_kw = 100.0;
    f.in.q_kvar = -9.0;
    f.in.pf = 0.98058;

    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A4-gain", &before, &d);
    assert_near(f.st.cycle.gain.plant_gain_id, 0.98, "0.2*0.9 + 0.8*1.0");
    assert_true(f.st.cycle.gain.gain_ever_id);
    assert_true(f.st.cycle.q_cmd_model_prev == 0.0);
    assert_true(f.st.cycle.q_pcc_prev_eval == 0.0);
    assert_true(f.st.cycle.q_load_estimate == 0.0);
    assert_true(f.st.cycle.gain.have_prev);
    assert_near(f.st.cycle.gain.prev_q, -9.0, "settle sample");
    assert_int_equal(f.st.cycle.gain.still_count, 0);

    /* dq = 0 rejects; the identified plant stays. */
    f.in.q_kvar = 0.0;
    d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A4-reject", &before, &d);
    assert_near(f.st.cycle.gain.plant_gain_id, 0.98, "reject keeps the plant");
    assert_true(f.st.cycle.gain.gain_ever_id);
    assert_true(f.st.cycle.q_cmd_model_prev == 0.0);
    assert_true(f.st.cycle.q_pcc_prev_eval == 0.0);

    /* gain_id_ready = false: settle only, no identification. */
    fix_t g;
    fixture_init(&g);
    g.st.decision.state = IEMS_PF_STATE_STANDBY;
    g.st.cycle.gain_id_ready = false;
    g.st.cycle.q_cmd_model = 10.0;
    g.in.p_kw = 100.0;
    g.in.q_kvar = -9.0;
    g.in.pf = 0.98058;
    d = iems_pf_core_step(&g.st, &CFG, &g.in);
    note_step("A4-not-ready", &g.st, &d);
    assert_near(g.st.cycle.gain.plant_gain_id, 1.0, "no update before pair ready");
    assert_false(g.st.cycle.gain.gain_ever_id);
}

/* A5: the second sign flip exits to STANDBY and arms the 5 s backoff. */
static void test_a5_overshoot_arms_standby(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.st.cycle.q_cmd_model = 0.0;
    f.st.cycle.q_last_cmd = 0.0;
    f.st.cycle.gain.still_count = IEMS_PF_GAIN_SETTLE_N;
    f.st.cycle.gain.have_prev = true;
    f.st.cycle.gain.prev_q = -40.0;
    f.st.cycle.overshoot = (iems_pf_overshoot_state_t){.cross_count = 1, .q_need_prev = 2.0};
    f.st.cycle.skip_overshoot = false;
    f.in.p_kw = 100.0;
    f.in.q_kvar = -40.0;
    f.in.pf = 0.9;

    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A5", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_OVERSHOOT_STANDBY);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_STANDBY);
    assert_false(d.committed);
    assert_int_equal(d.out_count, 0);
    assert_near(d.q_target_kvar, 0.0, "held model command");
    assert_int_equal(d.next_state.decision.state, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.next_state.decision.timer, 0);
    assert_int_equal(d.next_state.decision.standby_settle_ms, f.in.now_ms + 1u);
    assert_int_equal(f.st.cycle.overshoot.cross_count, 0u);
    assert_near(f.out[0].pct, OUT_PCT_SENTINEL, "overshoot does not dispatch");
}

/* A8(a): low P outranks the backoff; the armed stamp is cleared and the
 * carried model command ramps 7 -> 3.5. */
static void test_a8_low_power_clears_armed(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.decision.standby_settle_ms = 100001;
    f.st.cycle.q_cmd_model = 7.0;
    f.st.cycle.q_last_cmd = 7.0;
    f.in.p_kw = 1.0;
    f.in.q_kvar = 0.0;
    f.in.pf = 0.99;

    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A8-low-p", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_LOW_POWER);
    assert_true(d.committed);
    assert_int_equal(d.out_count, 1);
    assert_near(d.q_target_kvar, 3.5, "low-P ramp");
    assert_int_equal(d.next_state.decision.timer, 0);
    assert_int_equal(d.next_state.decision.standby_settle_ms, 0);
}

/* A9: reset clears both decision timers; the next out-of-band tick starts the
 * normal delay instead of the settle wait. */
static void test_a9_reset_clears_armed(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.decision.q_last = 5.0;
    f.st.decision.timer = 7;
    f.st.decision.standby_settle_ms = 100001;

    iems_pf_core_reset_command(&f.st);
    assert_int_equal(f.st.decision.state, IEMS_PF_STATE_STANDBY);
    assert_near(f.st.decision.q_last, 5.0, "state q_last kept");
    assert_int_equal(f.st.decision.timer, 0);
    assert_int_equal(f.st.decision.standby_settle_ms, 0);

    iems_pf_core_cfg_t cfg = CFG;
    cfg.decision.start_delay_s = 2;
    f.in.p_kw = 100.0;
    f.in.q_kvar = 40.0;
    f.in.pf = 0.93;
    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &cfg, &f.in);
    note_step("A9-next", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_WAITING_START);
    assert_int_equal(d.next_state.decision.timer, f.in.now_ms + 1u);
    assert_int_equal(d.next_state.decision.standby_settle_ms, 0);
}

/* A10: the migration tick samples settle exactly once in the cycle
 * (2 -> 3), never twice in core + cycle (would be 4). */
static void test_a10_migration_samples_once(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    f.st.decision.state = IEMS_PF_STATE_STANDBY;
    f.st.cycle.gain.have_prev = true;
    f.st.cycle.gain.prev_q = 9.9;
    f.st.cycle.gain.still_count = 2;
    f.in.p_kw = 100.0;
    f.in.q_kvar = 10.0;
    f.in.pf = 0.99503719;

    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &CFG, &f.in);
    note_step("A10", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_RUNNING);
    assert_int_equal(d.reason, IEMS_PF_REASON_OVER_COMPENSATED);
    assert_int_equal(d.next_state.cycle.gain.still_count, 3);
    assert_true(iems_pf_settled(&f.st.cycle.gain));
}

/* A11: the gate's normal convergence exit does not arm the backoff; the next
 * out-of-band tick uses the start delay. */
static void test_a11_convergence_not_armed(void **state) {
    (void)state;
    fix_t f;
    fixture_init(&f);
    iems_pf_core_cfg_t cfg = CFG;
    cfg.decision.start_delay_s = 2;
    f.st.decision.state = IEMS_PF_STATE_RUNNING;
    f.st.cycle.q_cmd_model = 20.0;
    f.st.cycle.q_last_cmd = 20.0;
    f.st.cycle.gain.plant_gain_id = 1.0;
    f.st.cycle.gain.gain_ever_id = true;
    f.st.cycle.gain.still_count = IEMS_PF_GAIN_SETTLE_N;
    f.st.cycle.gain.have_prev = true;
    f.st.cycle.gain.prev_q = 20.0;
    f.in.p_kw = 100.0;
    f.in.q_kvar = 20.0;
    f.in.pf = 0.98058;

    iems_pf_core_state_t before = f.st;
    iems_pf_core_decision_t d = iems_pf_core_step(&f.st, &cfg, &f.in);
    note_step("A11-exit", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_IN_BAND);
    assert_int_equal(d.verdict, IEMS_PF_CYCLE_STANDBY);
    assert_int_equal(d.next_state.decision.timer, 0);
    assert_int_equal(d.next_state.decision.standby_settle_ms, 0);
    assert_near(d.q_target_kvar, 20.0, "held model command");

    f.in.now_ms = 2000;
    f.in.now_s = 2;
    f.in.q_kvar = 40.0;
    f.in.pf = 0.93;
    before = f.st;
    d = iems_pf_core_step(&f.st, &cfg, &f.in);
    note_step("A11-next", &before, &d);
    assert_int_equal(d.status, IEMS_PF_STATE_STANDBY);
    assert_int_equal(d.reason, IEMS_PF_REASON_WAITING_START);
    assert_int_equal(d.next_state.decision.timer, 2001);
    assert_int_equal(d.next_state.decision.standby_settle_ms, 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_disabled),
        cmocka_unit_test(test_standby_hold),
        cmocka_unit_test(test_enable_standby_holds_command),
        cmocka_unit_test(test_enter_running_on_enter),
        cmocka_unit_test(test_enter_running_dispatch),
        cmocka_unit_test(test_in_band_ignored),
        cmocka_unit_test(test_low_power_exit),
        cmocka_unit_test(test_low_power_ramp_sequence),
        cmocka_unit_test(test_fault_entry_tick),
        cmocka_unit_test(test_fault_zero_branch),
        cmocka_unit_test(test_fault_sticky_ramp),
        cmocka_unit_test(test_fault_recovered),
        cmocka_unit_test(test_q_target_dispatch_model_command),
        cmocka_unit_test(test_q_target_hold_model_command),
        cmocka_unit_test(test_q_target_fault_entry_model_command),
        cmocka_unit_test(test_meter_fault),
        cmocka_unit_test(test_core_reset_command),
        cmocka_unit_test(test_bad_config_rollback),
        cmocka_unit_test(test_property_10k),
        cmocka_unit_test(test_a1_over_compensated_backoff),
        cmocka_unit_test(test_a3_standby_settle_track),
        cmocka_unit_test(test_a4_standby_gain_update),
        cmocka_unit_test(test_a5_overshoot_arms_standby),
        cmocka_unit_test(test_a8_low_power_clears_armed),
        cmocka_unit_test(test_a9_reset_clears_armed),
        cmocka_unit_test(test_a10_migration_samples_once),
        cmocka_unit_test(test_a11_convergence_not_armed),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
