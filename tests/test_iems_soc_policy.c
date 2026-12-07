/**
 * @file test_iems_soc_policy.c
 * @brief W2-03: one SOC policy source. Expected values come from the spec:
 * hard 5..98, soft 10..95, keep 95; order hard_min < soft_min <= keep <=
 * soft_max < hard_max.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include "iems_soc_policy.h"

#define EPS 1e-9

static void test_defaults_and_validation(void **state) {
    (void)state;
    iems_soc_policy_t policy;
    iems_soc_policy_default(&policy);
    assert_float_equal(policy.hard_min_pct, 5.0, EPS);
    assert_float_equal(policy.hard_max_pct, 98.0, EPS);
    assert_float_equal(policy.soft_min_pct, 10.0, EPS);
    assert_float_equal(policy.soft_max_pct, 95.0, EPS);
    assert_float_equal(policy.keep_target_pct, 95.0, EPS);
    assert_true(iems_soc_policy_valid(&policy));
    assert_false(iems_soc_policy_valid(NULL));

    /* Touching a hard edge is legal (v3 5/95 site band). */
    iems_soc_policy_t edge = policy;
    edge.soft_min_pct = edge.hard_min_pct;
    assert_true(iems_soc_policy_valid(&edge));
    edge = policy;
    edge.soft_max_pct = edge.hard_max_pct;
    assert_true(iems_soc_policy_valid(&edge));

    iems_soc_policy_t bad = policy;
    bad.hard_min_pct = 20.0; /* hard_min above soft_min */
    assert_false(iems_soc_policy_valid(&bad));

    bad = policy;
    bad.hard_max_pct = 5.0; /* hard_max below soft_max */
    assert_false(iems_soc_policy_valid(&bad));

    bad = policy;
    bad.keep_target_pct = 96.0; /* keep outside the soft band */
    assert_false(iems_soc_policy_valid(&bad));

    bad = policy;
    bad.soft_min_pct = bad.soft_max_pct; /* degenerate soft band */
    assert_false(iems_soc_policy_valid(&bad));

    bad = policy;
    bad.soft_min_pct = NAN;
    assert_false(iems_soc_policy_valid(&bad));
}

static void test_clamp_and_direction_gates(void **state) {
    (void)state;
    iems_soc_policy_t policy;
    iems_soc_policy_default(&policy);

    assert_float_equal(iems_soc_policy_clamp(&policy, 0.0), 5.0, EPS);
    assert_float_equal(iems_soc_policy_clamp(&policy, 100.0), 98.0, EPS);
    assert_float_equal(iems_soc_policy_clamp(&policy, 50.0), 50.0, EPS);
    assert_float_equal(iems_soc_policy_clamp(&policy, NAN), 5.0, EPS);
    assert_float_equal(iems_soc_policy_clamp(NULL, 50.0), 0.0, EPS);

    assert_true(iems_soc_policy_charge_allowed(&policy, 94.9));
    assert_false(iems_soc_policy_charge_allowed(&policy, 95.0));
    assert_true(iems_soc_policy_discharge_allowed(&policy, 10.1));
    assert_false(iems_soc_policy_discharge_allowed(&policy, 10.0));
    assert_false(iems_soc_policy_charge_allowed(&policy, NAN));
    assert_false(iems_soc_policy_discharge_allowed(NULL, 50.0));
}

static void test_keep_thresholds(void **state) {
    (void)state;
    iems_soc_policy_t policy;
    iems_soc_policy_default(&policy);
    double active = 0.0;
    double inactive = 0.0;
    iems_soc_policy_keep_thresholds(&policy, &active, &inactive);
    assert_float_equal(active, 95.0, EPS);
    assert_float_equal(inactive, 98.0, EPS);
    /* NULL outputs are tolerated independently. */
    iems_soc_policy_keep_thresholds(&policy, NULL, &inactive);
    iems_soc_policy_keep_thresholds(&policy, &active, NULL);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_defaults_and_validation),
        cmocka_unit_test(test_clamp_and_direction_gates),
        cmocka_unit_test(test_keep_thresholds),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
