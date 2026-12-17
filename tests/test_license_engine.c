#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "edge_license.h"

static void test_no_license_is_explicit_basic_tier(void **state) {
    (void)state;
    edge_license_state_t license;
    assert_int_equal(license_engine_init_in(&license, NULL), 0);
    assert_true(license_engine_check_feature_in(&license, "base_feature"));
    // An unlicensed binary never unlocks the paid tiers.
    assert_false(license_engine_check_feature_in(&license, "WASM"));
    assert_false(license_engine_check_feature_in(&license, "DSP"));
}

static void test_empty_license_is_basic_tier(void **state) {
    (void)state;
    edge_license_state_t license;
    assert_int_equal(license_engine_init_in(&license, ""), 0);
    assert_false(license_engine_check_feature_in(&license, "WASM"));
}

static void test_forged_enterprise_key_rejected(void **state) {
    (void)state;
    edge_license_state_t license;
    // No signature verifier is wired, so a prefix cannot buy a tier.
    assert_int_equal(license_engine_init_in(&license, "ENT-FAKE"), LICENSE_INVALID_SIGNATURE);
    assert_false(license_engine_check_feature_in(&license, "WASM"));
    assert_false(license_engine_check_feature_in(&license, "DSP"));
}

static void test_forged_professional_key_rejected(void **state) {
    (void)state;
    edge_license_state_t license;
    assert_int_equal(license_engine_init_in(&license, "PRO-FAKE"), LICENSE_INVALID_SIGNATURE);
    assert_int_equal(license_engine_init_in(&license, "foo-ENT-bar"),
                     LICENSE_INVALID_SIGNATURE);
    assert_false(license_engine_check_feature_in(&license, "base_feature"));
}

static void test_two_instances_are_isolated(void **state) {
    (void)state;
    edge_license_state_t rejected;
    edge_license_state_t unlicensed;
    // A rejected key must not poison a second, independently booted instance.
    assert_int_equal(license_engine_init_in(&rejected, "ENT-FAKE"), LICENSE_INVALID_SIGNATURE);
    assert_int_equal(license_engine_init_in(&unlicensed, NULL), 0);
    assert_false(license_engine_check_feature_in(&rejected, "base_feature"));
    assert_true(license_engine_check_feature_in(&unlicensed, "base_feature"));
    assert_false(license_engine_check_feature_in(&rejected, "WASM"));
    assert_false(license_engine_check_feature_in(&unlicensed, "WASM"));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_no_license_is_explicit_basic_tier),
        cmocka_unit_test(test_empty_license_is_basic_tier),
        cmocka_unit_test(test_forged_enterprise_key_rejected),
        cmocka_unit_test(test_forged_professional_key_rejected),
        cmocka_unit_test(test_two_instances_are_isolated),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
