/**
 * @file test_iems_ev_active.c
 * @brief P5-03c behavior tests for the pure EV ACTIVE/STABLE adjust machine.
 *
 * Expected values are derived from the ticket five-column spec and v3
 * strategy_chargingpile.c:690-807, never from a run of the implementation:
 *   A1: cp_max 107 - cp 100 = 7, inside [add 5, reduce 10] -> deadband;
 *       now 10000 - stable_since 0 >= 10000 -> STABLE, target stays 100.
 *   A2: step 1 p_diff 4 < 5 latches up at 1000 (WAITING_UP, target 100);
 *       step 2 now 9000 - 1000 = 8000 -> adjust floor((1000-950)*1) = 50,
 *       min(50, 500) = 50 -> target 100 + 50 = 150.
 *   A3: adjust floor((1000-400)*1) = 600, min(600, max 500) = 500 ->
 *       target 100 + 500 = 600; v3 does not clamp target to max.
 *   A4: mid (5+10)/2 = 7.5 -> target 100 + 7.5 = 107.5.
 *   A5: 40 + 7.5 = 47.5 is below min 50 -> 50.
 *   A6: 850-800 = 50 -> max(100-50, 50) = 50; 700-800 = -100 -> max 0 ->
 *       max(100-0, 50) = 100.
 *   A7: adjust_enable false keeps p_diff 4 out of UP -> deadband/stable.
 *   A8: cp 1.0 with exit_since = now - 10000 -> VEHICLE_GONE, target 50.
 *   A9: now 1000 < up_since 5000 -> guard holds, no fire, since unchanged.
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_ev_active.h"

#define EV_MIN 50.0
#define EV_MAX 500.0
#define EV_ADD 5.0
#define EV_REDUCE 10.0
#define EV_EXPANSION_START 800.0
#define CLOSE 1e-9

static iems_ev_active_cfg_t cfg_default(void) {
    iems_ev_active_cfg_t cfg = {0};
    cfg.min_limit_kw = EV_MIN;
    cfg.max_limit_kw = EV_MAX;
    cfg.add_threshold_kw = EV_ADD;
    cfg.reduce_threshold_kw = EV_REDUCE;
    cfg.ratio = 1.0;
    cfg.expansion_start_kw = EV_EXPANSION_START;
    cfg.up_delay_ms = IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS;
    cfg.down_delay_ms = IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS;
    cfg.stable_delay_ms = IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS;
    cfg.exit_delay_ms = IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS;
    return cfg;
}

static iems_ev_active_state_t state_make(double prev) {
    iems_ev_active_state_t st = {0};
    st.prev_target_kw = prev;
    return st;
}

static iems_ev_active_input_t input(double cp, double cp_max, double grid, double threshold,
                                    double max_grid, uint64_t now) {
    iems_ev_active_input_t in = {0};
    in.cp_current_kw = cp;
    in.cp_max_kw = cp_max;
    in.grid_kw = grid;
    in.grid_threshold_kw = threshold;
    in.max_grid_kw = max_grid;
    in.now_ms = now;
    return in;
}

static void print_state(const char *tag, const iems_ev_active_state_t *st) {
    printf("%s state={prev=%.3f up=%d/%" PRIu64 " down=%d/%" PRIu64 " stable=%d/%" PRIu64
           " exit=%d/%" PRIu64 "}",
           tag, st->prev_target_kw, st->up_trigger, st->up_since_ms, st->down_trigger,
           st->down_since_ms, st->stable, st->stable_since_ms, st->exit_trigger, st->exit_since_ms);
}

static iems_ev_active_decision_t step(const char *tag, const iems_ev_active_cfg_t *cfg,
                                      const iems_ev_active_state_t *state,
                                      iems_ev_active_input_t in) {
    iems_ev_active_decision_t d = iems_ev_active_evaluate(cfg, state, &in);
    printf(
        "%s cp=%.3f cp_max=%.3f grid=%.3f thr=%.3f max_grid=%.3f ovl=%d bess=%d "
        "gstable=%d now=%" PRIu64 " ",
        tag, in.cp_current_kw, in.cp_max_kw, in.grid_kw, in.grid_threshold_kw, in.max_grid_kw,
        (int)in.grid_overload, (int)in.bess_active, (int)in.grid_power_stable, in.now_ms);
    print_state("", state);
    printf(" -> status=%d target=%.3f inactive=%d reason=%d ", (int)d.status, d.target_kw,
           (int)d.to_inactive, (int)d.reason);
    print_state("next", &d.next_state);
    printf("\n");
    return d;
}

static void assert_close(double actual, double expected) {
    assert_true(fabs(actual - expected) < CLOSE);
}

/* A1: p_diff 7 sits inside [5,10]; stable 10 s elapsed -> STABLE, no latch. */
static void test_a1_deadband_stable(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);
    st.stable_since_ms = 0;

    iems_ev_active_decision_t d = step("A1", &cfg, &st, input(100, 107, 800, 1000, 800, 10000));
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_STABLE);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.stable);
    assert_int_equal(d.next_state.stable_since_ms, 0);
    assert_false(d.next_state.up_trigger);
    assert_false(d.next_state.down_trigger);
    assert_false(d.to_inactive);

    /* One ms before the stable delay: DEADBAND and stable stays false. */
    st.stable = false;
    d = step("A1-9999", &cfg, &st, input(100, 107, 800, 1000, 800, 9999));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_DEADBAND);
    assert_false(d.next_state.stable);
    assert_close(d.target_kw, 100.0);

    /* Both edges are strict: p_diff == add and p_diff == reduce stay deadband. */
    d = step("A1-add-edge", &cfg, &st, input(100, 105, 800, 1000, 800, 10000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_STABLE);
    assert_false(d.next_state.up_trigger);
    d = step("A1-reduce-edge", &cfg, &st, input(100, 110, 800, 1000, 800, 10000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_STABLE);
    assert_false(d.next_state.down_trigger);
}

/* A2: first tick latches the 8 s up timer; the 8000 ms boundary fires. */
static void test_a2_up_latch_and_fire(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);

    iems_ev_active_decision_t d =
        step("A2-latch", &cfg, &st, input(100, 104, 800, 1000, 800, 1000));
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_UP);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.up_trigger);
    assert_int_equal(d.next_state.up_since_ms, 1000);
    assert_false(d.next_state.down_trigger);

    d = step("A2-fire", &cfg, &d.next_state, input(100, 104, 950, 1000, 800, 9000));
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_UP);
    assert_close(d.target_kw, 150.0);
    assert_false(d.next_state.up_trigger);
    assert_int_equal(d.next_state.up_since_ms, 1000);
    assert_false(d.next_state.down_trigger);
}

/* A3: the clamp is on adjust (600 -> 500), so target 600 exceeds max 500. */
static void test_a3_up_adjust_clamped_not_target(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);
    st.up_trigger = true;
    st.up_since_ms = 1000;

    iems_ev_active_decision_t d = step("A3", &cfg, &st, input(100, 104, 400, 1000, 800, 9000));
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_UP);
    assert_close(d.target_kw, 600.0);
    assert_true(d.target_kw > cfg.max_limit_kw);
    assert_false(d.next_state.up_trigger);
}

/* A4: down fires at the 60000 ms boundary with the deadband midpoint 7.5. */
static void test_a4_down_midpoint(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);
    st.down_trigger = true;
    st.down_since_ms = 0;

    iems_ev_active_decision_t d = step("A4", &cfg, &st, input(100, 120, 800, 1000, 800, 60000));
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_DOWN);
    assert_close(d.target_kw, 107.5);
    assert_false(d.next_state.down_trigger);
    assert_int_equal(d.next_state.down_since_ms, 0);

    /* One ms early: WAITING_DOWN, target stays prev. */
    d = step("A4-59999", &cfg, &st, input(100, 120, 800, 1000, 800, 59999));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.down_trigger);
}

/* A5: 40 + 7.5 = 47.5 is raised to the 50 kW minimum. */
static void test_a5_down_min_clamp(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(40.0);
    st.down_trigger = true;
    st.down_since_ms = 0;

    iems_ev_active_decision_t d = step("A5", &cfg, &st, input(40, 120, 800, 1000, 800, 60000));
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_DOWN);
    assert_close(d.target_kw, 50.0);
    assert_false(d.next_state.down_trigger);
}

/* A6: overload runs first, clears latches/stable and floors adjust at 0. */
static void test_a6_overload(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(123.0);
    st.up_trigger = true;
    st.up_since_ms = 100;
    st.stable = true;
    st.stable_since_ms = 5;

    iems_ev_active_input_t in = input(100, 104, 1050, 1000, 850, 2000);
    in.grid_overload = true;
    iems_ev_active_decision_t d = step("A6-850", &cfg, &st, in);
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_close(d.target_kw, 50.0);
    assert_false(d.next_state.up_trigger);
    assert_false(d.next_state.down_trigger);
    assert_false(d.next_state.stable);
    assert_int_equal(d.next_state.stable_since_ms, 2000);

    st = state_make(123.0);
    st.down_trigger = true;
    st.down_since_ms = 50;
    st.stable = true;
    st.stable_since_ms = 5;
    in = input(100, 104, 1050, 1000, 700, 3000);
    in.grid_overload = true;
    d = step("A6-700", &cfg, &st, in);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_close(d.target_kw, 100.0);
    assert_false(d.next_state.up_trigger);
    assert_false(d.next_state.down_trigger);
    assert_false(d.next_state.stable);

    /* Overload outranks BESS instability: no up/down adjust_enable gate. */
    st = state_make(100.0);
    in = input(100, 104, 1050, 1000, 850, 4000);
    in.grid_overload = true;
    in.bess_active = true;
    in.grid_power_stable = false;
    d = step("A6-priority", &cfg, &st, in);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_close(d.target_kw, 50.0);
}

/* A6b: v3's overload arm breaks out of the switch before the exit block, so
 * an overload tick neither starts nor fires the vehicle-gone latch. */
static void test_a6_overload_skips_exit(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);
    st.exit_trigger = true;
    st.exit_since_ms = 0;

    iems_ev_active_input_t in = input(1.0, 104, 1050, 1000, 850, 10000);
    in.grid_overload = true;
    iems_ev_active_decision_t d = step("A6-exit-overload", &cfg, &st, in);
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_OVERLOAD);
    assert_close(d.target_kw, 50.0);
    assert_false(d.to_inactive);
    assert_true(d.next_state.exit_trigger);
    assert_int_equal(d.next_state.exit_since_ms, 0);

    /* The next non-overload tick resumes the exit and fires at 10000 ms. */
    in.grid_overload = false;
    d = step("A6-exit-resume", &cfg, &d.next_state, in);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_VEHICLE_GONE);
    assert_true(d.to_inactive);
    assert_close(d.target_kw, 50.0);
}

/* A7: BESS active + grid unstable blocks up even with the timer long expired. */
static void test_a7_adjust_disabled(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);
    st.up_trigger = true;
    st.up_since_ms = 0;
    st.stable_since_ms = 0;

    iems_ev_active_input_t in = input(100, 104, 800, 1000, 800, 10000);
    in.bess_active = true;
    in.grid_power_stable = false;
    iems_ev_active_decision_t d = step("A7", &cfg, &st, in);
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_STABLE);
    assert_close(d.target_kw, 100.0);
    assert_false(d.next_state.up_trigger);
    assert_false(d.next_state.down_trigger);
    assert_true(d.next_state.stable);

    /* Already stable: the same arm reports DEADBAND and keeps prev. */
    d = step("A7-stable", &cfg, &d.next_state, in);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_DEADBAND);
    assert_close(d.target_kw, 100.0);
    assert_false(d.next_state.up_trigger);
}

/* A8: exit latches at cp <= 1.0 and fires after 10000 ms, overriding reason. */
static void test_a8_vehicle_gone(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);
    st.exit_trigger = true;
    st.exit_since_ms = 40000;

    iems_ev_active_decision_t d =
        step("A8-fire", &cfg, &st, input(1.0, 104, 800, 1000, 800, 50000));
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_VEHICLE_GONE);
    assert_close(d.target_kw, 50.0);
    assert_true(d.to_inactive);
    assert_false(d.next_state.exit_trigger);

    /* One second before the exit delay: still active, exit latch retained. */
    st.exit_since_ms = 41000;
    d = step("A8-wait", &cfg, &st, input(1.0, 104, 800, 1000, 800, 50000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_false(d.to_inactive);
    assert_true(d.next_state.exit_trigger);
    assert_int_equal(d.next_state.exit_since_ms, 41000);

    /* Latch edge at 1000, same state fires exactly at 11000. */
    st = state_make(100.0);
    d = step("A8-latch", &cfg, &st, input(1.0, 104, 800, 1000, 800, 1000));
    assert_true(d.next_state.exit_trigger);
    assert_int_equal(d.next_state.exit_since_ms, 1000);
    assert_false(d.to_inactive);
    d = step("A8-11000", &cfg, &d.next_state, input(1.0, 104, 800, 1000, 800, 11000));
    assert_true(d.to_inactive);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_VEHICLE_GONE);
    assert_close(d.target_kw, 50.0);
    assert_false(d.next_state.exit_trigger);

    /* cp 2.0 keeps the vehicle connected and clears the exit latch. */
    st = state_make(100.0);
    st.exit_trigger = true;
    st.exit_since_ms = 40000;
    d = step("A8-present", &cfg, &st, input(2.0, 104, 800, 1000, 800, 50000));
    assert_false(d.to_inactive);
    assert_int_not_equal(d.reason, IEMS_EV_ACTIVE_VEHICLE_GONE);
    assert_false(d.next_state.exit_trigger);
}

/* A9: a backwards clock never fires and never refreshes the latch timestamp. */
static void test_a9_clock_backwards(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(100.0);
    st.up_trigger = true;
    st.up_since_ms = 5000;

    iems_ev_active_decision_t d = step("A9-up", &cfg, &st, input(100, 104, 800, 1000, 800, 1000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_UP);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.up_trigger);
    assert_int_equal(d.next_state.up_since_ms, 5000);

    st = state_make(100.0);
    st.down_trigger = true;
    st.down_since_ms = 5000;
    d = step("A9-down", &cfg, &st, input(100, 120, 800, 1000, 800, 1000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_close(d.target_kw, 100.0);
    assert_true(d.next_state.down_trigger);
    assert_int_equal(d.next_state.down_since_ms, 5000);
}

/* Rule 1: add clamps up to 3, a lower reduce falls back to 7, ratio clamps. */
static void test_threshold_and_ratio_clamps(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    cfg.add_threshold_kw = 0.0;
    cfg.reduce_threshold_kw = 0.0;

    iems_ev_active_state_t st = state_make(100.0);
    iems_ev_active_decision_t d =
        step("CLAMP-add", &cfg, &st, input(100, 102, 800, 1000, 800, 1000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_UP);
    assert_true(d.next_state.up_trigger);

    st = state_make(100.0);
    d = step("CLAMP-dead", &cfg, &st, input(100, 104, 800, 1000, 800, 10000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_STABLE);
    assert_false(d.next_state.up_trigger);

    st = state_make(100.0);
    d = step("CLAMP-reduce", &cfg, &st, input(100, 110, 800, 1000, 800, 1000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_DOWN);
    assert_true(d.next_state.down_trigger);

    /* ratio 1.5 clamps to 1.0: floor((1000-900)*1.0) = 100 -> target 200. */
    cfg = cfg_default();
    cfg.ratio = 1.5;
    st = state_make(100.0);
    st.up_trigger = true;
    st.up_since_ms = 0;
    d = step("CLAMP-ratio-high", &cfg, &st, input(100, 104, 900, 1000, 800, 8000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_UP);
    assert_close(d.target_kw, 200.0);

    /* ratio 0 also clamps to 1.0. */
    cfg.ratio = 0.0;
    st = state_make(100.0);
    st.up_trigger = true;
    st.up_since_ms = 0;
    d = step("CLAMP-ratio-zero", &cfg, &st, input(100, 104, 900, 1000, 800, 8000));
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_UP);
    assert_close(d.target_kw, 200.0);
}

static void expect_bad(const char *tag, const iems_ev_active_cfg_t *cfg,
                       const iems_ev_active_state_t *st, const iems_ev_active_input_t *in) {
    iems_ev_active_decision_t d = iems_ev_active_evaluate(cfg, st, in);
    printf("%s -> status=%d target=%.3f inactive=%d reason=%d next_prev=%.3f\n", tag, (int)d.status,
           d.target_kw, (int)d.to_inactive, (int)d.reason, d.next_state.prev_target_kw);
    assert_int_equal(d.status, IEMS_EV_ACTIVE_BAD_CONFIG);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_DEADBAND);
    assert_close(d.target_kw, 0.0);
    assert_false(d.to_inactive);
    if (st != NULL) {
        assert_close(d.next_state.prev_target_kw, st->prev_target_kw);
        assert_int_equal(d.next_state.up_trigger, st->up_trigger);
        assert_int_equal(d.next_state.up_since_ms, st->up_since_ms);
        assert_int_equal(d.next_state.down_trigger, st->down_trigger);
        assert_int_equal(d.next_state.down_since_ms, st->down_since_ms);
        assert_int_equal(d.next_state.stable, st->stable);
        assert_int_equal(d.next_state.stable_since_ms, st->stable_since_ms);
        assert_int_equal(d.next_state.exit_trigger, st->exit_trigger);
        assert_int_equal(d.next_state.exit_since_ms, st->exit_since_ms);
    }
}

static void test_bad_config(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    iems_ev_active_state_t st = state_make(77.0);
    st.up_trigger = true;
    st.up_since_ms = 9;
    iems_ev_active_input_t in = input(100, 104, 800, 1000, 800, 1000);

    expect_bad("BAD-null-cfg", NULL, &st, &in);
    expect_bad("BAD-null-in", &cfg, &st, NULL);

    cfg = cfg_default();
    cfg.min_limit_kw = -1.0;
    expect_bad("BAD-min-negative", &cfg, &st, &in);
    cfg = cfg_default();
    cfg.min_limit_kw = NAN;
    expect_bad("BAD-min-nan", &cfg, &st, &in);
    cfg = cfg_default();
    cfg.max_limit_kw = INFINITY;
    expect_bad("BAD-max-inf", &cfg, &st, &in);
    cfg = cfg_default();
    cfg.min_limit_kw = 100.0;
    cfg.max_limit_kw = 40.0;
    expect_bad("BAD-max-lt-min", &cfg, &st, &in);
    cfg = cfg_default();
    cfg.add_threshold_kw = INFINITY;
    expect_bad("BAD-add-inf", &cfg, &st, &in);
    cfg = cfg_default();
    cfg.reduce_threshold_kw = NAN;
    expect_bad("BAD-reduce-nan", &cfg, &st, &in);
    cfg = cfg_default();
    cfg.ratio = INFINITY;
    expect_bad("BAD-ratio-inf", &cfg, &st, &in);
    cfg = cfg_default();
    cfg.expansion_start_kw = NAN;
    expect_bad("BAD-expansion-nan", &cfg, &st, &in);

    /* The invariant target_kw finite requires rejecting non-finite samples,
     * as iems_ev_trigger/overload do; v3 reads live values without a check. */
    cfg = cfg_default();
    iems_ev_active_input_t bad = in;
    bad.cp_current_kw = NAN;
    expect_bad("BAD-cp-nan", &cfg, &st, &bad);
    bad = in;
    bad.cp_max_kw = INFINITY;
    expect_bad("BAD-cpmax-inf", &cfg, &st, &bad);
    bad = in;
    bad.grid_kw = NAN;
    expect_bad("BAD-grid-nan", &cfg, &st, &bad);
    bad = in;
    bad.grid_threshold_kw = NAN;
    expect_bad("BAD-threshold-nan", &cfg, &st, &bad);
    bad = in;
    bad.max_grid_kw = INFINITY;
    expect_bad("BAD-maxgrid-inf", &cfg, &st, &bad);

    /* Finite inputs whose arithmetic overflows must also be BAD_CONFIG;
     * the target-finite invariant otherwise breaks with +/-inf targets. */
    cfg = cfg_default();
    cfg.max_limit_kw = 1e308;
    st = state_make(100.0);
    st.up_trigger = true;
    st.up_since_ms = 0;
    bad = input(1e308, 1e308, -1e308, 1e308, 0, 8000);
    expect_bad("BAD-overflow-up", &cfg, &st, &bad);

    cfg = cfg_default();
    cfg.add_threshold_kw = 1e308;
    cfg.reduce_threshold_kw = 1e308;
    st = state_make(100.0);
    st.down_trigger = true;
    st.down_since_ms = 0;
    bad = input(6e307, 1.7e308, 0, 0, 0, 60000);
    expect_bad("BAD-overflow-down", &cfg, &st, &bad);

    cfg = cfg_default();
    cfg.max_limit_kw = 1e308;
    st = state_make(100.0);
    st.up_trigger = true;
    st.up_since_ms = 0;
    bad = input(100, 104, 1e308, -1e308, 0, 8000);
    expect_bad("BAD-overflow-neg-up", &cfg, &st, &bad);

    /* A NULL state is the zero state, not a rejection: p_diff 4 < add 5
     * latches UP from prev 0 -> WAITING_UP, target 0. */
    cfg = cfg_default();
    iems_ev_active_decision_t d = iems_ev_active_evaluate(&cfg, NULL, &in);
    assert_int_equal(d.status, IEMS_EV_ACTIVE_OK);
    assert_int_equal(d.reason, IEMS_EV_ACTIVE_WAITING_UP);
    assert_close(d.target_kw, 0.0);
    assert_true(d.next_state.up_trigger);
    assert_int_equal(d.next_state.up_since_ms, 1000);
}

static uint64_t rng_next(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* A10: 10k deterministic ticks; invariants must have zero counterexamples. */
static void test_property_10k(void **unused) {
    (void)unused;
    iems_ev_active_cfg_t cfg = cfg_default();
    static const double cp_choices[] = {0.0,  0.5,  1.0,   1.0001, 1.5,
                                        10.0, 40.0, 100.0, 100.5,  150.0};
    const size_t cp_count = sizeof(cp_choices) / sizeof(cp_choices[0]);
    uint64_t seed = 0x9E3779B97F4A7C15ULL;
    iems_ev_active_state_t st = {0};
    uint64_t now = 0;
    int violations = 0;
    int runs = 0;
    int overload_ticks = 0;
    int unstable_ticks = 0;
    int backwards = 0;
    int exits = 0;
    int rollback_guard_ticks = 0;
    int reason_counts[8] = {0};

    for (int tick = 0; tick < 10000; tick++) {
        iems_ev_active_input_t in = {0};
        in.cp_current_kw = cp_choices[rng_next(&seed) % cp_count];
        in.cp_max_kw = 80.0 + (double)(rng_next(&seed) % 121);
        in.grid_kw = 200.0 + (double)(rng_next(&seed) % 901);
        in.grid_threshold_kw = 900.0 + (double)(rng_next(&seed) % 201);
        in.max_grid_kw = 600.0 + (double)(rng_next(&seed) % 401);
        in.grid_overload = (rng_next(&seed) % 8) == 0;
        in.bess_active = (rng_next(&seed) & 1u) != 0;
        in.grid_power_stable = (rng_next(&seed) & 1u) != 0;
        if (now > 0 && (rng_next(&seed) % 10) == 0) {
            in.now_ms = rng_next(&seed) % now;
            backwards++;
        } else {
            in.now_ms = now + 1 + (rng_next(&seed) % 20000);
        }
        now = in.now_ms;

        if ((st.up_trigger && in.now_ms < st.up_since_ms) ||
            (st.down_trigger && in.now_ms < st.down_since_ms) ||
            (st.exit_trigger && in.now_ms < st.exit_since_ms) ||
            in.now_ms < st.stable_since_ms) {
            rollback_guard_ticks++;
        }

        iems_ev_active_decision_t d = iems_ev_active_evaluate(&cfg, &st, &in);
        if (in.grid_overload) overload_ticks++;
        if (in.bess_active && !in.grid_power_stable) unstable_ticks++;
        reason_counts[(int)d.reason]++;

        bool bad = d.status != IEMS_EV_ACTIVE_OK || d.next_state.prev_target_kw != d.target_kw ||
                   (d.next_state.up_trigger && d.next_state.down_trigger) ||
                   !isfinite(d.target_kw) || !isfinite(d.next_state.prev_target_kw) ||
                   (in.grid_overload
                        ? d.reason != IEMS_EV_ACTIVE_OVERLOAD || d.to_inactive ||
                              d.next_state.exit_trigger != st.exit_trigger ||
                              d.next_state.exit_since_ms != st.exit_since_ms
                        : d.next_state.exit_trigger != (in.cp_current_kw <= 1.0 && !d.to_inactive)) ||
                   (!d.to_inactive && d.reason == IEMS_EV_ACTIVE_VEHICLE_GONE);
        if (d.to_inactive) {
            exits++;
            bad = bad || in.cp_current_kw > 1.0 || d.target_kw != cfg.min_limit_kw ||
                  d.reason != IEMS_EV_ACTIVE_VEHICLE_GONE || d.next_state.exit_trigger;
        }
        if (bad) {
            violations++;
            if (violations <= 5) {
                printf(
                    "VIOLATION tick=%d cp=%.4f cp_max=%.3f grid=%.3f thr=%.3f "
                    "max_grid=%.3f ovl=%d bess=%d gstable=%d now=%" PRIu64
                    " target=%.6f inactive=%d reason=%d next_up=%d next_down=%d "
                    "next_exit=%d next_prev=%.6f\n",
                    tick, in.cp_current_kw, in.cp_max_kw, in.grid_kw, in.grid_threshold_kw,
                    in.max_grid_kw, (int)in.grid_overload, (int)in.bess_active,
                    (int)in.grid_power_stable, in.now_ms, d.target_kw, (int)d.to_inactive,
                    (int)d.reason, (int)d.next_state.up_trigger, (int)d.next_state.down_trigger,
                    (int)d.next_state.exit_trigger, d.next_state.prev_target_kw);
            }
        }
        if (d.reason == IEMS_EV_ACTIVE_UP || d.reason == IEMS_EV_ACTIVE_WAITING_UP ||
            d.reason == IEMS_EV_ACTIVE_DOWN || d.reason == IEMS_EV_ACTIVE_WAITING_DOWN) {
            runs++;
        }
        st = d.next_state;
    }

    printf(
        "property: 10000 ticks, runs=%d overload=%d unstable=%d backwards=%d exits=%d "
        "reasons[DEADBAND=%d OVERLOAD=%d UP=%d WAITING_UP=%d DOWN=%d WAITING_DOWN=%d "
        "STABLE=%d VEHICLE_GONE=%d], %d violations\n",
        runs, overload_ticks, unstable_ticks, backwards, exits, reason_counts[0], reason_counts[1],
        reason_counts[2], reason_counts[3], reason_counts[4], reason_counts[5], reason_counts[6],
        reason_counts[7], violations);
    assert_int_equal(violations, 0);
    assert_true(runs > 0);
    assert_true(overload_ticks > 0);
    assert_true(unstable_ticks > 0);
    assert_true(backwards > 0);
    assert_true(exits > 0);
    assert_true(rollback_guard_ticks > 0);
    assert_true(reason_counts[IEMS_EV_ACTIVE_DEADBAND] > 0);
    assert_true(reason_counts[IEMS_EV_ACTIVE_STABLE] > 0);
    assert_true(reason_counts[IEMS_EV_ACTIVE_UP] > 0);
    assert_true(reason_counts[IEMS_EV_ACTIVE_DOWN] > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_deadband_stable),
        cmocka_unit_test(test_a2_up_latch_and_fire),
        cmocka_unit_test(test_a3_up_adjust_clamped_not_target),
        cmocka_unit_test(test_a4_down_midpoint),
        cmocka_unit_test(test_a5_down_min_clamp),
        cmocka_unit_test(test_a6_overload),
        cmocka_unit_test(test_a6_overload_skips_exit),
        cmocka_unit_test(test_a7_adjust_disabled),
        cmocka_unit_test(test_a8_vehicle_gone),
        cmocka_unit_test(test_a9_clock_backwards),
        cmocka_unit_test(test_threshold_and_ratio_clamps),
        cmocka_unit_test(test_bad_config),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
