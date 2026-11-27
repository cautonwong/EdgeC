/**
 * @file test_iems_pf_overshoot.c
 * @brief Behavior tests for the pure PF overshoot counter (P5-03c).
 *
 * Expected values come from the ticket five-column spec
 * (/home/edge/migration/p5-03c-pf-overshoot-2026-11-27.md) and iems_v3
 * strategy_pf_ctrl.c:588-590,809,861-876,880, never from a run of the
 * implementation:
 *
 *   q_need  = q_pcc - q_target
 *   counted = !skip && q_need*prev < 0 && |prev| > 0.5    (both strict)
 *   counted -> count++ ; count >= 2 -> count = 0, standby
 *   prev = q_need after every step except NULL/non-finite
 *
 * Hand-computed goldens:
 *   A1 target 0, pcc 3             -> q_need 3, prev 0 -> no count, prev 3
 *   A2 target 3, pcc 2 (prev 2)    -> q_need -1        -> count 1, prev -1
 *   A3 target -2, pcc 0 (prev -1)  -> q_need 2         -> count 2 -> reset 0,
 *                                                          standby true, prev 2
 *   A4 prev 0.5, q_need -1         -> |prev| == 0.5    -> no count
 *      prev 0.5001, q_need -1      -> |prev| > 0.5     -> count 1
 *   A5 skip, prev 2, q_need -1     -> no count, count 1 stays 1, prev -1
 *   A6 q_need 0 (prev 2)           -> product 0        -> no count, prev 0
 *   A7 NaN/Inf input or NULL state -> state untouched, standby false
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_pf_overshoot.h"

#define EPS 1e-12
/* cmocka assert_float_equal casts to float; these are double formulas. */
#define assert_double_near(actual, expected, eps) \
    assert_true(fabs((double)(actual) - (double)(expected)) <= (double)(eps))

static iems_pf_overshoot_result_t step(const char *tag, iems_pf_overshoot_state_t *st,
                                       double q_target, double q_pcc, bool skip) {
    iems_pf_overshoot_result_t r = iems_pf_overshoot_step(st, q_target, q_pcc, skip);
    printf("[%s] q_target=%.17g q_pcc=%.17g skip=%d -> standby=%d count=%u"
           " q_need=%.17g counted=%d | next count=%u prev=%.17g\n",
           tag, q_target, q_pcc, skip, r.standby, r.cross_count, r.q_need, r.counted,
           st ? st->cross_count : 0, st ? st->q_need_prev : 0.0);
    return r;
}

static void check(const char *tag, const iems_pf_overshoot_result_t *r,
                  const iems_pf_overshoot_state_t *st, bool standby, uint32_t count,
                  double q_need, bool counted, double prev) {
    printf("[%s] expect standby=%d count=%u q_need=%.17g counted=%d,"
           " next count=%u prev=%.17g\n",
           tag, standby, count, q_need, counted, count, prev);
    assert_int_equal(r->standby, standby);
    assert_int_equal(r->cross_count, count);
    assert_double_near(r->q_need, q_need, EPS);
    assert_int_equal(r->counted, counted);
    assert_int_equal(st->cross_count, count);
    assert_double_near(st->q_need_prev, prev, EPS);
}

/* A1: a positive q_need against prev 0 is not a flip, but prev refreshes. */
static void test_first_tick(void **state) {
    (void)state;
    iems_pf_overshoot_state_t st = {0, 0.0};
    iems_pf_overshoot_result_t r = step("A1", &st, 0.0, 3.0, false);
    check("A1", &r, &st, false, 0, 3.0, false, 3.0);
}

/* A2: prev 2 -> q_need -1 is the first strict flip; no standby yet. */
static void test_one_flip_counts(void **state) {
    (void)state;
    iems_pf_overshoot_state_t st = {0, 0.0};
    step("A2a", &st, 0.0, 2.0, false);
    assert_double_near(st.q_need_prev, 2.0, EPS);

    iems_pf_overshoot_result_t r = step("A2b", &st, 3.0, 2.0, false);
    check("A2b", &r, &st, false, 1, -1.0, true, -1.0);
}

/* A3: prev -1 -> q_need 2 is the second flip: reset and standby. The next
 * flip starts a fresh count, so standby belongs only to the 1 -> 2 step. */
static void test_two_flips_standby_and_restart(void **state) {
    (void)state;
    iems_pf_overshoot_state_t st = {0, 2.0};
    iems_pf_overshoot_result_t r = step("A3a", &st, 3.0, 2.0, false);
    check("A3a", &r, &st, false, 1, -1.0, true, -1.0);

    r = step("A3b", &st, -2.0, 0.0, false);
    check("A3b", &r, &st, true, 0, 2.0, true, 2.0);

    r = step("A3c", &st, 3.0, 2.0, false);
    check("A3c", &r, &st, false, 1, -1.0, true, -1.0);
}

/* A4: |prev| == 0.5 does not count; 0.5001 does. The check is strict. */
static void test_magnitude_boundary(void **state) {
    (void)state;
    iems_pf_overshoot_state_t st = {0, 0.5};
    iems_pf_overshoot_result_t r = step("A4a", &st, 1.0, 0.0, false);
    check("A4a", &r, &st, false, 0, -1.0, false, -1.0);

    st = (iems_pf_overshoot_state_t){0, -0.5};
    r = step("A4b", &st, -1.0, 0.0, false);
    check("A4b", &r, &st, false, 0, 1.0, false, 1.0);

    st = (iems_pf_overshoot_state_t){0, 0.5001};
    r = step("A4c", &st, 1.0, 0.0, false);
    check("A4c", &r, &st, false, 1, -1.0, true, -1.0);
}

/* A5: skip suppresses only this tick's count. The prev refresh still runs,
 * so the next non-skip flip counts against the skipped tick's q_need. */
static void test_skip_suppresses_count_only(void **state) {
    (void)state;
    iems_pf_overshoot_state_t st = {1, 2.0};
    iems_pf_overshoot_result_t r = step("A5a", &st, 3.0, 2.0, true);
    check("A5a", &r, &st, false, 1, -1.0, false, -1.0);

    r = step("A5b", &st, -3.0, 0.0, false);
    check("A5b", &r, &st, true, 0, 3.0, true, 3.0);
}

/* A6: q_need == 0 gives a zero product, not a negative one. */
static void test_zero_is_not_a_flip(void **state) {
    (void)state;
    iems_pf_overshoot_state_t st = {0, 2.0};
    iems_pf_overshoot_result_t r = step("A6a", &st, 2.0, 2.0, false);
    check("A6a", &r, &st, false, 0, 0.0, false, 0.0);

    st = (iems_pf_overshoot_state_t){0, -2.0};
    r = step("A6b", &st, 0.0, 0.0, false);
    check("A6b", &r, &st, false, 0, 0.0, false, 0.0);
}

/* A7: NULL and non-finite inputs cannot move the counter or prev. */
static void test_bad_input_leaves_state(void **state) {
    (void)state;
    iems_pf_overshoot_result_t r = step("A7a", NULL, 0.0, 1.0, false);
    printf("[A7a] expect standby=0 count=0 q_need=0 counted=0\n");
    assert_false(r.standby);
    assert_int_equal(r.cross_count, 0);
    assert_double_near(r.q_need, 0.0, EPS);
    assert_false(r.counted);

    const double bad[] = {NAN, INFINITY, -INFINITY};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        iems_pf_overshoot_state_t st = {1, 2.0};
        r = step("A7b", &st, bad[i], 5.0, false);
        printf("[A7b] q_target=%g expect standby=0 count=1 q_need=0 counted=0,"
               " state untouched {1, 2}\n", bad[i]);
        assert_false(r.standby);
        assert_int_equal(r.cross_count, 1);
        assert_double_near(r.q_need, 0.0, EPS);
        assert_false(r.counted);
        assert_int_equal(st.cross_count, 1);
        assert_double_near(st.q_need_prev, 2.0, EPS);

        st = (iems_pf_overshoot_state_t){1, 2.0};
        r = step("A7c", &st, 5.0, bad[i], false);
        printf("[A7c] q_pcc=%g expect standby=0 count=1 q_need=0 counted=0,"
               " state untouched {1, 2}\n", bad[i]);
        assert_false(r.standby);
        assert_int_equal(r.cross_count, 1);
        assert_double_near(r.q_need, 0.0, EPS);
        assert_false(r.counted);
        assert_int_equal(st.cross_count, 1);
        assert_double_near(st.q_need_prev, 2.0, EPS);
    }
}

/* Reference model written from the spec with sign tests, a different shape
 * than the module's product, so a shared transcription slip stays visible. */
static iems_pf_overshoot_result_t oracle_step(iems_pf_overshoot_state_t *st,
                                              double q_target, double q_pcc, bool skip) {
    iems_pf_overshoot_result_t r = {.cross_count = st->cross_count};
    double q_need = q_pcc - q_target;
    bool opposite = (q_need > 0.0 && st->q_need_prev < 0.0) ||
                    (q_need < 0.0 && st->q_need_prev > 0.0);
    if (!skip && opposite && fabs(st->q_need_prev) > 0.5) {
        st->cross_count++;
        r.counted = true;
        if (st->cross_count >= 2) {
            st->cross_count = 0;
            r.standby = true;
        }
    }
    st->q_need_prev = q_need;
    r.q_need = q_need;
    r.cross_count = st->cross_count;
    return r;
}

static uint64_t rng_state;

static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

static double rng_grid(uint64_t k) {
    switch (k % 12) {
    case 0: return 0.0;
    case 1: return 0.5;
    case 2: return -0.5;
    case 3: return 0.5001;
    case 4: return -0.5001;
    case 5: return 10.0;
    case 6: return -10.0;
    default: return ((double)(k % 2001) - 1000.0) / 100.0;
    }
}

/* A8: 10k ticks, mixed signs, zeros, exact +-0.5 boundaries and skip ticks,
 * against the spec reference and the stated invariants. */
static void test_property_10k(void **state) {
    (void)state;
    rng_state = 0x9e3779b97f4a7c15ULL;
    const int rounds = 10;
    const int ticks = 1000;
    int violations = 0;
    int counted_cases = 0, standby_cases = 0, skip_cases = 0;
    int zero_cases = 0, boundary_cases = 0;

    for (int round = 0; round < rounds; round++) {
        iems_pf_overshoot_state_t st = {0, 0.0};
        iems_pf_overshoot_state_t ref = {0, 0.0};
        if (round % 3 == 1) st.cross_count = ref.cross_count = 1;
        double seed_prev = rng_grid(rng_next());
        st.q_need_prev = ref.q_need_prev = seed_prev;

        for (int i = 0; i < ticks; i++) {
            uint64_t a = rng_next();
            uint64_t b = rng_next();
            uint64_t c = rng_next();
            double q_target = rng_grid(a);
            double q_pcc = rng_grid(b);
            bool skip = c % 5 == 0;
            if (i % 11 == 0) q_pcc = q_target;
            if (i % 13 == 0) {
                q_target = 0.0;
                q_pcc = 0.5;
                skip = c % 4 == 0;
            }
            if (i % 13 == 1) {
                q_target = 1.0;
                q_pcc = 0.0;
                skip = false;
            }

            double prev_before = st.q_need_prev;
            uint32_t count_before = st.cross_count;
            iems_pf_overshoot_result_t got = iems_pf_overshoot_step(&st, q_target, q_pcc, skip);
            iems_pf_overshoot_result_t want = oracle_step(&ref, q_target, q_pcc, skip);

            bool mismatch = got.standby != want.standby ||
                            got.cross_count != want.cross_count ||
                            got.q_need != want.q_need || got.counted != want.counted ||
                            st.cross_count != ref.cross_count ||
                            st.q_need_prev != ref.q_need_prev;
            bool invariant_bad =
                st.cross_count > 1 || got.cross_count != st.cross_count ||
                got.standby != (count_before == 1 && got.counted) ||
                (got.counted && skip) ||
                (!got.counted && st.cross_count != count_before) ||
                st.q_need_prev != got.q_need ||
                (got.q_need == 0.0 && got.counted);
            if (mismatch || invariant_bad) {
                if (violations < 5) {
                    printf("[A8] counterexample round %d tick %d: q_target=%.17g"
                           " q_pcc=%.17g skip=%d prev=%.17g count=%u\n"
                           "     got  standby=%d count=%u q_need=%.17g counted=%d"
                           " next{count=%u prev=%.17g}\n"
                           "     want standby=%d count=%u q_need=%.17g counted=%d"
                           " next{count=%u prev=%.17g}\n",
                           round, i, q_target, q_pcc, skip, prev_before, count_before,
                           got.standby, got.cross_count, got.q_need, got.counted,
                           st.cross_count, st.q_need_prev, want.standby, want.cross_count,
                           want.q_need, want.counted, ref.cross_count, ref.q_need_prev);
                }
                violations++;
            }

            if (skip) skip_cases++;
            if (got.q_need == 0.0) zero_cases++;
            if (got.counted) counted_cases++;
            if (got.standby) standby_cases++;
            bool opposite = (got.q_need > 0.0 && prev_before < 0.0) ||
                            (got.q_need < 0.0 && prev_before > 0.0);
            if (fabs(prev_before) == 0.5 && opposite) boundary_cases++;
        }
    }

    printf("[A8] property 10k: counted=%d standby=%d skip=%d zero=%d boundary=%d"
           " counterexamples=%d | expect 0 counterexamples and every class > 0\n",
           counted_cases, standby_cases, skip_cases, zero_cases, boundary_cases, violations);
    assert_int_equal(violations, 0);
    assert_true(counted_cases > 0);
    assert_true(standby_cases > 0);
    assert_true(skip_cases > 0);
    assert_true(zero_cases > 0);
    assert_true(boundary_cases > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_first_tick),
        cmocka_unit_test(test_one_flip_counts),
        cmocka_unit_test(test_two_flips_standby_and_restart),
        cmocka_unit_test(test_magnitude_boundary),
        cmocka_unit_test(test_skip_suppresses_count_only),
        cmocka_unit_test(test_zero_is_not_a_flip),
        cmocka_unit_test(test_bad_input_leaves_state),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
