#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "domain_app_governance.h"

static void test_registry_transitions(void **state) {
    (void)state;
    app_gov_state_t app_state = APP_GOV_STATE_INSTALLED;
    assert_int_equal(app_gov_apply(&app_state, APP_GOV_ACTION_ENABLE), APP_GOV_OK);
    assert_int_equal(app_state, APP_GOV_STATE_ENABLED);
    assert_int_equal(app_gov_apply(&app_state, APP_GOV_ACTION_BEGIN_UPGRADE), APP_GOV_OK);
    assert_int_equal(app_state, APP_GOV_STATE_UPGRADING);
    assert_int_equal(app_gov_apply(&app_state, APP_GOV_ACTION_FINISH_UPGRADE), APP_GOV_OK);
    assert_int_equal(app_state, APP_GOV_STATE_ENABLED);
}

static void test_registry_rejects_illegal_transition(void **state) {
    (void)state;
    app_gov_state_t app_state = APP_GOV_STATE_FAILED;
    assert_int_equal(app_gov_apply(&app_state, APP_GOV_ACTION_FINISH_UPGRADE),
                     APP_GOV_ERR_TRANSITION);
    assert_int_equal(app_state, APP_GOV_STATE_FAILED);
}

static void test_grant_generation_invalidates_cache(void **state) {
    (void)state;
    app_gov_grant_record_t record = {.state = APP_GOV_STATE_ENABLED, .grant_generation = 4u};
    strcpy(record.app_id, "demo");
    assert_true(app_gov_authorized(&record, 4u));
    assert_false(app_gov_authorized(&record, app_gov_bump_generation(4u)));
    record.state = APP_GOV_STATE_DISABLED;
    assert_false(app_gov_authorized(&record, 4u));
}

static void test_quota_rule(void **state) {
    (void)state;
    assert_true(app_gov_quota_allows(10u, 5u, 20u));
    assert_true(app_gov_quota_allows(15u, 5u, 20u));
    assert_false(app_gov_quota_allows(16u, 5u, 20u));
    assert_false(app_gov_quota_allows(0u, 21u, 20u));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_registry_transitions),
        cmocka_unit_test(test_registry_rejects_illegal_transition),
        cmocka_unit_test(test_grant_generation_invalidates_cache),
        cmocka_unit_test(test_quota_rule),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
