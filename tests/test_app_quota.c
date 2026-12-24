/**
 * @file test_app_quota.c
 * @brief per-app storage_kb quota on app_kv writes (closes the old stub).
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
#include <unistd.h>
#include <uv.h>

#include "app_quota_sqlite.h"
#include "app_repo_sqlite.h"
#include "edge_app_mgr.h"
#include "sqlite_service.h"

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

static void test_storage_quota(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    const char *path = "test_app_quota.db";
    sqlite_svc_t *svc = open_db(&loop, path);
    assert_non_null(svc);
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    _exec(db,
          "INSERT INTO app_registry(id, version, state) VALUES('demo','1.0.0',2);"
          "INSERT INTO app_registry(id, version, state) VALUES('nolimit','1.0.0',2);");
    edge_app_repo_t repo = app_repo_sqlite(svc);
    app_limits_t limits;
    memset(&limits, 0, sizeof(limits));
    limits.storage_kb = 1;
    assert_int_equal(repo.save_limits(repo.ctx, "demo", &limits), 0);

    char reason[64];
    char value[700];
    memset(value, 'x', sizeof(value));
    assert_int_equal(app_kv_put(svc, "demo", "a", value, 600, reason, sizeof(reason)), 0);
    /* Replacing the same key counts only the new bytes. */
    assert_int_equal(app_kv_put(svc, "demo", "a", value, 600, reason, sizeof(reason)), 0);
    assert_int_equal(app_kv_put(svc, "demo", "b", value, 600, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_quota");

    char out[700];
    size_t len = 0;
    assert_int_equal(app_kv_get(svc, "demo", "a", out, sizeof(out), &len), 1);
    assert_int_equal(len, 600);
    assert_int_equal(app_kv_usage(svc, "demo"), 600);

    /* Delete is idempotent and frees quota for a later write. */
    assert_int_equal(app_kv_delete(svc, "demo", "a", reason, sizeof(reason)), 0);
    assert_int_equal(app_kv_get(svc, "demo", "a", out, sizeof(out), &len), 0);
    assert_int_equal(app_kv_usage(svc, "demo"), 0);
    assert_int_equal(app_kv_delete(svc, "demo", "missing", reason, sizeof(reason)), 0);
    assert_int_equal(app_kv_put(svc, "demo", "b", value, 600, reason, sizeof(reason)), 0);
    assert_int_equal(app_kv_delete(NULL, "demo", "b", reason, sizeof(reason)), -1);
    assert_string_equal(reason, "bad_args");

    assert_int_equal(app_kv_put(svc, "nolimit", "a", value, 10, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "storage_kb_not_configured");

    sqlite_svc_destroy(svc);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    unlink(path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_storage_quota),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
