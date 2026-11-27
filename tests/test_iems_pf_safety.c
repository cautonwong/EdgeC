/**
 * @file test_iems_pf_safety.c
 * @brief Behavior tests for the pure PF safety helpers (P5-03c slice).
 *
 * Expected values are derived from the ticket five-column spec
 * (/home/edge/migration/p5-03c-pf-safety-2026-11-27.md) and iems_v3
 * strategy_pf_ctrl.c:218-222,448-462,749-752,774-817, not from a run of the
 * implementation:
 *
 *   over   = |pf| > |pf_target| + deadband            (strict >)
 *   dm     = |q_cmd_model - q_cmd_model_prev|
 *   dq     = |q_pcc - q_pcc_prev|
 *   noresp = dm > 0.50 && dq < 0.50*dm*0.30 -> count++ (5th -> fault, count 0)
 *            else id_updated || dm <= 0.50  -> count 0
 *            else                           -> count unchanged
 *   pair   = id_updated || dm <= 0.50
 *   apply  = q*factor; |q*factor| < 0.50 -> 0
 *   hold   = hold != 0 && timer != 0 && now >= timer && now-timer < hold
 *
 * Hand-computed goldens:
 *   0.95 > 0.90 + 0.02 = 0.92                        (A1)
 *   0.50 * 1.0 * 0.30 = 0.15                         (A2 threshold)
 *   10 * 0.75 = 7.5; 0.6 * 0.75 = 0.45 -> 0          (A4)
 *   now - timer == hold == 3 -> not active           (A5)
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_pf_safety.h"

#define EPS 1e-12
/* cmocka assert_float_equal casts to float; these are double formulas. */
#define assert_double_near(actual, expected, eps) \
    assert_true(fabs((double)(actual) - (double)(expected)) <= (double)(eps))

static void check_noresp(const char *tag, iems_pf_safety_state_t *st, uint32_t count_before,
                         double dm, double dq, bool id_updated, uint32_t expected_count,
                         bool expected_fault) {
    iems_pf_noresp_result_t r =
        iems_pf_noresp_step(st, dm, 0.0, dq, 0.0, id_updated);
    printf("[%s] dm=%.17g dq=%.17g id=%d count_before=%u -> {fault=%d, count=%u}"
           " | expect {fault=%d, count=%u}\n",
           tag, dm, dq, id_updated, count_before, r.fault, r.count, expected_fault,
           expected_count);
    assert_int_equal(r.fault, expected_fault);
    assert_int_equal(r.count, expected_count);
    assert_int_equal(st->noresp_count, expected_count);
}

/* A1: strict over-compensation on |pf|, boundary and non-finite cases. */
static void test_over_compensated(void **state) {
    (void)state;
    const struct {
        double pf;
        double target;
        double deadband;
        bool expected;
        const char *why;
    } cases[] = {
        {0.95, 0.90, 0.02, true, "0.95 > 0.90+0.02=0.92"},
        {0.92, 0.90, 0.02, false, "0.92 == 0.92 exact boundary, strict >"},
        {0.93, 0.90, 0.02, true, "0.93 > 0.92"},
        {-0.95, -0.90, 0.02, true, "|-0.95| > |-0.90|+0.02"},
        {-0.92, 0.90, 0.02, false, "|-0.92| == 0.92 boundary"},
        {0.5, -0.9, 0.02, false, "target magnitude is abs: 0.5 < 0.92"},
        {0.95, 0.90, 0.00, true, "0.95 > 0.90, zero deadband"},
        {0.90, 0.90, 0.00, false, "equal magnitudes, zero deadband"},
        {NAN, 0.90, 0.02, false, "pf NaN"},
        {0.95, NAN, 0.02, false, "pf_target NaN"},
        {0.95, 0.90, INFINITY, false, "deadband Inf"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool got = iems_pf_over_compensated(cases[i].pf, cases[i].target, cases[i].deadband);
        printf("[A1] over(pf=%.17g, target=%.17g, deadband=%.17g) -> %d"
               " | expect %d (%s)\n",
               cases[i].pf, cases[i].target, cases[i].deadband, got, cases[i].expected,
               cases[i].why);
        assert_int_equal(got, cases[i].expected);
    }
}

/* A2: dm=1.0, dq=0.10 < 0.15 increments; the 5th consecutive tick faults and
 * resets the count. */
static void test_noresp_increment_and_fault(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {0};
    for (uint32_t i = 1; i <= IEMS_PF_NORESP_MAX; i++) {
        bool fault = i == IEMS_PF_NORESP_MAX;
        uint32_t expected = fault ? 0 : i;
        printf("[A2] tick %u: dm=1.0 dq=0.10 threshold=0.50*1.0*0.30=0.15"
               " 0.10<0.15 -> count %u | expect count=%u fault=%d\n",
               i, fault ? 0u : i, expected, fault);
        check_noresp("A2", &st, i - 1, 1.0, 0.10, false, expected, fault);
    }
}

/* A2: normal response keeps the count; id_updated or dm <= 0.50 clears it. */
static void test_noresp_hold_and_clear(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {0};

    st.noresp_count = 2;
    printf("[A2] dm=1.0 dq=0.20 >= 0.15, id=0 -> count unchanged\n");
    check_noresp("A2", &st, 2, 1.0, 0.20, false, 2, false);

    st.noresp_count = 2;
    printf("[A2] dm=1.0 dq=0.15 == threshold, id=0 -> not <, count unchanged\n");
    check_noresp("A2", &st, 2, 1.0, 0.15, false, 2, false);

    st.noresp_count = 2;
    printf("[A2] dm=1.0 dq=0.20, id=1 -> clear\n");
    check_noresp("A2", &st, 2, 1.0, 0.20, true, 0, false);

    st.noresp_count = 2;
    printf("[A2] dm=0.50 dq=0.00, id=0 -> dm <= 0.50 clears\n");
    check_noresp("A2", &st, 2, 0.50, 0.00, false, 0, false);

    st.noresp_count = 2;
    printf("[A2] dm=0.49 dq=0.00, id=0 -> dm <= 0.50 clears\n");
    check_noresp("A2", &st, 2, 0.49, 0.00, false, 0, false);

    st.noresp_count = 2;
    printf("[A2] dm=0.50 dq=0.00, id=1 -> clear (mutant dm>=0.50 must go red)\n");
    check_noresp("A2", &st, 2, 0.50, 0.00, true, 0, false);

    st.noresp_count = 0;
    printf("[A2] dm=1.0 dq=0.15 exact dq threshold: strict < -> no increment\n");
    check_noresp("A2", &st, 0, 1.0, 0.15, false, 0, false);

    st.noresp_count = 0;
    printf("[A2] dm=2.0 dq=0.10 id=1: first branch wins -> count 1\n");
    check_noresp("A2", &st, 0, 2.0, 0.10, true, 1, false);

    st.noresp_count = 4;
    printf("[A2] dm=2.0 dq=0.10 id=1 on count 4 -> 5th no-response faults\n");
    check_noresp("A2", &st, 4, 2.0, 0.10, true, 0, true);
}

/* A2: NULL or any non-finite numeric input reports the current count and
 * leaves the state unchanged. */
static void test_noresp_bad_input(void **state) {
    (void)state;
    iems_pf_noresp_result_t r =
        iems_pf_noresp_step(NULL, 1.0, 0.0, 0.10, 0.0, false);
    printf("[A2] st=NULL -> {fault=%d, count=%u} | expect {0,0}\n", r.fault, r.count);
    assert_false(r.fault);
    assert_int_equal(r.count, 0);

    iems_pf_safety_state_t st = {.noresp_count = 3};
    const double bad[] = {NAN, INFINITY, -INFINITY};
    for (size_t b = 0; b < sizeof(bad) / sizeof(bad[0]); b++) {
        for (int pos = 0; pos < 4; pos++) {
            double a[4] = {1.0, 0.0, 0.10, 0.0};
            a[pos] = bad[b];
            r = iems_pf_noresp_step(&st, a[0], a[1], a[2], a[3], false);
            printf("[A2] input[%d]=%g -> {fault=%d, count=%u} state=%u"
                   " | expect {0,3} state 3\n",
                   pos, bad[b], r.fault, r.count, st.noresp_count);
            assert_false(r.fault);
            assert_int_equal(r.count, 3);
            assert_int_equal(st.noresp_count, 3);
        }
    }
}

/* A3: pair refresh accepts id_updated or |dm| <= 0.50; non-finite is false. */
static void test_pair_should_update(void **state) {
    (void)state;
    const struct {
        bool id;
        double cmd;
        double prev;
        bool expected;
        const char *why;
    } cases[] = {
        {true, 1.0, 0.0, true, "id_updated alone"},
        {false, 0.50, 0.0, true, "dm == 0.50 boundary accepts"},
        {false, 0.51, 0.0, false, "dm == 0.51 rejects"},
        {false, 0.0, 0.50, true, "abs handles negative dm"},
        {false, 0.0, 0.51, false, "-0.51 abs = 0.51 rejects"},
        {false, NAN, 0.0, false, "non-finite cmd"},
        {true, NAN, 0.0, false, "non-finite wins over id_updated"},
        {false, 1.0, INFINITY, false, "non-finite prev"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool got = iems_pf_pair_should_update(cases[i].id, cases[i].cmd, cases[i].prev);
        printf("[A3] pair(id=%d, cmd=%.17g, prev=%.17g) -> %d | expect %d (%s)\n",
               cases[i].id, cases[i].cmd, cases[i].prev, got, cases[i].expected,
               cases[i].why);
        assert_int_equal(got, cases[i].expected);
    }
}

/* A4: backoff/ramp-down factors and the 0.50 zeroing boundary. */
static void test_apply_factor(void **state) {
    (void)state;
    const struct {
        double q;
        double factor;
        double expected;
        const char *why;
    } cases[] = {
        {10.0, IEMS_PF_BACKOFF, 7.5, "10*0.75=7.5"},
        {0.6, IEMS_PF_BACKOFF, 0.0, "0.6*0.75=0.45 < 0.50 -> 0"},
        {-10.0, IEMS_PF_RAMP_DOWN, -5.0, "-10*0.5=-5"},
        {1.0, IEMS_PF_RAMP_DOWN, 0.5, "1*0.5 == 0.50 keeps (strict <)"},
        {-1.0, IEMS_PF_RAMP_DOWN, -0.5, "-1*0.5 == -0.50 keeps"},
        {0.66, IEMS_PF_BACKOFF, 0.0, "0.66*0.75=0.495 -> 0"},
        {0.68, IEMS_PF_BACKOFF, 0.51, "0.68*0.75=0.51 keeps"},
        {NAN, IEMS_PF_BACKOFF, 0.0, "NaN q"},
        {10.0, NAN, 0.0, "NaN factor"},
        {INFINITY, IEMS_PF_BACKOFF, 0.0, "Inf q"},
        {1e308, 10.0, 0.0, "product overflows to Inf -> 0"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        double got = iems_pf_apply_factor(cases[i].q, cases[i].factor);
        printf("[A4] apply(q=%.17g, factor=%.17g) -> %.17g | expect %.17g (%s)\n",
               cases[i].q, cases[i].factor, got, cases[i].expected, cases[i].why);
        assert_double_near(got, cases[i].expected, EPS);
    }
}

/* A5: hold active while now-timer < hold; now == timer active, now-timer ==
 * hold inactive, timer 0 or a rollback inactive. */
static void test_dispatch_hold(void **state) {
    (void)state;
    const struct {
        uint64_t now_s;
        uint64_t timer_s;
        uint32_t hold_s;
        bool expected;
        const char *why;
    } cases[] = {
        {100, 100, 3, true, "now == timer -> diff 0 < 3"},
        {102, 100, 3, true, "diff 2 < 3"},
        {103, 100, 3, false, "diff 3 == hold -> inactive"},
        {100, 0, 3, false, "timer 0 means no timer"},
        {1, 0, 3, false, "timer 0 with now < hold would false-positive without the guard"},
        {99, 100, 3, false, "clock rollback"},
        {100, 100, 0, false, "hold 0"},
        {101, 100, 1, false, "diff 1 == hold 1 -> inactive"},
        {101, 100, 2, true, "diff 1 < 2"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool got = iems_pf_dispatch_hold_active(cases[i].now_s, cases[i].timer_s,
                                                cases[i].hold_s);
        printf("[A5] hold(now=%llu, timer=%llu, hold=%u) -> %d | expect %d (%s)\n",
               (unsigned long long)cases[i].now_s, (unsigned long long)cases[i].timer_s,
               cases[i].hold_s, got, cases[i].expected, cases[i].why);
        assert_int_equal(got, cases[i].expected);
    }
}

static uint32_t lcg_next(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

/* The LCG low bits repeat with a short period; draw from the high bits. */
static uint32_t lcg_range(uint32_t *seed, uint32_t n) {
    return (lcg_next(seed) >> 16) % n;
}

/* A6: 10k deterministic ticks. The reference model is the ticket rule
 * evaluated directly, never the module: count range, fault equivalence with
 * five consecutive no-response ticks, the clear conditions and hold timing. */
static void test_property_10k(void **state) {
    (void)state;
    iems_pf_safety_state_t st = {0};
    uint32_t seed = 20261127u;
    uint32_t ref_count = 0;
    uint32_t noresp_ticks = 0;
    uint32_t faults = 0;
    uint32_t clears = 0;
    uint32_t hold_active = 0;
    uint32_t hold_inactive = 0;
    int violations = 0;

    for (int i = 0; i < 10000; i++) {
        static const double mags[] = {0.0, 0.25, 0.49, 0.50, 0.5001, 0.75, 1.0, 2.0};
        static const double scales[] = {0.0, 0.5, 0.9, 1.1, 2.0};
        double dm = mags[lcg_range(&seed, 8)];
        bool cmd_negative = lcg_range(&seed, 2) != 0;
        double q_cmd = cmd_negative ? -dm : dm;
        double dq = dm * 0.15 * scales[lcg_range(&seed, 5)];
        bool id_updated = lcg_range(&seed, 2) != 0;

        uint32_t before = ref_count;
        bool ref_fault = false;
        bool noresp = dm > 0.50 && dq < 0.50 * dm * 0.30;
        if (noresp) {
            ref_count++;
            if (ref_count >= 5) {
                ref_count = 0;
                ref_fault = true;
            }
        } else if (id_updated || dm <= 0.50) {
            ref_count = 0;
        }
        if (ref_count == 0 && before != 0 && !ref_fault) clears++;

        iems_pf_noresp_result_t r =
            iems_pf_noresp_step(&st, q_cmd, 0.0, dq, 0.0, id_updated);
        if (r.fault != ref_fault || r.count != ref_count || st.noresp_count != ref_count) {
            if (violations < 5) {
                printf("[A6] counterexample tick %d: dm=%.17g dq=%.17g id=%d before=%u"
                       " -> {fault=%d,count=%u} state=%u, reference {fault=%d,count=%u}\n",
                       i, dm, dq, id_updated, before, r.fault, r.count, st.noresp_count,
                       ref_fault, ref_count);
            }
            violations++;
        }
        if (st.noresp_count > IEMS_PF_NORESP_MAX - 1) {
            if (violations < 5) {
                printf("[A6] counterexample tick %d: stored count %u outside [0,4]\n", i,
                       st.noresp_count);
            }
            violations++;
        }
        if (r.fault && (r.count != 0 || st.noresp_count != 0)) {
            if (violations < 5) {
                printf("[A6] counterexample tick %d: fault with count=%u state=%u\n", i,
                       r.count, st.noresp_count);
            }
            violations++;
        }
        if (noresp) noresp_ticks++;
        if (ref_fault) faults++;

        uint32_t hold = lcg_range(&seed, 5);
        uint64_t timer = (lcg_range(&seed, 4) == 0) ? 0 : 100u + lcg_range(&seed, 5);
        uint64_t now = 95u + lcg_range(&seed, 16);
        bool ref_hold =
            hold != 0 && timer != 0 && now >= timer && (now - timer) < (uint64_t)hold;
        bool got_hold = iems_pf_dispatch_hold_active(now, timer, hold);
        if (got_hold != ref_hold) {
            if (violations < 5) {
                printf("[A6] counterexample tick %d: hold(now=%llu,timer=%llu,hold=%u)=%d"
                       " reference %d\n",
                       i, (unsigned long long)now, (unsigned long long)timer, hold,
                       got_hold, ref_hold);
            }
            violations++;
        }
        if (ref_hold) hold_active++;
        else hold_inactive++;
    }

    printf("[A6] property 10k: noresp_ticks=%u faults=%u clears=%u hold_active=%u"
           " hold_inactive=%u counterexamples=%d"
           " | expect 0 counterexamples, all classes exercised\n",
           noresp_ticks, faults, clears, hold_active, hold_inactive, violations);
    assert_int_equal(violations, 0);
    assert_true(noresp_ticks > 0);
    assert_true(faults > 0);
    assert_true(clears > 0);
    assert_true(hold_active > 0);
    assert_true(hold_inactive > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_over_compensated),
        cmocka_unit_test(test_noresp_increment_and_fault),
        cmocka_unit_test(test_noresp_hold_and_clear),
        cmocka_unit_test(test_noresp_bad_input),
        cmocka_unit_test(test_pair_should_update),
        cmocka_unit_test(test_apply_factor),
        cmocka_unit_test(test_dispatch_hold),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
