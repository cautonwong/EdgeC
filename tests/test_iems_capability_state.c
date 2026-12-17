/* G2 PCS read capability: state parsing and coverage counting.
 *
 * Expected values come from docs/evidence/IEMS-G2/spec.md (rules 1-3), not
 * from the implementation. */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_capability_state.h"

static void test_parse_accepts_exact_literals(void **state) {
    (void)state;
    iems_capability_state_t parsed = (iems_capability_state_t)99;
    assert_int_equal(iems_capability_state_parse("old", &parsed), 0);
    assert_int_equal(parsed, IEMS_CAPABILITY_OLD);
    assert_int_equal(iems_capability_state_parse("shadow", &parsed), 0);
    assert_int_equal(parsed, IEMS_CAPABILITY_SHADOW);
    assert_int_equal(iems_capability_state_parse("new", &parsed), 0);
    assert_int_equal(parsed, IEMS_CAPABILITY_NEW);
}

static void test_parse_rejects_everything_else(void **state) {
    (void)state;
    static const char *const bad[] = {"New", "SHADOW", "new ", " new", "", "0", "1", "newer"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        iems_capability_state_t parsed = (iems_capability_state_t)99;
        assert_int_equal(iems_capability_state_parse(bad[i], &parsed), -1);
        assert_int_equal(parsed, (iems_capability_state_t)99);
    }
    iems_capability_state_t parsed = (iems_capability_state_t)99;
    assert_int_equal(iems_capability_state_parse(NULL, &parsed), -1);
    assert_int_equal(parsed, (iems_capability_state_t)99);
    assert_int_equal(iems_capability_state_parse("new", NULL), -1);
}

static void test_names_and_control_gate(void **state) {
    (void)state;
    assert_string_equal(iems_capability_state_name(IEMS_CAPABILITY_OLD), "old");
    assert_string_equal(iems_capability_state_name(IEMS_CAPABILITY_SHADOW), "shadow");
    assert_string_equal(iems_capability_state_name(IEMS_CAPABILITY_NEW), "new");
    assert_string_equal(iems_capability_state_name((iems_capability_state_t)7), "?");

    assert_false(iems_capability_control_allowed(IEMS_CAPABILITY_OLD));
    assert_false(iems_capability_control_allowed(IEMS_CAPABILITY_SHADOW));
    assert_true(iems_capability_control_allowed(IEMS_CAPABILITY_NEW));
    assert_false(iems_capability_control_allowed((iems_capability_state_t)7));
}

static void test_coverage_counts_and_leaves_out_on_failure(void **state) {
    (void)state;
    const iems_capability_state_t states[] = {
        IEMS_CAPABILITY_OLD, IEMS_CAPABILITY_SHADOW,     IEMS_CAPABILITY_NEW,
        IEMS_CAPABILITY_NEW, (iems_capability_state_t)7,
    };
    iems_capability_coverage_t cov = {0};
    assert_int_equal(iems_capability_coverage(states, 5, &cov), 0);
    assert_int_equal(cov.total, 5u);
    assert_int_equal(cov.old_count, 1u);
    assert_int_equal(cov.shadow_count, 1u);
    assert_int_equal(cov.new_count, 2u);
    assert_int_equal(cov.invalid_count, 1u);

    cov = (iems_capability_coverage_t){0};
    assert_int_equal(iems_capability_coverage(NULL, 0, &cov), 0);
    assert_int_equal(cov.total, 0u);

    cov = (iems_capability_coverage_t){.total = 77u};
    assert_int_equal(iems_capability_coverage(NULL, 3, &cov), -1);
    assert_int_equal(cov.total, 77u);
    assert_int_equal(iems_capability_coverage(states, 5, NULL), -1);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_parse_accepts_exact_literals),
        cmocka_unit_test(test_parse_rejects_everything_else),
        cmocka_unit_test(test_names_and_control_gate),
        cmocka_unit_test(test_coverage_counts_and_leaves_out_on_failure),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
