/**
 * @file test_iems_power_stable.c
 * @brief P5-03c behavior tests for the caller-owned 10-sample stability window.
 *
 * Expected values come from the ticket five-column spec and v3
 * src/ems/strategy/strategy_chargingpile.c:295-323, never from a run of the
 * implementation:
 *   A5 identical: ten samples of 7.0 -> variance 0 -> true for threshold 3.
 *   A5 alternating: 0,10,... has mean 5, deviations +-5, variance 25; 25 < 9
 *       is false.
 *   A5 exact boundary: five 0s then five 6s has mean 3, deviations +-3,
 *       variance 9; 9 < 3^2 is false (strict), 9 < 3.1^2 is true.
 *   A5 eviction: ten 100s then 0 leaves nine 100s and one 0, mean 90, variance
 *       (9 * 10^2 + 90^2) / 10 = 900; 900 < 31^2 = 961 is true, which fails if
 *       the evicted sample is not subtracted from the sum.
 *   A6 partial: 0,0,6 has mean 2, variance (4+4+16)/3 = 8 -> true; a fourth 0
 *       has mean 1.5, variance (2.25+2.25+20.25+2.25)/4 = 6.75 -> true.
 *   A7 property: 10k generated sequences against a naive history model, with
 *       the window sum checked exactly.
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

#include "iems_power_stable.h"

#define WINDOW 10u
#define PROPERTY_CASES 10000
#define PROP_STEPS 40

static void print_window(const char *tag, const iems_power_stable_t *w, double threshold_kw) {
    const double avg = w->count ? w->sum / (double)w->count : 0.0;
    double sum_sq = 0.0;
    for (size_t i = 0; i < w->count; i++) {
        const double delta = w->values[i] - avg;
        sum_sq += delta * delta;
    }
    const double variance = w->count ? sum_sq / (double)w->count : 0.0;
    printf("  %s count=%zu index=%zu sum=%.6g avg=%.6g variance=%.6g threshold=%.6g values=[", tag,
           w->count, w->index, w->sum, avg, variance, threshold_kw);
    for (size_t i = 0; i < WINDOW; i++) printf("%s%.6g", i ? " " : "", w->values[i]);
    printf("]\n");
}

static bool step_logged(const char *tag, iems_power_stable_t *w, double value,
                        double threshold_kw) {
    const bool stable = iems_power_stable_step(w, value, threshold_kw);
    printf("  %s step value=%.6g -> stable=%d\n", tag, value, (int)stable);
    print_window(tag, w, threshold_kw);
    return stable;
}

static void assert_unchanged(const iems_power_stable_t *before, const iems_power_stable_t *w,
                             const char *what) {
    if (memcmp(before, w, sizeof(*w)) != 0) printf("MISMATCH %s window changed\n", what);
    assert_memory_equal(before, w, sizeof(*w));
}

/* ---------------------------------------------------------------- A5 */

static void test_a5_identical_and_alternating(void **state) {
    (void)state;
    iems_power_stable_t same = {0};
    for (int i = 0; i < 10; i++) {
        assert_true(step_logged("A5 same", &same, 7.0, 3.0));
    }
    assert_int_equal(same.count, WINDOW);

    iems_power_stable_t alternating = {0};
    for (int i = 0; i < 10; i++) {
        const bool stable = step_logged("A5 alternating", &alternating, (i % 2) ? 10.0 : 0.0, 3.0);
        if (i == 0) {
            assert_true(stable);
        } else {
            assert_false(stable);
        }
    }
    assert_int_equal(alternating.count, WINDOW);
}

static void test_a5_variance_boundary_and_eviction(void **state) {
    (void)state;
    iems_power_stable_t exact = {0};
    for (int i = 0; i < 5; i++) {
        assert_true(step_logged("A5 exact9 zeros", &exact, 0.0, 3.0));
    }
    for (int i = 0; i < 4; i++) {
        assert_true(step_logged("A5 exact9 sixes", &exact, 6.0, 3.0));
    }
    const bool at_nine = step_logged("A5 exact9 tenth", &exact, 6.0, 3.0);
    assert_false(at_nine);

    iems_power_stable_t above = {0};
    for (int i = 0; i < 5; i++) {
        assert_true(step_logged("A5 above zeros", &above, 0.0, 3.1));
    }
    for (int i = 0; i < 5; i++) {
        assert_true(step_logged("A5 above sixes", &above, 6.0, 3.1));
    }

    iems_power_stable_t evict = {0};
    for (int i = 0; i < 10; i++) {
        assert_true(step_logged("A5 evict fill", &evict, 100.0, 31.0));
    }
    assert_true(step_logged("A5 evict 0", &evict, 0.0, 31.0));
}

/* ---------------------------------------------------------------- A6 */

static void test_a6_partial_window(void **state) {
    (void)state;
    iems_power_stable_t w = {0};
    assert_true(step_logged("A6", &w, 0.0, 3.0));
    assert_true(step_logged("A6", &w, 0.0, 3.0));
    assert_true(step_logged("A6", &w, 6.0, 3.0));
    assert_int_equal(w.count, 3);
    assert_true(step_logged("A6", &w, 0.0, 3.0));
    assert_int_equal(w.count, 4);

    const double expected_values[4] = {0.0, 0.0, 6.0, 0.0};
    assert_memory_equal(w.values, expected_values, sizeof(expected_values));
}

/* ---------------------------------------------------------------- A5 invalid */

static void test_a5_invalid_unchanged(void **state) {
    (void)state;
    iems_power_stable_t w = {0};
    assert_true(step_logged("A5 invalid pre", &w, 1.0, 3.0));
    assert_true(step_logged("A5 invalid pre", &w, 2.0, 3.0));
    assert_true(step_logged("A5 invalid pre", &w, 3.0, 3.0));
    const iems_power_stable_t before = w;

    assert_false(iems_power_stable_step(NULL, 1.0, 3.0));

    assert_false(iems_power_stable_step(&w, NAN, 3.0));
    assert_unchanged(&before, &w, "value NaN");
    assert_false(iems_power_stable_step(&w, INFINITY, 3.0));
    assert_unchanged(&before, &w, "value inf");
    assert_false(iems_power_stable_step(&w, -INFINITY, 3.0));
    assert_unchanged(&before, &w, "value -inf");

    assert_false(iems_power_stable_step(&w, 4.0, 0.0));
    assert_unchanged(&before, &w, "threshold 0");
    assert_false(iems_power_stable_step(&w, 4.0, -3.0));
    assert_unchanged(&before, &w, "threshold negative");
    assert_false(iems_power_stable_step(&w, 4.0, NAN));
    assert_unchanged(&before, &w, "threshold NaN");
    assert_false(iems_power_stable_step(&w, 4.0, INFINITY));
    assert_unchanged(&before, &w, "threshold inf");
    print_window("A5 invalid final", &w, 3.0);
}

/* ---------------------------------------------------------------- A7 */

static uint32_t next_rand(uint32_t *state) {
    *state = *state * 2246822519u + 3266489917u;
    return *state;
}

static int property_case(unsigned iter) {
    iems_power_stable_t w = {0};
    iems_power_stable_t again = {0};
    double history[WINDOW];
    size_t written = 0;
    uint32_t seed = iter * 2654435761u + 7u;
    int violations = 0;

    for (size_t step = 0; step < PROP_STEPS; step++) {
        const double value = ((double)((int32_t)(next_rand(&seed) % 4001u)) - 2000.0) / 4.0;
        const double threshold = (double)(1u + next_rand(&seed) % 40u) / 4.0;
        const bool got = iems_power_stable_step(&w, value, threshold);
        const bool got_again = iems_power_stable_step(&again, value, threshold);

        if (written == WINDOW) {
            for (size_t i = 1; i < WINDOW; i++) history[i - 1] = history[i];
            history[WINDOW - 1] = value;
        } else {
            history[written] = value;
            written++;
        }
        double sum = 0.0;
        for (size_t i = 0; i < written; i++) sum += history[i];
        const double avg = sum / (double)written;
        double sum_sq = 0.0;
        for (size_t i = 0; i < written; i++) {
            const double delta = history[i] - avg;
            sum_sq += delta * delta;
        }
        const double variance = sum_sq / (double)written;
        const bool expected = variance < threshold * threshold;
        if (got != expected || got_again != got || w.sum != sum) {
            violations++;
            printf(
                "property iter=%u step=%zu value=%.6g threshold=%.6g got=%d again=%d "
                "expected=%d variance=%.12g sum=%.12g ref_sum=%.12g\n",
                iter, step, value, threshold, (int)got, (int)got_again, (int)expected, variance,
                w.sum, sum);
        }
    }

    if (memcmp(&w, &again, sizeof(w)) != 0) {
        violations++;
        printf("property iter=%u not deterministic\n", iter);
    }
    return violations;
}

static void test_a7_property_10k(void **state) {
    (void)state;
    unsigned failing_cases = 0;
    unsigned failures = 0;
    for (unsigned iter = 0; iter < PROPERTY_CASES; iter++) {
        const int violations = property_case(iter);
        if (violations > 0) {
            failing_cases++;
            failures += (unsigned)violations;
        }
    }
    printf("A7 property cases=%d failing_cases=%u failures=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a5_identical_and_alternating),
        cmocka_unit_test(test_a5_variance_boundary_and_eviction),
        cmocka_unit_test(test_a5_invalid_unchanged),
        cmocka_unit_test(test_a6_partial_window),
        cmocka_unit_test(test_a7_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
