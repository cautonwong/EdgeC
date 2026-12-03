#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "edge_license.h"

static void test_no_license_is_explicit_basic_tier(void **state) {
    (void)state;
    assert_int_equal(license_engine_init(NULL), 0);
    assert_true(license_engine_check_feature("base_feature"));
    // An unlicensed binary never unlocks the paid tiers.
    assert_false(license_engine_check_feature("WASM"));
    assert_false(license_engine_check_feature("DSP"));
}

static void test_empty_license_is_basic_tier(void **state) {
    (void)state;
    assert_int_equal(license_engine_init(""), 0);
    assert_false(license_engine_check_feature("WASM"));
}

static void test_forged_enterprise_key_rejected(void **state) {
    (void)state;
    // No signature verifier is wired, so a prefix cannot buy a tier.
    assert_int_equal(license_engine_init("ENT-FAKE"), LICENSE_INVALID_SIGNATURE);
    assert_false(license_engine_check_feature("WASM"));
    assert_false(license_engine_check_feature("DSP"));
}

static void test_forged_professional_key_rejected(void **state) {
    (void)state;
    assert_int_equal(license_engine_init("PRO-FAKE"), LICENSE_INVALID_SIGNATURE);
    assert_int_equal(license_engine_init("foo-ENT-bar"), LICENSE_INVALID_SIGNATURE);
    assert_false(license_engine_check_feature("base_feature"));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_no_license_is_explicit_basic_tier),
        cmocka_unit_test(test_empty_license_is_basic_tier),
        cmocka_unit_test(test_forged_enterprise_key_rejected),
        cmocka_unit_test(test_forged_professional_key_rejected),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
