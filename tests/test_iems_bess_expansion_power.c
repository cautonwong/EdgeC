/**
 * @file test_iems_bess_expansion_power.c
 * @brief P5-03c behavior tests for the pure BESS expansion power steps.
 *
 * Expected values come from the ticket five-column spec
 * (p5-03c-bess-power-spec-2026-11-28.md) and v3
 * src/ems/strategy/strategy_chargingpile.c:7-12, :85-290, :484-490, never from
 * a run of the implementation:
 *   A1 ratio branch: ratio 0.9 and 0.5 and 0.49749, fixed returns 6 and 2, the
 *       negative cfg floor and the lim == cfg error arm.
 *   A2 ramp origin: unstable pins base / 2 every tick; the first stable tick
 *       moves one 0.5 step; base may exceed cfg on the change path.
 *   A3 ramp step: +0.5, clamp to base, the current == base - 0.1 dead zone,
 *       a 2.0 step at base 40, target switch stable/unstable, fixed branch
 *       leaving state alone.
 *   A4 first window call: 1000 - 0 > 10 overwrites all slots; -2 is floored
 *       at 0, 130 is capped at 100.
 *   A5 timeout boundary: 10 s exactly stays closed, 11 s re-enters.
 *   A6 an over-target sample sets anti-exceed, max 14 and pcs 24.
 *   A7 closed gate, anti-exceed re-entry with the early return, and the
 *       unchanged pcs_output_last.
 *   A8 anti-reflux refresh on the 5th forced entry, with the v3 comment
 *       off-by-one: 1013-1016 keep returning 24 until 1016 returns 22.
 *   A9 ring wrap 9 -> 0 and 8 -> 9; the old 100 kW slots drive arr_max.
 *   A10 the flag reset arm, without and with a timeout, and the preserved
 *       delay_cnt on the timeout path.
 *   A11 the > target_max boundary, the cnt_min == 10 adjustment, and the
 *       grid >= target third gate arm.
 *   A12 the active-gate composition and the inactive tick that calls neither
 *       step.
 *   A13 10k random states and inputs, forward and backward clocks, against an
 *       independent reference written from the ticket plus the invariants.
 *
 * Spec corrections carried into the expectations, with v3 as the tie-breaker:
 *   - Spec A10(a) lists max = 8 after the reset call. v3 assigns max only in
 *     the two target branches (:245, :259); this call takes neither, so max
 *     stays 0 after the reset. The test asserts 0.
 *   - Spec invariant 3 bounds the ramp output by max(base, 0). The fixed
 *     branch returns min(cfg, lim) and leaves base untouched (A1(a) gives
 *     current 10 with base 0), so the property test asserts only the true part,
 *     output >= 0, plus the reference equality.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_bess_expansion_power.h"

#define PROPERTY_CASES 10000u
#define WINDOW 10u

#define M_DEFAULT 13.0
#define FILTER_DEFAULT 1.0
#define PCS_MAX_DEFAULT 100.0
#define PCS_MIN_DEFAULT 0.0
#define TARGET_DEFAULT 10.0

static void assert_near(double got, double want, const char *what) {
    if (fabs(got - want) > 1e-9) {
        printf("MISMATCH %s got %.12g want %.12g\n", what, got, want);
    }
    assert_true(fabs(got - want) <= 1e-9);
}

static bool ramp_equal(const iems_bess_expansion_ramp_state_t *a,
                       const iems_bess_expansion_ramp_state_t *b) {
    return a->current_output_kw == b->current_output_kw && a->base_target_kw == b->base_target_kw;
}

static void assert_ramp_state(const iems_bess_expansion_ramp_state_t *st, double current,
                              double base, const char *what) {
    if (!ramp_equal(st, &(iems_bess_expansion_ramp_state_t){.current_output_kw = current,
                                                            .base_target_kw = base})) {
        printf("MISMATCH %s state=(%.12g,%.12g) want=(%.12g,%.12g)\n", what, st->current_output_kw,
               st->base_target_kw, current, base);
    }
    assert_near(st->current_output_kw, current, what);
    assert_near(st->base_target_kw, base, what);
}

static double ramp_step(const char *what, iems_bess_expansion_ramp_state_t *st, double cfg,
                        double lim, bool stable, bool *err) {
    double out = -12345.0;
    bool config_error = true;
    const iems_bess_expansion_status_t status =
        iems_bess_expansion_target_step(st, cfg, lim, stable, &out, &config_error);
    printf("  %s cfg=%.6g lim=%.6g stable=%d -> status=%d out=%.6g err=%d state=(%.6g,%.6g)\n", what,
           cfg, lim, (int)stable, (int)status, out, (int)config_error, st->current_output_kw,
           st->base_target_kw);
    assert_int_equal(status, IEMS_BESS_EXPANSION_OK);
    *err = config_error;
    return out;
}

static void ov_arr_all(iems_bess_expansion_overload_state_t *st, double value) {
    for (size_t i = 0; i < WINDOW; i++) st->arr[i] = value;
}

static iems_bess_expansion_overload_state_t ov_state(int32_t cnt, double arr_all, double max_kw,
                                                     double pcs, bool anti, int32_t reflux,
                                                     double last, int64_t time_new,
                                                     int32_t delay) {
    iems_bess_expansion_overload_state_t st = {0};
    st.cnt = cnt;
    ov_arr_all(&st, arr_all);
    st.max_kw = max_kw;
    st.pcs_power_kw = pcs;
    st.anti_exceed_en = anti;
    st.anti_reflux_cnt = reflux;
    st.pcs_output_last_kw = last;
    st.time_new_s = time_new;
    st.delay_cnt = delay;
    return st;
}

static bool ov_equal(const iems_bess_expansion_overload_state_t *a,
                     const iems_bess_expansion_overload_state_t *b) {
    if (a->cnt != b->cnt || a->delay_cnt != b->delay_cnt ||
        a->anti_exceed_en != b->anti_exceed_en || a->anti_reflux_cnt != b->anti_reflux_cnt ||
        a->pcs_power_kw != b->pcs_power_kw || a->pcs_output_last_kw != b->pcs_output_last_kw ||
        a->max_kw != b->max_kw || a->time_new_s != b->time_new_s) {
        return false;
    }
    for (size_t i = 0; i < WINDOW; i++) {
        if (a->arr[i] != b->arr[i]) return false;
    }
    return true;
}

static void print_ov_state(const char *tag, const iems_bess_expansion_overload_state_t *st) {
    printf("%s cnt=%d delay=%d anti=%d reflux=%d pcs=%.12g last=%.12g max=%.12g tn=%lld arr=[",
           tag, (int)st->cnt, (int)st->delay_cnt, (int)st->anti_exceed_en,
           (int)st->anti_reflux_cnt, st->pcs_power_kw, st->pcs_output_last_kw, st->max_kw,
           (long long)st->time_new_s);
    for (size_t i = 0; i < WINDOW; i++) printf("%.12g%s", st->arr[i], i + 1 < WINDOW ? "," : "");
    printf("]\n");
}

static void assert_ov_state(const iems_bess_expansion_overload_state_t *st,
                            const iems_bess_expansion_overload_state_t *want, const char *what) {
    if (!ov_equal(st, want)) {
        printf("MISMATCH %s state differs\n", what);
        print_ov_state("  got ", st);
        print_ov_state("  want", want);
    }
    assert_true(ov_equal(st, want));
}

static double ov_step_full(const char *what, iems_bess_expansion_overload_state_t *st, double grid,
                           double target_max, double filter, double pcs_max, double pcs_min,
                           double pout, double target, bool reset, int64_t now) {
    double out = -12345.0;
    const iems_bess_expansion_status_t status =
        iems_bess_expansion_overload_step(st, grid, target_max, filter, pcs_max, pcs_min, pout,
                                          target, reset, now, &out);
    printf("  %s grid=%.6g M=%.6g filter=%.6g pmax=%.6g pmin=%.6g pout=%.6g T=%.6g reset=%d "
           "now=%lld -> status=%d out=%.6g\n",
           what, grid, target_max, filter, pcs_max, pcs_min, pout, target, (int)reset,
           (long long)now, (int)status, out);
    print_ov_state("    next", st);
    assert_int_equal(status, IEMS_BESS_EXPANSION_OK);
    return out;
}

static double ov_step(const char *what, iems_bess_expansion_overload_state_t *st, double grid,
                      double pout, int64_t now) {
    return ov_step_full(what, st, grid, M_DEFAULT, FILTER_DEFAULT, PCS_MAX_DEFAULT,
                        PCS_MIN_DEFAULT, pout, TARGET_DEFAULT, false, now);
}

/* ---------------------------------------------------------------- A1 */

static void test_a1_ratio_branch_and_fixed_return(void **state) {
    (void)state;
    iems_bess_expansion_ramp_state_t st = {0};
    bool err = true;

    /* (a) ratio = (100 - 10) / 100 = 0.9, change disabled, base untouched. */
    assert_near(ramp_step("A1a", &st, 10.0, 100.0, false, &err), 10.0, "A1a out");
    assert_ramp_state(&st, 10.0, 0.0, "A1a state");
    assert_false(err);

    /* (b) ratio = 10 / 20 = 0.5, not below 0.5. */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A1b", &st, 10.0, 20.0, false, &err), 10.0, "A1b out");
    assert_ramp_state(&st, 10.0, 0.0, "A1b state");
    assert_false(err);

    /* (c) ratio = 9.9 / 19.9 = 0.49749 < 0.5, unstable gives base / 2. */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A1c", &st, 10.0, 19.9, false, &err), 5.0, "A1c out");
    assert_ramp_state(&st, 5.0, 10.0, "A1c state");
    assert_false(err);

    /* (d) lim <= cfg is the error arm; the fixed branch applies no MIN_TARGET. */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A1d", &st, 10.0, 6.0, false, &err), 6.0, "A1d out");
    assert_ramp_state(&st, 6.0, 0.0, "A1d state");
    assert_true(err);

    /* (e) cfg 2 is below MIN_TARGET, but only the change path would use eff. */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A1e", &st, 2.0, 10.0, false, &err), 2.0, "A1e out");
    assert_ramp_state(&st, 2.0, 0.0, "A1e state");
    assert_false(err);

    /* (f) cfg -5 floors to 0, lim 10 is above it, so the fixed branch returns 0. */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A1f", &st, -5.0, 10.0, false, &err), 0.0, "A1f out");
    assert_ramp_state(&st, 0.0, 0.0, "A1f state");
    assert_false(err);

    /* (g) lim == cfg 0 takes the error arm and returns min(0, 0). */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A1g", &st, 0.0, 0.0, false, &err), 0.0, "A1g out");
    assert_ramp_state(&st, 0.0, 0.0, "A1g state");
    assert_true(err);
}

/* ---------------------------------------------------------------- A2 */

static void test_a2_ramp_origin_and_stability_gate(void **state) {
    (void)state;
    iems_bess_expansion_ramp_state_t st = {0};
    bool err = true;

    /* (a) first unstable change tick pins base / 2. */
    assert_near(ramp_step("A2a", &st, 10.0, 15.0, false, &err), 5.0, "A2a out");
    assert_ramp_state(&st, 5.0, 10.0, "A2a state");

    /* (b) first stable tick from zero moves one max(0.5, 0.5) step, not 50%. */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A2b", &st, 10.0, 15.0, true, &err), 0.5, "A2b out");
    assert_ramp_state(&st, 0.5, 10.0, "A2b state");

    /* (c) every unstable tick repins to base / 2. */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 9.5, .base_target_kw = 10.0};
    assert_near(ramp_step("A2c", &st, 10.0, 15.0, false, &err), 5.0, "A2c out");
    assert_ramp_state(&st, 5.0, 10.0, "A2c state");

    /* (d) cfg 2 raises base to MIN_TARGET 3 on the change path. */
    st = (iems_bess_expansion_ramp_state_t){0};
    assert_near(ramp_step("A2d", &st, 2.0, 3.0, false, &err), 1.5, "A2d out");
    assert_ramp_state(&st, 1.5, 3.0, "A2d state");
}

/* ---------------------------------------------------------------- A3 */

static void test_a3_ramp_steps_clamp_deadband_and_target_switch(void **state) {
    (void)state;
    iems_bess_expansion_ramp_state_t st = {0};
    bool err = true;

    /* (a) base 10, step max(0.5, 0.5). */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 5.0, .base_target_kw = 10.0};
    assert_near(ramp_step("A3a", &st, 10.0, 15.0, true, &err), 5.5, "A3a out");
    assert_ramp_state(&st, 5.5, 10.0, "A3a state");

    /* (b) 9.6 + 0.5 = 10.1 clamps to base 10. */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 9.6, .base_target_kw = 10.0};
    assert_near(ramp_step("A3b", &st, 10.0, 15.0, true, &err), 10.0, "A3b out");
    assert_ramp_state(&st, 10.0, 10.0, "A3b state");

    /* (c) current == base - 0.1 is the strict dead-zone boundary. */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 9.9, .base_target_kw = 10.0};
    assert_near(ramp_step("A3c", &st, 10.0, 15.0, true, &err), 9.9, "A3c out");
    assert_ramp_state(&st, 9.9, 10.0, "A3c state");

    /* (d) base 40 takes a 2.0 step. */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 20.0, .base_target_kw = 40.0};
    assert_near(ramp_step("A3d", &st, 40.0, 50.0, true, &err), 22.0, "A3d out");
    assert_ramp_state(&st, 22.0, 40.0, "A3d state");

    /* (e) stable target raise adds one step of the new base and keeps output. */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 9.5, .base_target_kw = 10.0};
    assert_near(ramp_step("A3e", &st, 20.0, 30.0, true, &err), 10.5, "A3e out");
    assert_ramp_state(&st, 10.5, 20.0, "A3e state");

    /* (f) the same target raise while unstable gives 50% of the new base. */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 9.5, .base_target_kw = 10.0};
    assert_near(ramp_step("A3f", &st, 20.0, 30.0, false, &err), 10.0, "A3f out");
    assert_ramp_state(&st, 10.0, 20.0, "A3f state");

    /* (g) the fixed branch ignores stability and leaves (current, base) alone. */
    st = (iems_bess_expansion_ramp_state_t){.current_output_kw = 10.0, .base_target_kw = 10.0};
    assert_near(ramp_step("A3g", &st, 10.0, 100.0, false, &err), 10.0, "A3g out");
    assert_ramp_state(&st, 10.0, 10.0, "A3g state");
}

/* ---------------------------------------------------------------- A4 */

static void test_a4_first_timeout_whole_window_and_clamps(void **state) {
    (void)state;
    iems_bess_expansion_overload_state_t st = {0};

    /* (a) 1000 - 0 > 10 overwrites the window; pcs -2 is floored to 0. */
    assert_near(ov_step("A4a", &st, 8.0, 0.0, 1000), 0.0, "A4a out");
    iems_bess_expansion_overload_state_t want =
        ov_state(1, 8.0, 8.0, 0.0, false, 0, 0.0, 1000, 0);
    assert_ov_state(&st, &want, "A4a state");

    /* (b) pcs 120 - 10 + 20 = 130 is capped at 100. */
    st = (iems_bess_expansion_overload_state_t){0};
    assert_near(ov_step("A4b", &st, 120.0, 20.0, 1000), 100.0, "A4b out");
    want = ov_state(1, 120.0, 120.0, 100.0, true, 0, 20.0, 1000, 0);
    assert_ov_state(&st, &want, "A4b state");
}

/* ---------------------------------------------------------------- A5 */

static void test_a5_timeout_is_strict(void **state) {
    (void)state;
    iems_bess_expansion_overload_state_t st = {0};
    assert_near(ov_step("A5 prep", &st, 8.0, 0.0, 1000), 0.0, "A5 prep");

    /* (a) 1010 - 1000 == 10 is not a timeout and the gate stays closed. */
    const iems_bess_expansion_overload_state_t before = st;
    assert_near(ov_step("A5a", &st, 8.0, 0.0, 1010), 0.0, "A5a out");
    assert_ov_state(&st, &before, "A5a state");

    /* (b) 1011 - 1000 > 10 re-enters; the timeout arm forces the adjustment. */
    assert_near(ov_step("A5b", &st, 8.0, 0.0, 1011), 0.0, "A5b out");
    const iems_bess_expansion_overload_state_t want =
        ov_state(2, 8.0, 8.0, 0.0, false, 0, 0.0, 1011, 0);
    assert_ov_state(&st, &want, "A5b state");
}

/* ---------------------------------------------------------------- A6 */

static void test_a6_anti_exceed(void **state) {
    (void)state;
    iems_bess_expansion_overload_state_t st = {0};
    assert_near(ov_step("A6", &st, 14.0, 20.0, 1000), 24.0, "A6 out");
    const iems_bess_expansion_overload_state_t want =
        ov_state(1, 14.0, 14.0, 24.0, true, 0, 20.0, 1000, 0);
    assert_ov_state(&st, &want, "A6 state");
}

/* ---------------------------------------------------------------- A7 */

static void test_a7_hold_and_anti_exceed_reentry(void **state) {
    (void)state;
    iems_bess_expansion_overload_state_t st = ov_state(1, 14.0, 14.0, 24.0, true, 0, 20.0, 1000, 0);

    /* (a) grid equals the last slot, 1 s is short and 14 < 13 fails. */
    const iems_bess_expansion_overload_state_t before = st;
    assert_near(ov_step("A7a", &st, 14.0, 20.0, 1001), 24.0, "A7a out");
    assert_ov_state(&st, &before, "A7a state");

    /* (b) 12 < 13 and 12 >= 10 with anti set forces entry; anti clears, the
     * counter arms at 1, increments to 2 and returns before the branches. */
    st = ov_state(1, 14.0, 14.0, 24.0, true, 0, 20.0, 1000, 0);
    assert_near(ov_step("A7b", &st, 12.0, 20.0, 1002), 24.0, "A7b out");
    iems_bess_expansion_overload_state_t want =
        ov_state(2, 12.0, 14.0, 24.0, false, 2, 20.0, 1002, 0);
    assert_ov_state(&st, &want, "A7b state");

    /* (c) a changed pcs output does not reach the early return path. */
    st = ov_state(1, 14.0, 14.0, 24.0, true, 0, 20.0, 1000, 0);
    assert_near(ov_step("A7c", &st, 12.0, 21.0, 1002), 24.0, "A7c out");
    want = ov_state(2, 12.0, 14.0, 24.0, false, 2, 20.0, 1002, 0);
    assert_ov_state(&st, &want, "A7c state");
}

/* ---------------------------------------------------------------- A8 */

static void test_a8_anti_reflux_refresh(void **state) {
    (void)state;
    iems_bess_expansion_overload_state_t st = ov_state(2, 12.0, 14.0, 24.0, false, 2, 20.0, 1002, 0);

    /* 1013: the 11 s timeout re-enters, the counter goes to 3 and returns. */
    assert_near(ov_step("A8 1013", &st, 12.0, 20.0, 1013), 24.0, "A8 1013 out");
    iems_bess_expansion_overload_state_t want =
        ov_state(3, 12.0, 14.0, 24.0, false, 3, 20.0, 1002, 0);
    assert_ov_state(&st, &want, "A8 1013 state");

    /* 1014 and 1015 keep returning 24 while the counter is below 6. */
    assert_near(ov_step("A8 1014", &st, 12.0, 20.0, 1014), 24.0, "A8 1014 out");
    want = ov_state(4, 12.0, 14.0, 24.0, false, 4, 20.0, 1002, 0);
    assert_ov_state(&st, &want, "A8 1014 state");

    assert_near(ov_step("A8 1015", &st, 12.0, 20.0, 1015), 24.0, "A8 1015 out");
    want = ov_state(5, 12.0, 14.0, 24.0, false, 5, 20.0, 1002, 0);
    assert_ov_state(&st, &want, "A8 1015 state");

    /* 1016: 5 -> 6 is not below 6, so the counter clears and the adjustment
     * branch runs. v3's comment says 6 points; this is the 5th forced entry. */
    assert_near(ov_step("A8 1016", &st, 12.0, 20.0, 1016), 22.0, "A8 1016 out");
    want = ov_state(6, 12.0, 12.0, 22.0, true, 0, 20.0, 1016, 0);
    assert_ov_state(&st, &want, "A8 1016 state");
}

/* ---------------------------------------------------------------- A9 */

static void test_a9_window_wrap(void **state) {
    (void)state;
    iems_bess_expansion_overload_state_t st = ov_state(9, 100.0, 0.0, 0.0, false, 0, 0.0, 1000, 0);

    /* (a) cnt 9 wraps to 0; the old 100 kW slots make arr_max 100. */
    assert_near(ov_step("A9a", &st, 8.0, 0.0, 1001), 90.0, "A9a out");
    iems_bess_expansion_overload_state_t want =
        ov_state(0, 100.0, 100.0, 90.0, true, 0, 0.0, 1001, 0);
    want.arr[0] = 8.0;
    assert_ov_state(&st, &want, "A9a state");

    /* (b) cnt 8 wraps to 9, which a % 9 style mutation would fail. */
    st = ov_state(8, 100.0, 0.0, 0.0, false, 0, 0.0, 1000, 0);
    assert_near(ov_step("A9b", &st, 8.0, 0.0, 1001), 90.0, "A9b out");
    want = ov_state(9, 100.0, 100.0, 90.0, true, 0, 0.0, 1001, 0);
    want.arr[9] = 8.0;
    assert_ov_state(&st, &want, "A9b state");
}

/* ---------------------------------------------------------------- A10 */

static void test_a10_flag_reset_arm(void **state) {
    (void)state;

    /* (a) reset clears arr, cnt, max, pcs, anti and reflux, keeps delay, last
     * and time_new, then the diff branch sets time_new and clears delay.
     * Spec A10(a) lists max = 8; v3 only assigns max in the two target
     * branches, and this call takes neither, so the expected max is 0. */
    iems_bess_expansion_overload_state_t st = ov_state(4, 99.0, 40.0, 50.0, true, 3, 7.0, 1000, 7);
    assert_near(ov_step_full("A10a", &st, 8.0, M_DEFAULT, FILTER_DEFAULT, PCS_MAX_DEFAULT,
                             PCS_MIN_DEFAULT, 0.0, TARGET_DEFAULT, true, 1001),
                0.0, "A10a out");
    iems_bess_expansion_overload_state_t want = ov_state(1, 0.0, 0.0, 0.0, false, 0, 0.0, 1001, 0);
    want.arr[1] = 8.0;
    assert_ov_state(&st, &want, "A10a state");

    /* (b) with a timeout the window is overwritten before the diff check, so
     * the diff cannot fire and delay_cnt survives at 7. */
    st = ov_state(4, 99.0, 40.0, 50.0, true, 3, 7.0, 900, 7);
    assert_near(ov_step_full("A10b", &st, 8.0, M_DEFAULT, FILTER_DEFAULT, PCS_MAX_DEFAULT,
                             PCS_MIN_DEFAULT, 0.0, TARGET_DEFAULT, true, 1000),
                0.0, "A10b out");
    want = ov_state(1, 8.0, 8.0, 0.0, false, 0, 0.0, 1000, 7);
    assert_ov_state(&st, &want, "A10b state");
}

/* ---------------------------------------------------------------- A11 */

static void test_a11_target_max_boundary_and_anti_reflux_equality(void **state) {
    (void)state;

    /* (a) grid == target_max is not over target; the counter path returns at
     * 2 and leaves max at 14. */
    iems_bess_expansion_overload_state_t st = ov_state(1, 12.0, 14.0, 24.0, true, 0, 20.0, 1000, 0);
    assert_near(ov_step("A11a", &st, 13.0, 20.0, 1001), 24.0, "A11a out");
    iems_bess_expansion_overload_state_t want =
        ov_state(2, 13.0, 14.0, 24.0, false, 2, 20.0, 1001, 0);
    assert_ov_state(&st, &want, "A11a state");

    /* (b) pcs_output_last != pcs_output skips the early return; cnt_min == 10
     * runs the adjustment and sets anti because max 13 > target 10. */
    st = ov_state(1, 12.0, 14.0, 24.0, true, 0, 20.0, 1000, 0);
    assert_near(ov_step("A11b", &st, 13.0, 21.0, 1001), 24.0, "A11b out");
    want = ov_state(2, 13.0, 13.0, 24.0, true, 1, 21.0, 1001, 0);
    assert_ov_state(&st, &want, "A11b state");

    /* (c) grid == target satisfies the third gate arm; 10 < 13 returns early. */
    st = ov_state(1, 12.0, 14.0, 24.0, true, 0, 20.0, 1000, 0);
    assert_near(ov_step("A11c", &st, 10.0, 20.0, 1001), 24.0, "A11c out");
    want = ov_state(2, 10.0, 14.0, 24.0, false, 2, 20.0, 1001, 0);
    assert_ov_state(&st, &want, "A11c state");

    /* (d) grid == target_max with no early return and arr_max == 13. The
     * strict > arm skips the over-target branch, so max stays 10, anti stays
     * false and pcs stays 0; a >= mutation returns 3 and sets anti. The
     * ticket's M3 names A11(a), but A11(a) returns at the anti-reflux arm
     * before this branch, so this vector is the direct guard. */
    st = ov_state(1, 10.0, 10.0, 0.0, false, 0, 0.0, 1000, 0);
    assert_near(ov_step("A11d", &st, 13.0, 0.0, 1001), 0.0, "A11d out");
    want = ov_state(2, 10.0, 10.0, 0.0, false, 0, 0.0, 1001, 0);
    want.arr[2] = 13.0;
    assert_ov_state(&st, &want, "A11d state");
}

/* ---------------------------------------------------------------- A12 */

static void test_a12_active_gate_composition(void **state) {
    (void)state;
    iems_bess_expansion_ramp_state_t ramp = {0};
    iems_bess_expansion_overload_state_t overload = {0};
    double power = -12345.0;
    bool err = true;
    iems_bess_expansion_status_t status = iems_bess_expansion_power_step(
        &ramp, &overload, true, 10.0, 15.0, false, 8.0, 100.0, 0.0, 1000, &power, &err);
    printf("  A12 active status=%d power=%.6g err=%d\n", (int)status, power, (int)err);
    assert_int_equal(status, IEMS_BESS_EXPANSION_OK);
    assert_near(power, 3.0, "A12 power");
    assert_false(err);
    assert_ramp_state(&ramp, 5.0, 10.0, "A12 ramp");
    iems_bess_expansion_overload_state_t want =
        ov_state(1, 8.0, 8.0, 3.0, true, 0, 0.0, 1000, 0);
    assert_ov_state(&overload, &want, "A12 overload");

    /* Inactive ticks call neither step and keep both states. */
    const iems_bess_expansion_ramp_state_t ramp_before = ramp;
    const iems_bess_expansion_overload_state_t overload_before = overload;
    status = iems_bess_expansion_power_step(&ramp, &overload, false, 99.0, 1.0, true, 999.0, 1.0,
                                            999.0, 5000, &power, &err);
    assert_int_equal(status, IEMS_BESS_EXPANSION_OK);
    assert_near(power, 0.0, "A12 inactive power");
    assert_false(err);
    assert_true(ramp_equal(&ramp, &ramp_before));
    assert_ov_state(&overload, &overload_before, "A12 inactive overload");
}

/* ------------------------------------------------------- BAD_CONFIG */

static void test_bad_config_contract(void **state) {
    (void)state;

    /* Ramp: null state or output, and non-finite inputs, zero the outputs and
     * leave the state untouched. */
    iems_bess_expansion_ramp_state_t ramp = {.current_output_kw = 4.0, .base_target_kw = 8.0};
    const iems_bess_expansion_ramp_state_t ramp_before = ramp;
    double out = 7.0;
    bool err = true;
    assert_int_equal(iems_bess_expansion_target_step(NULL, 10.0, 15.0, false, &out, &err),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_near(out, 0.0, "bad ramp null state out");
    assert_false(err);
    out = 7.0;
    err = true;
    assert_int_equal(iems_bess_expansion_target_step(&ramp, 10.0, 15.0, false, NULL, &err),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_false(err);
    assert_true(ramp_equal(&ramp, &ramp_before));
    out = 7.0;
    err = true;
    assert_int_equal(iems_bess_expansion_target_step(&ramp, NAN, 15.0, false, &out, &err),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_near(out, 0.0, "bad ramp NaN out");
    assert_false(err);
    assert_true(ramp_equal(&ramp, &ramp_before));
    out = 7.0;
    err = true;
    assert_int_equal(iems_bess_expansion_target_step(&ramp, 10.0, INFINITY, false, &out, &err),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_true(ramp_equal(&ramp, &ramp_before));

    /* Window: a reset flag must not run when the input is invalid. */
    iems_bess_expansion_overload_state_t ov = ov_state(4, 99.0, 40.0, 50.0, true, 3, 7.0, 1000, 7);
    const iems_bess_expansion_overload_state_t ov_before = ov;
    out = 7.0;
    assert_int_equal(iems_bess_expansion_overload_step(NULL, 8.0, 13.0, 1.0, 100.0, 0.0, 0.0,
                                                       10.0, true, 1001, &out),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_near(out, 0.0, "bad ov null state out");
    out = 7.0;
    assert_int_equal(iems_bess_expansion_overload_step(&ov, 8.0, 13.0, 1.0, 100.0, 0.0, NAN, 10.0,
                                                       true, 1001, &out),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_near(out, 0.0, "bad ov NaN out");
    assert_ov_state(&ov, &ov_before, "bad ov state");
    out = 7.0;
    assert_int_equal(iems_bess_expansion_overload_step(&ov, 8.0, 13.0, 1.0, 100.0, 0.0, 0.0, 10.0,
                                                       true, 1001, NULL),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_ov_state(&ov, &ov_before, "bad ov null out");

    /* Composition: a null output is rejected, invalid inputs are rejected even
     * while inactive, and an inactive tick still reports 0 without touching
     * either state. */
    bool config_error = true;
    double power = 7.0;
    assert_int_equal(iems_bess_expansion_power_step(&ramp, &ov, true, 10.0, 15.0, false, 8.0, 100.0,
                                                    0.0, 1000, NULL, &config_error),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_int_equal(iems_bess_expansion_power_step(NULL, &ov, true, 10.0, 15.0, false, 8.0, 100.0,
                                                    0.0, 1000, &power, &config_error),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_near(power, 0.0, "bad composition out");
    power = 7.0;
    assert_int_equal(iems_bess_expansion_power_step(&ramp, &ov, false, 10.0, 15.0, false, NAN, 100.0,
                                                    0.0, 1000, &power, &config_error),
                     IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_near(power, 0.0, "bad inactive composition out");
    assert_true(ramp_equal(&ramp, &ramp_before));
    assert_ov_state(&ov, &ov_before, "bad composition state");
}

/* ---------------------------------------------------------------- A13 */

static uint64_t next_rand(uint64_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static double rand_power(uint64_t *s) {
    return (double)(next_rand(s) % 400001u) / 1000.0 - 200.0;
}

static double rand_nonneg_kw(uint64_t *s) {
    return (double)(next_rand(s) % 200001u) / 1000.0;
}

static void random_ramp_input(uint64_t *s, double *cfg, double *lim, bool *stable) {
    static const double specials[] = {-5.0, 0.0, 2.0, 2.9, 3.0,   5.0,
                                      10.0, 15.0, 19.9, 20.0, 40.0, 100.0};
    *stable = (next_rand(s) & 1u) != 0;
    if (next_rand(s) % 4u == 0) {
        *cfg = specials[next_rand(s) % (sizeof(specials) / sizeof(specials[0]))];
        *lim = specials[next_rand(s) % (sizeof(specials) / sizeof(specials[0]))];
    } else {
        *cfg = rand_power(s) / 2.0;
        *lim = rand_power(s) / 2.0;
    }
    if (next_rand(s) % 128u == 0) {
        *cfg = NAN;
    } else if (next_rand(s) % 128u == 0) {
        *lim = INFINITY;
    }
}

static iems_bess_expansion_overload_state_t random_ov_state(uint64_t *s) {
    iems_bess_expansion_overload_state_t st = {0};
    st.cnt = (int32_t)(next_rand(s) % WINDOW);
    st.delay_cnt = (int32_t)(next_rand(s) % 20u);
    st.anti_exceed_en = (next_rand(s) & 1u) != 0;
    st.anti_reflux_cnt = (int32_t)(next_rand(s) % 9u);
    st.pcs_power_kw = rand_power(s) / 2.0;
    st.pcs_output_last_kw = rand_power(s) / 2.0;
    const bool uniform = next_rand(s) % 3u == 0;
    for (size_t i = 0; i < WINDOW; i++) {
        st.arr[i] = uniform ? st.pcs_power_kw : rand_power(s) / 2.0;
    }
    st.max_kw = rand_power(s) / 2.0;
    st.time_new_s = (int64_t)(next_rand(s) % 2001u);
    return st;
}

static void random_ov_input(uint64_t *s, const iems_bess_expansion_overload_state_t *st,
                            double *grid, double *target_max, double *filter, double *pcs_max,
                            double *pcs_min, double *pout, double *target, bool *reset,
                            int64_t *now) {
    *target = 5.0 + (double)(next_rand(s) % 111u) / 10.0;
    *target_max = *target + 3.0;
    *filter = 0.5 + (double)(next_rand(s) % 31u) / 10.0;
    *pcs_max = 100.0;
    *pcs_min = 0.0;
    *pout = rand_power(s) / 2.0;
    *now = (int64_t)(next_rand(s) % 2201u);
    *reset = next_rand(s) % 8u == 0;
    switch (next_rand(s) % 10u) {
        case 0:
            *grid = st->arr[st->cnt];
            break;
        case 1:
            *grid = *target_max;
            break;
        case 2:
            *grid = *target_max - 0.1;
            break;
        case 3:
            *grid = *target;
            break;
        case 4:
            *grid = *target - 0.1;
            break;
        case 5:
            *grid = st->max_kw;
            break;
        case 6:
            *grid = *target_max + 0.1;
            break;
        default:
            *grid = rand_power(s) / 2.0;
            break;
    }
    if (next_rand(s) % 64u == 0) {
        *grid = NAN;
    } else if (next_rand(s) % 64u == 0) {
        *target_max = INFINITY;
    }
}

/* Ticket rules written a second time, not calling the module. */
static iems_bess_expansion_status_t reference_target(iems_bess_expansion_ramp_state_t *st,
                                                     double cfg0, double lim0, bool stable,
                                                     double *out, bool *err) {
    *out = 0.0;
    *err = false;
    if (st == NULL || !isfinite(cfg0) || !isfinite(lim0)) return IEMS_BESS_EXPANSION_BAD_CONFIG;

    const double cfg = cfg0 < 0.0 ? 0.0 : cfg0;
    const double lim = lim0 < 0.0 ? 0.0 : lim0;
    const double eff = cfg0 < 3.0 ? 3.0 : cfg0;
    double ratio;
    if (lim > cfg) {
        ratio = (lim - cfg) / lim;
    } else {
        ratio = 1.0;
        *err = true;
    }
    if (!(ratio < 0.5)) {
        st->current_output_kw = cfg < lim ? cfg : lim;
        *out = st->current_output_kw;
        return IEMS_BESS_EXPANSION_OK;
    }
    if (fabs(eff - st->base_target_kw) > 0.1) st->base_target_kw = eff;
    if (!stable) {
        st->current_output_kw = st->base_target_kw * 0.5;
    } else {
        const double step = fmax(st->base_target_kw * 0.05, 0.5);
        if (st->current_output_kw < st->base_target_kw - 0.1) {
            st->current_output_kw += step;
            if (st->current_output_kw > st->base_target_kw) {
                st->current_output_kw = st->base_target_kw;
            }
        }
    }
    *out = st->current_output_kw;
    return IEMS_BESS_EXPANSION_OK;
}

static iems_bess_expansion_status_t reference_overload(
    iems_bess_expansion_overload_state_t *st, double grid, double target_max, double filter,
    double pcs_max, double pcs_min, double pout, double target, bool reset, int64_t now,
    double *out) {
    *out = 0.0;
    if (st == NULL || !isfinite(grid) || !isfinite(target_max) || !isfinite(filter) ||
        !isfinite(pcs_max) || !isfinite(pcs_min) || !isfinite(pout) || !isfinite(target)) {
        return IEMS_BESS_EXPANSION_BAD_CONFIG;
    }

    if (reset) {
        for (size_t i = 0; i < WINDOW; i++) st->arr[i] = 0.0;
        st->cnt = 0;
        st->max_kw = 0.0;
        st->pcs_power_kw = 0.0;
        st->anti_exceed_en = false;
        st->anti_reflux_cnt = 0;
    }
    if (st->pcs_power_kw > pcs_max) st->pcs_power_kw = pcs_max;
    if (st->pcs_power_kw < pcs_min) st->pcs_power_kw = pcs_min;

    const bool enter = grid != st->arr[st->cnt] || now - st->time_new_s > 10 ||
                       (grid < target_max && grid >= target && st->anti_exceed_en);
    if (enter) {
        const bool over = now - st->time_new_s > 10;
        if (over) {
            for (size_t i = 0; i < WINDOW; i++) st->arr[i] = grid;
        }
        if (grid != st->arr[st->cnt]) {
            st->time_new_s = now;
            st->delay_cnt = 0;
        }
        st->cnt = (st->cnt + 1) % (int32_t)WINDOW;
        double arr_max = grid;
        st->arr[st->cnt] = grid;
        int cnt_max = 0;
        int cnt_min = 0;
        for (size_t i = 0; i < WINDOW; i++) {
            if (grid > target_max || st->anti_exceed_en) st->arr[i] = grid;
            if (arr_max < st->arr[i]) arr_max = st->arr[i];
            if (st->arr[i] > st->max_kw ||
                (st->arr[i] < target_max && st->arr[i] > target)) {
                cnt_max++;
            } else if (st->arr[i] < st->max_kw) {
                cnt_min++;
            }
        }
        if (st->anti_exceed_en) {
            st->anti_exceed_en = false;
            st->anti_reflux_cnt = 1;
        }
        bool early = false;
        if (st->anti_reflux_cnt != 0 &&
            (grid < target_max || st->pcs_output_last_kw == pout)) {
            st->anti_reflux_cnt++;
            if (st->anti_reflux_cnt < 6) {
                early = true;
            } else {
                st->anti_reflux_cnt = 0;
            }
        }
        if (!early) {
            if (st->arr[st->cnt] > target_max) {
                st->time_new_s = now;
                st->pcs_power_kw = arr_max - target + pout;
                st->max_kw = arr_max;
                st->anti_exceed_en = true;
            } else if (cnt_max >= 3 || cnt_min == (int)WINDOW || over) {
                st->time_new_s = now;
                if (pout < st->pcs_power_kw + filter && pout > st->pcs_power_kw - filter &&
                    grid <= target) {
                    pout = st->pcs_power_kw;
                }
                st->pcs_power_kw = arr_max - target + pout;
                st->max_kw = arr_max;
                if (st->max_kw > target) st->anti_exceed_en = true;
            }
            st->pcs_output_last_kw = pout;
        }
    }

    if (st->pcs_power_kw > 0.0 && st->pcs_power_kw > pcs_max) st->pcs_power_kw = pcs_max;
    if (st->pcs_power_kw < 0.0 && st->pcs_power_kw < pcs_min) st->pcs_power_kw = pcs_min;
    *out = st->pcs_power_kw;
    return IEMS_BESS_EXPANSION_OK;
}

static void test_a13_property(void **state) {
    (void)state;
    int violations = 0;

    for (unsigned iter = 0; iter < PROPERTY_CASES && violations <= 20; iter++) {
        uint64_t seed = (uint64_t)iter * 2654435761u + 12345u;

        /* Ramp: compare against the reference and the repeat call, and check
         * the observable range. States drawn here are non-negative, the
         * domain the module itself maintains; the spec bound
         * current <= max(base, 0) still only holds on the change path, since
         * A1(a) shows the fixed branch can exceed a stale base of 0, so only
         * output >= 0 is asserted here. */
        {
            iems_bess_expansion_ramp_state_t st = {
                .current_output_kw = rand_nonneg_kw(&seed),
                .base_target_kw = rand_nonneg_kw(&seed)};
            const iems_bess_expansion_ramp_state_t prev = st;
            iems_bess_expansion_ramp_state_t ref = prev;
            iems_bess_expansion_ramp_state_t again = prev;
            double cfg = 0.0;
            double lim = 0.0;
            bool stable = false;
            random_ramp_input(&seed, &cfg, &lim, &stable);
            double out = -1.0;
            double ref_out = -2.0;
            double again_out = -3.0;
            bool err = true;
            bool ref_err = true;
            bool again_err = true;
            const iems_bess_expansion_status_t status =
                iems_bess_expansion_target_step(&st, cfg, lim, stable, &out, &err);
            const iems_bess_expansion_status_t ref_status =
                reference_target(&ref, cfg, lim, stable, &ref_out, &ref_err);
            const iems_bess_expansion_status_t again_status =
                iems_bess_expansion_target_step(&again, cfg, lim, stable, &again_out, &again_err);
            bool bad = status != ref_status || out != ref_out || err != ref_err ||
                       !ramp_equal(&st, &ref);
            if (again_status != status || again_out != out || again_err != err ||
                !ramp_equal(&again, &st)) {
                bad = true;
            }
            if (status == IEMS_BESS_EXPANSION_BAD_CONFIG) {
                if (!ramp_equal(&st, &prev) || out != 0.0 || err) bad = true;
            } else if (!(out >= 0.0) || out != st.current_output_kw) {
                bad = true;
            }
            if (bad) {
                violations++;
                if (violations <= 5) {
                    printf("property ramp iter=%u cfg=%.12g lim=%.12g stable=%d status=%d "
                           "ref=%d out=%.12g ref_out=%.12g\n",
                           iter, cfg, lim, (int)stable, (int)status, (int)ref_status, out,
                           ref_out);
                    printf("  got=(%.12g,%.12g) ref=(%.12g,%.12g)\n", st.current_output_kw,
                           st.base_target_kw, ref.current_output_kw, ref.base_target_kw);
                }
            }
        }

        /* Window: compare against the reference and the repeat call, then the
         * contract invariants. With 0 <= pcs_min <= pcs_max the return and the
         * stored pcs_power stay in [min, max], cnt stays in [0, 9], the just
         * written slot holds the sample, and bad input changes nothing. */
        {
            iems_bess_expansion_overload_state_t st = random_ov_state(&seed);
            const iems_bess_expansion_overload_state_t prev = st;
            iems_bess_expansion_overload_state_t ref = prev;
            iems_bess_expansion_overload_state_t again = prev;
            double grid = 0.0;
            double target_max = 0.0;
            double filter = 0.0;
            double pcs_max = 0.0;
            double pcs_min = 0.0;
            double pout = 0.0;
            double target = 0.0;
            bool reset = false;
            int64_t now = 0;
            random_ov_input(&seed, &st, &grid, &target_max, &filter, &pcs_max, &pcs_min, &pout,
                            &target, &reset, &now);
            double out = -1.0;
            double ref_out = -2.0;
            double again_out = -3.0;
            const iems_bess_expansion_status_t status =
                iems_bess_expansion_overload_step(&st, grid, target_max, filter, pcs_max, pcs_min,
                                                  pout, target, reset, now, &out);
            const iems_bess_expansion_status_t ref_status =
                reference_overload(&ref, grid, target_max, filter, pcs_max, pcs_min, pout, target,
                                   reset, now, &ref_out);
            const iems_bess_expansion_status_t again_status =
                iems_bess_expansion_overload_step(&again, grid, target_max, filter, pcs_max,
                                                  pcs_min, pout, target, reset, now, &again_out);
            bool bad = status != ref_status || out != ref_out || !ov_equal(&st, &ref);
            if (again_status != status || again_out != out || !ov_equal(&again, &st)) bad = true;
            if (status == IEMS_BESS_EXPANSION_BAD_CONFIG) {
                if (!ov_equal(&st, &prev) || out != 0.0) bad = true;
            } else {
                if (st.cnt < 0 || st.cnt > 9) bad = true;
                if (st.arr[st.cnt] != grid) bad = true;
                if (out < pcs_min || out > pcs_max) bad = true;
                if (st.pcs_power_kw != out) bad = true;
            }
            if (bad) {
                violations++;
                if (violations <= 5) {
                    printf("property window iter=%u grid=%.12g M=%.12g pout=%.12g T=%.12g "
                           "reset=%d now=%lld status=%d ref=%d out=%.12g ref_out=%.12g\n",
                           iter, grid, target_max, pout, target, (int)reset, (long long)now,
                           (int)status, (int)ref_status, out, ref_out);
                    print_ov_state("  got ", &st);
                    print_ov_state("  ref ", &ref);
                }
            }
        }
    }

    assert_int_equal(violations, 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_ratio_branch_and_fixed_return),
        cmocka_unit_test(test_a2_ramp_origin_and_stability_gate),
        cmocka_unit_test(test_a3_ramp_steps_clamp_deadband_and_target_switch),
        cmocka_unit_test(test_a4_first_timeout_whole_window_and_clamps),
        cmocka_unit_test(test_a5_timeout_is_strict),
        cmocka_unit_test(test_a6_anti_exceed),
        cmocka_unit_test(test_a7_hold_and_anti_exceed_reentry),
        cmocka_unit_test(test_a8_anti_reflux_refresh),
        cmocka_unit_test(test_a9_window_wrap),
        cmocka_unit_test(test_a10_flag_reset_arm),
        cmocka_unit_test(test_a11_target_max_boundary_and_anti_reflux_equality),
        cmocka_unit_test(test_a12_active_gate_composition),
        cmocka_unit_test(test_bad_config_contract),
        cmocka_unit_test(test_a13_property),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
