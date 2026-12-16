/**
 * @file test_edge_authz_sqlite.c
 * @brief Round-trip tests for the D-60 scope-row authorization store.
 */

#include <cmocka.h>
#include <cjson/cJSON.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "edge_authz_sqlite.h"
#include "sqlite_service.h"

static void _on_close_cb(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static int setup(void **state) {
    uv_loop_t *loop = malloc(sizeof(uv_loop_t));
    uv_loop_init(loop);
    *state = loop;
    return 0;
}

static int teardown(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    uv_walk(loop, _on_close_cb, NULL);
    while (uv_loop_close(loop) == UV_EBUSY) uv_run(loop, UV_RUN_ONCE);
    free(loop);
    return 0;
}

static void _exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) fprintf(stderr, "sqlite exec failed: %s\n", err ? err : sql);
    assert_int_equal(rc, SQLITE_OK);
    sqlite3_free(err);
}

static sqlite_svc_t *_open(uv_loop_t *loop, const char *path) {
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = path};
    sqlite_svc_t *svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    return svc;
}

static void test_sqlite_authz_roundtrip_and_revoke(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *path = "test_edge_authz.db";
    unlink(path);

    sqlite_svc_t *svc = _open(loop, path);
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    _exec(db,
          "INSERT INTO app_grant (app_id, capability, scope, granted_at) "
          "VALUES ('app.demo', 'tags.read', 'U_A', 100);"
          "INSERT INTO point_profile VALUES ('U_A', 2);"
          "INSERT INTO publisher_trust VALUES ('app.demo', 2, 1);");

    edge_authz_repo_t repo = edge_authz_sqlite(svc);
    edge_authz_engine_t engine;
    edge_authz_engine_init(&engine, &repo);
    edge_authz_engine_set_enforcement(&engine, true);

    edge_app_grant_t grant;
    assert_int_equal(repo.get_grant(repo.ctx, "app.demo", "tags.read", &grant), 1);
    assert_string_equal(grant.app_id, "app.demo");
    assert_string_equal(grant.scope_json, "[\"U_A\"]");
    assert_int_equal(grant.state, EDGE_GRANT_GRANTED);
    assert_int_equal(grant.granted_at, 100);

    edge_point_profile_t point;
    assert_int_equal(repo.get_point_profile(repo.ctx, "U_A", &point), 1);
    assert_int_equal(point.sensitivity, 2);

    edge_publisher_trust_t trust;
    assert_int_equal(repo.get_publisher_trust(repo.ctx, "app.demo", &trust), 1);
    assert_int_equal(trust.trust_level, 2);
    assert_true(trust.verified);

    assert_int_equal(edge_authz_check(&engine, "app.demo", "tags.read", "U_A", 200),
                     EDGE_AUTHZ_OK);
    assert_int_equal(edge_authz_check(&engine, "app.demo", "tags.read", "U_B", 200),
                     EDGE_AUTHZ_DENIED_SCOPE);

    edge_authz_store_t store = edge_authz_sqlite_store(svc);
    uint64_t before = 0;
    uint64_t after = 0;
    assert_int_equal(edge_authz_sqlite_generation(svc, &before), 0);
    assert_int_equal(edge_authz_revoke_grant(&store, "app.demo", "tags.read", 300),
                     EDGE_AUTHZ_OK);
    assert_int_equal(edge_authz_sqlite_generation(svc, &after), 0);
    assert_true(after > before);
    assert_int_equal(repo.get_grant(repo.ctx, "app.demo", "tags.read", &grant), 0);
    assert_int_equal(edge_authz_check(&engine, "app.demo", "tags.read", "U_A", 301),
                     EDGE_AUTHZ_DENIED_NOT_GRANTED);

    assert_int_equal(repo.get_grant(repo.ctx, "app.demo", "missing", &grant), 0);

    sqlite_svc_destroy(svc);
    unlink(path);
}

static void test_sqlite_authz_absent_rows(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *path = "test_edge_authz_absent.db";
    unlink(path);

    sqlite_svc_t *svc = _open(loop, path);
    edge_authz_repo_t repo = edge_authz_sqlite(svc);

    edge_authz_engine_t engine;
    edge_authz_engine_init(&engine, &repo);
    edge_authz_engine_set_enforcement(&engine, true);
    assert_int_equal(edge_authz_check(&engine, "app.demo", "tags.read", "U_A", 100),
                     EDGE_AUTHZ_DENIED_NOT_GRANTED);

    edge_app_grant_t grant;
    assert_int_equal(repo.get_grant(repo.ctx, "app.demo", "tags.read", &grant), 0);
    edge_point_profile_t point;
    assert_int_equal(repo.get_point_profile(repo.ctx, "U_A", &point), 0);
    edge_publisher_trust_t trust;
    assert_int_equal(repo.get_publisher_trust(repo.ctx, "app.demo", &trust), 0);

    sqlite_svc_destroy(svc);
    unlink(path);
}

static void test_sqlite_store_admin(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *path = "test_edge_authz_store.db";
    unlink(path);

    sqlite_svc_t *svc = _open(loop, path);
    edge_authz_store_t store = edge_authz_sqlite_store(svc);

    edge_app_grant_t g;
    memset(&g, 0, sizeof(g));
    snprintf(g.app_id, sizeof(g.app_id), "app.demo");
    snprintf(g.capability, sizeof(g.capability), "tags.read");
    snprintf(g.scope_json, sizeof(g.scope_json), "[\"U_A\",\"U_B\"]");
    snprintf(g.purpose, sizeof(g.purpose), "display");
    g.sensitivity_max = 1;

    assert_int_equal(edge_authz_approve_grant(&store, &g, 100), EDGE_AUTHZ_OK);

    edge_app_grant_t out;
    assert_int_equal(store.get_grant(store.ctx, "app.demo", "tags.read", &out), 1);
    assert_int_equal(out.state, EDGE_GRANT_GRANTED);
    assert_int_equal(out.granted_at, 100);
    assert_string_equal(out.scope_json, "[\"U_A\",\"U_B\"]");

    edge_app_grant_t listed[4];
    size_t count = 0;
    assert_int_equal(store.list_grants(store.ctx, "app.demo", listed, 4, &count), 0);
    assert_int_equal(count, 1);
    assert_string_equal(listed[0].capability, "tags.read");

    /* Narrowing keeps the subset; new capabilities stay unpersisted pending. */
    assert_int_equal(
        edge_authz_inherit_upgrade(&store, "app.demo", "tags.read", "[\"U_A\"]", 400),
        EDGE_AUTHZ_INHERIT_NARROWED);
    assert_int_equal(store.get_grant(store.ctx, "app.demo", "tags.read", &out), 1);
    assert_string_equal(out.scope_json, "[\"U_A\"]");

    assert_int_equal(
        edge_authz_inherit_upgrade(&store, "app.demo", "alarms.raise", "[\"power\"]", 500),
        EDGE_AUTHZ_INHERIT_AWAITING);
    assert_int_equal(store.get_grant(store.ctx, "app.demo", "alarms.raise", &out), 0);

    assert_int_equal(edge_authz_revoke_grant(&store, "app.demo", "tags.read", 600),
                     EDGE_AUTHZ_OK);
    assert_int_equal(store.get_grant(store.ctx, "app.demo", "tags.read", &out), 0);

    /* A revoked capability never revives through inheritance: the row is gone,
     * so the upgrade path starts a fresh pending request. */
    assert_int_equal(
        edge_authz_inherit_upgrade(&store, "app.demo", "tags.read", "[\"U_A\"]", 700),
        EDGE_AUTHZ_INHERIT_AWAITING);
    assert_int_equal(store.get_grant(store.ctx, "app.demo", "tags.read", &out), 0);

    sqlite_svc_destroy(svc);
    unlink(path);
}

/* list_grants must always emit valid JSON scope arrays, including when the
 * fixed-size scope_json buffer truncates a large scope list. */
static void test_sqlite_list_grants_scope_json(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *path = "test_edge_authz_list_scope.db";
    unlink(path);

    sqlite_svc_t *svc = _open(loop, path);
    edge_authz_store_t store = edge_authz_sqlite_store(svc);

    edge_app_grant_t g;
    memset(&g, 0, sizeof(g));
    snprintf(g.app_id, sizeof(g.app_id), "app.demo");
    snprintf(g.capability, sizeof(g.capability), "tags.read");
    snprintf(g.scope_json, sizeof(g.scope_json), "[\"U_A\",\"U_B\",\"U_C\"]");
    snprintf(g.purpose, sizeof(g.purpose), "test");
    g.sensitivity_max = 1;
    assert_int_equal(edge_authz_approve_grant(&store, &g, 100), EDGE_AUTHZ_OK);

    memset(&g, 0, sizeof(g));
    snprintf(g.app_id, sizeof(g.app_id), "app.demo");
    snprintf(g.capability, sizeof(g.capability), "points.publish");
    snprintf(g.scope_json, sizeof(g.scope_json), "[\"app.demo.p1\",\"app.demo.p2\"]");
    snprintf(g.purpose, sizeof(g.purpose), "test");
    g.sensitivity_max = 1;
    assert_int_equal(edge_authz_approve_grant(&store, &g, 100), EDGE_AUTHZ_OK);

    edge_app_grant_t listed[4];
    size_t count = 0;
    assert_int_equal(store.list_grants(store.ctx, "app.demo", listed, 4, &count), 0);
    assert_int_equal(count, 2);
    for (size_t i = 0; i < count; i++) {
        cJSON *root = cJSON_Parse(listed[i].scope_json);
        assert_non_null(root);
        assert_true(cJSON_IsArray(root));
        int expected = strcmp(listed[i].capability, "tags.read") == 0 ? 3 : 2;
        assert_int_equal(cJSON_GetArraySize(root), expected);
        for (cJSON *item = root->child; item; item = item->next) {
            assert_true(cJSON_IsString(item));
        }
        cJSON_Delete(root);
    }

    /* Overflow the 512-byte scope_json with six 80-byte scopes. Output must
     * stay parseable and contain a truncated prefix rather than malformed JSON. */
    char overflow_json[EDGE_AUTHZ_SCOPE_JSON_SIZE];
    size_t used = 0;
    overflow_json[used++] = '[';
    for (int i = 0; i < 6; i++) {
        char scope[81];
        int prefix = snprintf(scope, sizeof(scope), "s%02d", i);
        memset(scope + prefix, 'a', 80 - (size_t)prefix);
        scope[80] = '\0';
        int n = snprintf(overflow_json + used, sizeof(overflow_json) - used, "%s\"%s\"",
                         i == 0 ? "" : ",", scope);
        assert_true(n > 0 && (size_t)n < sizeof(overflow_json) - used);
        used += (size_t)n;
    }
    overflow_json[used++] = ']';
    overflow_json[used] = '\0';

    memset(&g, 0, sizeof(g));
    snprintf(g.app_id, sizeof(g.app_id), "app.demo");
    snprintf(g.capability, sizeof(g.capability), "kv");
    snprintf(g.scope_json, sizeof(g.scope_json), "%s", overflow_json);
    snprintf(g.purpose, sizeof(g.purpose), "test");
    g.sensitivity_max = 1;
    assert_int_equal(edge_authz_approve_grant(&store, &g, 200), EDGE_AUTHZ_OK);

    edge_app_grant_t overflow_listed[4];
    count = 0;
    assert_int_equal(store.list_grants(store.ctx, "app.demo", overflow_listed, 4, &count), 0);
    assert_int_equal(count, 3);
    edge_app_grant_t *overflow_entry = NULL;
    for (size_t i = 0; i < count; i++) {
        if (strcmp(overflow_listed[i].capability, "kv") == 0) overflow_entry = &overflow_listed[i];
    }
    assert_non_null(overflow_entry);
    size_t json_len = strlen(overflow_entry->scope_json);
    assert_true(json_len > 2);
    assert_int_equal(overflow_entry->scope_json[json_len - 1], ']');
    cJSON *overflow_root = cJSON_Parse(overflow_entry->scope_json);
    assert_non_null(overflow_root);
    assert_true(cJSON_IsArray(overflow_root));
    int overflow_count = cJSON_GetArraySize(overflow_root);
    assert_true(overflow_count >= 1 && overflow_count < 6);
    for (cJSON *item = overflow_root->child; item; item = item->next) {
        assert_true(cJSON_IsString(item));
        assert_int_equal(strlen(item->valuestring), 80);
    }
    cJSON_Delete(overflow_root);

    sqlite_svc_destroy(svc);
    unlink(path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_sqlite_authz_roundtrip_and_revoke, setup, teardown),
        cmocka_unit_test_setup_teardown(test_sqlite_authz_absent_rows, setup, teardown),
        cmocka_unit_test_setup_teardown(test_sqlite_store_admin, setup, teardown),
        cmocka_unit_test_setup_teardown(test_sqlite_list_grants_scope_json, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
