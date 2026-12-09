/**
 * @file test_iems_pf_strategy.c
 * @brief Behavior tests for the PF strategy-port adapter (P5-03b c6).
 *
 * Expected values come from the ticket five-column spec
 * (/home/edge/migration/p5-03b-c6-pf-strategy-2026-11-28.md), the core and
 * sub-module contracts, and v3 strategy_pf_ctrl.c:582-930, never from a run
 * of the implementation. The A2/A3/A4/A5 arithmetic is repeated in verify.md.
 *
 * Each case prints the enabled flag, the core state, the port result/reason,
 * the Q target and whether the per-PCS out array was written.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_pf_strategy.h"
#include "iems_strategy_group.h"

#define NEAR 1e-9
#define OUT_PCT_SENTINEL 777.0
#define OUT_Q_SENTINEL 888.0
#define MAX_UNITS 2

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

static int output_bytes_eq(const iems_strategy_output_t *a, const iems_strategy_output_t *b) {
    iems_strategy_output_t ca = *a, cb = *b;
    TEST_CLEAR_PADDING(&ca);
    TEST_CLEAR_PADDING(&cb);
    return memcmp(&ca, &cb, sizeof ca) == 0;
}

static int ctx_bytes_eq(const iems_pf_strategy_ctx_t *a, const iems_pf_strategy_ctx_t *b) {
    iems_pf_strategy_ctx_t ca = *a, cb = *b;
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

typedef struct {
    iems_pf_strategy_ctx_t ctx;
    iems_pf_alloc_unit_t units[MAX_UNITS];
    iems_pf_alloc_out_t out[MAX_UNITS];
    iems_strategy_config_t cfg;
    iems_strategy_input_t in;
} fix_t;

static const char *state_name(iems_pf_status_t s) {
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

static const char *result_name(iems_strategy_result_t r) {
    switch (r) {
        case IEMS_STRAT_OK:
            return "OK";
        case IEMS_STRAT_IDLE:
            return "IDLE";
        case IEMS_STRAT_STALE:
            return "STALE";
        case IEMS_STRAT_BAD_CONFIG:
            return "BAD_CONFIG";
        case IEMS_STRAT_INPUT_FAULT:
            return "INPUT_FAULT";
        case IEMS_STRAT_INTERNAL_FAULT:
            return "INTERNAL_FAULT";
    }
    return "?";
}

static void fix_init(fix_t *f) {
    memset(f, 0, sizeof *f);
    f->ctx.enabled = true;
    f->ctx.q_avail_kvar = 50.0;
    f->ctx.units = f->units;
    f->ctx.unit_count = 1;
    f->ctx.out_units = f->out;
    f->units[0] = (iems_pf_alloc_unit_t){
        .weight = 1.0,
        .p_max_kw = 100.0,
        .p_cur_kw = 0.0,
        .eligible = true,
        .failed = false,
    };
    f->cfg.u.pf.pf_target = 0.97;
    f->cfg.u.pf.deadband = 0.02;
    f->cfg.u.pf.p_min_kw = 2.5;
    f->cfg.u.pf.cycle_s = 2;
    f->cfg.u.pf.start_delay_s = 2;
    f->cfg.u.pf.hold_s = 3;
    f->cfg.u.pf.reactive_mode = 1;
    f->in.clock.ts_ms = 10000;
    f->in.grid = (iems_grid_sample_t){
        .p_kw = 100.0,
        .q_kvar = 30.0,
        .s_kva = 104.4,
        .pf = 0.9,
        .online = 1,
    };
    f->in.system.all_online = 1;
    f->in.system.any_pcs_online = 1;
    f->in.cfg = &f->cfg;
    f->in.auto_mode = true;
}

static void prewarm_standby(fix_t *f, double q_last) {
    f->ctx.core.decision.state = IEMS_PF_STATE_STANDBY;
    f->ctx.core.cycle.gain = iems_pf_gain_state_init();
    f->ctx.core.cycle.q_last_cmd = q_last;
}

static void prewarm_running(fix_t *f, double q_cmd, double q_last, double q_pcc_prev,
                            uint64_t hold_since_s, bool gain_identified) {
    prewarm_standby(f, q_last);
    f->ctx.core.decision.state = IEMS_PF_STATE_RUNNING;
    if (gain_identified) {
        f->ctx.core.cycle.gain.plant_gain_id = 1.0;
        f->ctx.core.cycle.gain.gain_ever_id = true;
        f->ctx.core.cycle.gain.still_count = IEMS_PF_GAIN_SETTLE_N;
        f->ctx.core.cycle.gain.have_prev = true;
        f->ctx.core.cycle.gain.prev_q = q_pcc_prev;
    }
    f->ctx.core.cycle.q_cmd_model = q_cmd;
    f->ctx.core.cycle.q_last_cmd = q_last;
    f->ctx.core.cycle.q_cmd_model_prev = q_cmd;
    f->ctx.core.cycle.q_pcc_prev_eval = q_pcc_prev;
    f->ctx.core.cycle.gain_id_ready = true;
    f->ctx.core.cycle.skip_overshoot = true;
    f->ctx.core.cycle.gate.hold_since_s = hold_since_s;
}

/* One raw tick: paces exactly as the adapter sees the ctx. */
static iems_strategy_result_t step_once(fix_t *f, iems_strategy_output_t *out) {
    for (size_t i = 0; i < MAX_UNITS; i++) {
        f->out[i] = (iems_pf_alloc_out_t){.pct = OUT_PCT_SENTINEL, .actual_q = OUT_Q_SENTINEL};
    }
    memset(out, 0, sizeof *out);
    const iems_strategy_t *s = iems_pf_strategy(&f->ctx);
    return s->ops->step(s->self, &f->in, out);
}

/* Legacy cases keep their "every tick advances" intent: !stepped forces the
 * adapter to run the core. Pacing itself is covered by test_a2_pacing. */
static iems_strategy_result_t run(fix_t *f, iems_strategy_output_t *out) {
    f->ctx.stepped = false;
    return step_once(f, out);
}

static bool dispatched(const fix_t *f) {
    for (size_t i = 0; i < MAX_UNITS; i++) {
        if (f->out[i].pct != OUT_PCT_SENTINEL) return true;
    }
    return false;
}

static void report(const char *tag, const fix_t *f, const iems_strategy_output_t *out,
                   iems_strategy_result_t rc) {
    printf("[%s] enabled=%d core=%s result=%s reason=%s q=%.3f mask=0x%x ts=%llu dispatched=%d\n",
           tag, f->ctx.enabled ? 1 : 0, state_name(f->ctx.core.decision.state), result_name(rc),
           out->reason ? out->reason : "(none)", out->setpoints.pcs_q_kvar,
           out->setpoints.valid_mask, (unsigned long long)out->setpoints.ts_ms,
           dispatched(f) ? 1 : 0);
}

/* A6: no path may write a bit outside PCS_Q, and ts_ms follows the clock. */
static void assert_q_only(const iems_strategy_output_t *out, uint64_t ts_ms) {
    assert_int_equal(out->setpoints.valid_mask & ~(uint32_t)IEMS_STRAT_OUT_PCS_Q, 0);
    assert_true(out->setpoints.pcs_p_kw == 0.0);
    assert_true(out->setpoints.pv_limit_kw == 0.0);
    assert_true(out->setpoints.pf_target == 0.0);
    assert_true(out->setpoints.ev_limit_kw == 0.0);
    assert_true(out->setpoints.ts_ms == ts_ms);
}

static void test_a1_disabled_is_idle(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    f.ctx.enabled = false;
    prewarm_standby(&f, 22.0);
    f.ctx.core.cycle.q_cmd_model = 20.0;
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A1", &f, &out, rc);

    const iems_strategy_t *s = iems_pf_strategy(&f.ctx);
    assert_int_equal(s->kind, IEMS_STRAT_PF);
    assert_int_equal(s->role, IEMS_STRAT_ROLE_DECIDE);
    assert_int_equal(s->period_ms, 1000);
    assert_ptr_equal(s->self, &f.ctx);

    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.result, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_DISABLED);
    assert_true(f.ctx.core.cycle.q_cmd_model == 0.0);
    assert_true(f.ctx.core.cycle.q_last_cmd == 0.0);
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a2_standby_holds_model_command(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_standby(&f, 9.0);
    f.ctx.core.cycle.q_cmd_model = 5.0; /* model command; q_last is telemetry only */
    f.in.grid.p_kw = 10.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A2", &f, &out, rc);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 5.0) < NEAR);
    assert_string_equal(out.reason, "pf:standby");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_STANDBY);
    assert_false(dispatched(&f));
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a3_running_dispatches(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_running(&f, 0.0, 0.0, 0.0, 0, false);
    f.ctx.core.cycle.gain_id_ready = false;
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A3", &f, &out, rc);

    /* Hand calc in verify.md: target 24.7624, ff 5.2376, q_fb 1.5713, m 3.4045,
     * q_avail ramp 50*0.03 = 1.5; one 100 kVA unit -> 1.5. */
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 1.5) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_RUNNING);
    assert_true(dispatched(&f));
    assert_true(fabs(f.out[0].pct - 1.5) < NEAR);
    assert_true(fabs(f.out[0].actual_q - 1.5) < NEAR);
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a4_fault_entry_and_ramp(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    f.in.grid.online = 0; /* fresh DISABLED state -> FAULT entry, no ramp */
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A4-entry", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_string_equal(out.reason, "pf:fault");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_FAULT);
    assert_false(dispatched(&f));
    assert_q_only(&out, f.in.clock.ts_ms);

    fix_init(&f);
    f.ctx.core.decision.state = IEMS_PF_STATE_FAULT;
    f.ctx.core.cycle.gain = iems_pf_gain_state_init();
    f.ctx.core.cycle.q_cmd_model = 4.0;
    f.ctx.core.cycle.q_last_cmd = 4.0;
    f.in.grid.online = 0;
    rc = run(&f, &out);
    report("A4-ramp", &f, &out, rc);
    /* 4.0 halved by the fault ramp -> 2.0 dispatched through one unit. */
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 2.0) < NEAR);
    assert_string_equal(out.reason, "pf:fault");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_FAULT);
    assert_true(dispatched(&f));
    assert_true(fabs(f.out[0].pct - 2.0) < NEAR);
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a5_pf_target_selects_band(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_standby(&f, 0.0);
    f.in.grid.p_kw = 100.0;
    f.in.grid.q_kvar = 30.0;
    f.in.grid.pf = 0.9;
    f.cfg.u.pf.start_delay_s = 0;
    f.cfg.u.pf.pf_target = 0.8; /* qt = 75, q=30 is in band */
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A5-target-0.8", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    /* 0.9 > 0.8 + 0.02: the in-band over-compensation migration enters
     * RUNNING; the cycle holds Q=0 there (model 0, no dispatch delta). */
    assert_string_equal(out.reason, "pf:running");

    fix_init(&f);
    prewarm_standby(&f, 0.0);
    f.in.grid.p_kw = 100.0;
    f.in.grid.q_kvar = 30.0;
    f.in.grid.pf = 0.9;
    f.cfg.u.pf.start_delay_s = 0;
    f.cfg.u.pf.pf_target = 0.97; /* qt = 25.08, q=30 is out of band -> RUNNING */
    rc = run(&f, &out);
    report("A5-target-0.97", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 1.5) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a5_deadband_over_compensation(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 0.0, 0, true);
    f.in.clock.ts_ms = 101000;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.deadband = 0.02; /* 0.99 == 0.97 + 0.02, not over-compensated */
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A5-deadband-0.02", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR);
    assert_string_equal(out.reason, "pf:standby");

    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 0.0, 0, true);
    f.in.clock.ts_ms = 101000;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 1.0;
    f.cfg.u.pf.deadband = 0.021; /* 1.0 > 0.991 -> soft backoff 10*0.75 */
    iems_pf_state_t pre_state = f.ctx.core.decision;
    rc = run(&f, &out);
    report("A5-deadband-0.021", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 7.5) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_true(dispatched(&f));
    assert_q_only(&out, f.in.clock.ts_ms);
    /* The same carried RUNNING state now reports OVER_COMPENSATED, not
     * IN_BAND, from the decision layer. */
    iems_pf_input_t din = {
        .now_ms = f.in.clock.ts_ms,
        .p_kw = f.in.grid.p_kw,
        .q_kvar = f.in.grid.q_kvar,
        .pf = f.in.grid.pf,
        .meter_online = f.in.grid.online != 0,
    };
    iems_pf_decision_t raw = iems_pf_evaluate(&f.ctx.core_cfg.decision, &pre_state, &din);
    assert_int_equal(raw.state, IEMS_PF_STATE_RUNNING);
    assert_int_equal(raw.reason, IEMS_PF_REASON_OVER_COMPENSATED);
}

static void test_a5_p_min_low_power(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_standby(&f, 7.0);
    f.in.grid.p_kw = 1.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.p_min_kw = 2.5; /* |P|=1 < 2.5 -> LOW_POWER, zero the command */
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A5-pmin-2.5", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_string_equal(out.reason, "pf:standby");

    fix_init(&f);
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.p_kw = 1.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.p_min_kw = 0.5; /* |P|=1 >= 0.5 -> in band, hold model command */
    rc = run(&f, &out);
    report("A5-pmin-0.5", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 7.0) < NEAR);
    assert_string_equal(out.reason, "pf:standby");

    /* p_min <= 0 falls back to 2.5: |P|=1 is low power, so 7 ramps to 3.5. */
    fix_init(&f);
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.p_kw = 1.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.p_min_kw = 0.0;
    rc = run(&f, &out);
    report("A5-pmin-0", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 3.5) < NEAR);
    assert_string_equal(out.reason, "pf:standby");
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a5_hold_gate(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_running(&f, 10.0, 12.0, 30.0, 100, true);
    f.in.clock.ts_ms = 101000;
    f.cfg.u.pf.hold_s = 3; /* now_s 102 - 100 = 2 s < 3 s -> gate HOLD */
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A5-hold-3", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR); /* model command, not q_last 12 */
    assert_string_equal(out.reason, "pf:running");
    assert_false(dispatched(&f));

    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 30.0, 100, true);
    f.in.clock.ts_ms = 101000;
    f.cfg.u.pf.hold_s = 1; /* 2 s >= 1 s -> hold closes; m 16.809 ramps 10 -> 11.5 */
    rc = run(&f, &out);
    report("A5-hold-1", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 11.5) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_true(dispatched(&f));
    assert_q_only(&out, f.in.clock.ts_ms);
}

/* A1 (ticket PF-fix-A rule 1): out-of-range port cfg falls back to the v3
 * value before the core sees it. Scenarios distinguish the fallback from the
 * raw value; start_delay has no observable difference (the decision module
 * already falls back), so its derived core cfg is asserted. */
static void test_a1_cfg_fallbacks(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;
    iems_strategy_result_t rc;

    /* deadband 0.005 -> 0.02: 0.99 is not over-compensated after the fallback;
     * the raw 0.005 would soft-backoff 10 -> 7.5. */
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 0.0, 0, true);
    f.in.clock.ts_ms = 101000;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.deadband = 0.005;
    rc = run(&f, &out);
    report("A1-deadband-0.005", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR);
    assert_string_equal(out.reason, "pf:standby");

    /* deadband 0.5 -> 0.02: pf 1.0 is over-compensated only with the fallback. */
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 0.0, 0, true);
    f.in.clock.ts_ms = 101000;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 1.0;
    f.cfg.u.pf.deadband = 0.5;
    rc = run(&f, &out);
    report("A1-deadband-0.5", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 7.5) < NEAR);
    assert_string_equal(out.reason, "pf:running");

    /* hold 60 -> 3: the raw 60 is a safety BAD_CONFIG; the fallback holds. */
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 30.0, 100, true);
    f.in.clock.ts_ms = 101000;
    f.cfg.u.pf.hold_s = 60;
    rc = run(&f, &out);
    report("A1-hold-60", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_false(dispatched(&f));

    /* hold 0 -> 3: the raw 0 closes the hold gate and dispatches 11.5. */
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 30.0, 100, true);
    f.in.clock.ts_ms = 101000;
    f.cfg.u.pf.hold_s = 0;
    rc = run(&f, &out);
    report("A1-hold-0", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_false(dispatched(&f));

    /* p_min 0 -> 2.5: |P|=1 becomes low power, so 7 ramps to 3.5; the raw 0
     * would keep the in-band STANDBY hold at 7. */
    fix_init(&f);
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.p_kw = 1.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.p_min_kw = 0.0;
    rc = run(&f, &out);
    report("A1-pmin-0", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 3.5) < NEAR);
    assert_string_equal(out.reason, "pf:standby");

    /* start_delay: no behavior difference (the decision already falls back),
     * so assert the core cfg the adapter derived. */
    fix_init(&f);
    f.cfg.u.pf.start_delay_s = UINT32_MAX; /* (uint32_t)-1 on the unsigned port */
    rc = run(&f, &out);
    report("A1-start-delay-neg", &f, &out, rc);
    assert_int_equal(f.ctx.core_cfg.decision.start_delay_s, 2);

    fix_init(&f);
    f.cfg.u.pf.start_delay_s = 61;
    rc = run(&f, &out);
    report("A1-start-delay-61", &f, &out, rc);
    assert_int_equal(f.ctx.core_cfg.decision.start_delay_s, 2);
    assert_q_only(&out, f.in.clock.ts_ms);
}

/* A2 (rule 2): the adapter advances the core only once per cfg.cycle_s. */
static void test_a2_pacing(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;
    iems_strategy_result_t rc;

    /* cycle_s = 1: t=0 advances, 500/999 hold, 1000 advances. */
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 1;
    f.in.clock.ts_ms = 0;
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    rc = step_once(&f, &out);
    report("A2-t0", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:standby");
    assert_true(f.ctx.stepped);
    assert_true(f.ctx.last_step_ms == 0);

    for (size_t i = 0; i < 2; i++) {
        const uint64_t t = i == 0 ? 500 : 999;
        iems_pf_core_state_t core_before = f.ctx.core;
        f.in.clock.ts_ms = t;
        rc = step_once(&f, &out);
        report(i == 0 ? "A2-t500" : "A2-t999", &f, &out, rc);
        assert_int_equal(rc, IEMS_STRAT_OK);
        assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
        assert_true(fabs(out.setpoints.pcs_q_kvar - 7.0) < NEAR);
        assert_string_equal(out.reason, "pf:hold");
        assert_true(out.setpoints.ts_ms == t);
        assert_true(state_bytes_eq(&f.ctx.core, &core_before));
        assert_true(f.ctx.last_step_ms == 0);
        assert_false(dispatched(&f));
    }

    f.in.clock.ts_ms = 1000;
    iems_pf_core_state_t core_before = f.ctx.core;
    rc = step_once(&f, &out);
    report("A2-t1000", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:standby");
    assert_true(f.ctx.last_step_ms == 1000);
    assert_int_equal(f.ctx.core.decision.state, core_before.decision.state);

    /* cycle_s = 2: t=0 advances, 1500 holds, 2000 advances. */
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 2;
    f.in.clock.ts_ms = 0;
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    rc = step_once(&f, &out);
    assert_int_equal(rc, IEMS_STRAT_OK);
    f.in.clock.ts_ms = 1500;
    rc = step_once(&f, &out);
    report("A2-cycle2-t1500", &f, &out, rc);
    assert_string_equal(out.reason, "pf:hold");
    assert_true(f.ctx.last_step_ms == 0);
    f.in.clock.ts_ms = 2000;
    rc = step_once(&f, &out);
    report("A2-cycle2-t2000", &f, &out, rc);
    assert_string_equal(out.reason, "pf:standby");
    assert_true(f.ctx.last_step_ms == 2000);

    /* Clock rollback after an advance at 1000: t=500 does not advance. */
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 1;
    f.in.clock.ts_ms = 1000;
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    rc = step_once(&f, &out);
    assert_string_equal(out.reason, "pf:standby");
    iems_pf_core_state_t rollback_before = f.ctx.core;
    f.in.clock.ts_ms = 500;
    rc = step_once(&f, &out);
    report("A2-rollback", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:hold");
    assert_true(f.ctx.last_step_ms == 1000);
    assert_true(state_bytes_eq(&f.ctx.core, &rollback_before));

    /* cycle_s 0 -> 1 and 11 -> 1: t=1000 advances with the fallback. */
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 0;
    f.in.clock.ts_ms = 0;
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    rc = step_once(&f, &out);
    f.in.clock.ts_ms = 500;
    rc = step_once(&f, &out);
    report("A2-cycle0-t500", &f, &out, rc);
    assert_string_equal(out.reason, "pf:hold");
    f.in.clock.ts_ms = 1000;
    rc = step_once(&f, &out);
    report("A2-cycle0-t1000", &f, &out, rc);
    assert_string_equal(out.reason, "pf:standby");
    assert_true(f.ctx.last_step_ms == 1000);

    fix_init(&f);
    f.cfg.u.pf.cycle_s = 11;
    f.in.clock.ts_ms = 0;
    prewarm_standby(&f, 7.0);
    f.ctx.core.cycle.q_cmd_model = 7.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    rc = step_once(&f, &out);
    f.in.clock.ts_ms = 1000;
    rc = step_once(&f, &out);
    report("A2-cycle11-t1000", &f, &out, rc);
    assert_string_equal(out.reason, "pf:standby");
    assert_true(f.ctx.last_step_ms == 1000);

    /* A hold tick while the core is DISABLED is IDLE with no bits. */
    fix_init(&f);
    f.ctx.stepped = true;
    f.ctx.last_step_ms = 0;
    f.in.clock.ts_ms = 500;
    rc = step_once(&f, &out);
    report("A2-hold-disabled", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_q_only(&out, f.in.clock.ts_ms);
}

/* A3 (rule 3): disable and no-output ticks clear the model command, so a
 * re-enable starts from zero and cannot republish the stale Q. */
static void test_a3_disable_clears_model_command(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;
    iems_strategy_result_t rc;

    /* enabled=false after a RUNNING dispatch at 10. */
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 1;
    prewarm_running(&f, 10.0, 10.0, 0.0, 0, true);
    f.ctx.enabled = false;
    rc = run(&f, &out);
    report("A3-disabled", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_DISABLED);
    assert_true(f.ctx.core.cycle.q_cmd_model == 0.0);
    assert_true(f.ctx.core.cycle.q_last_cmd == 0.0);

    /* Re-enable: DISABLED -> STANDBY from zero, never the old 10. */
    f.ctx.enabled = true;
    f.in.clock.ts_ms = 11000;
    rc = run(&f, &out);
    report("A3-reenabled", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_string_equal(out.reason, "pf:standby");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_STANDBY);
    assert_false(dispatched(&f));

    /* auto_mode=false follows the same clearing path. */
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 0.0, 0, true);
    f.in.auto_mode = false;
    rc = run(&f, &out);
    report("A3-auto-off", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_DISABLED);
    assert_true(f.ctx.core.cycle.q_cmd_model == 0.0);
    assert_true(f.ctx.core.cycle.q_last_cmd == 0.0);

    f.in.auto_mode = true;
    f.in.clock.ts_ms = 11000;
    rc = run(&f, &out);
    report("A3-auto-on", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_string_equal(out.reason, "pf:standby");

    /* reactive_mode=0: the core DISABLED branch clears the carried command. */
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 0.0, 0, true);
    f.cfg.u.pf.reactive_mode = 0;
    rc = run(&f, &out);
    report("A3-reactive-0", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_DISABLED);
    assert_true(f.ctx.core.cycle.q_cmd_model == 0.0);
    assert_true(f.ctx.core.cycle.q_last_cmd == 0.0);
}

/* B1 (PF-fix-B 规则 1/A1): a runtime target change > 0.001 resets the command
 * state on the next core beat and publishes 0. A hold beat between the change
 * and that beat still publishes the old command; the next beat re-decides on
 * the new target. */
static void test_b1_target_reset(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;
    iems_strategy_result_t rc;

    fix_init(&f);
    f.cfg.u.pf.cycle_s = 2;
    f.cfg.u.pf.start_delay_s = 0;
    f.cfg.u.pf.pf_target = 0.97;
    f.in.grid.q_kvar = 40.0;
    f.in.grid.pf = 0.93;
    f.in.clock.ts_ms = 0;
    rc = step_once(&f, &out); /* first beat caches 0.97; first sight never resets */
    report("B1-cache", &f, &out, rc);
    assert_true(out.reason != NULL && strcmp(out.reason, "pf:target-reset") != 0);

    /* Re-prewarm the command state the reset must clear. */
    prewarm_running(&f, 10.0, 10.0, 30.0, 0, true);
    f.ctx.core.cycle.q_cmd_model_prev = 9.0;
    f.ctx.core.cycle.q_pcc_prev_eval = 30.0;
    f.ctx.core.cycle.q_load_estimate = 7.0;
    f.ctx.core.cycle.overshoot = (iems_pf_overshoot_state_t){.cross_count = 1, .q_need_prev = 5.0};
    f.ctx.core.cycle.safety.noresp_count = 3;
    f.cfg.u.pf.pf_target = 0.85;
    f.in.clock.ts_ms = 1000; /* cycle_s 2: a hold beat still publishes the old 10 */
    rc = step_once(&f, &out);
    report("B1-hold", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:hold");
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR);
    assert_true(f.ctx.core.cycle.q_cmd_model == 10.0);
    assert_true(f.ctx.core.cycle.gain_id_ready);

    f.in.clock.ts_ms = 2000; /* next due beat: reset and publish 0 */
    rc = step_once(&f, &out);
    report("B1-reset", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.result, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_string_equal(out.reason, "pf:target-reset");
    assert_false(f.ctx.last_committed);
    assert_int_equal(f.ctx.last_out_count, 0);
    assert_false(dispatched(&f));
    assert_q_only(&out, f.in.clock.ts_ms);

    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_RUNNING);
    assert_true(f.ctx.core.cycle.q_cmd_model == 0.0);
    assert_true(f.ctx.core.cycle.q_last_cmd == 0.0);
    assert_true(f.ctx.core.cycle.q_cmd_model_prev == 0.0);
    assert_true(f.ctx.core.cycle.q_pcc_prev_eval == 0.0);
    assert_int_equal(f.ctx.core.cycle.overshoot.cross_count, 0u);
    assert_true(f.ctx.core.cycle.overshoot.q_need_prev == 0.0);
    assert_true(f.ctx.core.cycle.gate.hold_since_s == 0);
    assert_true(f.ctx.core.cycle.gate.settle_since_s == 0);
    assert_false(f.ctx.core.cycle.gain_id_ready);
    assert_false(f.ctx.core.cycle.skip_overshoot);
    /* Kept: identified gain, settle tracker, load estimate, safety. */
    assert_true(fabs(f.ctx.core.cycle.gain.plant_gain_id - 1.0) < NEAR);
    assert_true(f.ctx.core.cycle.gain.gain_ever_id);
    assert_int_equal(f.ctx.core.cycle.gain.still_count, IEMS_PF_GAIN_SETTLE_N);
    assert_true(f.ctx.core.cycle.gain.have_prev);
    assert_true(fabs(f.ctx.core.cycle.gain.prev_q - 30.0) < NEAR);
    assert_true(fabs(f.ctx.core.cycle.q_load_estimate - 7.0) < NEAR);
    assert_int_equal(f.ctx.core.cycle.safety.noresp_count, 3u);

    /* Next beat re-decides on 0.85 and never republishes 10. Hand calc in
     * verify.md: q_load_estimate = q_pcc + q_last = 40 + 0 = 40, q_target 40
     * (in band), ff = 0, q_fb = 0, m = 0 -> dispatched 0. */
    f.in.clock.ts_ms = 4000;
    rc = step_once(&f, &out);
    report("B1-redecide", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:running");
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_true(f.ctx.core.cycle.q_cmd_model == 0.0);
    assert_true(dispatched(&f));

    /* The cached target is the fallback value: these all resolve to 0.97 and
     * are not a change. */
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 2;
    f.cfg.u.pf.pf_target = 0.97;
    f.in.clock.ts_ms = 0;
    rc = step_once(&f, &out); /* cache 0.97 */
    assert_true(out.reason != NULL && strcmp(out.reason, "pf:target-reset") != 0);
    static const double equivalents[] = {1.5, 0.5, 0.79};
    for (size_t i = 0; i < sizeof equivalents / sizeof equivalents[0]; i++) {
        f.cfg.u.pf.pf_target = equivalents[i];
        f.in.clock.ts_ms += 2000;
        rc = step_once(&f, &out);
        report("B1-fallback", &f, &out, rc);
        assert_false(f.ctx.pending_target_reset);
        assert_true(out.reason != NULL && strcmp(out.reason, "pf:target-reset") != 0);
    }

    /* A DISABLED core consumes a pending reset as IDLE with no bits: there is
     * no carried command to clear. */
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 2;
    f.cfg.u.pf.reactive_mode = 0;
    f.in.clock.ts_ms = 0;
    rc = step_once(&f, &out); /* cache 0.97; core DISABLED */
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    f.cfg.u.pf.pf_target = 0.85;
    f.in.clock.ts_ms = 2000;
    rc = step_once(&f, &out);
    report("B1-disabled-reset", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_false(f.ctx.pending_target_reset);
}

/* B2 (A2): non-target cfg changes never reset. A deadband/hold reload on a
 * due beat under an active hold keeps the command and the state the reset
 * scope would clear. */
static void test_b2_non_target_cfg_keeps_state(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;
    iems_strategy_result_t rc;

    fix_init(&f);
    f.cfg.u.pf.cycle_s = 2;
    f.cfg.u.pf.pf_target = 0.97;
    f.in.clock.ts_ms = 0;
    rc = step_once(&f, &out); /* cache 0.97 */
    report("B2-cache", &f, &out, rc);

    prewarm_running(&f, 10.0, 10.0, 30.0, 100, true);
    f.ctx.core.cycle.q_cmd_model_prev = 9.0;
    f.ctx.core.cycle.q_pcc_prev_eval = 30.0;
    f.ctx.core.cycle.q_load_estimate = 7.0;
    f.ctx.core.cycle.overshoot = (iems_pf_overshoot_state_t){.cross_count = 2, .q_need_prev = 5.0};
    f.ctx.core.cycle.safety.noresp_count = 3;
    f.cfg.u.pf.deadband = 0.03;
    f.cfg.u.pf.hold_s = 5;
    f.in.clock.ts_ms = 2000; /* due beat; now_s 3 < hold_since 100 -> gate HOLD */
    iems_pf_cycle_state_t before = f.ctx.core.cycle;
    rc = step_once(&f, &out);
    report("B2-due", &f, &out, rc);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:running");
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR);
    assert_false(f.ctx.last_committed);
    assert_true(f.ctx.core.cycle.q_cmd_model == before.q_cmd_model);
    assert_true(f.ctx.core.cycle.q_last_cmd == before.q_last_cmd);
    assert_true(f.ctx.core.cycle.q_cmd_model_prev == before.q_cmd_model_prev);
    assert_true(f.ctx.core.cycle.q_pcc_prev_eval == before.q_pcc_prev_eval);
    assert_true(f.ctx.core.cycle.gain_id_ready);
    assert_true(f.ctx.core.cycle.skip_overshoot);
    assert_int_equal(f.ctx.core.cycle.overshoot.cross_count, before.overshoot.cross_count);
    assert_true(f.ctx.core.cycle.gate.hold_since_s == before.gate.hold_since_s);
    assert_true(f.ctx.core.cycle.gate.settle_since_s == before.gate.settle_since_s);
    assert_int_equal(f.ctx.core.cycle.safety.noresp_count, before.safety.noresp_count);
}

/* B3 (规则 2/A3): FAULT recovery reads any_pcs_online, not all_online. A
 * recovered meter with any=1/all=0 enters STANDBY; any=0/all=1 stays FAULT. */
static void test_b3_fault_recovery_any_pcs_online(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;
    iems_strategy_result_t rc;

    fix_init(&f);
    f.ctx.core.decision.state = IEMS_PF_STATE_FAULT;
    f.ctx.core.cycle.q_cmd_model = 0.0;
    f.ctx.core.cycle.q_last_cmd = 0.0;
    f.in.grid.online = 1;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.in.system.any_pcs_online = 1;
    f.in.system.all_online = 0;
    rc = run(&f, &out);
    report("B3-any1-all0", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:standby");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_STANDBY);
    assert_true(f.ctx.core.cycle.q_cmd_model == 0.0);

    fix_init(&f);
    f.ctx.core.decision.state = IEMS_PF_STATE_FAULT;
    f.ctx.core.cycle.q_cmd_model = 0.0;
    f.ctx.core.cycle.q_last_cmd = 0.0;
    f.in.grid.online = 1;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.in.system.any_pcs_online = 0;
    f.in.system.all_online = 1;
    rc = run(&f, &out);
    report("B3-any0-all1", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:fault");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_FAULT);
    assert_q_only(&out, f.in.clock.ts_ms);
}

/* A6 (rule 6): a BAD_CONFIG tick after a dispatch clears the per-tick fields
 * at step entry instead of leaving the previous dispatch visible. */
static void test_a6_bad_config_clears_tick_fields(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;

    fix_init(&f);
    prewarm_running(&f, 0.0, 0.0, 0.0, 0, false);
    f.ctx.core.cycle.gain_id_ready = false;
    iems_strategy_result_t rc = run(&f, &out);
    report("A6-dispatch", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(f.ctx.last_committed);
    assert_int_equal(f.ctx.last_out_count, 1);

    f.in.cfg = NULL;
    rc = run(&f, &out);
    report("A6-null-cfg", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_BAD_CONFIG);
    assert_false(f.ctx.last_committed);
    assert_int_equal(f.ctx.last_out_count, 0);
}

static void test_a6_only_q_bits_and_clock(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;
    iems_strategy_result_t rc;

    fix_init(&f);
    f.ctx.enabled = false;
    rc = run(&f, &out);
    report("A6-idle", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_q_only(&out, f.in.clock.ts_ms);

    fix_init(&f);
    prewarm_standby(&f, 5.0);
    f.ctx.core.cycle.q_cmd_model = 5.0;
    f.in.grid.p_kw = 10.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    rc = run(&f, &out);
    report("A6-standby", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_q_only(&out, f.in.clock.ts_ms);

    fix_init(&f);
    f.in.grid.online = 0;
    rc = run(&f, &out);
    report("A6-fault", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_q_only(&out, f.in.clock.ts_ms);

    fix_init(&f);
    prewarm_running(&f, 0.0, 0.0, 0.0, 0, false);
    f.cfg.u.pf.deadband = NAN;
    rc = run(&f, &out);
    report("A6-badcfg", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a7_bad_inputs(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    const iems_strategy_t *s = iems_pf_strategy(&f.ctx);
    iems_strategy_output_t out;

    assert_int_equal(s->ops->step(s->self, NULL, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_int_equal(s->ops->step(s->self, &f.in, NULL), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(s->ops->step(NULL, &f.in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_true(out.setpoints.ts_ms == f.in.clock.ts_ms);
    f.in.cfg = NULL;
    assert_int_equal(s->ops->step(s->self, &f.in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_true(out.setpoints.ts_ms == f.in.clock.ts_ms);
    printf("[A7] NULL self/in/out/cfg -> BAD_CONFIG, no bits\n");
}

static void test_a7_nonfinite_cfg(void **state) {
    (void)state;
    static const iems_pf_status_t states[] = {IEMS_PF_STATE_DISABLED, IEMS_PF_STATE_STANDBY,
                                              IEMS_PF_STATE_RUNNING};
    static const char *state_tags[] = {"DISABLED", "STANDBY", "RUNNING"};
    static const char *field_tags[] = {"pf_target", "deadband", "p_min_kw"};
    int red = 0;

    for (size_t s = 0; s < 3; s++) {
        for (size_t fld = 0; fld < 3; fld++) {
            fix_t f;
            fix_init(&f);
            if (states[s] == IEMS_PF_STATE_STANDBY) {
                prewarm_standby(&f, 5.0);
            } else if (states[s] == IEMS_PF_STATE_RUNNING) {
                prewarm_running(&f, 0.0, 0.0, 0.0, 0, false);
            }
            if (fld == 0) f.cfg.u.pf.pf_target = NAN;
            if (fld == 1) f.cfg.u.pf.deadband = NAN;
            if (fld == 2) f.cfg.u.pf.p_min_kw = NAN;
            iems_strategy_output_t out;
            iems_strategy_result_t rc = run(&f, &out);
            report(field_tags[fld], &f, &out, rc);
            if (rc != IEMS_STRAT_BAD_CONFIG || out.result != IEMS_STRAT_BAD_CONFIG ||
                out.setpoints.valid_mask != 0) {
                red++;
            }
            /* Validation sits at the adapter boundary, before the core call. */
            assert_int_equal(f.ctx.core.decision.state, states[s]);
            assert_q_only(&out, f.in.clock.ts_ms);
            printf("[A7-nan] state=%s field=%s -> result=%s mask=0x%x\n", state_tags[s],
                   field_tags[fld], result_name(rc), out.setpoints.valid_mask);
        }
    }
    assert_int_equal(red, 0);
}

static void test_out_units_lifecycle(void **state) {
    (void)state;
    fix_t f;
    iems_strategy_output_t out;

    fix_init(&f);
    prewarm_running(&f, 0.0, 0.0, 0.0, 0, false);
    f.ctx.core.cycle.gain_id_ready = false;
    iems_strategy_result_t rc = run(&f, &out);
    report("out-dispatch", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(f.ctx.last_committed);
    assert_int_equal(f.ctx.last_out_count, 1);
    assert_true(fabs(f.out[0].pct - 1.5) < NEAR);

    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 30.0, 100, true);
    f.in.clock.ts_ms = 101000;
    rc = run(&f, &out);
    report("out-hold", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_false(f.ctx.last_committed);
    assert_int_equal(f.ctx.last_out_count, 0);
    assert_true(f.out[0].pct == OUT_PCT_SENTINEL && f.out[0].actual_q == OUT_Q_SENTINEL);

    fix_init(&f);
    prewarm_running(&f, 0.0, 0.0, 0.0, 0, false);
    f.ctx.core.cycle.gain_id_ready = false;
    f.units[0].failed = true; /* allocation fails: no dispatch commit */
    rc = run(&f, &out);
    report("out-failed", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:fault");
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_false(f.ctx.last_committed);
    assert_int_equal(f.ctx.last_out_count, 0);
    assert_true(f.out[0].pct == OUT_PCT_SENTINEL && f.out[0].actual_q == OUT_Q_SENTINEL);
}

static void test_now_s_offset(void **state) {
    (void)state;
    static const uint64_t stamps[] = {0, 999, 1000};
    for (size_t i = 0; i < 3; i++) {
        fix_t f;
        fix_init(&f);
        prewarm_standby(&f, 5.0);
        f.ctx.core.cycle.q_cmd_model = 5.0;
        f.in.clock.ts_ms = stamps[i];
        iems_strategy_output_t out;
        iems_strategy_result_t rc = run(&f, &out);
        report("now_s", &f, &out, rc);
        assert_int_equal(rc, IEMS_STRAT_OK);
        assert_true(fabs(out.setpoints.pcs_q_kvar - 5.0) < NEAR);
        assert_true(out.setpoints.ts_ms == stamps[i]);
        assert_false(f.ctx.last_committed);
    }
}

/* A6 (strategy cadence): cycle_s=2 advances at +2000/+4000 (wait), +6000
 * (backoff ends, start delay restarts) and +8000 (RUNNING). */
static void test_a6_cycle2_settle_pacing(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    f.cfg.u.pf.cycle_s = 2;
    f.cfg.u.pf.start_delay_s = 2;
    prewarm_running(&f, 0.0, 0.0, -40.0, 0, true);
    f.ctx.core.cycle.skip_overshoot = false;
    f.ctx.core.cycle.overshoot.cross_count = 1;
    f.ctx.core.cycle.overshoot.q_need_prev = 2.0;
    f.in.grid.p_kw = 100.0;
    f.in.grid.q_kvar = -40.0;
    f.in.grid.pf = 0.9;
    f.in.clock.ts_ms = 100000;
    iems_strategy_output_t out;

    iems_strategy_result_t rc = step_once(&f, &out);
    report("A6-overshoot", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:standby");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_STANDBY);
    assert_int_equal(f.ctx.core.decision.standby_settle_ms, 100001);
    assert_int_equal(f.ctx.core.decision.timer, 0);

    const uint64_t wait_ticks[] = {102000, 104000};
    for (size_t i = 0; i < sizeof wait_ticks / sizeof wait_ticks[0]; i++) {
        f.in.clock.ts_ms = wait_ticks[i];
        rc = step_once(&f, &out);
        report("A6-wait", &f, &out, rc);
        assert_int_equal(rc, IEMS_STRAT_OK);
        assert_string_equal(out.reason, "pf:standby");
        assert_int_equal(f.ctx.core.decision.standby_settle_ms, 100001);
        assert_int_equal(f.ctx.core.decision.timer, 0);
    }

    f.in.clock.ts_ms = 106000;
    rc = step_once(&f, &out);
    report("A6-end", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:standby");
    assert_int_equal(f.ctx.core.decision.standby_settle_ms, 0);
    assert_int_equal(f.ctx.core.decision.timer, 106001);

    f.in.clock.ts_ms = 108000;
    rc = step_once(&f, &out);
    report("A6-run", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:running");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_RUNNING);
}

/* A8(d): adapter disable parks DISABLED; re-enable goes through
 * DISABLED -> STANDBY, clearing the armed stamp, so the next out-of-band tick
 * starts the normal delay instead of a 5 s settle wait. */
static void test_a8_adapter_disable_clears_backoff(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_standby(&f, 5.0);
    f.ctx.core.decision.standby_settle_ms = 100001;
    f.in.clock.ts_ms = 10000;
    iems_strategy_output_t out;

    f.ctx.enabled = false;
    iems_strategy_result_t rc = run(&f, &out);
    report("A8-disabled", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0);
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_DISABLED);

    f.ctx.enabled = true;
    f.in.clock.ts_ms = 11000;
    rc = run(&f, &out);
    report("A8-reenabled", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:standby");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_STANDBY);
    assert_int_equal(f.ctx.core.decision.standby_settle_ms, 0);
    assert_int_equal(f.ctx.core.decision.timer, 0);

    f.in.clock.ts_ms = 13000;
    f.in.grid.p_kw = 100.0;
    f.in.grid.q_kvar = 40.0;
    f.in.grid.pf = 0.93;
    rc = run(&f, &out);
    report("A8-out-of-band", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:standby");
    assert_int_equal(f.ctx.core.decision.state, IEMS_PF_STATE_STANDBY);
    assert_int_equal(f.ctx.core.decision.standby_settle_ms, 0);
    assert_int_equal(f.ctx.core.decision.timer, 13001);
}

static uint64_t rng_next(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static double rnd_range(uint64_t *s, double lo, double hi) {
    return lo + (hi - lo) * (double)(rng_next(s) >> 11) / 9007199254740992.0;
}

static uint32_t spec_cycle_s(uint32_t v) { return (v < 1 || v > 10) ? 1 : v; }

static void test_a8_property_10k(void **state) {
    (void)state;
    static const double targets[] = {-0.9, 0.8, 0.85, 0.9, 0.95, 0.97, 0.99, 1.0};
    fix_t f;
    fix_init(&f);
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    unsigned counts[3] = {0, 0, 0}; /* OK, IDLE, BAD_CONFIG */
    unsigned dispatch_count = 0;
    unsigned hold_count = 0;
    int violations = 0;
    uint64_t now = 0;

    for (int i = 0; i < 10000; i++) {
        f.ctx.enabled = (rng_next(&seed) & 1u) != 0;
        f.ctx.unit_count = 1 + (size_t)(rng_next(&seed) % MAX_UNITS);
        f.ctx.q_avail_kvar = rnd_range(&seed, 0.0, 100.0);
        for (size_t u = 0; u < f.ctx.unit_count; u++) {
            double p_max = rnd_range(&seed, 10.0, 100.0);
            f.units[u] = (iems_pf_alloc_unit_t){
                .weight = rnd_range(&seed, 0.5, 2.0),
                .p_max_kw = p_max,
                .p_cur_kw = rnd_range(&seed, 0.0, 0.8 * p_max),
                .eligible = (rng_next(&seed) % 4u) != 0,
                .failed = (rng_next(&seed) % 10u) == 0,
            };
        }
        f.cfg.u.pf.pf_target = targets[rng_next(&seed) % (sizeof targets / sizeof targets[0])];
        f.cfg.u.pf.deadband = rnd_range(&seed, 0.0, 0.3);
        f.cfg.u.pf.p_min_kw = rnd_range(&seed, 0.0, 5.0);
        f.cfg.u.pf.cycle_s = (uint32_t)(rng_next(&seed) % 13u); /* 0 and 11..12 out of range */
        f.cfg.u.pf.start_delay_s = (uint32_t)(rng_next(&seed) % 64u);
        f.cfg.u.pf.hold_s = (uint32_t)(rng_next(&seed) % 32u);
        f.cfg.u.pf.reactive_mode = (int8_t)(rng_next(&seed) % 3u);
        f.in.auto_mode = (rng_next(&seed) & 1u) != 0;
        f.in.grid.online = (uint8_t)(rng_next(&seed) & 1u);
        f.in.system.all_online = (uint8_t)(rng_next(&seed) & 1u);
        f.in.system.any_pcs_online = (uint8_t)(rng_next(&seed) & 1u);
        f.in.grid.p_kw = rnd_range(&seed, -200.0, 200.0);
        f.in.grid.q_kvar = rnd_range(&seed, -50.0, 50.0);
        f.in.grid.pf = rnd_range(&seed, -0.99, 0.99);

        /* Deterministic dispatch windows keep the RUNNING dispatch path in the
         * sample; random disable/reset ticks would otherwise never let the
         * start delay elapse. */
        if (i % 128 < 8) {
            f.ctx.enabled = true;
            f.in.auto_mode = true;
            f.cfg.u.pf.reactive_mode = 1;
            f.cfg.u.pf.cycle_s = 1;
            f.cfg.u.pf.start_delay_s = 0;
            f.cfg.u.pf.p_min_kw = 0.5;
            f.cfg.u.pf.deadband = 0.02;
            f.cfg.u.pf.pf_target = 0.97;
            f.in.grid.online = 1;
            f.in.system.all_online = 1;
            f.in.system.any_pcs_online = 1;
            f.in.grid.p_kw = 100.0;
            f.in.grid.q_kvar = 40.0;
            f.in.grid.pf = 0.93;
            f.ctx.q_avail_kvar = 100.0;
            if (i % 128 == 0) {
                f.ctx.core.decision.state = IEMS_PF_STATE_DISABLED;
                f.ctx.core.cycle.q_cmd_model = 0.0;
                f.ctx.core.cycle.q_last_cmd = 0.0;
            }
        }

        now += 1000;
        if (i > 0 && (rng_next(&seed) % 9u) == 0 && now > 4000) now -= 3000;
        f.in.clock.ts_ms = now;

        const iems_pf_strategy_ctx_t pre = f.ctx;
        const bool paced = f.in.auto_mode && f.ctx.enabled;
        const uint64_t period_ms = (uint64_t)spec_cycle_s(f.cfg.u.pf.cycle_s) * 1000u;
        const bool advances =
            paced && (!pre.stepped || (now >= pre.last_step_ms &&
                                       now - pre.last_step_ms >= period_ms));

        iems_strategy_output_t out;
        iems_strategy_result_t rc = step_once(&f, &out);
        iems_pf_strategy_ctx_t post = f.ctx;
        iems_pf_alloc_out_t out_after[2];
        memcpy(out_after, f.out, sizeof out_after);
        if (dispatched(&f)) dispatch_count++;

        if (out.setpoints.valid_mask & ~(uint32_t)IEMS_STRAT_OUT_PCS_Q) violations++;
        if (!isfinite(out.setpoints.pcs_q_kvar)) violations++;
        if (out.setpoints.ts_ms != now) violations++;
        if (out.setpoints.pcs_p_kw != 0.0 || out.setpoints.pv_limit_kw != 0.0 ||
            out.setpoints.pf_target != 0.0 || out.setpoints.ev_limit_kw != 0.0) {
            violations++;
        }
        if (rc == IEMS_STRAT_OK) {
            if (out.setpoints.valid_mask != IEMS_STRAT_OUT_PCS_Q || out.reason == NULL)
                violations++;
            /* Rule 5: the station Q is the model command on every path. */
            if (out.setpoints.pcs_q_kvar != post.core.cycle.q_cmd_model) {
                if (violations < 5) {
                    printf("    tick %d: OK q=%.17g != model %.17g\n", i,
                           out.setpoints.pcs_q_kvar, post.core.cycle.q_cmd_model);
                }
                violations++;
            }
            if (out.reason != NULL && strcmp(out.reason, "pf:hold") == 0) hold_count++;
            counts[0]++;
        } else if (rc == IEMS_STRAT_IDLE) {
            if (out.setpoints.valid_mask != 0 || out.setpoints.pcs_q_kvar != 0.0) violations++;
            counts[1]++;
        } else if (rc == IEMS_STRAT_BAD_CONFIG) {
            if (out.setpoints.valid_mask != 0) violations++;
            counts[2]++;
        } else {
            violations++;
        }

        /* Rule 3: disable and no-output paths clear the carried commands. */
        if (!f.in.auto_mode || !f.ctx.enabled) {
            if (rc != IEMS_STRAT_IDLE || out.setpoints.valid_mask != 0 ||
                post.core.decision.state != IEMS_PF_STATE_DISABLED ||
                post.core.cycle.q_cmd_model != 0.0 || post.core.cycle.q_last_cmd != 0.0) {
                if (violations < 5) printf("    tick %d: disable did not clear\n", i);
                violations++;
            }
        }

        /* Rule 2: pacing advances at most once per cycle_s, and a gated
         * non-advancing tick holds without touching the core or last_step_ms. */
        if (paced) {
            if (advances) {
                if (!post.stepped || post.last_step_ms != now) {
                    if (violations < 5) printf("    tick %d: advance bookkeeping\n", i);
                    violations++;
                }
            } else {
                if (pre.core.decision.state == IEMS_PF_STATE_DISABLED) {
                    if (rc != IEMS_STRAT_IDLE || out.setpoints.valid_mask != 0) {
                        if (violations < 5) printf("    tick %d: disabled hold not IDLE\n", i);
                        violations++;
                    }
                } else if (rc != IEMS_STRAT_OK || out.setpoints.valid_mask != IEMS_STRAT_OUT_PCS_Q ||
                           out.reason == NULL || strcmp(out.reason, "pf:hold") != 0 ||
                           out.setpoints.pcs_q_kvar != pre.core.cycle.q_cmd_model) {
                    if (violations < 5) printf("    tick %d: hold output mismatch\n", i);
                    violations++;
                }
                if (!state_bytes_eq(&post.core, &pre.core) ||
                    post.last_step_ms != pre.last_step_ms) {
                    if (violations < 5) printf("    tick %d: hold touched core/pacing\n", i);
                    violations++;
                }
            }
        }

        /* Same state and input must produce the same output and state bytes. */
        f.ctx = pre;
        iems_strategy_output_t out2;
        iems_strategy_result_t rc2 = step_once(&f, &out2);
        if (rc2 != rc || !output_bytes_eq(&out, &out2) || !ctx_bytes_eq(&f.ctx, &post) ||
            !out_array_bytes_eq(f.out, out_after, MAX_UNITS)) {
            if (violations < 5) printf("    tick %d: replay differs\n", i);
            violations++;
        }
    }

    printf("[A8] property 10k: OK=%u (hold=%u) IDLE=%u BAD_CONFIG=%u dispatched=%u"
           " counterexamples=%d\n",
           counts[0], hold_count, counts[1], counts[2], dispatch_count, violations);
    assert_int_equal(violations, 0);
    assert_true(counts[0] > 0);
    assert_true(counts[1] > 0);
    assert_true(hold_count > 0);
    assert_true(dispatch_count > 0);
}

static void test_a11_group_merges_only_q(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_standby(&f, 5.0);
    f.ctx.core.cycle.q_cmd_model = 5.0;
    f.in.grid.p_kw = 10.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    iems_strategy_group_t g = {.pf = iems_pf_strategy(&f.ctx)};
    iems_strategy_output_t final;
    iems_strategy_result_t rc = iems_strategy_group_step(&g, &f.in, &final);
    printf("[A11] group result=%s reason=%s mask=0x%x q=%.3f p=%.3f ts=%llu\n", result_name(rc),
           final.reason ? final.reason : "(none)", final.setpoints.valid_mask,
           final.setpoints.pcs_q_kvar, final.setpoints.pcs_p_kw,
           (unsigned long long) final.setpoints.ts_ms);

    /* No P source in the group: it synthesizes IDLE and PF only merges Q. */
    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(final.result, IEMS_STRAT_IDLE);
    assert_string_equal(final.reason, "group:no-economic");
    assert_int_equal(final.setpoints.valid_mask, IEMS_STRAT_OUT_PCS_Q);
    assert_true(fabs(final.setpoints.pcs_q_kvar - 5.0) < NEAR);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pv_limit_kw == 0.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ev_limit_kw == 0.0);
    assert_true(final.setpoints.ts_ms == f.in.clock.ts_ms);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_disabled_is_idle),
        cmocka_unit_test(test_a1_cfg_fallbacks),
        cmocka_unit_test(test_a2_standby_holds_model_command),
        cmocka_unit_test(test_a2_pacing),
        cmocka_unit_test(test_a3_running_dispatches),
        cmocka_unit_test(test_a3_disable_clears_model_command),
        cmocka_unit_test(test_b1_target_reset),
        cmocka_unit_test(test_b2_non_target_cfg_keeps_state),
        cmocka_unit_test(test_b3_fault_recovery_any_pcs_online),
        cmocka_unit_test(test_a4_fault_entry_and_ramp),
        cmocka_unit_test(test_a5_pf_target_selects_band),
        cmocka_unit_test(test_a5_deadband_over_compensation),
        cmocka_unit_test(test_a5_p_min_low_power),
        cmocka_unit_test(test_a5_hold_gate),
        cmocka_unit_test(test_a6_only_q_bits_and_clock),
        cmocka_unit_test(test_a6_bad_config_clears_tick_fields),
        cmocka_unit_test(test_a7_bad_inputs),
        cmocka_unit_test(test_a7_nonfinite_cfg),
        cmocka_unit_test(test_out_units_lifecycle),
        cmocka_unit_test(test_now_s_offset),
        cmocka_unit_test(test_a6_cycle2_settle_pacing),
        cmocka_unit_test(test_a8_adapter_disable_clears_backoff),
        cmocka_unit_test(test_a8_property_10k),
        cmocka_unit_test(test_a11_group_merges_only_q),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
