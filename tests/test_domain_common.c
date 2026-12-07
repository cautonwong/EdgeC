#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "domain_common.h"

static void test_quality_usability(void **state) {
    (void)state;
    assert_true(edge_quality_is_usable(EDGE_QUAL_GOOD));
    assert_true(edge_quality_is_usable(EDGE_QUAL_UNCERTAIN));
    assert_false(edge_quality_is_usable(EDGE_QUAL_BAD));
}

static void test_unit_names(void **state) {
    (void)state;
    assert_string_equal(edge_unit_name(EDGE_UNIT_VOLT), "V");
    assert_string_equal(edge_unit_name(EDGE_UNIT_PERCENT), "%");
    assert_string_equal(edge_unit_name(EDGE_UNIT_NONE), "");
}

static void test_control_receipt_lifecycle(void **state) {
    (void)state;
    edge_control_receipt_t receipt;

    edge_control_receipt_init(&receipt, 7u, 42u, 1000u);
    assert_false(edge_control_receipt_is_terminal(&receipt));
    assert_true(edge_control_receipt_valid(&receipt));

    edge_control_receipt_complete(&receipt, EDGE_RECEIPT_ACCEPTED, 1200u);
    assert_true(edge_control_receipt_is_terminal(&receipt));
    assert_int_equal(receipt.completed_ms, 1200u);
    assert_true(edge_control_receipt_valid(&receipt));

    /* Re-completing a terminal receipt must not overwrite the outcome. */
    edge_control_receipt_complete(&receipt, EDGE_RECEIPT_REJECTED, 1300u);
    assert_int_equal(receipt.status, EDGE_RECEIPT_ACCEPTED);
}

static void test_control_receipt_rejects_clock_regression(void **state) {
    (void)state;
    edge_control_receipt_t receipt;
    edge_control_receipt_init(&receipt, 1u, 2u, 500u);
    edge_control_receipt_complete(&receipt, EDGE_RECEIPT_TIMEOUT, 400u);
    assert_false(edge_control_receipt_valid(&receipt));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_quality_usability),
        cmocka_unit_test(test_unit_names),
        cmocka_unit_test(test_control_receipt_lifecycle),
        cmocka_unit_test(test_control_receipt_rejects_clock_regression),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
