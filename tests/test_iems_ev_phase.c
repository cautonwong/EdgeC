/**
 * @file test_iems_ev_phase.c
 * @brief P5-03c behavior tests for the pure EV INACTIVE<->ACTIVE phase composer.
 *
 * Expected values come from the ticket five-column spec and live v3
 * strategy_chargingpile.c:610-813, never from a run of the implementation:
 *   A1: cp 0 < 1.0 -> trigger IDLE, target min 16, phase stays INACTIVE;
 *       cp 1.0 meets the v3:663 `>= 1.0` presence gate -> WAITING, target 0.
 *       A NULL state is the zero state.
 *   A2: cp 1.5 at now 1000 latches the 2 s trigger; at now 3000
 *       adjust = floor((1000-800)*1) = 200, capped to max 500 -> target 200,
 *       phase ACTIVE, active.prev_target 200, trigger.active cleared.
 *   A3: ACTIVE branches through the composer: p_diff 498.5 > reduce 10 ->
 *       WAITING_DOWN; p_diff 2.5 < add 5 -> 8 s UP gives 100.5 + 200 =
 *       300.5; p_diff 7 in [5,10] -> STABLE at 10 s; grid 1000 at the
 *       threshold latches overload, 3 s later OVERLOAD gives
 *       max(100 - floor(850-800), 16) = 50; an overload tick skips exit;
 *       bess_active with an unstable grid disables adjustment. v3:570 uses
 *       apparent power for overload while v3:651 uses active power for
 *       trigger/active, tested in both directions.
 *   A4: cp 1.0 exit latch at 1000 fires at 11000: target min 16,
 *       to_inactive, phase INACTIVE, all sub-states zero. At exactly cp 1.0
 *       the next INACTIVE tick is WAITING (v3:663 gate), not IDLE; IDLE/min
 *       needs cp < 1.0, so the restart case uses 0.9. A cp > 1.0 tick resets
 *       the exit latch, so the next cp 1.0 tick restarts the 10 s timer.
 *   A5: INACTIVE ticks never touch overload (grid above threshold leaves
 *       last_over 222); ACTIVE ticks never touch trigger; the trigger-entry
 *       tick does not consult overload either.
 *   A6: trigger/overload/active BAD_CONFIG aborts the whole tick, target 0,
 *       next_state equal to the input state; an overload result from the
 *       same tick is discarded when the active stage fails. An INACTIVE
 *       phase with trigger.active set is corrupt and becomes BAD_CONFIG.
 *   A7: backwards clocks block trigger/up/down/exit delays; the overload
 *       latch follows the overload module (grid refreshes last_over, the
 *       enter delay is blocked by now < since, recovery counts from the last
 *       overload tick).
 *   S21: a trigger entry normalizes a pre-dirty active sub-state to only
 *       prev_target = target (v3:813), clearing up/down/stable/exit.
 *   S23: the configured overload enter/recover delays are passed through;
 *       enter fires at exactly 1000 ms and recovery at exactly 2000 ms.
 *   A8: 10000 deterministic random ticks assert migration, BAD_CONFIG
 *       state preservation, entry seeding, exit clearing, phase isolation
 *       and finite targets, 0 violations.
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_ev_phase.h"

#define PH_MIN 16.0
#define PH_MAX 500.0
#define CLOSE 1e-9

static iems_ev_phase_cfg_t cfg_default(void) {
    iems_ev_phase_cfg_t cfg = {0};
    cfg.trigger_cfg.min_limit_kw = PH_MIN;
    cfg.trigger_cfg.max_limit_kw = PH_MAX;
    cfg.trigger_cfg.ratio = 1.0;
    cfg.trigger_cfg.trigger_delay_ms = IEMS_EV_TRIGGER_DEFAULT_DELAY_MS;
    cfg.active_cfg.min_limit_kw = PH_MIN;
    cfg.active_cfg.max_limit_kw = PH_MAX;
    cfg.active_cfg.add_threshold_kw = 5.0;
    cfg.active_cfg.reduce_threshold_kw = 10.0;
    cfg.active_cfg.ratio = 1.0;
    cfg.active_cfg.expansion_start_kw = 800.0;
    cfg.active_cfg.up_delay_ms = IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS;
    cfg.active_cfg.down_delay_ms = IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS;
    cfg.active_cfg.stable_delay_ms = IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS;
    cfg.active_cfg.exit_delay_ms = IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS;
    cfg.overload_enter_delay_ms = 3000;
    cfg.overload_recover_delay_ms = 5000;
    return cfg;
}

static iems_ev_phase_input_t input(double cp, double grid, uint64_t now) {
    iems_ev_phase_input_t in = {0};
    in.cp_current_kw = cp;
    in.cp_max_kw = PH_MAX;
    in.grid_kw = grid;
    in.grid_apparent_kw = grid;
    in.grid_threshold_kw = 1000.0;
    in.max_grid_kw = 850.0;
    in.now_ms = now;
    return in;
}

static iems_ev_phase_input_t input_full(double cp, double cp_max, double grid, uint64_t now) {
    iems_ev_phase_input_t in = input(cp, grid, now);
    in.cp_max_kw = cp_max;
    return in;
}

static iems_ev_phase_state_t active_state(double prev) {
    iems_ev_phase_state_t st = {0};
    st.phase = IEMS_EV_PHASE_ACTIVE;
    st.active.prev_target_kw = prev;
    return st;
}

static void print_phase_state(const char *tag, const iems_ev_phase_state_t *st) {
    printf("%s phase=%d trig={a=%d t=%d since=%" PRIu64 "} ovl={l=%d since=%" PRIu64
           " a=%d last=%" PRIu64 "} act={prev=%.3f up=%d/%" PRIu64 " down=%d/%" PRIu64
           " stable=%d/%" PRIu64 " exit=%d/%" PRIu64 "}",
           tag, (int)st->phase, (int)st->trigger.active, (int)st->trigger.trigger,
           st->trigger.trigger_since_ms, (int)st->overload.latched, st->overload.since_ms,
           (int)st->overload.active, st->overload.last_over_ms, st->active.prev_target_kw,
           (int)st->active.up_trigger, st->active.up_since_ms, (int)st->active.down_trigger,
           st->active.down_since_ms, (int)st->active.stable, st->active.stable_since_ms,
           (int)st->active.exit_trigger, st->active.exit_since_ms);
}

static iems_ev_phase_decision_t step(const char *tag, const iems_ev_phase_cfg_t *cfg,
                                     const iems_ev_phase_state_t *state, iems_ev_phase_input_t in) {
    iems_ev_phase_decision_t d = iems_ev_phase_evaluate(cfg, state, &in);
    printf(
        "%s in={cp=%.3f cp_max=%.3f grid=%.3f thr=%.3f max_grid=%.3f bess=%d "
        "gstable=%d now=%" PRIu64 "} ",
        tag, in.cp_current_kw, in.cp_max_kw, in.grid_kw, in.grid_threshold_kw, in.max_grid_kw,
        (int)in.bess_active, (int)in.grid_power_stable, in.now_ms);
    iems_ev_phase_state_t prev = state != NULL ? *state : (iems_ev_phase_state_t){0};
    print_phase_state("prev", &prev);
    printf(" -> status=%d phase=%d target=%.3f inactive=%d reasons={t=%d a=%d o=%d} ",
           (int)d.status, (int)d.phase, d.target_kw, (int)d.to_inactive, (int)d.trigger_reason,
           (int)d.active_reason, (int)d.overload_reason);
    print_phase_state("next", &d.next_state);
    printf("\n");
    return d;
}

static void assert_close(double actual, double expected) {
    assert_true(fabs(actual - expected) < CLOSE);
}

static void assert_trigger_state(const iems_ev_trigger_state_t *st, bool active, bool trigger,
                                 uint64_t since) {
    assert_int_equal(st->active, active);
    assert_int_equal(st->trigger, trigger);
    assert_int_equal(st->trigger_since_ms, since);
}

static void assert_overload_state(const iems_ev_overload_state_t *st, bool latched, uint64_t since,
                                  bool active, uint64_t last_over) {
    assert_int_equal(st->latched, latched);
    assert_int_equal(st->since_ms, since);
    assert_int_equal(st->active, active);
    assert_int_equal(st->last_over_ms, last_over);
}

static void assert_active_state_only_prev(const iems_ev_active_state_t *st, double prev) {
    assert_close(st->prev_target_kw, prev);
    assert_false(st->up_trigger);
    assert_int_equal(st->up_since_ms, 0);
    assert_false(st->down_trigger);
    assert_int_equal(st->down_since_ms, 0);
    assert_false(st->stable);
    assert_int_equal(st->stable_since_ms, 0);
    assert_false(st->exit_trigger);
    assert_int_equal(st->exit_since_ms, 0);
}

static void assert_active_state_zero(const iems_ev_active_state_t *st) {
    assert_active_state_only_prev(st, 0.0);
}

static void assert_phase_state_equal(const iems_ev_phase_state_t *expected,
                                     const iems_ev_phase_state_t *actual) {
    assert_int_equal(actual->phase, expected->phase);
    assert_int_equal(actual->trigger.active, expected->trigger.active);
    assert_int_equal(actual->trigger.trigger, expected->trigger.trigger);
    assert_int_equal(actual->trigger.trigger_since_ms, expected->trigger.trigger_since_ms);
    assert_int_equal(actual->overload.latched, expected->overload.latched);
    assert_int_equal(actual->overload.since_ms, expected->overload.since_ms);
    assert_int_equal(actual->overload.active, expected->overload.active);
    assert_int_equal(actual->overload.last_over_ms, expected->overload.last_over_ms);
    assert_close(actual->active.prev_target_kw, expected->active.prev_target_kw);
    assert_int_equal(actual->active.up_trigger, expected->active.up_trigger);
    assert_int_equal(actual->active.up_since_ms, expected->active.up_since_ms);
    assert_int_equal(actual->active.down_trigger, expected->active.down_trigger);
    assert_int_equal(actual->active.down_since_ms, expected->active.down_since_ms);
    assert_int_equal(actual->active.stable, expected->active.stable);
    assert_int_equal(actual->active.stable_since_ms, expected->active.stable_since_ms);
    assert_int_equal(actual->active.exit_trigger, expected->active.exit_trigger);
    assert_int_equal(actual->active.exit_since_ms, expected->active.exit_since_ms);
}

/* A1: no vehicle stays INACTIVE with the trigger minimum; a NULL state is the
 * zero state. The presence boundary is pinned separately in A4. */
static void test_a1_inactive_idle(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();

    iems_ev_phase_decision_t d = step("A1", &cfg, NULL, input(0.0, 800.0, 1000));
    assert_int_equal(d.status, IEMS_EV_PHASE_OK);
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_close(d.target_kw, PH_MIN);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_IDLE);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_DEADBAND);
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_OK);
    assert_false(d.to_inactive);
    assert_int_equal(d.next_state.phase, IEMS_EV_PHASE_INACTIVE);
    assert_trigger_state(&d.next_state.trigger, false, false, 0);
    assert_overload_state(&d.next_state.overload, false, 0, false, 0);
    assert_active_state_zero(&d.next_state.active);
}

/* A2: 2 s trigger latch then entry; the entry tick seeds active.prev_target. */
static void test_a2_trigger_entry(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();

    iems_ev_phase_decision_t d = step("A2-wait", &cfg, NULL, input(1.5, 800.0, 1000));
    assert_int_equal(d.status, IEMS_EV_PHASE_OK);
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_WAITING);
    assert_false(d.to_inactive);
    assert_trigger_state(&d.next_state.trigger, false, true, 1000);

    d = step("A2-fire", &cfg, &d.next_state, input(1.5, 800.0, 3000));
    assert_int_equal(d.status, IEMS_EV_PHASE_OK);
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(d.target_kw, 200.0);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_false(d.to_inactive);
    assert_int_equal(d.next_state.phase, IEMS_EV_PHASE_ACTIVE);
    assert_trigger_state(&d.next_state.trigger, false, false, 1000);
    assert_active_state_only_prev(&d.next_state.active, 200.0);
    assert_overload_state(&d.next_state.overload, false, 0, false, 0);
}

/* S21: a trigger entry must normalize a pre-dirty active sub-state to only
 * prev_target = the entry target. v3:813 seeds prev_target on the entry tick;
 * no adjustment state may survive the INACTIVE phase. */
static void test_s21_entry_normalizes_active(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();
    iems_ev_phase_state_t st = {0};
    st.active.prev_target_kw = 999.0;
    st.active.up_trigger = true;
    st.active.up_since_ms = 1;
    st.active.down_trigger = true;
    st.active.down_since_ms = 2;
    st.active.stable = true;
    st.active.stable_since_ms = 3;
    st.active.exit_trigger = true;
    st.active.exit_since_ms = 4;
    st.trigger.trigger = true;
    st.trigger.trigger_since_ms = 0;

    iems_ev_phase_decision_t d = step("S21", &cfg, &st, input(1.5, 800.0, 2000));
    assert_int_equal(d.status, IEMS_EV_PHASE_OK);
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 200.0);
    assert_active_state_only_prev(&d.next_state.active, 200.0);
}

/* A3: every ACTIVE branch through the composer, in v3 order. */
static void test_a3_active_branches(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();

    /* p_diff = 500 - 1.5 = 498.5 > reduce 10 -> DOWN latch, target prev 200. */
    iems_ev_phase_state_t st = active_state(200.0);
    iems_ev_phase_decision_t d = step("A3-down", &cfg, &st, input(1.5, 800.0, 4000));
    assert_int_equal(d.status, IEMS_EV_PHASE_OK);
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(d.target_kw, 200.0);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_IDLE);
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_OK);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_false(d.to_inactive);
    assert_true(d.next_state.active.down_trigger);
    assert_int_equal(d.next_state.active.down_since_ms, 4000);
    assert_false(d.next_state.active.up_trigger);
    assert_overload_state(&d.next_state.overload, false, 0, false, 0);
    assert_trigger_state(&d.next_state.trigger, false, false, 0);

    /* p_diff = 103 - 100.5 = 2.5 < add 5 -> 8 s UP; adjust 200 -> 300.5. */
    st = active_state(100.0);
    d = step("A3-up-latch", &cfg, &st, input_full(100.5, 103.0, 800.0, 1000));
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_UP);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.active.up_trigger);
    assert_int_equal(d.next_state.active.up_since_ms, 1000);
    d = step("A3-up-fire", &cfg, &d.next_state, input_full(100.5, 103.0, 800.0, 9000));
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_UP);
    assert_close(d.target_kw, 300.5);
    assert_false(d.next_state.active.up_trigger);
    assert_int_equal(d.next_state.active.up_since_ms, 1000);

    /* p_diff = 107 - 100 = 7 in [5,10]; 10 s stable timer -> STABLE. */
    st = active_state(150.0);
    d = step("A3-stable", &cfg, &st, input_full(100.0, 107.0, 800.0, 10000));
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_STABLE);
    assert_close(d.target_kw, 150.0);
    assert_true(d.next_state.active.stable);
    assert_int_equal(d.next_state.active.stable_since_ms, 0);

    /* grid 1000 == threshold latches overload (v3:561 `>=`); after 3 s the
     * OVERLOAD arm takes max(100 - floor(850-800), 16) = 50. */
    st = active_state(200.0);
    d = step("A3-ovl-latch", &cfg, &st, input(100.0, 1000.0, 1000));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_PENDING);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_close(d.target_kw, 200.0);
    assert_overload_state(&d.next_state.overload, true, 1000, false, 1000);
    d = step("A3-ovl-fires", &cfg, &d.next_state, input(100.0, 1000.0, 4000));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_ACTIVE);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_close(d.target_kw, 50.0);
    assert_false(d.to_inactive);
    assert_overload_state(&d.next_state.overload, false, 1000, true, 4000);
    assert_false(d.next_state.active.up_trigger);
    assert_false(d.next_state.active.down_trigger);
    assert_false(d.next_state.active.stable);
    assert_int_equal(d.next_state.active.stable_since_ms, 4000);

    /* v3's overload arm breaks before the exit block, so an overload tick
     * never fires the vehicle-gone latch even at cp 1.0. */
    st = active_state(200.0);
    st.overload.latched = true;
    st.overload.since_ms = 17000;
    st.overload.last_over_ms = 19000;
    st.active.exit_trigger = true;
    st.active.exit_since_ms = 0;
    d = step("A3-ovl-exit", &cfg, &st, input(1.0, 1050.0, 20000));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_ACTIVE);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_false(d.to_inactive);
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(d.target_kw, 16.0);
    assert_true(d.next_state.active.exit_trigger);
    assert_int_equal(d.next_state.active.exit_since_ms, 0);

    /* bess_active with an unstable grid disables adjustment (v3:697). */
    st = active_state(120.0);
    iems_ev_phase_input_t in = input_full(100.0, 103.0, 800.0, 1000);
    in.bess_active = true;
    in.grid_power_stable = false;
    d = step("A3-bess", &cfg, &st, in);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_DEADBAND);
    assert_close(d.target_kw, 120.0);
    assert_false(d.next_state.active.up_trigger);
    assert_false(d.next_state.active.down_trigger);

    /* One input threshold feeds overload and trigger: with threshold 1100,
     * grid 1050 is below it (no latch), and the trigger computes
     * floor((1100-1050)*1) = 50. A separate overload threshold would drift. */
    st = active_state(200.0);
    iems_ev_phase_input_t hi = input(100.0, 1050.0, 1000);
    hi.grid_threshold_kw = 1100.0;
    d = step("A3-shared-thr-active", &cfg, &st, hi);
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_OK);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_overload_state(&d.next_state.overload, false, 0, false, 0);

    st = (iems_ev_phase_state_t){0};
    st.trigger.trigger = true;
    st.trigger.trigger_since_ms = 0;
    hi.cp_current_kw = 1.5;
    hi.now_ms = 2000;
    d = step("A3-shared-thr-trigger", &cfg, &st, hi);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(d.target_kw, 50.0);
    assert_active_state_only_prev(&d.next_state.active, 50.0);

    /* v3:570 compares apparent power for overload while v3:651 uses active
     * power for trigger/active. Apparent above the threshold with active
     * power below must still overload. */
    st = active_state(200.0);
    iems_ev_phase_input_t app = input(100.0, 800.0, 1000);
    app.grid_apparent_kw = 1100.0;
    d = step("A3-app-overload", &cfg, &st, app);
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_PENDING);
    assert_overload_state(&d.next_state.overload, true, 1000, false, 1000);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    app.now_ms = 4000;
    d = step("A3-app-overload-fire", &cfg, &d.next_state, app);
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_ACTIVE);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_close(d.target_kw, 50.0);
    assert_true(d.next_state.overload.active);

    /* Active power above the threshold with apparent power below must not
     * overload. */
    st = active_state(200.0);
    iems_ev_phase_input_t act = input(100.0, 1100.0, 1000);
    act.grid_apparent_kw = 800.0;
    d = step("A3-active-grid-only", &cfg, &st, act);
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_OK);
    assert_overload_state(&d.next_state.overload, false, 0, false, 0);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_close(d.target_kw, 200.0);
}

/* A4: exit after 10 s at cp 1.0, then the INACTIVE restart boundary. The
 * ticket says the next cp=1.0 tick gives min; v3:663's `>= 1.0` presence gate
 * makes it WAITING/0, so IDLE/min uses cp 0.9. */
static void test_a4_exit_and_restart(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();
    iems_ev_phase_state_t st = active_state(200.0);

    iems_ev_phase_decision_t d = step("A4-latch", &cfg, &st, input(1.0, 800.0, 1000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_false(d.to_inactive);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_close(d.target_kw, 200.0);
    assert_true(d.next_state.active.exit_trigger);
    assert_int_equal(d.next_state.active.exit_since_ms, 1000);

    d = step("A4-exit", &cfg, &d.next_state, input(1.0, 800.0, 11000));
    assert_int_equal(d.status, IEMS_EV_PHASE_OK);
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_close(d.target_kw, PH_MIN);
    assert_true(d.to_inactive);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_VEHICLE_GONE);
    assert_int_equal(d.next_state.phase, IEMS_EV_PHASE_INACTIVE);
    assert_trigger_state(&d.next_state.trigger, false, false, 0);
    assert_overload_state(&d.next_state.overload, false, 0, false, 0);
    assert_active_state_zero(&d.next_state.active);

    d = step("A4-restart-1.0", &cfg, &d.next_state, input(1.0, 800.0, 12000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_WAITING);
    assert_trigger_state(&d.next_state.trigger, false, true, 12000);

    d = step("A4-restart-0.9", &cfg, &d.next_state, input(0.9, 800.0, 13000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_close(d.target_kw, PH_MIN);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_IDLE);
    /* IDLE clears the trigger flag; trigger_since_ms is written only on the
     * rising edge, so the old timestamp survives (trigger header contract). */
    assert_trigger_state(&d.next_state.trigger, false, false, 12000);
}

/* Exit-latch reset at the phase level: cp > 1.0 clears the latch in
 * iems_ev_active, so the next cp <= 1.0 tick starts a fresh 10 s timer. */
static void test_a4_exit_latch_reset(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();
    iems_ev_phase_state_t st = active_state(200.0);
    st.active.exit_trigger = true;
    st.active.exit_since_ms = 1000;

    iems_ev_phase_decision_t d = step("A4-reset-cp2", &cfg, &st, input(2.0, 800.0, 2000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_false(d.to_inactive);
    assert_false(d.next_state.active.exit_trigger);
    assert_int_equal(d.next_state.active.exit_since_ms, 1000);

    d = step("A4-reset-relatch", &cfg, &d.next_state, input(1.0, 800.0, 3000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_false(d.to_inactive);
    assert_true(d.next_state.active.exit_trigger);
    assert_int_equal(d.next_state.active.exit_since_ms, 3000);

    d = step("A4-reset-12999", &cfg, &d.next_state, input(1.0, 800.0, 12999));
    assert_false(d.to_inactive);
    assert_true(d.next_state.active.exit_trigger);
    assert_int_equal(d.next_state.active.exit_since_ms, 3000);

    d = step("A4-reset-13000", &cfg, &d.next_state, input(1.0, 800.0, 13000));
    assert_true(d.to_inactive);
    assert_close(d.target_kw, PH_MIN);
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_active_state_zero(&d.next_state.active);
}

/* A5: each phase calls only its own stage modules. */
static void test_a5_phase_isolation(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();

    /* An INACTIVE tick with a distinctive overload state and a grid above the
     * threshold must not refresh last_over; 222 survives, 1000 would mean the
     * overload module ran. */
    iems_ev_phase_state_t st = {0};
    st.overload.latched = true;
    st.overload.since_ms = 111;
    st.overload.active = true;
    st.overload.last_over_ms = 222;
    iems_ev_phase_decision_t d = step("A5-inactive", &cfg, &st, input(1.5, 1050.0, 1000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_WAITING);
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_OK);
    assert_overload_state(&d.next_state.overload, true, 111, true, 222);

    /* An ACTIVE tick must not latch the trigger even though cp >= 1.0. */
    st = active_state(200.0);
    d = step("A5-active", &cfg, &st, input(1.5, 800.0, 1000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_trigger_state(&d.next_state.trigger, false, false, 0);

    /* The trigger-entry tick must not consult overload: the grid is above the
     * threshold but the supplied overload state stays byte-for-byte. */
    st = (iems_ev_phase_state_t){0};
    st.trigger.trigger = true;
    st.trigger.trigger_since_ms = 0;
    st.overload.latched = true;
    st.overload.since_ms = 111;
    st.overload.active = false;
    st.overload.last_over_ms = 222;
    d = step("A5-trigger-tick", &cfg, &st, input(1.5, 1050.0, 2000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 0.0);
    assert_active_state_only_prev(&d.next_state.active, 0.0);
    assert_overload_state(&d.next_state.overload, true, 111, false, 222);
}

/* A6: BAD_CONFIG is all-or-nothing and never mutates state. */
static void test_a6_bad_config(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();

    cfg.trigger_cfg.ratio = NAN;
    iems_ev_phase_state_t st = {0};
    st.trigger.trigger = true;
    st.trigger.trigger_since_ms = 77;
    st.overload.latched = true;
    st.overload.since_ms = 1;
    st.overload.active = true;
    st.overload.last_over_ms = 2;
    st.active.prev_target_kw = 33.0;
    st.active.up_trigger = true;
    st.active.up_since_ms = 9;
    iems_ev_phase_state_t before = st;
    iems_ev_phase_decision_t d = step("A6-trigger", &cfg, &st, input(1.5, 800.0, 1000));
    assert_int_equal(d.status, IEMS_EV_PHASE_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_false(d.to_inactive);
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_phase_state_equal(&before, &d.next_state);

    /* A non-finite shared threshold yields BAD_CONFIG with the input state.
     * This pins the all-or-nothing rule, not the stage call order: trigger,
     * overload and active all reject the same sample, so the interface cannot
     * prove which stage aborted first. */
    cfg = cfg_default();
    st = active_state(200.0);
    st.trigger.trigger_since_ms = 55;
    before = st;
    iems_ev_phase_input_t bad_in = input(100.0, 1000.0, 1000);
    bad_in.grid_threshold_kw = NAN;
    d = step("A6-overload", &cfg, &st, bad_in);
    assert_int_equal(d.status, IEMS_EV_PHASE_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_phase_state_equal(&before, &d.next_state);

    /* The overload stage succeeds here (grid 1050 latches at 1000), but the
     * active stage fails, so the overload result is discarded. */
    cfg = cfg_default();
    cfg.active_cfg.ratio = NAN;
    st = active_state(200.0);
    before = st;
    d = step("A6-active", &cfg, &st, input(100.0, 1050.0, 1000));
    assert_int_equal(d.status, IEMS_EV_PHASE_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_phase_state_equal(&before, &d.next_state);

    iems_ev_phase_input_t in = input(100.0, 800.0, 1000);
    d = iems_ev_phase_evaluate(NULL, &before, &in);
    assert_int_equal(d.status, IEMS_EV_PHASE_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_phase_state_equal(&before, &d.next_state);

    d = iems_ev_phase_evaluate(&cfg, &before, NULL);
    assert_int_equal(d.status, IEMS_EV_PHASE_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_phase_state_equal(&before, &d.next_state);
}

/* An INACTIVE phase whose trigger sub-state has active=true is inconsistent.
 * iems_ev_trigger reports NOT_INACTIVE; the composer folds that into
 * BAD_CONFIG with the whole state preserved (ticket rule 6). */
static void test_corrupt_state_bad_config(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();
    iems_ev_phase_state_t st = {0};
    st.trigger.active = true;
    st.trigger.trigger_since_ms = 3000;
    st.overload.latched = true;
    st.overload.since_ms = 7;
    st.overload.active = true;
    st.overload.last_over_ms = 8;
    iems_ev_phase_state_t before = st;

    iems_ev_phase_decision_t d = step("corrupt-inactive", &cfg, &st, input(1.5, 800.0, 1000));
    assert_int_equal(d.status, IEMS_EV_PHASE_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_false(d.to_inactive);
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_phase_state_equal(&before, &d.next_state);
}

/* A7: backwards clocks block the delays they guard; the overload latch keeps
 * the overload module's grid-driven semantics. */
static void test_a7_clock_backwards(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();

    iems_ev_phase_state_t st = {0};
    st.trigger.trigger = true;
    st.trigger.trigger_since_ms = 3000;
    iems_ev_phase_decision_t d = step("A7-trigger", &cfg, &st, input(1.5, 800.0, 1000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_INACTIVE);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.trigger_reason, IEMS_EV_TRIGGER_WAITING);
    assert_trigger_state(&d.next_state.trigger, false, true, 3000);

    st = active_state(100.0);
    st.active.up_trigger = true;
    st.active.up_since_ms = 10000;
    d = step("A7-up", &cfg, &st, input_full(100.5, 103.0, 800.0, 5000));
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_UP);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.active.up_trigger);
    assert_int_equal(d.next_state.active.up_since_ms, 10000);

    st = active_state(100.0);
    st.active.down_trigger = true;
    st.active.down_since_ms = 10000;
    d = step("A7-down", &cfg, &st, input_full(100.0, 120.0, 800.0, 5000));
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.active.down_trigger);
    assert_int_equal(d.next_state.active.down_since_ms, 10000);

    st = active_state(100.0);
    st.active.exit_trigger = true;
    st.active.exit_since_ms = 10000;
    d = step("A7-exit", &cfg, &st, input(1.0, 800.0, 5000));
    assert_int_equal(d.phase, IEMS_EV_PHASE_ACTIVE);
    assert_false(d.to_inactive);
    assert_true(d.next_state.active.exit_trigger);
    assert_int_equal(d.next_state.active.exit_since_ms, 10000);

    /* Overload module semantics: the grid refreshes last_over even backwards,
     * the enter delay is blocked because now < since. */
    st = active_state(200.0);
    st.overload.latched = true;
    st.overload.since_ms = 1000;
    st.overload.last_over_ms = 1000;
    d = step("A7-overload", &cfg, &st, input(100.0, 1050.0, 500));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_PENDING);
    assert_overload_state(&d.next_state.overload, true, 1000, false, 500);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_WAITING_DOWN);

    /* Recovery counts from the last overload tick; 2 s of 5 s keeps active. */
    st = active_state(200.0);
    st.overload.active = true;
    st.overload.last_over_ms = 1000;
    d = step("A7-recover", &cfg, &st, input(100.0, 800.0, 3000));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_RECOVERING);
    assert_true(d.next_state.overload.active);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_close(d.target_kw, 50.0);
}

/* S23: the phase must pass the configured overload delays, not the v3
 * defaults. Enter fires at exactly 1000 ms and recovery at exactly 2000 ms. */
static void test_s23_overload_delays(void **unused) {
    (void)unused;
    iems_ev_phase_cfg_t cfg = cfg_default();
    cfg.overload_enter_delay_ms = 1000;
    cfg.overload_recover_delay_ms = 2000;
    iems_ev_phase_state_t st = active_state(200.0);

    iems_ev_phase_decision_t d = step("S23-enter-latch", &cfg, &st, input(100.0, 1000.0, 1000));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_PENDING);
    assert_overload_state(&d.next_state.overload, true, 1000, false, 1000);

    d = step("S23-enter-999", &cfg, &d.next_state, input(100.0, 1000.0, 1999));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_PENDING);
    assert_false(d.next_state.overload.active);

    d = step("S23-enter-1000", &cfg, &d.next_state, input(100.0, 1000.0, 2000));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_ACTIVE);
    assert_true(d.next_state.overload.active);
    assert_int_equal(d.active_reason, IEMS_EV_ACTIVE_OVERLOAD);

    /* last_over was refreshed at 2000; 1999 ms later is still recovering. */
    d = step("S23-recover-1999", &cfg, &d.next_state, input(100.0, 800.0, 3999));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_RECOVERING);
    assert_true(d.next_state.overload.active);

    d = step("S23-recover-2000", &cfg, &d.next_state, input(100.0, 800.0, 4000));
    assert_int_equal(d.overload_reason, IEMS_EV_OVERLOAD_OK);
    assert_false(d.next_state.overload.active);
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

static bool trigger_state_equal(const iems_ev_trigger_state_t *a,
                                const iems_ev_trigger_state_t *b) {
    return a->active == b->active && a->trigger == b->trigger &&
           a->trigger_since_ms == b->trigger_since_ms;
}

static bool overload_state_equal(const iems_ev_overload_state_t *a,
                                 const iems_ev_overload_state_t *b) {
    return a->latched == b->latched && a->since_ms == b->since_ms && a->active == b->active &&
           a->last_over_ms == b->last_over_ms;
}

static bool active_state_equal(const iems_ev_active_state_t *a, const iems_ev_active_state_t *b) {
    return a->prev_target_kw == b->prev_target_kw && a->up_trigger == b->up_trigger &&
           a->up_since_ms == b->up_since_ms && a->down_trigger == b->down_trigger &&
           a->down_since_ms == b->down_since_ms && a->stable == b->stable &&
           a->stable_since_ms == b->stable_since_ms && a->exit_trigger == b->exit_trigger &&
           a->exit_since_ms == b->exit_since_ms;
}

static bool phase_state_equal(const iems_ev_phase_state_t *a, const iems_ev_phase_state_t *b) {
    return a->phase == b->phase && trigger_state_equal(&a->trigger, &b->trigger) &&
           overload_state_equal(&a->overload, &b->overload) &&
           active_state_equal(&a->active, &b->active);
}

static bool active_state_only_prev(const iems_ev_active_state_t *a, double prev) {
    return a->prev_target_kw == prev && !a->up_trigger && a->up_since_ms == 0 && !a->down_trigger &&
           a->down_since_ms == 0 && !a->stable && a->stable_since_ms == 0 && !a->exit_trigger &&
           a->exit_since_ms == 0;
}

static bool active_state_zero(const iems_ev_active_state_t *a) {
    return active_state_only_prev(a, 0.0);
}

static bool trigger_state_zero(const iems_ev_trigger_state_t *a) {
    return !a->active && !a->trigger && a->trigger_since_ms == 0;
}

static bool overload_state_zero(const iems_ev_overload_state_t *a) {
    return !a->latched && a->since_ms == 0 && !a->active && a->last_over_ms == 0;
}

static void property_check(bool ok, int tick, const char *what) {
    if (!ok) {
        printf("property violation tick=%d: %s\n", tick, what);
    }
    assert_true(ok);
}

/* A8: 10000 deterministic random ticks. BAD_CONFIG preserves the input state,
 * entry seeds active.prev_target and zeroes the rest, exit zeroes all
 * sub-states, phases only move through the two transition causes, each phase
 * touches only its stage modules, and every target stays finite. */
static void test_a8_property_10k(void **unused) {
    (void)unused;
    rng_state = 0x9E3779B97F4A7C15ull;
    iems_ev_phase_state_t st = {0};
    uint64_t now = 0;
    int inactive_ticks = 0;
    int active_ticks = 0;
    int entries = 0;
    int exits = 0;
    int bad_config = 0;
    int backwards = 0;
    int overload_ticks = 0;
    int bess_unstable = 0;

    for (int tick = 0; tick < 10000; tick++) {
        iems_ev_phase_cfg_t cfg = cfg_default();
        bool corrupt = rng_next() % 20 == 0;
        if (corrupt) {
            switch (rng_next() % 5) {
                case 0:
                    cfg.trigger_cfg.ratio = NAN;
                    break;
                case 1:
                    cfg.active_cfg.min_limit_kw = -1.0;
                    break;
                case 2:
                    cfg.active_cfg.ratio = NAN;
                    break;
                case 3:
                    cfg.active_cfg.max_limit_kw = NAN;
                    break;
                default:
                    cfg.trigger_cfg.max_limit_kw = -5.0;
                    break;
            }
        }

        if (rng_next() % 10 == 0) {
            uint64_t drop = 1u + rng_next() % 20000u;
            now = now > drop ? now - drop : 0;
            backwards++;
        } else {
            now += rng_next() % 5001u;
        }

        iems_ev_phase_input_t in = {0};
        in.now_ms = now;
        bool bad_threshold = rng_next() % 40 == 0;
        switch (rng_next() % 4) {
            case 0:
                in.cp_current_kw = 0.5; /* exit bait */
                break;
            case 1:
                in.cp_current_kw = 1.5; /* entry bait */
                break;
            case 2:
                in.cp_current_kw = rng_between(0.0, 2.0);
                break;
            default:
                in.cp_current_kw = rng_between(0.0, 550.0);
                break;
        }
        in.cp_max_kw = rng_between(0.0, 600.0);
        in.grid_kw = rng_between(0.0, 1400.0);
        /* v3 overload uses apparent power (:570), the other stages active
         * power (:651); keep them mostly equal but sometimes divergent. */
        in.grid_apparent_kw = (rng_next() % 8 == 0) ? rng_between(0.0, 1400.0) : in.grid_kw;
        in.grid_threshold_kw = bad_threshold ? NAN : rng_between(900.0, 1100.0);
        in.max_grid_kw = rng_between(0.0, 1000.0);
        in.bess_active = (rng_next() & 1u) != 0;
        in.grid_power_stable = (rng_next() & 1u) != 0;

        iems_ev_phase_state_t prev = st;
        iems_ev_phase_decision_t d = iems_ev_phase_evaluate(&cfg, &prev, &in);

        if (prev.phase == IEMS_EV_PHASE_ACTIVE) {
            active_ticks++;
            if (in.bess_active && !in.grid_power_stable) {
                bess_unstable++;
            }
        } else {
            inactive_ticks++;
        }

        bool status_ok = d.status == IEMS_EV_PHASE_OK;
        bool status_bad = d.status == IEMS_EV_PHASE_BAD_CONFIG;
        property_check(status_ok || status_bad, tick, "status is OK or BAD_CONFIG");
        property_check(d.phase == d.next_state.phase, tick, "decision phase mirrors next_state");
        property_check(isfinite(d.target_kw), tick, "target finite");

        if (status_bad) {
            bad_config++;
            property_check(d.target_kw == 0.0, tick, "BAD_CONFIG target 0");
            property_check(!d.to_inactive, tick, "BAD_CONFIG is not to_inactive");
            property_check(d.phase == prev.phase, tick, "BAD_CONFIG keeps the phase");
            property_check(phase_state_equal(&d.next_state, &prev), tick,
                           "BAD_CONFIG keeps every sub-state");
            st = d.next_state;
            continue;
        }

        if (prev.phase == IEMS_EV_PHASE_INACTIVE) {
            if (d.phase == IEMS_EV_PHASE_ACTIVE) {
                entries++;
                property_check(d.trigger_reason == IEMS_EV_TRIGGER_TRIGGERED, tick,
                               "entry only on TRIGGERED");
                property_check(!d.to_inactive, tick, "INACTIVE tick is not to_inactive");
                property_check(d.next_state.active.prev_target_kw == d.target_kw, tick,
                               "entry seeds active.prev_target");
                property_check(active_state_only_prev(&d.next_state.active, d.target_kw), tick,
                               "entry zeroes the rest of active");
                property_check(!d.next_state.trigger.active, tick,
                               "entry clears the trigger active flag");
            } else {
                property_check(d.phase == IEMS_EV_PHASE_INACTIVE, tick,
                               "INACTIVE tick stays INACTIVE");
                property_check(d.trigger_reason != IEMS_EV_TRIGGER_TRIGGERED, tick,
                               "TRIGGERED without entry");
                property_check(!d.to_inactive, tick, "INACTIVE tick is not to_inactive");
                property_check(active_state_equal(&d.next_state.active, &prev.active), tick,
                               "INACTIVE tick leaves active state");
                property_check(overload_state_equal(&d.next_state.overload, &prev.overload), tick,
                               "INACTIVE tick leaves overload state");
                if (d.trigger_reason == IEMS_EV_TRIGGER_IDLE) {
                    property_check(d.target_kw == cfg.trigger_cfg.min_limit_kw, tick,
                                   "IDLE target is the trigger minimum");
                } else {
                    property_check(d.trigger_reason == IEMS_EV_TRIGGER_WAITING, tick,
                                   "INACTIVE reason is IDLE or WAITING");
                    property_check(d.target_kw == 0.0, tick, "WAITING target 0");
                }
            }
        } else {
            property_check(prev.phase == IEMS_EV_PHASE_ACTIVE, tick, "phase is one of two");
            if (d.to_inactive) {
                exits++;
                property_check(d.phase == IEMS_EV_PHASE_INACTIVE, tick, "exit moves to INACTIVE");
                property_check(d.target_kw == cfg.active_cfg.min_limit_kw, tick,
                               "exit target is the active minimum");
                property_check(d.active_reason == IEMS_EV_ACTIVE_VEHICLE_GONE, tick,
                               "exit reason VEHICLE_GONE");
                property_check(d.next_state.phase == IEMS_EV_PHASE_INACTIVE, tick,
                               "exit next phase INACTIVE");
                property_check(trigger_state_zero(&d.next_state.trigger), tick,
                               "exit zeroes trigger");
                property_check(overload_state_zero(&d.next_state.overload), tick,
                               "exit zeroes overload");
                property_check(active_state_zero(&d.next_state.active), tick, "exit zeroes active");
            } else {
                property_check(trigger_state_equal(&d.next_state.trigger, &prev.trigger), tick,
                               "ACTIVE tick leaves trigger state");
                property_check(d.phase == IEMS_EV_PHASE_ACTIVE, tick, "ACTIVE stays ACTIVE");
                property_check(d.active_reason != IEMS_EV_ACTIVE_VEHICLE_GONE, tick,
                               "VEHICLE_GONE implies exit");
                if (d.overload_reason == IEMS_EV_OVERLOAD_ACTIVE ||
                    d.overload_reason == IEMS_EV_OVERLOAD_RECOVERING) {
                    overload_ticks++;
                    property_check(d.active_reason == IEMS_EV_ACTIVE_OVERLOAD, tick,
                                   "overload maps to the active OVERLOAD arm");
                }
            }
        }
        st = d.next_state;
    }

    printf(
        "property: 10000 ticks, inactive=%d active=%d entries=%d exits=%d bad_config=%d "
        "backwards=%d overload_ticks=%d bess_unstable=%d, 0 violations\n",
        inactive_ticks, active_ticks, entries, exits, bad_config, backwards, overload_ticks,
        bess_unstable);
    property_check(entries > 0, -1, "generator reached an entry");
    property_check(exits > 0, -1, "generator reached an exit");
    property_check(bad_config > 0, -1, "generator reached BAD_CONFIG");
    property_check(backwards > 0, -1, "generator reached a backwards clock");
    property_check(overload_ticks > 0, -1, "generator reached grid overload");
    property_check(bess_unstable > 0, -1, "generator reached an unstable BESS tick");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_inactive_idle),
        cmocka_unit_test(test_a2_trigger_entry),
        cmocka_unit_test(test_s21_entry_normalizes_active),
        cmocka_unit_test(test_a3_active_branches),
        cmocka_unit_test(test_a4_exit_and_restart),
        cmocka_unit_test(test_a4_exit_latch_reset),
        cmocka_unit_test(test_a5_phase_isolation),
        cmocka_unit_test(test_a6_bad_config),
        cmocka_unit_test(test_a7_clock_backwards),
        cmocka_unit_test(test_s23_overload_delays),
        cmocka_unit_test(test_corrupt_state_bad_config),
        cmocka_unit_test(test_a8_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
