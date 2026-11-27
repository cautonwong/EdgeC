/**
 * @file test_iems_pf_dispatch.c
 * @brief Behavior tests for the pure PF dispatch composition (P5-03c).
 *
 * Expected values are hand-derived from the ticket five-column spec and
 * iems_v3 strategy_pf_ctrl.c:414-445, not from a run of the implementation:
 *
 *   q_cmd_model = alloc.actual_q
 *   q_last_cmd  = q_cmd_model * dispatch_scale(gain)
 *   max_abs_pct = alloc.max_abs_pct (OK/NO_DISPATCH only)
 *   dispatch_scale(gain) = max(plant_gain_id, 0.5); init 1.0; NULL reads as 1.0
 *                          (v3 :433-437 uses g_use=max(plant_gain_id,MIN), not
 *                          the pre-identification effective gain MAX)
 *
 * Hand-computed goldens:
 *   A1 two c=10 units, q=10, gain unidentified -> alloc 50/50, actual 10,
 *      q_cmd 10, q_last 10*1.0 = 10, max 50
 *   A2 identified gain 0.98                    -> q_last 10*0.98 = 9.8
 *   A3 q_avail 4                               -> alloc pct 20/20, actual 4,
 *      q_cmd 4, q_last 4*1.0 = 4, clipped
 *   A4 three failed units                      -> NO_DISPATCH, q_cmd/q_last 0
 *   A5 p_max 0                                 -> NO_CAPACITY, q_cmd/q_last 0
 *
 * The ticket lists a "result NULL" case; the data-shape prototype returns the
 * result by value, so that case cannot occur. units NULL, out NULL and
 * count 0 are covered instead (see verify.md deviation 1).
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_pf_dispatch.h"

#define EPS 1e-12
/* cmocka assert_float_equal casts to float; these are double formulas. */
#define assert_double_near(actual, expected, eps) \
    assert_true(fabs((double)(actual) - (double)(expected)) <= (double)(eps))

static const iems_pf_alloc_unit_t UNIT10 = {
    .weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false};

/* v3 :433-437: q_last_cmd uses max(plant_gain_id, 0.5), and the plant gain
 * starts at 1.0. Until the first identification, gain_ever_id is false and the
 * scale is that initial 1.0 regardless of plant_gain_id (PF-fix-A rule 4). */
static double dispatch_scale(const iems_pf_gain_state_t *gain) {
    if (!gain || !gain->gain_ever_id) return IEMS_PF_GAIN_INIT;
    if (!isfinite(gain->plant_gain_id)) return IEMS_PF_GAIN_MIN;
    return gain->plant_gain_id > IEMS_PF_GAIN_MIN ? gain->plant_gain_id : IEMS_PF_GAIN_MIN;
}

static void dump_case(const char *tag, const iems_pf_gain_state_t *gain,
                      const iems_pf_dispatch_result_t *r) {
    printf("[%s] alloc_status=%d actual(q_cmd)=%.17g g_use=%.17g q_last=%.17g"
           " max_abs=%.17g ok=%u failed=%u clipped=%d\n",
           tag, (int)r->alloc_status, r->q_cmd_model, dispatch_scale(gain),
           r->q_last_cmd, r->max_abs_pct, (unsigned)r->dispatch_ok,
           (unsigned)r->dispatch_failed, (int)r->clipped);
}

static void assert_dispatch(const iems_pf_dispatch_result_t *r, iems_pf_alloc_status_t status,
                            double q_cmd, double q_last, double max_abs, int ok, int failed,
                            bool clipped) {
    assert_int_equal(r->alloc_status, status);
    assert_double_near(r->q_cmd_model, q_cmd, EPS);
    assert_double_near(r->q_last_cmd, q_last, EPS);
    assert_double_near(r->max_abs_pct, max_abs, EPS);
    assert_int_equal(r->dispatch_ok, ok);
    assert_int_equal(r->dispatch_failed, failed);
    assert_int_equal(r->clipped, clipped);
}

/* A1: unidentified gain keeps v3's initial plant gain 1.0; q_last is 1x the model command. */
static void test_unidentified_gain(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {UNIT10, UNIT10};
    iems_pf_alloc_out_t out[2] = {{0}};
    iems_pf_gain_state_t gain = iems_pf_gain_state_init();

    iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(units, 2, &gain, 10.0, 0.0, out);
    dump_case("A1", &gain, &r);
    printf("[A1] expect pct 50/50, actual 10, g_use 1.0, q_cmd 10, q_last 10, max 50\n");
    assert_double_near(out[0].pct, 50.0, EPS);
    assert_double_near(out[1].pct, 50.0, EPS);
    assert_double_near(out[0].actual_q, 5.0, EPS);
    assert_double_near(out[1].actual_q, 5.0, EPS);
    assert_dispatch(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);

    /* Pure and deterministic: the same inputs give the same fields and the
     * caller's gain state is untouched. */
    iems_pf_dispatch_result_t again = iems_pf_dispatch_plan(units, 2, &gain, 10.0, 0.0, out);
    assert_dispatch(&again, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);
    assert_double_near(gain.plant_gain_id, IEMS_PF_GAIN_INIT, EPS);
    assert_int_equal(gain.gain_ever_id, false);

    /* PF-fix-A rule 4: a zero-initialized state and a stale plant_gain_id that
     * was never identified both read as the initial 1.0. */
    iems_pf_gain_state_t zero = {0};
    r = iems_pf_dispatch_plan(units, 2, &zero, 10.0, 0.0, out);
    dump_case("A1-zero-init", &zero, &r);
    assert_dispatch(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);

    iems_pf_gain_state_t stale = {.plant_gain_id = 0.4};
    r = iems_pf_dispatch_plan(units, 2, &stale, 10.0, 0.0, out);
    dump_case("A1-stale", &stale, &r);
    assert_dispatch(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);
}

/* A2: identified gain 0.98 scales the command: 10 * 0.98 = 9.8. */
static void test_identified_gain(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {UNIT10, UNIT10};
    iems_pf_alloc_out_t out[2] = {{0}};
    iems_pf_gain_state_t gain = {.plant_gain_id = 0.98, .gain_ever_id = true};

    iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(units, 2, &gain, 10.0, 0.0, out);
    dump_case("A2", &gain, &r);
    printf("[A2] expect g_use 0.98, q_cmd 10, q_last 10*0.98=9.8\n");
    assert_dispatch(&r, IEMS_PF_ALLOC_OK, 10.0, 9.8, 50.0, 2, 0, false);
}

/* A3: q_avail caps the allocation at 4 kvar before the gain is applied. */
static void test_q_avail_clip(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {UNIT10, UNIT10};
    iems_pf_alloc_out_t out[2] = {{0}};
    iems_pf_gain_state_t gain = iems_pf_gain_state_init();

    iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(units, 2, &gain, 10.0, 4.0, out);
    dump_case("A3", &gain, &r);
    printf("[A3] expect pct 20/20, actual 4, q_cmd 4, q_last 4*1.0=4, clipped 1\n");
    assert_double_near(out[0].pct, 20.0, EPS);
    assert_double_near(out[1].pct, 20.0, EPS);
    assert_double_near(out[0].actual_q, 2.0, EPS);
    assert_double_near(out[1].actual_q, 2.0, EPS);
    assert_dispatch(&r, IEMS_PF_ALLOC_OK, 4.0, 4.0, 20.0, 2, 0, true);
}

/* A4: capacity exists but every unit failed: NO_DISPATCH, no command. */
static void test_all_failed_no_dispatch(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[3] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = true},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = true},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = true},
    };
    iems_pf_alloc_out_t out[3] = {{0}};
    iems_pf_gain_state_t gain = iems_pf_gain_state_init();

    iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(units, 3, &gain, 10.0, 0.0, out);
    dump_case("A4", &gain, &r);
    printf("[A4] expect NO_DISPATCH, q_cmd 0, q_last 0, max 0, ok 0, failed 3\n");
    for (size_t i = 0; i < 3; i++) {
        assert_double_near(out[i].pct, 0.0, EPS);
        assert_double_near(out[i].actual_q, 0.0, EPS);
    }
    assert_dispatch(&r, IEMS_PF_ALLOC_NO_DISPATCH, 0.0, 0.0, 0.0, 0, 3, false);
}

/* A5: no usable capacity: NO_CAPACITY, every numeric field 0. */
static void test_no_capacity(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {
        {.weight = 1.0, .p_max_kw = 0.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 0.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[2] = {{0}};
    iems_pf_gain_state_t gain = iems_pf_gain_state_init();

    iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(units, 2, &gain, 10.0, 0.0, out);
    dump_case("A5", &gain, &r);
    printf("[A5] expect NO_CAPACITY, q_cmd 0, q_last 0, max 0, ok 0, failed 0\n");
    assert_dispatch(&r, IEMS_PF_ALLOC_NO_CAPACITY, 0.0, 0.0, 0.0, 0, 0, false);
}

/* A6: omitted arrays and an empty plan are BAD_CONFIG, not a crash. */
static void test_bad_input(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {UNIT10, UNIT10};
    iems_pf_alloc_out_t out[2] = {{0}};
    iems_pf_gain_state_t gain = iems_pf_gain_state_init();

    iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(NULL, 2, &gain, 10.0, 0.0, out);
    printf("[A6a] units NULL -> status=%d q_cmd=%.17g q_last=%.17g | expect BAD_CONFIG all 0\n",
           (int)r.alloc_status, r.q_cmd_model, r.q_last_cmd);
    assert_dispatch(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    r = iems_pf_dispatch_plan(units, 2, &gain, 10.0, 0.0, NULL);
    printf("[A6b] out NULL -> status=%d q_cmd=%.17g q_last=%.17g | expect BAD_CONFIG all 0\n",
           (int)r.alloc_status, r.q_cmd_model, r.q_last_cmd);
    assert_dispatch(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    r = iems_pf_dispatch_plan(units, 0, &gain, 10.0, 0.0, out);
    printf("[A6c] count 0 -> status=%d q_cmd=%.17g q_last=%.17g | expect BAD_CONFIG all 0\n",
           (int)r.alloc_status, r.q_cmd_model, r.q_last_cmd);
    assert_dispatch(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);
}

/* A7: a NULL gain state reads as v3's initialized state, plant gain 1.0. */
static void test_null_gain(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {UNIT10, UNIT10};
    iems_pf_alloc_out_t out[2] = {{0}};

    iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(units, 2, NULL, 10.0, 0.0, out);
    dump_case("A7", NULL, &r);
    printf("[A7] expect NULL gain -> g_use 1.0, q_cmd 10, q_last 10\n");
    assert_dispatch(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);
}

/* A8: 10k random plans; the alloc result is the reference, the dispatch
 * invariants are checked on top of it. */
static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

static double rnd_range(double lo, double hi) {
    return lo + (hi - lo) * (double)(rnd() >> 11) / 9007199254740992.0;
}

static void set_units(iems_pf_alloc_unit_t *units, size_t count, bool failed) {
    for (size_t i = 0; i < count; i++) {
        units[i] = UNIT10;
        units[i].failed = failed;
    }
}

static void test_property_10k(void **state) {
    (void)state;
    int ok_cases = 0, no_capacity_cases = 0, no_dispatch_cases = 0, bad_config_cases = 0;
    int clipped_cases = 0, failed_cases = 0, zero_cmd_cases = 0, neg_cases = 0;
    int null_gain_cases = 0, violations = 0;

    for (int tick = 0; tick < 10000; tick++) {
        size_t count = 1 + (size_t)(rnd() % 8);
        iems_pf_alloc_unit_t units[8];
        for (size_t i = 0; i < count; i++) {
            units[i].weight = rnd() % 16 == 0 ? 0.0 : rnd_range(0.5, 3.0);
            units[i].p_max_kw = rnd_range(0.0, 50.0);
            units[i].p_cur_kw = rnd_range(0.0, 50.0);
            units[i].eligible = rnd() % 7 != 0;
            units[i].failed = rnd() % 4 == 0;
        }
        double q = rnd_range(-200.0, 200.0);
        double q_avail = rnd() % 3 == 0 ? 0.0 : rnd_range(0.0, 100.0);

        iems_pf_gain_state_t gain_state = iems_pf_gain_state_init();
        const iems_pf_gain_state_t *gain = &gain_state;
        switch (rnd() % 4) {
        case 0:
            gain = NULL;
            break;
        case 1:
            break; /* init state: unidentified, effective MAX */
        case 2:
            gain_state.plant_gain_id = rnd_range(0.5, 2.0);
            gain_state.gain_ever_id = true;
            break;
        default:
            gain_state.plant_gain_id = rnd_range(0.5, 2.0); /* set but never identified */
            break;
        }

        /* Force every status class so the counters are guaranteed non-zero. */
        if (tick % 97 == 0) {
            set_units(units, count, true);
            q = 10.0;
            q_avail = 0.0;
        }
        if (tick % 89 == 0) {
            for (size_t i = 0; i < count; i++) units[i].p_max_kw = 0.0;
        }
        if (tick % 83 == 0) q = NAN;
        if (tick % 79 == 0) {
            set_units(units, count, false);
            q = 100.0;
            q_avail = 20.0;
        }

        iems_pf_alloc_out_t ref_out[8] = {{0}};
        iems_pf_alloc_result_t ref;
        iems_pf_alloc_status_t ref_st = iems_pf_alloc_plan(units, count, q, q_avail, ref_out, &ref);

        iems_pf_alloc_out_t out[8] = {{0}};
        iems_pf_dispatch_result_t r = iems_pf_dispatch_plan(units, count, gain, q, q_avail, out);

        bool bad = r.alloc_status != ref_st;
        for (size_t i = 0; i < count; i++) {
            if (out[i].pct != ref_out[i].pct || out[i].actual_q != ref_out[i].actual_q) bad = true;
        }
        double g_use = dispatch_scale(gain);
        if (ref_st == IEMS_PF_ALLOC_OK || ref_st == IEMS_PF_ALLOC_NO_DISPATCH) {
            if (r.q_cmd_model != ref.actual_q || r.max_abs_pct != ref.max_abs_pct ||
                r.dispatch_ok != ref.dispatch_ok || r.dispatch_failed != ref.dispatch_failed ||
                r.clipped != ref.clipped) {
                bad = true;
            }
            if (fabs(r.q_last_cmd - r.q_cmd_model * g_use) > 0.0) bad = true;
            if (r.q_cmd_model == 0.0 && r.q_last_cmd != 0.0) bad = true;
        } else if (r.q_cmd_model != 0.0 || r.q_last_cmd != 0.0 || r.max_abs_pct != 0.0 ||
                   r.dispatch_ok != 0 || r.dispatch_failed != 0 || r.clipped) {
            bad = true;
        }
        if (bad) {
            if (violations < 5) {
                printf("[A8] counterexample tick %d count=%zu q=%.17g q_avail=%.17g"
                       " status=%d/%d q_cmd=%.17g/%.17g q_last=%.17g g_use=%.17g\n",
                       tick, count, q, q_avail, (int)r.alloc_status, (int)ref_st, r.q_cmd_model,
                       ref.actual_q, r.q_last_cmd, g_use);
            }
            violations++;
        }

        if (ref_st == IEMS_PF_ALLOC_OK) {
            ok_cases++;
            if (q < 0.0) neg_cases++;
        } else if (ref_st == IEMS_PF_ALLOC_NO_CAPACITY) {
            no_capacity_cases++;
        } else if (ref_st == IEMS_PF_ALLOC_NO_DISPATCH) {
            no_dispatch_cases++;
        } else {
            bad_config_cases++;
        }
        if (ref.clipped) clipped_cases++;
        if (ref.dispatch_failed > 0) failed_cases++;
        if (r.q_cmd_model == 0.0) zero_cmd_cases++;
        if (!gain) null_gain_cases++;

        if (tick % 1000 == 0) {
            iems_pf_alloc_out_t out2[8] = {{0}};
            iems_pf_dispatch_result_t r2 =
                iems_pf_dispatch_plan(units, count, gain, q, q_avail, out2);
            if (r2.alloc_status != r.alloc_status || r2.q_cmd_model != r.q_cmd_model ||
                r2.q_last_cmd != r.q_last_cmd || r2.max_abs_pct != r.max_abs_pct ||
                r2.dispatch_ok != r.dispatch_ok || r2.dispatch_failed != r.dispatch_failed ||
                r2.clipped != r.clipped) {
                if (violations < 5) printf("[A8] counterexample tick %d: not deterministic\n", tick);
                violations++;
            }
        }
    }

    printf("[A8] property 10k: ok=%d no_capacity=%d no_dispatch=%d bad_config=%d"
           " clipped=%d failed_units=%d zero_cmd=%d negative_q=%d null_gain=%d"
           " counterexamples=%d | expect 0 counterexamples, every class > 0\n",
           ok_cases, no_capacity_cases, no_dispatch_cases, bad_config_cases, clipped_cases,
           failed_cases, zero_cmd_cases, neg_cases, null_gain_cases, violations);
    assert_int_equal(violations, 0);
    assert_true(ok_cases > 0);
    assert_true(no_capacity_cases > 0);
    assert_true(no_dispatch_cases > 0);
    assert_true(bad_config_cases > 0);
    assert_true(clipped_cases > 0);
    assert_true(failed_cases > 0);
    assert_true(zero_cmd_cases > 0);
    assert_true(neg_cases > 0);
    assert_true(null_gain_cases > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_unidentified_gain),
        cmocka_unit_test(test_identified_gain),
        cmocka_unit_test(test_q_avail_clip),
        cmocka_unit_test(test_all_failed_no_dispatch),
        cmocka_unit_test(test_no_capacity),
        cmocka_unit_test(test_bad_input),
        cmocka_unit_test(test_null_gain),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
