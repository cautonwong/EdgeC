#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_grant_cache.h"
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
    assert_true(app_gov_storage_quota_allows(0u, 1u, 64u));
    assert_true(app_gov_storage_quota_allows(63u, 1u, 64u));
    assert_false(app_gov_storage_quota_allows(64u, 1u, 64u));
    assert_false(app_gov_storage_quota_allows(0u, 1u, 0u)); /* quota 0 = closed */
    assert_true(app_gov_storage_quota_allows(10u, 0u, 0u));
}

static app_grant_cache_grant_t grant(const char *app, const char *cap, const char *scope) {
    app_grant_cache_grant_t row;
    memset(&row, 0, sizeof(row));
    snprintf(row.app_id, sizeof(row.app_id), "%s", app);
    snprintf(row.capability, sizeof(row.capability), "%s", cap);
    snprintf(row.scope, sizeof(row.scope), "%s", scope);
    row.granted_at = 1;
    return row;
}

static void test_cache_allows_scope_and_detects_revoke(void **state) {
    (void)state;
    app_grant_cache_t *cache = app_grant_cache_init_in(malloc(app_grant_cache_storage_size()),
                                                       app_grant_cache_storage_size());
    assert_non_null(cache);
    app_grant_cache_grant_t rows[2] = {
        grant("demo", "tags.read", "U_A"),
        grant("demo", "tags.read", "U_B"),
    };
    app_grant_cache_point_t points[1];
    memset(points, 0, sizeof(points));
    snprintf(points[0].app_id, sizeof(points[0].app_id), "demo");
    snprintf(points[0].name, sizeof(points[0].name), "value");
    points[0].slot = 7;

    app_grant_cache_set(cache, rows, 2, points, 1, 10);
    assert_int_equal(app_grant_cache_generation(cache), 10);
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_A", 10),
                     APP_GRANT_CACHE_OK);
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_C", 10),
                     APP_GRANT_CACHE_DENIED_SCOPE);
    /* A live grant still authorizes a handle resolved at an older generation;
     * only an actually revoked scope turns stale. */
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_A", 9),
                     APP_GRANT_CACHE_OK);
    assert_int_equal(app_grant_cache_check(cache, "demo", "points.publish", "app.demo.value", 10),
                     APP_GRANT_CACHE_NOT_GRANTED);

    char owner[64];
    char name[64];
    assert_int_equal(app_grant_cache_point_slot(cache, 7, owner, sizeof(owner), name,
                                                sizeof(name)),
                     1);
    assert_string_equal(owner, "demo");
    assert_string_equal(name, "value");
    uint32_t slot = 0;
    assert_int_equal(app_grant_cache_find_point(cache, "demo", "value", &slot), 1);
    assert_int_equal(slot, 7);
    assert_int_equal(app_grant_cache_find_point(cache, "demo", "missing", &slot), 0);

    /* Revoke: the grant disappears and the generation advances. */
    app_grant_cache_set(cache, rows, 1, points, 1, 11);
    /* Same generation: the scope was simply never granted. */
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_B", 11),
                     APP_GRANT_CACHE_DENIED_SCOPE);
    /* Handle resolved before the revoke: denied_revoked. */
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_B", 10),
                     APP_GRANT_CACHE_REVOKED);
    free(cache);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_registry_transitions),
        cmocka_unit_test(test_registry_rejects_illegal_transition),
        cmocka_unit_test(test_grant_generation_invalidates_cache),
        cmocka_unit_test(test_quota_rule),
        cmocka_unit_test(test_cache_allows_scope_and_detects_revoke),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
