#include <cmocka.h>
#include <errno.h>
#include <pthread.h>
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

    assert_int_equal(app_grant_cache_set(cache, rows, 2, points, 1, 10), 0);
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
    assert_int_equal(app_grant_cache_set(cache, rows, 1, points, 1, 11), 0);
    /* Same generation: the scope was simply never granted. */
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_B", 11),
                     APP_GRANT_CACHE_DENIED_SCOPE);
    /* Handle resolved before the revoke: denied_revoked. */
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_B", 10),
                     APP_GRANT_CACHE_REVOKED);
    free(cache);
}

typedef struct {
    char scopes[4][APP_GRANT_CACHE_SCOPE_SIZE];
    size_t count;
    int stop_after;
} scope_visit_t;

static int collect_scope(void *ctx, const char *scope) {
    scope_visit_t *visit = ctx;
    if (visit->count < sizeof(visit->scopes) / sizeof(visit->scopes[0])) {
        snprintf(visit->scopes[visit->count], sizeof(visit->scopes[visit->count]), "%s", scope);
    }
    visit->count++;
    return visit->stop_after > 0 && (int)visit->count >= visit->stop_after ? 7 : 0;
}

static void test_cache_iterates_matching_scopes(void **state) {
    (void)state;
    app_grant_cache_t *cache = app_grant_cache_init_in(malloc(app_grant_cache_storage_size()),
                                                       app_grant_cache_storage_size());
    assert_non_null(cache);
    app_grant_cache_grant_t rows[4] = {
        grant("demo", "tags.read", "U_A"),
        grant("other", "tags.read", "U_X"),
        grant("demo", "device_io", "/dev/ttyS3"),
        grant("demo", "tags.read", "U_B"),
    };
    assert_int_equal(app_grant_cache_set(cache, rows, 4, NULL, 0, 5), 0);
    scope_visit_t visit;
    memset(&visit, 0, sizeof(visit));
    assert_int_equal(
        app_grant_cache_for_each_scope(cache, "demo", "tags.read", collect_scope, &visit), 0);
    assert_int_equal(visit.count, 2);
    assert_string_equal(visit.scopes[0], "U_A");
    assert_string_equal(visit.scopes[1], "U_B");

    memset(&visit, 0, sizeof(visit));
    visit.stop_after = 1;
    assert_int_equal(
        app_grant_cache_for_each_scope(cache, "demo", "tags.read", collect_scope, &visit), 7);
    assert_int_equal(visit.count, 1);

    memset(&visit, 0, sizeof(visit));
    assert_int_equal(app_grant_cache_for_each_scope(cache, "demo", "missing", collect_scope,
                                                    &visit),
                     0);
    assert_int_equal(visit.count, 0);
    assert_int_equal(
        app_grant_cache_for_each_scope(NULL, "demo", "tags.read", collect_scope, &visit),
        -EINVAL);
    assert_int_equal(
        app_grant_cache_for_each_scope(cache, "demo", "tags.read", NULL, &visit), -EINVAL);
    free(cache);
}

static void test_cache_rejects_overflow_without_truncating(void **state) {
    (void)state;
    app_grant_cache_t *cache = app_grant_cache_init_in(malloc(app_grant_cache_storage_size()),
                                                       app_grant_cache_storage_size());
    assert_non_null(cache);
    app_grant_cache_grant_t row = grant("demo", "tags.read", "U_A");
    app_grant_cache_point_t point;
    memset(&point, 0, sizeof(point));
    snprintf(point.app_id, sizeof(point.app_id), "demo");
    snprintf(point.name, sizeof(point.name), "value");
    assert_int_equal(app_grant_cache_set(cache, &row, 1, &point, 1, 10), 0);

    assert_int_equal(app_grant_cache_set(cache, NULL, 1, NULL, 0, 11), -EINVAL);
    assert_int_equal(app_grant_cache_set(cache, &row, APP_GRANT_CACHE_MAX_GRANTS + 1,
                                         &point, 1, 11),
                     -ENOSPC);
    assert_int_equal(app_grant_cache_set(cache, &row, 1, &point,
                                         APP_GRANT_CACHE_MAX_POINTS + 1, 11),
                     -ENOSPC);
    /* The rejected writes left the previous snapshot and generation intact. */
    assert_int_equal(app_grant_cache_generation(cache), 10);
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_A", 10),
                     APP_GRANT_CACHE_OK);
    free(cache);
}

typedef struct {
    app_grant_cache_t *cache;
    int iterations;
    long failures;
} cache_stress_arg_t;

static void *cache_reader_thread(void *arg) {
    cache_stress_arg_t *ctx = (cache_stress_arg_t *)arg;
    for (int i = 0; i < ctx->iterations; i++) {
        if (app_grant_cache_generation(ctx->cache) == 0) ctx->failures++;
        if (app_grant_cache_check(ctx->cache, "demo", "tags.read", "U_A", 1) !=
            APP_GRANT_CACHE_OK) {
            ctx->failures++;
        }
    }
    return NULL;
}

static void *cache_writer_thread(void *arg) {
    cache_stress_arg_t *ctx = (cache_stress_arg_t *)arg;
    app_grant_cache_grant_t row = grant("demo", "tags.read", "U_A");
    for (int i = 0; i < ctx->iterations; i++) {
        if (app_grant_cache_set(ctx->cache, &row, 1, NULL, 0, (uint64_t)i + 2u) != 0) {
            ctx->failures++;
        }
    }
    return NULL;
}

/* Continuous writes keep the same grant: no reader may see a spurious denial
 * or a zero generation, and no reader may observe a buffer being refilled. */
static void test_cache_concurrent_readers_never_miss(void **state) {
    (void)state;
    app_grant_cache_t *cache = app_grant_cache_init_in(malloc(app_grant_cache_storage_size()),
                                                       app_grant_cache_storage_size());
    assert_non_null(cache);
    app_grant_cache_grant_t row = grant("demo", "tags.read", "U_A");
    assert_int_equal(app_grant_cache_set(cache, &row, 1, NULL, 0, 1), 0);

    enum { READER_COUNT = 2, READ_ITERATIONS = 100000, WRITE_ITERATIONS = 20000 };
    cache_stress_arg_t reader_args[READER_COUNT];
    cache_stress_arg_t writer_arg = {.cache = cache, .iterations = WRITE_ITERATIONS};
    pthread_t readers[READER_COUNT];
    pthread_t writer;
    for (int i = 0; i < READER_COUNT; i++) {
        reader_args[i] = (cache_stress_arg_t){.cache = cache, .iterations = READ_ITERATIONS};
        assert_int_equal(pthread_create(&readers[i], NULL, cache_reader_thread, &reader_args[i]),
                         0);
    }
    assert_int_equal(pthread_create(&writer, NULL, cache_writer_thread, &writer_arg), 0);

    assert_int_equal(pthread_join(writer, NULL), 0);
    for (int i = 0; i < READER_COUNT; i++) {
        assert_int_equal(pthread_join(readers[i], NULL), 0);
        assert_int_equal(reader_args[i].failures, 0);
    }
    assert_int_equal(writer_arg.failures, 0);
    assert_int_equal(app_grant_cache_generation(cache), WRITE_ITERATIONS + 1);
    assert_int_equal(app_grant_cache_check(cache, "demo", "tags.read", "U_A", 1),
                     APP_GRANT_CACHE_OK);
    free(cache);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_registry_transitions),
        cmocka_unit_test(test_registry_rejects_illegal_transition),
        cmocka_unit_test(test_grant_generation_invalidates_cache),
        cmocka_unit_test(test_quota_rule),
        cmocka_unit_test(test_cache_allows_scope_and_detects_revoke),
        cmocka_unit_test(test_cache_iterates_matching_scopes),
        cmocka_unit_test(test_cache_rejects_overflow_without_truncating),
        cmocka_unit_test(test_cache_concurrent_readers_never_miss),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
