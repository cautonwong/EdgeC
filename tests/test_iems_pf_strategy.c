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

static iems_strategy_result_t run(fix_t *f, iems_strategy_output_t *out) {
    for (size_t i = 0; i < MAX_UNITS; i++) {
        f->out[i] = (iems_pf_alloc_out_t){.pct = OUT_PCT_SENTINEL, .actual_q = OUT_Q_SENTINEL};
    }
    memset(out, 0, sizeof *out);
    const iems_strategy_t *s = iems_pf_strategy(&f->ctx);
    return s->ops->step(s->self, &f->in, out);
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
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a2_standby_holds_q_last(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_standby(&f, 5.0);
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
    assert_string_equal(out.reason, "pf:standby");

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
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.deadband = 0.005; /* 0.99 > 0.975 -> soft backoff 10*0.75 */
    rc = run(&f, &out);
    report("A5-deadband-0.005", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 7.5) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_true(dispatched(&f));
    assert_q_only(&out, f.in.clock.ts_ms);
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
    f.in.grid.p_kw = 1.0;
    f.in.grid.q_kvar = 0.0;
    f.in.grid.pf = 0.99;
    f.cfg.u.pf.p_min_kw = 0.5; /* |P|=1 >= 0.5 -> in band, hold q_last */
    rc = run(&f, &out);
    report("A5-pmin-0.5", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 7.0) < NEAR);
    assert_string_equal(out.reason, "pf:standby");
    assert_q_only(&out, f.in.clock.ts_ms);
}

static void test_a5_hold_gate(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 30.0, 100, true);
    f.in.clock.ts_ms = 101000;
    f.cfg.u.pf.hold_s = 3; /* 101 - 100 = 1 s < 3 s -> gate HOLD */
    iems_strategy_output_t out;
    iems_strategy_result_t rc = run(&f, &out);
    report("A5-hold-3", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 10.0) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_false(dispatched(&f));

    fix_init(&f);
    prewarm_running(&f, 10.0, 10.0, 30.0, 100, true);
    f.in.clock.ts_ms = 101000;
    f.cfg.u.pf.hold_s = 0; /* hold disabled -> m 16.809 ramps 10 -> 11.5 */
    rc = run(&f, &out);
    report("A5-hold-0", &f, &out, rc);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_true(fabs(out.setpoints.pcs_q_kvar - 11.5) < NEAR);
    assert_string_equal(out.reason, "pf:running");
    assert_true(dispatched(&f));
    assert_q_only(&out, f.in.clock.ts_ms);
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

static void test_a8_property_10k(void **state) {
    (void)state;
    static const double targets[] = {-0.9, 0.8, 0.85, 0.9, 0.95, 0.97, 0.99, 1.0};
    fix_t f;
    fix_init(&f);
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    unsigned counts[3] = {0, 0, 0}; /* OK, IDLE, BAD_CONFIG */
    unsigned dispatch_count = 0;
    int violations = 0;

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
        f.cfg.u.pf.deadband = rnd_range(&seed, 0.0, 0.1);
        f.cfg.u.pf.p_min_kw = rnd_range(&seed, 0.0, 5.0);
        f.cfg.u.pf.cycle_s = 1 + (uint32_t)(rng_next(&seed) % 5u);
        f.cfg.u.pf.start_delay_s = (uint32_t)(rng_next(&seed) % 6u);
        f.cfg.u.pf.hold_s = (uint32_t)(rng_next(&seed) % 11u);
        f.cfg.u.pf.reactive_mode = (int8_t)(rng_next(&seed) % 3u);
        f.in.auto_mode = (rng_next(&seed) & 1u) != 0;
        f.in.grid.online = (uint8_t)(rng_next(&seed) & 1u);
        f.in.system.all_online = (uint8_t)(rng_next(&seed) & 1u);
        f.in.grid.p_kw = rnd_range(&seed, -200.0, 200.0);
        f.in.grid.q_kvar = rnd_range(&seed, -50.0, 50.0);
        f.in.grid.pf = rnd_range(&seed, -0.99, 0.99);
        f.in.clock.ts_ms = (uint64_t)(1000 + i * 1000);

        iems_pf_strategy_ctx_t pre = f.ctx;
        iems_strategy_output_t out;
        iems_strategy_result_t rc = run(&f, &out);
        iems_pf_strategy_ctx_t post = f.ctx;
        iems_pf_alloc_out_t out_after[2];
        memcpy(out_after, f.out, sizeof out_after);
        if (dispatched(&f)) dispatch_count++;

        if (out.setpoints.valid_mask & ~(uint32_t)IEMS_STRAT_OUT_PCS_Q) violations++;
        if (!isfinite(out.setpoints.pcs_q_kvar)) violations++;
        if (out.setpoints.ts_ms != f.in.clock.ts_ms) violations++;
        if (out.setpoints.pcs_p_kw != 0.0 || out.setpoints.pv_limit_kw != 0.0 ||
            out.setpoints.pf_target != 0.0 || out.setpoints.ev_limit_kw != 0.0) {
            violations++;
        }
        if (rc == IEMS_STRAT_OK) {
            if (out.setpoints.valid_mask != IEMS_STRAT_OUT_PCS_Q || out.reason == NULL)
                violations++;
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

        /* Same state and input must produce the same output and state bytes. */
        f.ctx = pre;
        iems_strategy_output_t out2;
        iems_strategy_result_t rc2 = run(&f, &out2);
        if (rc2 != rc || memcmp(&out, &out2, sizeof out) != 0 ||
            memcmp(&f.ctx, &post, sizeof post) != 0 ||
            memcmp(f.out, out_after, sizeof out_after) != 0) {
            violations++;
        }
    }

    printf("[A8] property 10k: OK=%u IDLE=%u BAD_CONFIG=%u dispatched=%u counterexamples=%d\n",
           counts[0], counts[1], counts[2], dispatch_count, violations);
    assert_int_equal(violations, 0);
    assert_true(counts[0] > 0);
    assert_true(counts[1] > 0);
    assert_true(dispatch_count > 0);
}

static void test_a11_group_merges_only_q(void **state) {
    (void)state;
    fix_t f;
    fix_init(&f);
    prewarm_standby(&f, 5.0);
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
        cmocka_unit_test(test_a2_standby_holds_q_last),
        cmocka_unit_test(test_a3_running_dispatches),
        cmocka_unit_test(test_a4_fault_entry_and_ramp),
        cmocka_unit_test(test_a5_pf_target_selects_band),
        cmocka_unit_test(test_a5_deadband_over_compensation),
        cmocka_unit_test(test_a5_p_min_low_power),
        cmocka_unit_test(test_a5_hold_gate),
        cmocka_unit_test(test_a6_only_q_bits_and_clock),
        cmocka_unit_test(test_a7_bad_inputs),
        cmocka_unit_test(test_a7_nonfinite_cfg),
        cmocka_unit_test(test_out_units_lifecycle),
        cmocka_unit_test(test_now_s_offset),
        cmocka_unit_test(test_a8_property_10k),
        cmocka_unit_test(test_a11_group_merges_only_q),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
