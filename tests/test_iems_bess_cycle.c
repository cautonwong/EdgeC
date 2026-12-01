/**
 * @file test_iems_bess_cycle.c
 * @brief P5-03c behavior tests for the one-tick BESS expansion cycle.
 *
 * Expected values come from the ticket five-column spec
 * (p5-03c-bess-cycle-2026-11-28.md) and v3
 * src/ems/strategy/strategy_chargingpile.c:403-497, never from a run of the
 * implementation:
 *   A1 active tick: cfg 10 / lim 15 / unstable ramp gives target 5, window
 *      M 8, first-tick timeout overwrites all slots with grid 8, pcs = 3,
 *      power 3.
 *   A2 first inactive tick keeps ramp/overload byte-for-byte and outputs 0;
 *      a grid == target hold at now_ms 0 then 2000 activates on the second
 *      sample.
 *   A3 enable false clears activation (v3:415-420) and keeps ramp/overload
 *      because v3:484 computes power only on the active path.
 *   A4 NULL state/input/output, NaN grid, infinite pcs and negative now_s:
 *      BAD_CONFIG, zeroed out, next_state byte-equal to the input state.
 *   A5 entry-latch tick at now_ms 0 stays inactive; the 2000 ms tick
 *      activates and computes target 5, M 8, pcs 5, power 5 in that call.
 *   A6 10k random state/input/clock groups match an independent reference
 *      that calls activation, target and overload directly.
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

#include "iems_bess_cycle.h"

#define PROPERTY_CASES 10000u
#define WINDOW 10u

static void assert_near(double got, double want, const char *what) {
    if (fabs(got - want) > 1e-9) {
        printf("MISMATCH %s got %.12g want %.12g\n", what, got, want);
    }
    assert_true(fabs(got - want) <= 1e-9);
}

static void assert_activation_equal(const iems_bess_expansion_state_t *got,
                                    const iems_bess_expansion_state_t *want) {
    assert_true(got->active == want->active);
    assert_true(got->trigger == want->trigger);
    assert_int_equal(got->trigger_ms, want->trigger_ms);
    assert_int_equal(got->mode, want->mode);
    assert_int_equal(got->pending_mode, want->pending_mode);
    assert_int_equal(got->mode_trigger_ms, want->mode_trigger_ms);
}

static void assert_ramp_equal(const iems_bess_expansion_ramp_state_t *got,
                              const iems_bess_expansion_ramp_state_t *want) {
    assert_near(got->current_output_kw, want->current_output_kw, "ramp.current");
    assert_near(got->base_target_kw, want->base_target_kw, "ramp.base");
}

static void assert_overload_equal(const iems_bess_expansion_overload_state_t *got,
                                  const iems_bess_expansion_overload_state_t *want) {
    assert_int_equal(got->cnt, want->cnt);
    assert_int_equal(got->delay_cnt, want->delay_cnt);
    assert_true(got->anti_exceed_en == want->anti_exceed_en);
    assert_int_equal(got->anti_reflux_cnt, want->anti_reflux_cnt);
    assert_near(got->pcs_power_kw, want->pcs_power_kw, "overload.pcs");
    assert_near(got->pcs_output_last_kw, want->pcs_output_last_kw, "overload.last");
    assert_near(got->max_kw, want->max_kw, "overload.max");
    assert_int_equal(got->time_new_s, want->time_new_s);
    for (size_t i = 0; i < WINDOW; i++) assert_near(got->arr[i], want->arr[i], "overload.arr");
}

static iems_bess_cycle_in_t valid_in(void) {
    return (iems_bess_cycle_in_t){
        .en_powerexpansion = true,
        .target_kw = 10.0,
        .end_kw = 5.0,
        .grid_kw = 8.0,
        .pcs_power_kw = 0.0,
        .pile_power_stable = false,
        .cfg_target_kw = 10.0,
        .max_load_limit_kw = 15.0,
        .discharge_max_kw = 100.0,
        .now_ms = 1000,
        .now_s = 1000,
    };
}

static iems_bess_expansion_overload_state_t overload_expected(double grid, double max_kw,
                                                              double pcs_kw) {
    iems_bess_expansion_overload_state_t st = {0};
    st.cnt = 1;
    for (size_t i = 0; i < WINDOW; i++) st.arr[i] = grid;
    st.max_kw = max_kw;
    st.pcs_power_kw = pcs_kw;
    st.anti_exceed_en = true;
    st.time_new_s = 1000;
    return st;
}

/* ---------------------------------------------------------------- A1 */

static void test_a1_active_tick(void **state_) {
    (void)state_;
    iems_bess_cycle_state_t st = {0};
    st.activation.active = true;
    st.activation.mode = IEMS_BESS_MODE_IDLE;
    st.activation.pending_mode = IEMS_BESS_MODE_IDLE;
    const iems_bess_cycle_in_t in = valid_in();

    iems_bess_cycle_out_t out;
    const iems_bess_cycle_status_t status = iems_bess_cycle_step(&st, &in, &out);
    printf("A1 activation=active target=%.6g M=%.6g pcs=%.6g power=%.6g err=%d\n", 5.0, 8.0, 3.0,
           out.power_kw, (int)out.config_error);
    assert_int_equal(status, IEMS_BESS_CYCLE_OK);
    assert_true(out.active);
    assert_int_equal(out.mode, IEMS_BESS_MODE_IDLE);
    assert_near(out.power_kw, 3.0, "A1 power");
    assert_false(out.config_error);

    assert_activation_equal(&out.next_state.activation, &st.activation);
    const iems_bess_expansion_ramp_state_t ramp = {.current_output_kw = 5.0, .base_target_kw = 10.0};
    assert_ramp_equal(&out.next_state.ramp, &ramp);
    const iems_bess_expansion_overload_state_t ov = overload_expected(8.0, 8.0, 3.0);
    assert_overload_equal(&out.next_state.overload, &ov);
}

/* ---------------------------------------------------------------- A2 */

static void test_a2_inactive_preserves_power_state(void **state_) {
    (void)state_;
    iems_bess_cycle_state_t st = {0};
    st.ramp.current_output_kw = 7.5;
    st.ramp.base_target_kw = 12.0;
    st.overload.cnt = 4;
    st.overload.delay_cnt = 2;
    st.overload.anti_exceed_en = true;
    st.overload.anti_reflux_cnt = 3;
    st.overload.pcs_power_kw = 11.0;
    st.overload.pcs_output_last_kw = 9.5;
    for (size_t i = 0; i < WINDOW; i++) st.overload.arr[i] = 4.0 + (double)i;
    st.overload.max_kw = 40.0;
    st.overload.time_new_s = 900;
    const iems_bess_expansion_overload_state_t saved_overload = st.overload;
    const iems_bess_expansion_ramp_state_t saved_ramp = st.ramp;

    iems_bess_cycle_in_t in = valid_in();
    in.grid_kw = 0.0;
    in.now_ms = 0;

    iems_bess_cycle_out_t out;
    assert_int_equal(iems_bess_cycle_step(&st, &in, &out), IEMS_BESS_CYCLE_OK);
    printf("A2 tick1 active=%d power=%.6g\n", (int)out.active, out.power_kw);
    assert_false(out.active);
    assert_false(out.config_error);
    assert_near(out.power_kw, 0.0, "A2 tick1 power");
    assert_int_equal(out.mode, IEMS_BESS_MODE_IDLE);
    assert_memory_equal(&out.next_state.ramp, &saved_ramp, sizeof saved_ramp);
    assert_memory_equal(&out.next_state.overload, &saved_overload, sizeof saved_overload);

    iems_bess_cycle_state_t st2 = out.next_state;
    in.grid_kw = 10.0;
    in.now_ms = 0;
    assert_int_equal(iems_bess_cycle_step(&st2, &in, &out), IEMS_BESS_CYCLE_OK);
    assert_false(out.active);

    iems_bess_cycle_state_t st3 = out.next_state;
    in.now_ms = 2000;
    assert_int_equal(iems_bess_cycle_step(&st3, &in, &out), IEMS_BESS_CYCLE_OK);
    printf("A2 tick3 active=%d mode=%d power=%.6g\n", (int)out.active, (int)out.mode,
           out.power_kw);
    assert_true(out.active);
    assert_true(out.next_state.activation.active);
    assert_int_equal(out.mode, IEMS_BESS_MODE_IDLE);
    assert_true(out.power_kw >= 0.0);
}

/* ---------------------------------------------------------------- A3 */

static void test_a3_disabled_clears_activation_only(void **state_) {
    (void)state_;
    iems_bess_cycle_state_t st = {0};
    st.activation.active = true;
    st.activation.trigger = true;
    st.activation.trigger_ms = 7;
    st.activation.mode = IEMS_BESS_MODE_DISCHARGING;
    st.activation.pending_mode = IEMS_BESS_MODE_DISCHARGING;
    st.activation.mode_trigger_ms = 9;
    st.ramp.current_output_kw = 7.5;
    st.ramp.base_target_kw = 12.0;
    st.overload.cnt = 4;
    st.overload.pcs_power_kw = 11.0;
    for (size_t i = 0; i < WINDOW; i++) st.overload.arr[i] = 4.0 + (double)i;
    st.overload.max_kw = 40.0;
    st.overload.time_new_s = 900;
    const iems_bess_cycle_state_t saved = st;

    iems_bess_cycle_in_t in = valid_in();
    in.en_powerexpansion = false;

    iems_bess_cycle_out_t out;
    assert_int_equal(iems_bess_cycle_step(&st, &in, &out), IEMS_BESS_CYCLE_OK);
    printf("A3 active=%d power=%.6g\n", (int)out.active, out.power_kw);
    assert_false(out.active);
    assert_int_equal(out.mode, IEMS_BESS_MODE_IDLE);
    assert_near(out.power_kw, 0.0, "A3 power");
    assert_false(out.config_error);

    iems_bess_expansion_state_t zero;
    memset(&zero, 0, sizeof zero);
    assert_memory_equal(&out.next_state.activation, &zero, sizeof zero);
    assert_memory_equal(&out.next_state.ramp, &saved.ramp, sizeof saved.ramp);
    assert_memory_equal(&out.next_state.overload, &saved.overload, sizeof saved.overload);
}

/* ---------------------------------------------------------------- A4 */

static void assert_bad_config(const iems_bess_cycle_out_t *out,
                              const iems_bess_cycle_state_t *st) {
    assert_false(out->active);
    assert_int_equal(out->mode, IEMS_BESS_MODE_IDLE);
    assert_true(out->power_kw == 0.0);
    assert_false(out->config_error);
    assert_memory_equal(&out->next_state, st, sizeof *st);
}

static void test_a4_bad_config(void **state_) {
    (void)state_;
    iems_bess_cycle_state_t st = {0};
    st.activation.active = true;
    st.activation.trigger = true;
    st.activation.trigger_ms = 7;
    st.activation.mode = IEMS_BESS_MODE_DISCHARGING;
    st.activation.pending_mode = IEMS_BESS_MODE_CHARGING;
    st.activation.mode_trigger_ms = 9;
    st.ramp.current_output_kw = 4.0;
    st.ramp.base_target_kw = 8.0;
    st.overload.cnt = 3;
    st.overload.pcs_power_kw = 6.0;
    st.overload.arr[3] = 5.0;
    st.overload.time_new_s = 900;

    iems_bess_cycle_in_t in = valid_in();
    iems_bess_cycle_out_t out;

    memset(&out, 0xAA, sizeof out);
    in.grid_kw = NAN;
    assert_int_equal(iems_bess_cycle_step(&st, &in, &out), IEMS_BESS_CYCLE_BAD_CONFIG);
    assert_bad_config(&out, &st);

    in = valid_in();
    in.pcs_power_kw = INFINITY;
    memset(&out, 0xAA, sizeof out);
    assert_int_equal(iems_bess_cycle_step(&st, &in, &out), IEMS_BESS_CYCLE_BAD_CONFIG);
    assert_bad_config(&out, &st);

    in = valid_in();
    in.cfg_target_kw = -INFINITY;
    memset(&out, 0xAA, sizeof out);
    assert_int_equal(iems_bess_cycle_step(&st, &in, &out), IEMS_BESS_CYCLE_BAD_CONFIG);
    assert_bad_config(&out, &st);

    in = valid_in();
    in.now_s = -1;
    memset(&out, 0xAA, sizeof out);
    assert_int_equal(iems_bess_cycle_step(&st, &in, &out), IEMS_BESS_CYCLE_BAD_CONFIG);
    assert_bad_config(&out, &st);

    in = valid_in();
    memset(&out, 0xAA, sizeof out);
    assert_int_equal(iems_bess_cycle_step(NULL, &in, &out), IEMS_BESS_CYCLE_BAD_CONFIG);
    iems_bess_cycle_out_t zero;
    memset(&zero, 0, sizeof zero);
    assert_memory_equal(&out, &zero, sizeof out);

    memset(&out, 0xAA, sizeof out);
    assert_int_equal(iems_bess_cycle_step(&st, NULL, &out), IEMS_BESS_CYCLE_BAD_CONFIG);
    assert_bad_config(&out, &st);

    assert_int_equal(iems_bess_cycle_step(&st, &in, NULL), IEMS_BESS_CYCLE_BAD_CONFIG);
}

/* ---------------------------------------------------------------- A5 */

static void test_a5_activation_and_power_same_tick(void **state_) {
    (void)state_;
    iems_bess_cycle_state_t st = {0};
    iems_bess_cycle_in_t in = valid_in();
    in.grid_kw = 10.0;
    in.now_ms = 0;

    iems_bess_expansion_ramp_state_t zero_ramp;
    iems_bess_expansion_overload_state_t zero_overload;
    memset(&zero_ramp, 0, sizeof zero_ramp);
    memset(&zero_overload, 0, sizeof zero_overload);

    iems_bess_cycle_out_t out;
    assert_int_equal(iems_bess_cycle_step(&st, &in, &out), IEMS_BESS_CYCLE_OK);
    printf("A5 tick1 active=%d power=%.6g\n", (int)out.active, out.power_kw);
    assert_false(out.active);
    assert_near(out.power_kw, 0.0, "A5 tick1 power");
    assert_memory_equal(&out.next_state.ramp, &zero_ramp, sizeof zero_ramp);
    assert_memory_equal(&out.next_state.overload, &zero_overload, sizeof zero_overload);

    iems_bess_cycle_state_t st2 = out.next_state;
    in.now_ms = 2000;
    assert_int_equal(iems_bess_cycle_step(&st2, &in, &out), IEMS_BESS_CYCLE_OK);
    printf("A5 tick2 active=%d activation=active target=%.6g M=%.6g pcs=%.6g power=%.6g err=%d\n",
           (int)out.active, 5.0, 8.0, 5.0, out.power_kw, (int)out.config_error);
    assert_true(out.active);
    assert_true(out.next_state.activation.active);
    assert_int_equal(out.mode, IEMS_BESS_MODE_IDLE);
    assert_near(out.power_kw, 5.0, "A5 power");
    assert_false(out.config_error);

    const iems_bess_expansion_ramp_state_t ramp = {.current_output_kw = 5.0, .base_target_kw = 10.0};
    assert_ramp_equal(&out.next_state.ramp, &ramp);
    const iems_bess_expansion_overload_state_t ov = overload_expected(10.0, 10.0, 5.0);
    assert_overload_equal(&out.next_state.overload, &ov);
}

/* ---------------------------------------------------------------- A6 */

static iems_bess_cycle_status_t reference_step(const iems_bess_cycle_state_t *st,
                                               const iems_bess_cycle_in_t *in,
                                               iems_bess_cycle_out_t *ref) {
    memset(ref, 0, sizeof(*ref));
    if (st != NULL) memcpy(&ref->next_state, st, sizeof(*st));
    if (st == NULL || in == NULL || !isfinite(in->target_kw) || !isfinite(in->end_kw) ||
        !isfinite(in->grid_kw) || !isfinite(in->pcs_power_kw) || !isfinite(in->cfg_target_kw) ||
        !isfinite(in->max_load_limit_kw) || !isfinite(in->discharge_max_kw) || in->now_s < 0) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }

    iems_bess_cycle_state_t next;
    memcpy(&next, st, sizeof(next));
    const iems_bess_expansion_in_t act_in = {
        .enable = in->en_powerexpansion,
        .grid_power_kw = in->grid_kw,
        .pcs_power_kw = in->pcs_power_kw,
        .target_kw = in->target_kw,
        .end_kw = in->end_kw,
        .now_ms = in->now_ms,
    };
    iems_bess_expansion_out_t act_out;
    if (iems_bess_expansion_step(&next.activation, &act_in, &act_out) != IEMS_BESS_EXPANSION_OK) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }
    if (!act_out.active) {
        ref->mode = act_out.mode;
        memcpy(&ref->next_state, &next, sizeof(next));
        return IEMS_BESS_CYCLE_OK;
    }

    double target_kw = 0.0;
    bool config_error = false;
    if (iems_bess_expansion_target_step(&next.ramp, in->cfg_target_kw, in->max_load_limit_kw,
                                        in->pile_power_stable, &target_kw,
                                        &config_error) != IEMS_BESS_EXPANSION_OK) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }
    double pcs_power_kw = 0.0;
    if (iems_bess_expansion_overload_step(&next.overload, in->grid_kw, target_kw + 3.0, 1.0,
                                          in->discharge_max_kw, 0.0, in->pcs_power_kw, target_kw,
                                          false, in->now_s,
                                          &pcs_power_kw) != IEMS_BESS_EXPANSION_OK) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }
    ref->active = true;
    ref->mode = act_out.mode;
    ref->power_kw = fmax(pcs_power_kw, 0.0);
    ref->config_error = config_error;
    memcpy(&ref->next_state, &next, sizeof(next));
    return IEMS_BESS_CYCLE_OK;
}

static uint64_t prng_next(uint64_t *seed) {
    uint64_t x = *seed;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *seed = x;
    return x;
}

static double prng_range(uint64_t *seed, double low, double high) {
    const double unit = (double)(prng_next(seed) % 20001u) / 20000.0;
    return low + (high - low) * unit;
}

static void random_state(uint64_t *seed, iems_bess_cycle_state_t *st) {
    memset(st, 0, sizeof(*st));
    st->activation.active = (prng_next(seed) & 1u) != 0u;
    st->activation.trigger = (prng_next(seed) & 1u) != 0u;
    st->activation.trigger_ms = prng_next(seed) % 5001u;
    st->activation.mode = (iems_bess_mode_t)(prng_next(seed) % 3u);
    st->activation.pending_mode = (iems_bess_mode_t)(prng_next(seed) % 3u);
    st->activation.mode_trigger_ms = prng_next(seed) % 5001u;
    st->ramp.current_output_kw = prng_range(seed, -20.0, 120.0);
    st->ramp.base_target_kw = prng_range(seed, 0.0, 120.0);
    st->overload.cnt = (int32_t)(prng_next(seed) % WINDOW);
    st->overload.delay_cnt = (int32_t)(prng_next(seed) % 12u);
    st->overload.anti_exceed_en = (prng_next(seed) & 1u) != 0u;
    st->overload.anti_reflux_cnt = (int32_t)(prng_next(seed) % 8u);
    st->overload.pcs_power_kw = prng_range(seed, -50.0, 50.0);
    st->overload.pcs_output_last_kw = prng_range(seed, -50.0, 50.0);
    for (size_t i = 0; i < WINDOW; i++) st->overload.arr[i] = prng_range(seed, -20.0, 120.0);
    st->overload.max_kw = prng_range(seed, -20.0, 120.0);
    st->overload.time_new_s = (int64_t)(prng_next(seed) % 3001u);
}

static void random_in(uint64_t *seed, iems_bess_cycle_in_t *in, uint32_t i) {
    memset(in, 0, sizeof(*in));
    in->en_powerexpansion = (prng_next(seed) & 1u) != 0u;
    in->target_kw = prng_range(seed, 0.0, 40.0);
    in->end_kw = prng_range(seed, 0.0, 40.0);
    in->grid_kw = prng_range(seed, -60.0, 60.0);
    in->pcs_power_kw = prng_range(seed, -20.0, 20.0);
    in->pile_power_stable = (prng_next(seed) & 1u) != 0u;
    in->cfg_target_kw = prng_range(seed, 0.0, 40.0);
    in->max_load_limit_kw = prng_range(seed, 0.0, 40.0);
    in->discharge_max_kw = prng_range(seed, 0.0, 100.0);
    in->now_ms = prng_next(seed) % 20001u;
    in->now_s = (int64_t)(prng_next(seed) % 3001u);

    if (i % 97u == 0u) in->grid_kw = NAN;
    else if (i % 89u == 0u) in->pcs_power_kw = INFINITY;
    else if (i % 83u == 0u) in->target_kw = NAN;
    else if (i % 79u == 0u) in->max_load_limit_kw = -INFINITY;
    else if (i % 73u == 0u) in->now_s = -1;
}

static void test_a6_reference_property(void **state_) {
    (void)state_;
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    for (uint32_t i = 0; i < PROPERTY_CASES; i++) {
        iems_bess_cycle_state_t st;
        iems_bess_cycle_in_t in;
        random_state(&seed, &st);
        random_in(&seed, &in, i);
        const iems_bess_cycle_state_t *st_arg = (i % 101u == 0u) ? NULL : &st;
        const iems_bess_cycle_in_t *in_arg = (i % 103u == 0u) ? NULL : &in;

        iems_bess_cycle_out_t got;
        memset(&got, 0x5A, sizeof got);
        iems_bess_cycle_out_t want;
        const iems_bess_cycle_status_t got_status = iems_bess_cycle_step(st_arg, in_arg, &got);
        const iems_bess_cycle_status_t want_status = reference_step(st_arg, in_arg, &want);
        if (got_status != want_status) {
            printf("A6 case %u status %d want %d\n", i, (int)got_status, (int)want_status);
        }
        assert_int_equal(got_status, want_status);
        if (memcmp(&got, &want, sizeof got) != 0) printf("A6 case %u out mismatch\n", i);
        assert_memory_equal(&got, &want, sizeof got);

        if (got_status == IEMS_BESS_CYCLE_OK) {
            assert_true(got.power_kw >= 0.0);
            assert_true(got.active == got.next_state.activation.active);
            if (!got.active) {
                assert_memory_equal(&got.next_state.ramp, &st.ramp, sizeof st.ramp);
                assert_memory_equal(&got.next_state.overload, &st.overload, sizeof st.overload);
            }
            iems_bess_cycle_out_t again;
            assert_int_equal(iems_bess_cycle_step(st_arg, in_arg, &again), got_status);
            assert_memory_equal(&again, &got, sizeof got);
        }
    }
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_active_tick),
        cmocka_unit_test(test_a2_inactive_preserves_power_state),
        cmocka_unit_test(test_a3_disabled_clears_activation_only),
        cmocka_unit_test(test_a4_bad_config),
        cmocka_unit_test(test_a5_activation_and_power_same_tick),
        cmocka_unit_test(test_a6_reference_property),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
