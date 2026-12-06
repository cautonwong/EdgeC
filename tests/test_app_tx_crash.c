/**
 * @file test_app_tx_crash.c
 * @brief D-60 crash injection: a transaction killed before COMMIT leaves no rows.
 *
 * The child process writes app_registry + app_point + app_grant and dies inside
 * app_tx_commit() (EDGEC_TEST_CRASH_BEFORE_TX_COMMIT=1). The parent reopens the
 * same database and proves all three tables and grant_generation are untouched;
 * a second, normal transaction then commits all three together.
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
#include <sys/wait.h>
#include <unistd.h>
#include <uv.h>

#include "app_points_sqlite.h"
#include "app_repo_sqlite.h"
#include "app_tx_sqlite.h"
#include "edge_app_mgr.h"
#include "edge_authz_sqlite.h"
#include "edgeos/edge_authz.h"
#include "sqlite_service.h"

static sqlite_svc_t *open_db(uv_loop_t *loop, const char *path) {
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = path};
    return sqlite_svc_create(loop, &cfg);
}

static int count_rows(sqlite3 *db, const char *table) {
    char sql[128];
    snprintf(sql, sizeof(sql), "SELECT COUNT(*) FROM %s;", table);
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    int count = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return count;
}

static int64_t generation(sqlite3 *db) {
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "SELECT val FROM app_meta WHERE key='grant_generation';", -1,
                           &stmt, NULL) != SQLITE_OK)
        return -1;
    int64_t value = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) value = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return value;
}

/* One install-shaped mutation: registry row + point rows + grant rows, all in
 * the caller's transaction. Returns 0 on success. */
static int mutate(sqlite_svc_t *svc, const char *app_id, int64_t shell) {
    edge_app_repo_t repo = app_repo_sqlite(svc);
    app_manifest_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    snprintf(manifest.id, sizeof(manifest.id), "%s", app_id);
    snprintf(manifest.version, sizeof(manifest.version), "1.0.0");
    manifest.state = APP_STATE_RUNNING;
    manifest.heap_limit_kb = 64;
    if (repo.save_app(repo.ctx, &manifest) != 0) return -1;

    app_point_spec_t point;
    memset(&point, 0, sizeof(point));
    snprintf(point.name, sizeof(point.name), "value");
    snprintf(point.unit, sizeof(point.unit), "V");
    point.type = APP_POINT_NUMBER;
    point.contract_version = 1;
    char reason[160];
    if (app_points_sync(svc, app_id, &point, 1, reason, sizeof(reason)) != 0) return -1;

    edge_authz_store_t store = edge_authz_sqlite_store(svc);
    edge_app_grant_t grant;
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "%s", app_id);
    snprintf(grant.capability, sizeof(grant.capability), "tags.read");
    snprintf(grant.scope_json, sizeof(grant.scope_json), "[\"U_A\"]");
    snprintf(grant.purpose, sizeof(grant.purpose), "test");
    if (edge_authz_approve_grant(&store, &grant, 100) != EDGE_AUTHZ_OK) return -1;
    (void)shell;
    return 0;
}

int main(void) {
    const char *path = "test_app_tx_crash.db";
    unlink(path);
    {
        uv_loop_t loop;
        assert_int_equal(uv_loop_init(&loop), 0);
        sqlite_svc_t *svc = open_db(&loop, path);
        assert_non_null(svc); /* creates the schema before forking */
        sqlite_svc_destroy(svc);
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_loop_close(&loop);
    }

    /* Child: begin, write everything, crash before COMMIT. */
    pid_t child = fork();
    assert_true(child >= 0);
    if (child == 0) {
        uv_loop_t loop;
        if (uv_loop_init(&loop) != 0) _exit(2);
        sqlite_svc_t *svc = open_db(&loop, path);
        if (!svc) _exit(3);
        if (app_tx_begin(svc) != 0) _exit(4);
        if (mutate(svc, "demo", 0) != 0) _exit(5);
        if (app_tx_bump_grant_generation(svc, NULL) != 0) _exit(6);
        app_tx_set_crash_before_commit(svc, true);
        (void)app_tx_commit(svc, NULL, 0); /* never returns */
        _exit(7);
    }
    int status = 0;
    assert_int_equal(waitpid(child, &status, 0), child);
    assert_true(WIFSIGNALED(status));

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    sqlite_svc_t *svc = open_db(&loop, path);
    assert_non_null(svc);
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    assert_int_equal(count_rows(db, "app_registry"), 0);
    assert_int_equal(count_rows(db, "app_point"), 0);
    assert_int_equal(count_rows(db, "app_grant"), 0);
    assert_int_equal(generation(db), 0);

    /* Normal transaction: all three tables + generation commit together. */
    assert_int_equal(app_tx_begin(svc), 0);
    assert_int_equal(mutate(svc, "demo", 1), 0);
    assert_int_equal(app_tx_bump_grant_generation(svc, NULL), 0);
    char reason[128];
    assert_int_equal(app_tx_commit(svc, reason, sizeof(reason)), 0);
    assert_int_equal(count_rows(db, "app_registry"), 1);
    assert_int_equal(count_rows(db, "app_point"), 1);
    assert_int_equal(count_rows(db, "app_grant"), 1);
    assert_true(generation(db) > 0);

    /* Rollback path outside the crash seam. */
    assert_int_equal(app_tx_begin(svc), 0);
    assert_int_equal(mutate(svc, "second", 2), 0);
    app_tx_rollback(svc);
    assert_int_equal(count_rows(db, "app_registry"), 1);
    assert_int_equal(count_rows(db, "app_grant"), 1);

    sqlite_svc_destroy(svc);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    unlink(path);
    return 0;
}
