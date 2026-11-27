/**
 * @file test_iems_sample_filter.c
 * @brief P5-03c behavior tests for the caller-owned sample ring and extrema.
 *
 * Expected values come from the ticket five-column spec and v3
 * src/ems/strategy/strategy_period_ctrl.c:541-661, never from a run of the
 * implementation:
 *   A1 basic: cap 5, append 3,1,4 -> max(2)=4, min(3)=1, max(1)=4.
 *   A2 unfilled: append 3,1, last_n=5 uses both (max 3, min 1); a fresh filter
 *       is BAD_CONFIG because v3 would read unwritten data.
 *   A3 wrap: cap 4, append 1,2,3,4,5 leaves pos=1, full. last_n=3 starts at
 *       4-(3-1)=2, scans [3,4] then [5] -> max 5, min 3; last_n=4 -> [2,3,4,5]
 *       -> max 5, min 2.
 *   A4 invalid: NULL f/values/out, cap 0, last_n 0, last_n > cap -> BAD_CONFIG,
 *       out and state untouched.
 *   A7 property: 10k generated cap/sequence/last_n groups against a naive
 *       history model, zero counterexamples.
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_sample_filter.h"

#define SENTINEL 12345.0
#define OUT_SENTINEL 777.0
#define PROPERTY_CASES 10000
#define PROP_MAX_CAP 12
#define PROP_MAX_APPENDS 32

static void fill_sentinel(double *values, size_t cap) {
    for (size_t i = 0; i < cap; i++) values[i] = SENTINEL;
}

static void print_filter(const char *tag, const iems_sample_filter_t *f) {
    printf("  %s cap=%zu pos=%zu full=%d values=[", tag, f->cap, f->pos, (int)f->full);
    for (size_t i = 0; i < f->cap; i++) printf("%s%.6g", i ? " " : "", f->values[i]);
    printf("]\n");
}

static void append_all(const char *tag, iems_sample_filter_t *f, const double *values,
                       size_t count) {
    for (size_t i = 0; i < count; i++) {
        iems_sample_filter_append(f, values[i]);
        printf("  %s append[%zu]=%.6g\n", tag, i, values[i]);
    }
    print_filter(tag, f);
}

static void assert_exact(double actual, double expected, const char *what) {
    if (actual != expected) {
        printf("MISMATCH %s actual=%.12g expected=%.12g\n", what, actual, expected);
    }
    assert_true(actual == expected);
}

static void check_extrema(const char *tag, const iems_sample_filter_t *f, size_t last_n,
                          double expected_max, double expected_min) {
    double got_max = -OUT_SENTINEL;
    double got_min = -OUT_SENTINEL;
    const iems_filter_status_t status_max = iems_sample_filter_max(f, last_n, &got_max);
    const iems_filter_status_t status_min = iems_sample_filter_min(f, last_n, &got_min);
    printf("  %s last_n=%zu max=(%d,%.6g) min=(%d,%.6g)\n", tag, last_n, (int)status_max, got_max,
           (int)status_min, got_min);
    assert_int_equal(status_max, IEMS_FILTER_OK);
    assert_int_equal(status_min, IEMS_FILTER_OK);
    assert_exact(got_max, expected_max, "max");
    assert_exact(got_min, expected_min, "min");
}

static void expect_bad(const char *tag, const iems_sample_filter_t *f, size_t last_n) {
    assert_true(f->cap <= 16);
    double buffer_before[16];
    const bool has_values = f->values != NULL;
    if (has_values) memcpy(buffer_before, f->values, f->cap * sizeof(double));
    const iems_sample_filter_t before = *f;
    double got_max = OUT_SENTINEL;
    double got_min = OUT_SENTINEL;
    const iems_filter_status_t status_max = iems_sample_filter_max(f, last_n, &got_max);
    const iems_filter_status_t status_min = iems_sample_filter_min(f, last_n, &got_min);
    printf("  %s last_n=%zu max=(%d,%.6g) min=(%d,%.6g)\n", tag, last_n, (int)status_max, got_max,
           (int)status_min, got_min);
    assert_int_equal(status_max, IEMS_FILTER_BAD_CONFIG);
    assert_int_equal(status_min, IEMS_FILTER_BAD_CONFIG);
    assert_true(got_max == OUT_SENTINEL);
    assert_true(got_min == OUT_SENTINEL);
    assert_memory_equal(&before, f, sizeof(before));
    if (has_values) assert_memory_equal(buffer_before, f->values, f->cap * sizeof(double));
}

/* ---------------------------------------------------------------- A1 */

static void test_a1_basic_extrema(void **state) {
    (void)state;
    double buf[5];
    fill_sentinel(buf, 5);
    iems_sample_filter_t f = {.values = buf, .cap = 5, .pos = 0, .full = false};
    const double values[] = {3.0, 1.0, 4.0};
    append_all("A1", &f, values, 3);

    check_extrema("A1 max(2)", &f, 2, 4.0, 1.0);
    check_extrema("A1 min(3)", &f, 3, 4.0, 1.0);
    check_extrema("A1 max(1)", &f, 1, 4.0, 4.0);
    assert_int_equal(f.pos, 3);
    assert_false(f.full);
}

/* ---------------------------------------------------------------- A2 */

static void test_a2_unfilled_window(void **state) {
    (void)state;
    double buf[5];
    fill_sentinel(buf, 5);
    iems_sample_filter_t f = {.values = buf, .cap = 5, .pos = 0, .full = false};
    const double values[] = {3.0, 1.0};
    append_all("A2", &f, values, 2);

    check_extrema("A2 last_n=5", &f, 5, 3.0, 1.0);
    check_extrema("A2 last_n=1", &f, 1, 1.0, 1.0);

    iems_sample_filter_t fresh = {.values = buf, .cap = 5, .pos = 0, .full = false};
    expect_bad("A2 fresh last_n=1", &fresh, 1);
    expect_bad("A2 fresh last_n=5", &fresh, 5);
    expect_bad("A2 last_n>cap", &f, 6);
}

/* ---------------------------------------------------------------- A3 */

static void test_a3_wraparound(void **state) {
    (void)state;
    double buf[4];
    fill_sentinel(buf, 4);
    iems_sample_filter_t f = {.values = buf, .cap = 4, .pos = 0, .full = false};
    const double values[] = {1.0, 2.0, 3.0, 4.0, 5.0};
    append_all("A3", &f, values, 5);
    assert_int_equal(f.pos, 1);
    assert_true(f.full);

    check_extrema("A3 last_n=3", &f, 3, 5.0, 3.0);
    check_extrema("A3 last_n=4", &f, 4, 5.0, 2.0);
    check_extrema("A3 last_n=1", &f, 1, 5.0, 5.0);
    check_extrema("A3 last_n=2", &f, 2, 5.0, 4.0);
}

/* ---------------------------------------------------------------- A4 */

static void test_a4_bad_config(void **state) {
    (void)state;
    double buf[4];
    fill_sentinel(buf, 4);
    iems_sample_filter_t f = {.values = buf, .cap = 4, .pos = 0, .full = false};
    const double values[] = {1.0, 2.0};
    append_all("A4", &f, values, 2);

    double out = OUT_SENTINEL;
    assert_int_equal(iems_sample_filter_max(NULL, 1, &out), IEMS_FILTER_BAD_CONFIG);
    assert_int_equal(iems_sample_filter_min(NULL, 1, &out), IEMS_FILTER_BAD_CONFIG);
    assert_true(out == OUT_SENTINEL);

    assert_int_equal(iems_sample_filter_max(&f, 1, NULL), IEMS_FILTER_BAD_CONFIG);
    assert_int_equal(iems_sample_filter_min(&f, 1, NULL), IEMS_FILTER_BAD_CONFIG);

    iems_sample_filter_t no_values = {.values = NULL, .cap = 4, .pos = 0, .full = false};
    expect_bad("A4 values NULL", &no_values, 1);

    iems_sample_filter_t zero_cap = {.values = buf, .cap = 0, .pos = 0, .full = false};
    expect_bad("A4 cap 0", &zero_cap, 1);

    expect_bad("A4 last_n 0", &f, 0);
    expect_bad("A4 last_n > cap", &f, 5);

    double buffer_before[4];
    memcpy(buffer_before, buf, sizeof(buffer_before));
    iems_sample_filter_t target = {.values = buf, .cap = 4, .pos = 0, .full = false};
    iems_sample_filter_append(NULL, 9.0);
    iems_sample_filter_append(&no_values, 9.0);
    iems_sample_filter_append(&zero_cap, 9.0);
    assert_memory_equal(buffer_before, buf, sizeof(buffer_before));
    assert_int_equal(target.pos, 0);
    assert_false(target.full);
    print_filter("A4 append no-ops", &target);
}

/* ---------------------------------------------------------------- A7 */

static uint32_t next_rand(uint32_t *state) {
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

static void reference_extrema(const double *history, size_t written, size_t cap, size_t last_n,
                              bool *ok, double *ref_max, double *ref_min) {
    size_t count = last_n;
    if (written < cap && count > written) count = written;
    if (count == 0) {
        *ok = false;
        return;
    }
    *ok = true;
    const size_t start = written - count;
    double max = history[start];
    double min = history[start];
    for (size_t i = start + 1; i < written; i++) {
        if (max < history[i]) max = history[i];
        if (min > history[i]) min = history[i];
    }
    *ref_max = max;
    *ref_min = min;
}

static int property_case(unsigned iter) {
    double buf[PROP_MAX_CAP];
    double history[PROP_MAX_APPENDS];
    uint32_t seed = iter * 2654435761u + 12345u;
    const size_t cap = 1 + next_rand(&seed) % PROP_MAX_CAP;
    const size_t appends = next_rand(&seed) % (PROP_MAX_APPENDS + 1);
    fill_sentinel(buf, cap);
    iems_sample_filter_t f = {.values = buf, .cap = cap, .pos = 0, .full = false};
    size_t written = 0;
    int violations = 0;

    for (size_t step = 0; step <= appends; step++) {
        if (step > 0) {
            const double value = ((double)((int32_t)(next_rand(&seed) % 4001u)) - 2000.0) / 8.0;
            iems_sample_filter_append(&f, value);
            history[written++] = value;
        }

        double buffer_before[PROP_MAX_CAP];
        memcpy(buffer_before, buf, sizeof(buffer_before));
        const iems_sample_filter_t state_before = f;

        for (size_t k = 0; k < 3; k++) {
            const size_t last_n = 1 + next_rand(&seed) % cap;
            double got_max = -OUT_SENTINEL;
            double got_min = -OUT_SENTINEL;
            const iems_filter_status_t status_max = iems_sample_filter_max(&f, last_n, &got_max);
            const iems_filter_status_t status_min = iems_sample_filter_min(&f, last_n, &got_min);
            bool ok = false;
            double ref_max = 0.0;
            double ref_min = 0.0;
            reference_extrema(history, written, cap, last_n, &ok, &ref_max, &ref_min);
            if (!ok) {
                if (status_max != IEMS_FILTER_BAD_CONFIG || status_min != IEMS_FILTER_BAD_CONFIG) {
                    violations++;
                    printf("property iter=%u step=%zu written=%zu last_n=%zu expected BAD\n", iter,
                           step, written, last_n);
                }
            } else if (status_max != IEMS_FILTER_OK || status_min != IEMS_FILTER_OK ||
                       got_max != ref_max || got_min != ref_min) {
                violations++;
                printf(
                    "property iter=%u step=%zu cap=%zu written=%zu last_n=%zu "
                    "max=%d/%.12g ref=%.12g min=%d/%.12g ref=%.12g\n",
                    iter, step, cap, written, last_n, (int)status_max, got_max, ref_max,
                    (int)status_min, got_min, ref_min);
            }
        }

        if (next_rand(&seed) % 4u == 0) {
            double got_max = OUT_SENTINEL;
            double got_min = OUT_SENTINEL;
            if (iems_sample_filter_max(&f, 0, &got_max) != IEMS_FILTER_BAD_CONFIG ||
                iems_sample_filter_min(&f, 0, &got_min) != IEMS_FILTER_BAD_CONFIG ||
                got_max != OUT_SENTINEL || got_min != OUT_SENTINEL) {
                violations++;
                printf("property iter=%u step=%zu last_n=0 not rejected\n", iter, step);
            }
            if (iems_sample_filter_max(&f, cap + 1, &got_max) != IEMS_FILTER_BAD_CONFIG ||
                iems_sample_filter_min(&f, cap + 1, &got_min) != IEMS_FILTER_BAD_CONFIG ||
                got_max != OUT_SENTINEL || got_min != OUT_SENTINEL) {
                violations++;
                printf("property iter=%u step=%zu last_n>cap not rejected\n", iter, step);
            }
        }

        if (memcmp(&state_before, &f, sizeof(f)) != 0 ||
            memcmp(buffer_before, buf, sizeof(buffer_before)) != 0) {
            violations++;
            printf("property iter=%u step=%zu extrema mutated the filter state\n", iter, step);
        }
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
        cmocka_unit_test(test_a1_basic_extrema), cmocka_unit_test(test_a2_unfilled_window),
        cmocka_unit_test(test_a3_wraparound),    cmocka_unit_test(test_a4_bad_config),
        cmocka_unit_test(test_a7_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
