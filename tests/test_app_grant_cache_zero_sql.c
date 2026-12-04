/**
 * @file test_app_grant_cache_zero_sql.c
 * @brief Hot-path proof: point_resolve/read/publish use the grant snapshot only.
 *
 * A SQLite statement counter wraps the control DB; after the snapshot is
 * loaded, the Host ABI calls under test must not execute a single statement.
 * The same test proves that revoking a grant bumps the generation and an
 * already-resolved handle gets DENIED_REVOKED on its next call.
 */

#include <cmocka.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "app_grant_cache.h"
#include "app_grant_cache_sqlite.h"
#include "app_host_product_ports.h"
#include "app_points_sqlite.h"
#include "app_repo_sqlite.h"
#include "edge_app_mgr.h"
#include "edge_authz_sqlite.h"
#include "edgeos/edge_authz.h"
#include "point_store.h"
#include "sqlite_service.h"

#define APP_BASE 8u
#define APP_POINTS 4096u
#define ITERATIONS 1000

static uint64_t g_sql_statements;

static int compare_timespec(const void *a, const void *b) {
    const struct timespec *x = a;
    const struct timespec *y = b;
    if (x->tv_sec != y->tv_sec) return x->tv_sec < y->tv_sec ? -1 : 1;
    return x->tv_nsec < y->tv_nsec ? -1 : (x->tv_nsec > y->tv_nsec ? 1 : 0);
}

static int count_statement(unsigned type, void *ctx, void *stmt, void *sql) {
    (void)type;
    (void)ctx;
    (void)stmt;
    (void)sql;
    g_sql_statements++;
    return 0;
}

static void _exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) fprintf(stderr, "sqlite: %s\n", err ? err : sql);
    assert_int_equal(rc, SQLITE_OK);
    sqlite3_free(err);
}

static sqlite_svc_t *open_db(uv_loop_t *loop, const char *path) {
    unlink(path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = path};
    return sqlite_svc_create(loop, &cfg);
}

static int test_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    if (tag_id != 1) return -1;
    *dense = 0; /* product U_A lives at dense slot 0 */
    return 0;
}

static int test_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample, char *reason,
                        size_t reason_size) {
    (void)reason;
    (void)reason_size;
    point_store_t *store = (point_store_t *)ctx;
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = sample->kind == APP_HOST_VALUE_FLOAT ? sample->number : (double)sample->integer;
    slot.source_ts_ns = (uint64_t)time(NULL) * 1000000000ULL;
    return point_store_write(store, handle, &slot) == 0 ? 0 : -1;
}

static int test_setting_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                            char *reason, size_t reason_size) {
    (void)ctx;
    (void)app_id;
    (void)key;
    (void)reason;
    (void)reason_size;
    snprintf(out, cap, "1");
    return 0;
}

static void test_zero_sql_hot_path(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    const char *path = "test_app_grant_cache_zero_sql.db";
    sqlite_svc_t *svc = open_db(&loop, path);
    assert_non_null(svc);
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);

    _exec(db,
          "INSERT INTO app_registry(id, name, version, author, wasm_path, trigger_tag, "
          "entry_func, fault_policy, heap_limit_kb, timeout_ms, state, restart_count, "
          "created_at, desired_state) "
          "VALUES('demo','demo','1.0.0','me','/tmp/demo.wasm',0,'',0,64,1000,2,0,1,1);");

    app_point_spec_t point;
    memset(&point, 0, sizeof(point));
    snprintf(point.name, sizeof(point.name), "value");
    snprintf(point.unit, sizeof(point.unit), "V");
    point.type = APP_POINT_NUMBER;
    point.contract_version = 1;
    char reason[160];
    assert_int_equal(app_points_sync(svc, "demo", &point, 1, reason, sizeof(reason)), 0);

    edge_app_repo_t repo = app_repo_sqlite(svc);
    app_limits_t limits;
    memset(&limits, 0, sizeof(limits));
    limits.heap_kb = 64;
    limits.storage_kb = 64;
    assert_int_equal(repo.save_limits(repo.ctx, "demo", &limits), 0);

    edge_authz_store_t store = edge_authz_sqlite_store(svc);
    edge_app_grant_t grant;
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "demo");
    snprintf(grant.capability, sizeof(grant.capability), "tags.read");
    snprintf(grant.scope_json, sizeof(grant.scope_json), "[\"U_A\"]");
    snprintf(grant.purpose, sizeof(grant.purpose), "test");
    assert_int_equal(edge_authz_approve_grant(&store, &grant, 100), EDGE_AUTHZ_OK);
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "demo");
    snprintf(grant.capability, sizeof(grant.capability), "points.publish");
    snprintf(grant.scope_json, sizeof(grant.scope_json), "[\"app.demo.value\"]");
    snprintf(grant.purpose, sizeof(grant.purpose), "test");
    assert_int_equal(edge_authz_approve_grant(&store, &grant, 100), EDGE_AUTHZ_OK);

    app_grant_cache_t *cache = app_grant_cache_init_in(malloc(app_grant_cache_storage_size()),
                                                       app_grant_cache_storage_size());
    assert_non_null(cache);
    assert_int_equal(app_grant_cache_sqlite_load(svc, cache), 0);

    point_store_t store_ctx;
    point_slot_t *slots = aligned_alloc(64, (APP_BASE + APP_POINTS) * sizeof(point_slot_t));
    assert_non_null(slots);
    assert_int_equal(point_store_init(&store_ctx, slots, APP_BASE, APP_POINTS, NULL, NULL), 0);
    point_slot_t product_value;
    memset(&product_value, 0, sizeof(product_value));
    product_value.value_type = (uint8_t)EDGE_VAL_F64;
    product_value.quality = (uint8_t)EDGE_QUAL_GOOD;
    product_value.flags = EDGE_POINT_FLAG_VALID;
    product_value.val.f64 = 220.5;
    product_value.source_ts_ns = (uint64_t)time(NULL) * 1000000000ULL;
    assert_int_equal(point_store_write(&store_ctx, 0, &product_value), 0);

    static const product_point_t no_points[1] = {{0}};
    static const product_profile_t profile = {
        .profile = "test@1", .points = no_points, .count = 0};
    static const app_host_tag_t tags[] = {{1, "U_A"}};
    app_host_product_ports_t product = {
        .ctx = &store_ctx,
        .profile = &profile,
        .app_base = APP_BASE,
        .store = &store_ctx,
        .tags = tags,
        .tag_count = 1,
        .tag_map = test_tag_map,
        .publish = test_publish,
        .setting_get = test_setting_get,
    };
    app_host_product_ctx_t product_ctx = {
        .app_id = "demo",
        .product = &product,
        .grants = cache,
    };
    app_host_ports_t ports;
    app_host_product_ports_init(&ports, &product_ctx);

    /* Warm one resolve so the handle carries a generation. */
    uint32_t handle = 0;
    uint8_t access = 0;
    assert_int_equal(ports.resolve(ports.ctx, "U_A", &handle, &access, reason, sizeof(reason)),
                     0);
    uint32_t app_handle = 0;
    assert_int_equal(ports.resolve(ports.ctx, "app.demo.value", &app_handle, &access, reason,
                                   sizeof(reason)),
                     0);
    assert_int_equal(app_handle, APP_BASE);

    g_sql_statements = 0;
    sqlite3_trace_v2(db, SQLITE_TRACE_STMT, count_statement, NULL);

    struct timespec samples[ITERATIONS];
    for (int i = 0; i < ITERATIONS; i++) {
        struct timespec start;
        struct timespec end;
        clock_gettime(CLOCK_MONOTONIC, &start);
        app_host_sample_t sample;
        int read_rc = ports.read(ports.ctx, 1, &sample, reason, sizeof(reason));
        if (read_rc != 0) fprintf(stderr, "read failed: %s\n", reason);
        assert_int_equal(read_rc, 0);
        clock_gettime(CLOCK_MONOTONIC, &end);
        samples[i] = end;
        samples[i].tv_sec -= start.tv_sec;
        if (end.tv_nsec < start.tv_nsec) {
            samples[i].tv_sec -= 1;
            samples[i].tv_nsec += 1000000000L;
        }
        samples[i].tv_nsec -= start.tv_nsec;

        app_host_sample_t publish;
        memset(&publish, 0, sizeof(publish));
        publish.kind = APP_HOST_VALUE_FLOAT;
        publish.number = 1.5;
        publish.quality = APP_HOST_QUALITY_GOOD;
        assert_int_equal(ports.publish(ports.ctx, app_handle, &publish, reason, sizeof(reason)), 0);
        assert_int_equal(ports.resolve(ports.ctx, "app.demo.value", &app_handle, &access, reason,
                                       sizeof(reason)),
                         0);
    }
    sqlite3_trace_v2(db, 0, NULL, NULL);

    assert_int_equal(g_sql_statements, 0);
    fprintf(stderr, "hot path SQL statements: %llu over %d iterations\n",
            (unsigned long long)g_sql_statements, ITERATIONS);

    qsort(samples, ITERATIONS, sizeof(samples[0]), compare_timespec);
    const struct timespec *p99 = &samples[(ITERATIONS * 99) / 100];
    assert_true(p99->tv_sec == 0 && p99->tv_nsec < 500000L);

    /* Revoke -> generation bump; the handle resolved before revocation must
     * fail with DENIED_REVOKED on its next call. */
    assert_int_equal(edge_authz_revoke_grant(&store, "demo", "tags.read", 200), EDGE_AUTHZ_OK);
    assert_int_equal(app_grant_cache_sqlite_load(svc, cache), 0);
    app_host_sample_t sample;
    assert_int_equal(ports.read(ports.ctx, 1, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_revoked");

    /* app_now is CLOCK_MONOTONIC: two calls are monotonic and track the
     * monotonic clock, never the wall clock. */
    struct timespec mono_before;
    struct timespec mono_after;
    clock_gettime(CLOCK_MONOTONIC, &mono_before);
    uint64_t now_a = app_host_product_now_ms();
    uint64_t now_b = app_host_product_now_ms();
    clock_gettime(CLOCK_MONOTONIC, &mono_after);
    assert_true(now_b >= now_a);
    assert_true(now_a >= (uint64_t)mono_before.tv_sec * 1000ULL);
    assert_true(now_b <= (uint64_t)mono_after.tv_sec * 1000ULL + 1000ULL);

    /* A7: cross-app point subscription is denied_scope. */
    int32_t sub_id = 0;
    assert_int_equal(ports.subscribe(ports.ctx, app_handle,
                                     (app_host_event_cb_t)(uintptr_t)1, NULL, &sub_id, reason,
                                     sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_scope");

    free(slots);
    free(cache);
    sqlite_svc_destroy(svc);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    unlink(path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_zero_sql_hot_path),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
