/**
 * @file test_iems_ev_strategy.c
 * @brief P5-03b c7 behavior tests for the EV capacity strategy adapter.
 *
 * Expected values come from the ticket five-column spec and live v3
 * strategy_chargingpile.c:610-813, never from a run of the implementation:
 *   A1: disabled or manual -> IDLE, no bit, evaluate skipped, and ctx->phase
 *       zeroed byte for byte; a second disabled tick stays zero. A parked
 *       cp 1.5 and a dirty ACTIVE state would move the phases if evaluate ran.
 *   A2: ACTIVE -> disabled (zeroed) -> enabled: the first enabled tick is
 *       INACTIVE with target min_limit 16; ACTIVE returns only after the 2 s
 *       trigger delay, and no old up/prev_target is reused.
 *   A3: overload_start is the active stage's expansion_start, not
 *       pcu_target_power: ACTIVE overload, cp 499, max_grid 100 gives
 *       449 at 50 and 499 at 180.
 *   A4: ACTIVE overload uses apparent power: 3 s over threshold gives
 *       max(100 - floor(850-800), 16) = 50; bess_active with an unstable grid
 *       blocks the 8 s UP adjustment, stable=true lets it fire 499+200=699.
 *   A5: u.ev.max_load_kw=1000/overload_start_kw=800 override ctx 900/700:
 *       trigger target floor((1000-850)*1) = 150 and overload 50; <=0 values
 *       keep ctx: 50 and max(100-(850-700),16) = 16.
 *   A5b: non-positive and NaN u.ev.overload_start_kw keep ctx expansion 700.
 *       The vector separates retention from override: max_grid 100, cp 499
 *       gives 499 retained, 299 with -100 applied, BAD_CONFIG with NaN
 *       applied.
 *   A6: every OK path writes exactly EV_LIMIT, ts=clock.ts_ms, and leaves
 *       P/Q/PV/PF zero.
 *   A7: NULL self/in/out/cfg and phase BAD_CONFIG (non-finite grid s or ctx
 *       sample, non-finite cfg) -> BAD_CONFIG with the dirty phase state
 *       preserved.
 *   A8: 10000 deterministic random ticks assert bit isolation, enabled
 *       gating, IDLE zeroes the state, BAD_CONFIG preserves it, finite
 *       targets and determinism, 0 violations.
 *   Metadata: kind EV_CAPACITY, role DECIDE, period 500 ms.
 *   A11: one-slot group pass-through. The adapter rides the economic DECIDE
 *       slot (so the P channel returns OK) and the group copies EV_LIMIT
 *       through with P/Q untouched. The production g.ev slot merges the same
 *       EV-only output; this vector does not exercise arbitration.
 *
 * Each case prints enabled/cp/grid/apparent/threshold and the resulting
 * phase/status/target. Literal expectations below are hand calculations from
 * the spec, not implementation output.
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

#include "iems_ev_strategy.h"
#include "iems_strategy_group.h"

#define EV_MIN 16.0
#define EV_MAX 500.0
#define CLOSE 1e-9
#define EV_BIT ((uint32_t)IEMS_STRAT_OUT_EV_LIMIT)

typedef struct {
    iems_ev_strategy_ctx_t ctx;
    iems_strategy_config_t cfg;
    iems_strategy_input_t in;
} fixture_t;

static void fixture_init(fixture_t *f) {
    memset(f, 0, sizeof *f);

    f->ctx.phase_cfg.trigger_cfg.min_limit_kw = EV_MIN;
    f->ctx.phase_cfg.trigger_cfg.max_limit_kw = EV_MAX;
    f->ctx.phase_cfg.trigger_cfg.ratio = 1.0;
    f->ctx.phase_cfg.trigger_cfg.trigger_delay_ms = IEMS_EV_TRIGGER_DEFAULT_DELAY_MS;
    f->ctx.phase_cfg.active_cfg.min_limit_kw = EV_MIN;
    f->ctx.phase_cfg.active_cfg.max_limit_kw = EV_MAX;
    f->ctx.phase_cfg.active_cfg.add_threshold_kw = 5.0;
    f->ctx.phase_cfg.active_cfg.reduce_threshold_kw = 10.0;
    f->ctx.phase_cfg.active_cfg.ratio = 1.0;
    f->ctx.phase_cfg.active_cfg.expansion_start_kw = 800.0;
    f->ctx.phase_cfg.active_cfg.up_delay_ms = IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS;
    f->ctx.phase_cfg.active_cfg.down_delay_ms = IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS;
    f->ctx.phase_cfg.active_cfg.stable_delay_ms = IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS;
    f->ctx.phase_cfg.active_cfg.exit_delay_ms = IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS;
    f->ctx.phase_cfg.overload_enter_delay_ms = 3000;
    f->ctx.phase_cfg.overload_recover_delay_ms = 5000;
    f->ctx.grid_threshold_kw = 1000.0;
    f->ctx.cp_max_kw = EV_MAX;
    f->in.grid.s_kva = 800.0;
    f->ctx.max_grid_kw = 850.0;
    f->ctx.enabled = true;

    f->cfg.u.ev.enable = true;
    f->in.cfg = &f->cfg;
    f->in.auto_mode = true;
    f->in.clock.ts_ms = 1000;
    f->in.grid.online = 1;
    f->in.grid.p_kw = 800.0;
    f->in.system.ev_p_kw = 0.0;
}

static double resolved_threshold(const fixture_t *f) {
    return f->cfg.u.ev.max_load_kw > 0.0 ? f->cfg.u.ev.max_load_kw : f->ctx.grid_threshold_kw;
}

static iems_strategy_result_t step(const char *tag, fixture_t *f, iems_strategy_output_t *out) {
    const iems_ev_phase_t prev_phase = f->ctx.phase.phase;
    const iems_strategy_t *s = iems_ev_strategy(&f->ctx);
    iems_strategy_result_t rc = s->ops->step(s->self, &f->in, out);
    printf(
        "%s enabled={ctx=%d ev=%d auto=%d} in={cp=%.3f grid=%.3f apparent=%.3f "
        "thr=%.3f expand=%.3f} ovr={max_load=%.3f overload_start=%.3f} -> rc=%d "
        "phase=%d->%d mask=0x%x ev=%.3f reason=%s ts=%" PRIu64 "\n",
        tag, (int)f->ctx.enabled, (int)f->cfg.u.ev.enable, (int)f->in.auto_mode,
        f->in.system.ev_p_kw, f->in.grid.p_kw, f->in.grid.s_kva, resolved_threshold(f),
        f->ctx.phase_cfg.active_cfg.expansion_start_kw, f->cfg.u.ev.max_load_kw,
        f->cfg.u.ev.overload_start_kw, (int)rc, (int)prev_phase, (int)f->ctx.phase.phase,
        out->setpoints.valid_mask, out->setpoints.ev_limit_kw,
        out->reason != NULL ? out->reason : "(null)", out->setpoints.ts_ms);
    return rc;
}

static void assert_close(double actual, double expected) {
    assert_true(fabs(actual - expected) < CLOSE);
}

/* A6 applies on every OK path: only the EV bit, no P/Q/PV/PF value, and the
 * consumer clock is echoed. */
static iems_strategy_output_t step_ok(const char *tag, fixture_t *f) {
    iems_strategy_output_t out;
    memset(&out, 0xA5, sizeof out);
    iems_strategy_result_t rc = step(tag, f, &out);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out.result, IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask, EV_BIT);
    assert_true(out.setpoints.pcs_p_kw == 0.0);
    assert_true(out.setpoints.pcs_q_kvar == 0.0);
    assert_true(out.setpoints.pv_limit_kw == 0.0);
    assert_true(out.setpoints.pf_target == 0.0);
    assert_int_equal(out.setpoints.ts_ms, f->in.clock.ts_ms);
    return out;
}

static void assert_state_unchanged(const iems_ev_phase_state_t *before,
                                   const iems_ev_phase_state_t *after) {
    assert_memory_equal(after, before, sizeof *before);
}

/* Every field the phase state owns, set to a non-zero value. */
static void phase_dirty(iems_ev_phase_state_t *p) {
    memset(p, 0, sizeof *p);
    p->phase = IEMS_EV_PHASE_ACTIVE;
    p->trigger.active = true;
    p->trigger.trigger = true;
    p->trigger.trigger_since_ms = 500;
    p->overload.latched = true;
    p->overload.since_ms = 500;
    p->overload.active = true;
    p->overload.last_over_ms = 500;
    p->active.prev_target_kw = 200.0;
    p->active.up_trigger = true;
    p->active.up_since_ms = 500;
    p->active.down_trigger = true;
    p->active.down_since_ms = 500;
    p->active.stable = true;
    p->active.stable_since_ms = 500;
    p->active.exit_trigger = true;
    p->active.exit_since_ms = 500;
}

static bool phase_state_is_zero(const iems_ev_phase_state_t *p) {
    const iems_ev_phase_state_t zero = {0};
    return memcmp(p, &zero, sizeof zero) == 0;
}

static void assert_phase_zero(const iems_ev_phase_state_t *p) {
    const iems_ev_phase_state_t zero = {0};
    assert_memory_equal(p, &zero, sizeof zero);
}

static bool phase_state_equal(const iems_ev_phase_state_t *a, const iems_ev_phase_state_t *b) {
    return a->phase == b->phase && a->trigger.active == b->trigger.active &&
           a->trigger.trigger == b->trigger.trigger &&
           a->trigger.trigger_since_ms == b->trigger.trigger_since_ms &&
           a->overload.latched == b->overload.latched &&
           a->overload.since_ms == b->overload.since_ms &&
           a->overload.active == b->overload.active &&
           a->overload.last_over_ms == b->overload.last_over_ms &&
           a->active.prev_target_kw == b->active.prev_target_kw &&
           a->active.up_trigger == b->active.up_trigger &&
           a->active.up_since_ms == b->active.up_since_ms &&
           a->active.down_trigger == b->active.down_trigger &&
           a->active.down_since_ms == b->active.down_since_ms &&
           a->active.stable == b->active.stable &&
           a->active.stable_since_ms == b->active.stable_since_ms &&
           a->active.exit_trigger == b->active.exit_trigger &&
           a->active.exit_since_ms == b->active.exit_since_ms;
}

/* A1: either switch off, or auto_mode off, is IDLE with no bit, no evaluate,
 * and a byte-zero phase state. A dirty ACTIVE state and a parked cp 1.5 tick
 * would move the trigger/active stages if evaluate ran. */
static void test_a1_disabled(void **unused) {
    (void)unused;
    fixture_t f;
    iems_strategy_output_t out;

    fixture_init(&f);
    f.ctx.enabled = false;
    f.in.system.ev_p_kw = 1.5;
    f.in.clock.ts_ms = 1000;
    phase_dirty(&f.ctx.phase);
    assert_int_equal(step("A1-ctx-disabled", &f, &out), IEMS_STRAT_IDLE);
    assert_int_equal(out.result, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0u);
    assert_true(out.setpoints.ev_limit_kw == 0.0);
    assert_int_equal(out.setpoints.ts_ms, 1000u);
    assert_string_equal(out.reason, "ev:idle");
    assert_phase_zero(&f.ctx.phase);

    f.in.clock.ts_ms = 1500;
    assert_int_equal(step("A1-ctx-disabled-again", &f, &out), IEMS_STRAT_IDLE);
    assert_phase_zero(&f.ctx.phase);

    f.ctx.enabled = true;
    f.cfg.u.ev.enable = false;
    f.in.clock.ts_ms = 2000;
    phase_dirty(&f.ctx.phase);
    assert_int_equal(step("A1-ev-disabled", &f, &out), IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0u);
    assert_int_equal(out.setpoints.ts_ms, 2000u);
    assert_phase_zero(&f.ctx.phase);

    f.cfg.u.ev.enable = true;
    f.in.auto_mode = false;
    f.in.clock.ts_ms = 3000;
    phase_dirty(&f.ctx.phase);
    assert_int_equal(step("A1-auto-off", &f, &out), IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0u);
    assert_int_equal(out.setpoints.ts_ms, 3000u);
    assert_string_equal(out.reason, "ev:idle");
    assert_phase_zero(&f.ctx.phase);
}

/* A2: ACTIVE -> disabled (zeroed) -> enabled. The first enabled tick starts
 * from INACTIVE with the min limit, not from the old prev_target; ACTIVE only
 * returns after the 2 s trigger delay. */
static void test_a2_disable_reenable(void **unused) {
    (void)unused;
    fixture_t f;
    iems_strategy_output_t out;

    fixture_init(&f);
    f.ctx.phase.phase = IEMS_EV_PHASE_ACTIVE;
    f.ctx.phase.active.prev_target_kw = 200.0;
    f.in.system.ev_p_kw = 1.5;
    f.in.clock.ts_ms = 1000;
    step_ok("A2-active", &f);
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(f.ctx.phase.active.prev_target_kw, 200.0);

    f.in.auto_mode = false;
    f.in.clock.ts_ms = 2000;
    assert_int_equal(step("A2-manual", &f, &out), IEMS_STRAT_IDLE);
    assert_phase_zero(&f.ctx.phase);

    f.in.auto_mode = true;
    f.in.system.ev_p_kw = 0.0;
    f.in.clock.ts_ms = 3000;
    out = step_ok("A2-first-enabled", &f);
    assert_close(out.setpoints.ev_limit_kw, EV_MIN);
    assert_string_equal(out.reason, "ev:idle");
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_INACTIVE);
    assert_false(f.ctx.phase.active.up_trigger);
    assert_false(f.ctx.phase.active.down_trigger);
    assert_close(f.ctx.phase.active.prev_target_kw, 0.0);

    f.in.system.ev_p_kw = 1.5;
    f.in.clock.ts_ms = 4000;
    out = step_ok("A2-reentry-wait", &f);
    assert_close(out.setpoints.ev_limit_kw, 0.0);
    assert_string_equal(out.reason, "ev:waiting");
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_INACTIVE);

    f.in.clock.ts_ms = 6000;
    out = step_ok("A2-reentry-active", &f);
    assert_close(out.setpoints.ev_limit_kw, 200.0);
    assert_string_equal(out.reason, "ev:active");
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_ACTIVE);
}

/* No vehicle is OK with the configured minimum, not IDLE: the phase is
 * enabled and the trigger's IDLE target is a real limit. */
static void test_no_vehicle_min_limit(void **unused) {
    (void)unused;
    fixture_t f;
    fixture_init(&f);
    f.in.system.ev_p_kw = 0.0;
    f.in.grid.p_kw = 800.0;
    f.in.clock.ts_ms = 1000;

    iems_strategy_output_t out = step_ok("A2", &f);
    assert_close(out.setpoints.ev_limit_kw, EV_MIN);
    assert_string_equal(out.reason, "ev:idle");
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_INACTIVE);
    assert_false(f.ctx.phase.trigger.active);
    assert_false(f.ctx.phase.trigger.trigger);
}

/* Two ticks from no vehicle: the 2 s presence delay elapses and the entry
 * target is floor((1000-800)*1) = 200 kW. */
static void test_trigger_entry(void **unused) {
    (void)unused;
    fixture_t f;
    fixture_init(&f);
    f.in.system.ev_p_kw = 1.5;
    f.in.grid.p_kw = 800.0;

    f.in.clock.ts_ms = 1000;
    iems_strategy_output_t out = step_ok("A3-wait", &f);
    assert_close(out.setpoints.ev_limit_kw, 0.0);
    assert_string_equal(out.reason, "ev:waiting");
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_INACTIVE);
    assert_true(f.ctx.phase.trigger.trigger);
    assert_int_equal(f.ctx.phase.trigger.trigger_since_ms, 1000u);

    f.in.clock.ts_ms = 3000;
    out = step_ok("A3-entry", &f);
    assert_close(out.setpoints.ev_limit_kw, 200.0);
    assert_string_equal(out.reason, "ev:active");
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(f.ctx.phase.active.prev_target_kw, 200.0);
    assert_false(f.ctx.phase.trigger.active);
}

/* A3: the port's overload start is the active stage's expansion_start, not
 * pcu_target_power. ACTIVE + latched overload, cp 499, max_grid 100:
 *   overload_start 50  -> expansion 50  -> adjust floor(100-50)=50 -> 449
 *   overload_start 180 -> adjust max(100-180,0)=0 -> 499
 * A non-positive or NaN field keeps ctx expansion 700 (A5b), also 499. */
static void test_a3_overload_start_mapping(void **unused) {
    (void)unused;
    const double starts[] = {50.0, 180.0};
    const double expected[] = {449.0, 499.0};
    const char *tags[] = {"A3-start-50", "A3-start-180"};
    for (size_t i = 0; i < 2; i++) {
        fixture_t f;
        fixture_init(&f);
        f.ctx.phase.phase = IEMS_EV_PHASE_ACTIVE;
        f.ctx.phase.active.prev_target_kw = 499.0;
        f.ctx.phase_cfg.active_cfg.expansion_start_kw = 700.0;
        f.in.grid.s_kva = 1100.0;
        f.ctx.max_grid_kw = 100.0;
        f.cfg.u.ev.max_load_kw = 0.0;
        f.cfg.u.ev.overload_start_kw = starts[i];
        f.in.system.ev_p_kw = 499.0;
        f.in.grid.p_kw = 800.0;

        f.in.clock.ts_ms = 10000;
        step_ok(tags[i], &f);
        f.in.clock.ts_ms = 13000;
        iems_strategy_output_t out = step_ok(tags[i], &f);
        assert_close(out.setpoints.ev_limit_kw, expected[i]);
        assert_string_equal(out.reason, "ev:overload");
        assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_ACTIVE);
    }
}

/* A4: ACTIVE overload runs on apparent power and uses max_grid minus the
 * expansion start; the BESS/stable flags gate the 8 s UP adjustment. */
static void test_a4_active_overload_and_bess(void **unused) {
    (void)unused;
    fixture_t f;
    fixture_init(&f);
    f.ctx.phase.phase = IEMS_EV_PHASE_ACTIVE;
    f.ctx.phase.active.prev_target_kw = 200.0;
    f.in.grid.s_kva = 1100.0;
    f.ctx.max_grid_kw = 850.0;
    f.in.system.ev_p_kw = 100.0;
    f.in.grid.p_kw = 800.0;

    f.in.clock.ts_ms = 10000;
    iems_strategy_output_t out = step_ok("A4-overload-latch", &f);
    assert_close(out.setpoints.ev_limit_kw, 200.0);
    assert_string_equal(out.reason, "ev:active");
    f.in.clock.ts_ms = 13000;
    out = step_ok("A4-overload", &f);
    assert_close(out.setpoints.ev_limit_kw, 50.0);
    assert_string_equal(out.reason, "ev:overload");
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_ACTIVE);

    fixture_init(&f);
    f.ctx.phase.phase = IEMS_EV_PHASE_ACTIVE;
    f.ctx.phase.active.prev_target_kw = 200.0;
    f.ctx.bess_active = true;
    f.ctx.grid_power_stable = false;
    f.in.system.ev_p_kw = 499.0;
    f.in.grid.p_kw = 800.0;

    f.in.clock.ts_ms = 20000;
    out = step_ok("A4-bess-unstable", &f);
    assert_close(out.setpoints.ev_limit_kw, 200.0);
    f.ctx.grid_power_stable = true;
    f.in.clock.ts_ms = 30000;
    out = step_ok("A4-bess-stable-wait", &f);
    assert_close(out.setpoints.ev_limit_kw, 200.0);
    f.in.clock.ts_ms = 38000;
    out = step_ok("A4-bess-stable-up", &f);
    assert_close(out.setpoints.ev_limit_kw, 699.0);
}

/* A5: positive u.ev fields override the context threshold/expansion; zero and
 * negative fields keep the context values. */
static void test_a5_mapping(void **unused) {
    (void)unused;
    fixture_t f;
    iems_strategy_output_t out;
    fixture_init(&f);
    f.ctx.grid_threshold_kw = 900.0;
    f.ctx.phase_cfg.active_cfg.expansion_start_kw = 700.0;
    f.cfg.u.ev.max_load_kw = 1000.0;
    f.cfg.u.ev.overload_start_kw = 800.0;
    f.in.system.ev_p_kw = 1.5;
    f.in.grid.p_kw = 850.0;

    f.in.clock.ts_ms = 1000;
    step_ok("A5-override-wait", &f);
    f.in.clock.ts_ms = 3000;
    out = step_ok("A5-override-entry", &f);
    assert_close(out.setpoints.ev_limit_kw, 150.0);

    f.in.grid.s_kva = 1100.0;
    f.in.system.ev_p_kw = 100.0;
    f.in.clock.ts_ms = 10000;
    step_ok("A5-override-latch", &f);
    f.in.clock.ts_ms = 13000;
    out = step_ok("A5-override-overload", &f);
    assert_close(out.setpoints.ev_limit_kw, 50.0);

    fixture_init(&f);
    f.ctx.grid_threshold_kw = 900.0;
    f.ctx.phase_cfg.active_cfg.expansion_start_kw = 700.0;
    f.cfg.u.ev.max_load_kw = 0.0;
    f.cfg.u.ev.overload_start_kw = 0.0;
    f.in.system.ev_p_kw = 1.5;
    f.in.grid.p_kw = 850.0;
    f.in.clock.ts_ms = 1000;
    step_ok("A5-retain-wait", &f);
    f.in.clock.ts_ms = 3000;
    out = step_ok("A5-retain-entry", &f);
    assert_close(out.setpoints.ev_limit_kw, 50.0);

    f.in.grid.s_kva = 1100.0;
    f.in.system.ev_p_kw = 100.0;
    f.in.clock.ts_ms = 10000;
    step_ok("A5-retain-latch", &f);
    f.in.clock.ts_ms = 13000;
    out = step_ok("A5-retain-overload", &f);
    assert_close(out.setpoints.ev_limit_kw, 16.0);

    fixture_init(&f);
    f.ctx.grid_threshold_kw = 900.0;
    f.cfg.u.ev.max_load_kw = -1.0;
    f.cfg.u.ev.overload_start_kw = -5.0;
    f.in.system.ev_p_kw = 1.5;
    f.in.grid.p_kw = 850.0;
    f.in.clock.ts_ms = 1000;
    step_ok("A5-negative-wait", &f);
    f.in.clock.ts_ms = 3000;
    out = step_ok("A5-negative-entry", &f);
    assert_close(out.setpoints.ev_limit_kw, 50.0);
}

/* A5b: a non-positive or NaN u.ev.overload_start_kw keeps the context expansion start.
 * Overload target = max(cp - floor(max_grid - expansion_start), 16): with
 * max_grid 100 and ctx expansion 700 the retained value is
 * max(499 - floor(100-700), 16) = 499; applying -100 would give
 * 499 - floor(100-(-100)) = 299; applying NaN would make the target non-finite
 * and the active stage returns BAD_CONFIG. */
static void test_a5b_overload_start_retention(void **unused) {
    (void)unused;
    const double overrides[] = {0.0, -100.0, NAN};
    const char *tags[] = {"A5b-zero", "A5b-negative", "A5b-nan"};
    for (size_t i = 0; i < 3; i++) {
        fixture_t f;
        fixture_init(&f);
        f.ctx.grid_threshold_kw = 1000.0;
        f.ctx.phase_cfg.active_cfg.expansion_start_kw = 700.0;
        f.ctx.phase.phase = IEMS_EV_PHASE_ACTIVE;
        f.ctx.phase.active.prev_target_kw = 499.0;
        f.in.grid.s_kva = 1100.0;
        f.ctx.max_grid_kw = 100.0;
        f.cfg.u.ev.max_load_kw = 0.0;
        f.cfg.u.ev.overload_start_kw = overrides[i];
        f.in.system.ev_p_kw = 499.0;

        f.in.clock.ts_ms = 10000;
        iems_strategy_output_t out = step_ok(tags[i], &f);
        assert_close(out.setpoints.ev_limit_kw, 499.0);
        f.in.clock.ts_ms = 13000;
        out = step_ok(tags[i], &f);
        assert_close(out.setpoints.ev_limit_kw, 499.0);
        assert_string_equal(out.reason, "ev:overload");
        assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_ACTIVE);
    }
}

/* Metadata is part of the group contract: the handle must identify the EV
 * capacity DECIDE strategy and its 500 ms period. */
static void test_metadata(void **unused) {
    (void)unused;
    fixture_t f;
    fixture_init(&f);
    const iems_strategy_t *s = iems_ev_strategy(&f.ctx);
    assert_non_null(s);
    assert_non_null(s->ops);
    assert_non_null(s->ops->step);
    assert_ptr_equal(s->self, &f.ctx);
    assert_int_equal(s->kind, IEMS_STRAT_EV_CAPACITY);
    assert_int_equal(s->role, IEMS_STRAT_ROLE_DECIDE);
    assert_int_equal(s->period_ms, 500u);
}

/* A6: an explicit walk over idle, waiting, entry, overload and exit paths,
 * each still EV-only with the consumer timestamp. step_ok enforces the mask
 * and the untouched P/Q/PV/PF values. */
static void test_a6_only_ev_bit(void **unused) {
    (void)unused;
    fixture_t f;
    iems_strategy_output_t out;
    fixture_init(&f);
    f.in.grid.p_kw = 800.0;

    f.in.clock.ts_ms = 1000;
    out = step_ok("A6-idle", &f);
    assert_close(out.setpoints.ev_limit_kw, 16.0);

    f.in.system.ev_p_kw = 1.5;
    f.in.clock.ts_ms = 2000;
    out = step_ok("A6-waiting", &f);
    assert_close(out.setpoints.ev_limit_kw, 0.0);

    f.in.clock.ts_ms = 4000;
    out = step_ok("A6-entry", &f);
    assert_close(out.setpoints.ev_limit_kw, 200.0);

    f.in.grid.s_kva = 1100.0;
    f.in.system.ev_p_kw = 100.0;
    f.in.clock.ts_ms = 10000;
    step_ok("A6-overload-latch", &f);
    f.in.clock.ts_ms = 13000;
    out = step_ok("A6-overload", &f);
    assert_close(out.setpoints.ev_limit_kw, 50.0);

    fixture_init(&f);
    f.ctx.phase.phase = IEMS_EV_PHASE_ACTIVE;
    f.ctx.phase.active.prev_target_kw = 200.0;
    f.in.system.ev_p_kw = 1.0;
    f.in.clock.ts_ms = 1000;
    step_ok("A6-exit-latch", &f);
    f.in.clock.ts_ms = 11000;
    out = step_ok("A6-exit", &f);
    assert_close(out.setpoints.ev_limit_kw, 16.0);
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_INACTIVE);
}

/* A7: illegal handles and configurations are BAD_CONFIG without touching the
 * phase state, even when that state is dirty. Non-finite context values are
 * rejected by the phase modules. */
static void test_a7_bad_config(void **unused) {
    (void)unused;
    fixture_t f;
    iems_strategy_output_t out;
    iems_ev_phase_state_t before;

    fixture_init(&f);
    const iems_strategy_t *null_ctx = iems_ev_strategy(NULL);
    memset(&out, 0, sizeof out);
    assert_int_equal(null_ctx->ops->step(null_ctx->self, &f.in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.result, IEMS_STRAT_BAD_CONFIG);

    const iems_strategy_t *s = iems_ev_strategy(&f.ctx);
    assert_int_equal(s->ops->step(s->self, NULL, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(s->ops->step(s->self, &f.in, NULL), IEMS_STRAT_BAD_CONFIG);

    f.in.cfg = NULL;
    phase_dirty(&f.ctx.phase);
    before = f.ctx.phase;
    assert_int_equal(step("A7-null-cfg", &f, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0u);
    assert_state_unchanged(&before, &f.ctx.phase);

    fixture_init(&f);
    phase_dirty(&f.ctx.phase);
    f.ctx.phase.phase = IEMS_EV_PHASE_INACTIVE;
    f.ctx.phase.trigger.active = false;
    f.ctx.phase_cfg.trigger_cfg.ratio = NAN;
    before = f.ctx.phase;
    assert_int_equal(step("A7-bad-phase-cfg", &f, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0u);
    assert_state_unchanged(&before, &f.ctx.phase);

    fixture_init(&f);
    phase_dirty(&f.ctx.phase);
    f.ctx.grid_threshold_kw = NAN;
    f.in.system.ev_p_kw = 0.0;
    before = f.ctx.phase;
    assert_int_equal(step("A7-nan-threshold", &f, &out), IEMS_STRAT_BAD_CONFIG);
    assert_state_unchanged(&before, &f.ctx.phase);

    fixture_init(&f);
    phase_dirty(&f.ctx.phase);
    f.ctx.cp_max_kw = NAN;
    f.in.system.ev_p_kw = 100.0;
    before = f.ctx.phase;
    assert_int_equal(step("A7-nan-cp-max", &f, &out), IEMS_STRAT_BAD_CONFIG);
    assert_state_unchanged(&before, &f.ctx.phase);

    fixture_init(&f);
    phase_dirty(&f.ctx.phase);
    f.in.grid.s_kva = NAN;
    f.in.system.ev_p_kw = 499.0;
    before = f.ctx.phase;
    assert_int_equal(step("A7-nan-apparent", &f, &out), IEMS_STRAT_BAD_CONFIG);
    assert_state_unchanged(&before, &f.ctx.phase);
}

static uint64_t rng_state;

static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return rng_state = x;
}

static double rng_unit(void) {
    return (double)(rng_next() >> 11) / 9007199254740992.0;
}

static double rng_between(double lo, double hi) {
    return lo + (hi - lo) * rng_unit();
}

static void property_check(bool ok, int tick, const char *what) {
    if (!ok) {
        printf("property violation tick=%d: %s\n", tick, what);
    }
    assert_true(ok);
}

/* A8: 10000 deterministic random ticks. The adapter never writes a non-EV
 * bit, disabled ticks are IDLE and zero the phase state, enabled ticks are OK
 * or BAD_CONFIG, BAD_CONFIG preserves the state, OK targets are finite, and
 * the same pre-state/input replays the same output and next state. */
static void test_a8_property_10k(void **unused) {
    (void)unused;
    rng_state = 0x9E3779B97F4A7C15ull;
    fixture_t f;
    fixture_init(&f);
    const iems_strategy_t *s = iems_ev_strategy(&f.ctx);
    uint64_t now = 0;
    int ok_ticks = 0;
    int idle_ticks = 0;
    int bad_ticks = 0;
    int enabled_ticks = 0;
    int disabled_ticks = 0;
    int overrides = 0;
    int entries = 0;
    int exits = 0;

    for (int tick = 0; tick < 10000; tick++) {
        f.ctx.enabled = (rng_next() & 1u) != 0;
        f.cfg.u.ev.enable = (rng_next() & 1u) != 0;
        f.in.auto_mode = (rng_next() % 4u) != 0;
        uint64_t pick = rng_next() % 5u;
        if (pick == 0) {
            f.cfg.u.ev.max_load_kw = -1.0;
        } else if (pick == 1) {
            f.cfg.u.ev.max_load_kw = 0.0;
        } else {
            f.cfg.u.ev.max_load_kw = rng_between(500.0, 1500.0);
            overrides++;
        }
        pick = rng_next() % 5u;
        if (pick == 0) {
            f.cfg.u.ev.overload_start_kw = -5.0;
        } else if (pick == 1) {
            f.cfg.u.ev.overload_start_kw = 0.0;
        } else {
            f.cfg.u.ev.overload_start_kw = rng_between(100.0, 1000.0);
            overrides++;
        }
        f.ctx.grid_threshold_kw = (rng_next() % 20u == 0) ? NAN : rng_between(800.0, 1100.0);
        f.ctx.cp_max_kw = rng_between(0.0, 600.0);
        f.ctx.max_grid_kw = rng_between(0.0, 1000.0);
        f.in.grid.s_kva = rng_between(0.0, 1400.0);
        f.ctx.bess_active = (rng_next() & 1u) != 0;
        f.ctx.grid_power_stable = (rng_next() & 1u) != 0;

        if (rng_next() % 10u == 0) {
            uint64_t drop = 1u + rng_next() % 20000u;
            now = now > drop ? now - drop : 0;
        } else {
            now += rng_next() % 5001u;
        }
        f.in.clock.ts_ms = now;
        f.in.grid.p_kw = rng_between(0.0, 1400.0);
        switch (rng_next() % 4u) {
            case 0:
                f.in.system.ev_p_kw = 0.5; /* exit bait */
                break;
            case 1:
                f.in.system.ev_p_kw = 1.5; /* entry bait */
                break;
            case 2:
                f.in.system.ev_p_kw = rng_between(0.0, 2.0);
                break;
            default:
                f.in.system.ev_p_kw = rng_between(0.0, 550.0);
                break;
        }
        if (rng_next() % 40u == 0) f.in.system.ev_p_kw = NAN;

        const iems_ev_phase_state_t before = f.ctx.phase;
        const bool enabled = f.ctx.enabled && f.cfg.u.ev.enable && f.in.auto_mode;
        iems_strategy_output_t out;
        memset(&out, 0xA5, sizeof out);
        iems_strategy_result_t rc = s->ops->step(s->self, &f.in, &out);

        const bool mask_ok = out.setpoints.valid_mask == 0u || out.setpoints.valid_mask == EV_BIT;
        property_check(mask_ok, tick, "mask is 0 or EV_LIMIT");
        property_check(out.setpoints.pcs_p_kw == 0.0 && out.setpoints.pcs_q_kvar == 0.0 &&
                           out.setpoints.pv_limit_kw == 0.0 && out.setpoints.pf_target == 0.0,
                       tick, "P/Q/PV/PF untouched");
        property_check(rc == out.result, tick, "return code mirrors out->result");
        property_check(out.setpoints.ts_ms == now, tick, "ts is clock.ts_ms");

        switch (rc) {
            case IEMS_STRAT_OK:
                ok_ticks++;
                property_check(out.setpoints.valid_mask == EV_BIT, tick, "OK sets EV");
                property_check(isfinite(out.setpoints.ev_limit_kw), tick, "target finite");
                property_check(out.reason != NULL, tick, "OK has a static reason");
                break;
            case IEMS_STRAT_IDLE:
                idle_ticks++;
                property_check(out.setpoints.valid_mask == 0u, tick, "IDLE no bits");
                property_check(!enabled, tick, "IDLE implies disabled or auto off");
                property_check(phase_state_is_zero(&f.ctx.phase), tick,
                               "IDLE zeroes the phase state");
                break;
            case IEMS_STRAT_BAD_CONFIG:
                bad_ticks++;
                property_check(out.setpoints.valid_mask == 0u, tick, "BAD no bits");
                property_check(phase_state_equal(&f.ctx.phase, &before), tick,
                               "BAD keeps the state");
                break;
            default:
                property_check(false, tick, "result enum is known");
                break;
        }

        if (enabled) {
            enabled_ticks++;
            property_check(rc != IEMS_STRAT_IDLE, tick, "enabled tick never IDLE");
        } else {
            disabled_ticks++;
            property_check(rc == IEMS_STRAT_IDLE, tick, "disabled tick is IDLE");
        }
        if (before.phase == IEMS_EV_PHASE_INACTIVE && f.ctx.phase.phase == IEMS_EV_PHASE_ACTIVE) {
            entries++;
        }
        if (before.phase == IEMS_EV_PHASE_ACTIVE && f.ctx.phase.phase == IEMS_EV_PHASE_INACTIVE) {
            exits++;
        }

        if (tick % 97 == 0) {
            const iems_ev_phase_state_t after = f.ctx.phase;
            iems_strategy_output_t replay;
            memset(&replay, 0xA5, sizeof replay);
            f.ctx.phase = before;
            iems_strategy_result_t replay_rc = s->ops->step(s->self, &f.in, &replay);
            property_check(replay_rc == rc, tick, "deterministic return code");
            property_check(replay.setpoints.valid_mask == out.setpoints.valid_mask &&
                               replay.setpoints.ev_limit_kw == out.setpoints.ev_limit_kw,
                           tick, "deterministic setpoints");
            property_check(replay.reason == out.reason, tick, "deterministic reason");
            property_check(phase_state_equal(&f.ctx.phase, &after), tick,
                           "deterministic next state");
        }
    }

    printf(
        "property: 10000 ticks, ok=%d idle=%d bad_config=%d enabled=%d disabled=%d "
        "overrides=%d entries=%d exits=%d, 0 violations\n",
        ok_ticks, idle_ticks, bad_ticks, enabled_ticks, disabled_ticks, overrides, entries, exits);
    property_check(ok_ticks > 0, -1, "generator reached OK");
    property_check(idle_ticks > 0, -1, "generator reached IDLE");
    property_check(bad_ticks > 0, -1, "generator reached BAD_CONFIG");
    property_check(enabled_ticks > 0, -1, "generator reached enabled ticks");
    property_check(disabled_ticks > 0, -1, "generator reached disabled ticks");
    property_check(overrides > 0, -1, "generator reached overrides");
    property_check(entries > 0, -1, "generator reached an entry");
    property_check(exits > 0, -1, "generator reached an exit");
}

/* A11: one-slot group pass-through. The role-DECIDE adapter rides the
 * economic slot with the other slots NULL, so final.result is OK and the
 * group copies the EV-only output unchanged. The production g.ev slot merges
 * the same EV_LIMIT bit; this vector is not arbitration (with
 * soc_keep/anti_rev present the DECIDE slot is the P channel and can envelope
 * or discard the EV output). */
static void test_a11_group_integration(void **unused) {
    (void)unused;
    fixture_t f;
    fixture_init(&f);
    iems_strategy_group_t g = {0};
    g.economic = iems_ev_strategy(&f.ctx);
    iems_strategy_output_t final;

    f.in.system.ev_p_kw = 0.0;
    f.in.grid.p_kw = 800.0;
    f.in.clock.ts_ms = 1000;
    assert_int_equal(iems_strategy_group_step(&g, &f.in, &final), IEMS_STRAT_OK);
    assert_int_equal(final.result, IEMS_STRAT_OK);
    assert_int_equal(final.setpoints.valid_mask, EV_BIT);
    assert_close(final.setpoints.ev_limit_kw, EV_MIN);
    assert_string_equal(final.reason, "ev:idle");
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 0.0);
    assert_int_equal(final.setpoints.ts_ms, 1000u);

    f.in.system.ev_p_kw = 1.5;
    f.in.clock.ts_ms = 2000;
    assert_int_equal(iems_strategy_group_step(&g, &f.in, &final), IEMS_STRAT_OK);
    assert_close(final.setpoints.ev_limit_kw, 0.0);

    f.in.clock.ts_ms = 4000;
    assert_int_equal(iems_strategy_group_step(&g, &f.in, &final), IEMS_STRAT_OK);
    assert_int_equal(final.setpoints.valid_mask, EV_BIT);
    assert_close(final.setpoints.ev_limit_kw, 200.0);
    assert_string_equal(final.reason, "ev:active");
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 0.0);
    assert_int_equal(f.ctx.phase.phase, IEMS_EV_PHASE_ACTIVE);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_disabled),
        cmocka_unit_test(test_a2_disable_reenable),
        cmocka_unit_test(test_no_vehicle_min_limit),
        cmocka_unit_test(test_trigger_entry),
        cmocka_unit_test(test_a3_overload_start_mapping),
        cmocka_unit_test(test_a4_active_overload_and_bess),
        cmocka_unit_test(test_a5_mapping),
        cmocka_unit_test(test_a5b_overload_start_retention),
        cmocka_unit_test(test_a6_only_ev_bit),
        cmocka_unit_test(test_a7_bad_config),
        cmocka_unit_test(test_a8_property_10k),
        cmocka_unit_test(test_metadata),
        cmocka_unit_test(test_a11_group_integration),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
