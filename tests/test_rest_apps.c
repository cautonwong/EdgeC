extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uv.h>

#include "app_repo_sqlite.h"
#include "crypto_backend_test_support.h"
#include "edge_authz_sqlite.h"
#include "edge_crypto_openssl.h"
#include "edge_secret_sqlite.h"
#include "edge_time_trust.h"
#include "app_points_sqlite.h"
#include "edge_app_mgr.h"
#include "edgeos/edge_eapp.h"
#include "edge_api.h"
#include "iems_app_manager_adapter.h"
#include "edge_service.h"
#include "rest_server.h"
#include "sqlite_service.h"
#include "stream_engine.h"
#include "datahub_priv.h"

static int g_edge_api_control_calls;

int __real_edge_api_control(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                            const void *control_desc, size_t control_desc_len,
                            edge_control_on_complete_cb cb, void *user_data);
int __wrap_edge_api_control(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                            const void *control_desc, size_t control_desc_len,
                            edge_control_on_complete_cb cb, void *user_data);
int __wrap_edge_api_control(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                            const void *control_desc, size_t control_desc_len,
                            edge_control_on_complete_cb cb, void *user_data) {
    g_edge_api_control_calls++;
    return __real_edge_api_control(api, bus_id, protocol, slave_id, control_desc,
                                   control_desc_len, cb, user_data);
}

static char *hex_of_bytes(const uint8_t *data, size_t len);

static const char *test_device_key_path(void *ctx) {
    (void)ctx;
    return getenv("EDGEC_DEVICE_KEY_PATH");
}


#define TEST_APPS_DIR "edgeos_test_apps"

/* Per-server state for the legacy upload gate: production enables it per
 * rest_uds_server_t, never process-wide. */
static rest_server_state_t g_legacy_state;

static char *dispatch_legacy(service_t *svc, const char *method, const char *path,
                             const char *body) {
    return rest_dispatch_with_state(svc, &g_legacy_state, method, path, body, NULL);
}

static const char *valid_manifest =
    "{\"abi\":1,\"id\":\"voltage-guard\",\"version\":\"1.0.0\",\"language\":\"c\","
    "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
    "\"limits\":{\"heapKb\":256,\"cpuMsPerSec\":50},"
    "\"capabilities\":{\"tags\":{\"read\":[\"U_A\"],\"write\":[]},\"log\":true}}";

static void _on_close_cb(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) {
        uv_close(handle, NULL);
    }
}

static int setup(void **state) {
    setenv("EDGE_APPS_DIR", TEST_APPS_DIR, 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    uv_loop_t *loop = malloc(sizeof(uv_loop_t));
    uv_loop_init(loop);
    *state = loop;
    return 0;
}

static int teardown(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    /* Bounded drain: never block forever if a timer/handle remains active */
    uv_walk(loop, _on_close_cb, NULL);
    int close_rc = uv_loop_close(loop);
    for (int i = 0; i < 100000 && close_rc == UV_EBUSY; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        close_rc = uv_loop_close(loop);
    }
    free(loop);
    return close_rc == 0 ? 0 : -1;
}

static void _trust_clock(sqlite_svc_t *db) {
    char reason[EDGE_TIME_TRUST_REASON_SIZE];
    /* WSL 的墙钟会小幅回跳；floor 若正好取"现在"，下一次读时钟比 floor 小时
     * 安装会被判成 clock is untrusted（2026-11-18 全量跑复现过一次）。回退
     * 5 秒做 floor，测试关心的不是这种亚秒级抖动。 */
    uint64_t wall = edge_time_now_wall_ms();
    assert_true(wall > 5000);
    assert_int_equal(edge_time_trust_mark(db, wall - 5000, edge_time_now_monotonic_ms(), reason,
                                          sizeof(reason)),
                     0);
}

/* Force UNTRUSTED regardless of /dev/rtc presence: wall time is below the
 * trusted floor. CI hosts often have an RTC, which would otherwise classify a
 * fresh database as DEGRADED and let the install through. */
static void _force_untrusted_clock(sqlite_svc_t *db) {
    sqlite3 *handle = (sqlite3 *)sqlite_svc_get_db_handle(db);
    assert_non_null(handle);
    assert_int_equal(sqlite3_exec(handle,
        "INSERT OR REPLACE INTO system_time (key, value) VALUES ('trusted_floor_ms', 9999999999999);",
        NULL, NULL, NULL), SQLITE_OK);
    assert_int_equal(sqlite3_exec(handle,
        "INSERT OR REPLACE INTO system_time (key, value) VALUES ('last_sync_ms', 0);",
        NULL, NULL, NULL), SQLITE_OK);
}

static void _clear_untrusted_clock(sqlite_svc_t *db) {
    sqlite3 *handle = (sqlite3 *)sqlite_svc_get_db_handle(db);
    assert_non_null(handle);
    assert_int_equal(sqlite3_exec(handle,
        "DELETE FROM system_time WHERE key = 'trusted_floor_ms';",
        NULL, NULL, NULL), SQLITE_OK);
}

static void _drain_app_jobs(edge_app_mgr_t *mgr, uv_loop_t *loop) {
    while (edge_app_mgr_is_busy(mgr)) uv_run(loop, UV_RUN_ONCE);
}

static char *_upload_body(const char *name, const char *manifest, const char *payload_hex,
                         const char *idempotency_key) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "name", name);
    if (manifest) cJSON_AddStringToObject(root, "manifest", manifest);
    if (payload_hex) cJSON_AddStringToObject(root, "payload_hex", payload_hex);
    if (idempotency_key) cJSON_AddStringToObject(root, "idempotency_key", idempotency_key);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return body;
}

static char *_upgrade_manifest(const char *version, const char *read_scopes) {
    char *buf = malloc(1024);
    if (!buf) return NULL;
    snprintf(buf, 1024,
             "{\"abi\":1,\"id\":\"voltage-guard\",\"version\":\"%s\",\"language\":\"c\","
             "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
             "\"limits\":{\"heapKb\":256,\"cpuMsPerSec\":50},"
             "\"capabilities\":{\"tags\":{\"read\":%s,\"write\":[]},\"log\":true}}",
             version, read_scopes);
    return buf;
}

static char *_upgrade_body(const char *manifest, const char *payload_hex,
                           const char *idempotency_key) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "manifest", manifest);
    if (payload_hex) cJSON_AddStringToObject(root, "payload_hex", payload_hex);
    if (idempotency_key) cJSON_AddStringToObject(root, "idempotency_key", idempotency_key);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return body;
}

static const uint8_t kRestTestSeed[32] = {
    11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
    27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42};

static void rest_test_enable_package_key(void) {
    EVP_PKEY *key =
        EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kRestTestSeed, sizeof(kRestTestSeed));
    assert_non_null(key);
    uint8_t pub[32];
    size_t pub_len = sizeof(pub);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, pub, &pub_len), 1);
    EVP_PKEY_free(key);
    char *pubhex = hex_of_bytes(pub, sizeof(pub));
    assert_non_null(pubhex);
    setenv("EDGEC_PACKAGE_PUBKEY", pubhex, 1);
    free(pubhex);
    (void)iems_target_config_load(0, NULL, NULL, 0);
}

static void rest_test_disable_package_key(void) {
    unsetenv("EDGEC_PACKAGE_PUBKEY");
    (void)iems_target_config_load(0, NULL, NULL, 0);
}

static char *_signed_package_hex(const char *manifest, const uint8_t *wasm, size_t wasm_len) {
    void *pkg = NULL;
    size_t pkg_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(manifest, wasm, wasm_len, kRestTestSeed, &pkg, &pkg_len,
                                     reason, sizeof(reason)),
                     0);
    char *hex = hex_of_bytes(pkg, pkg_len);
    free(pkg);
    assert_non_null(hex);
    return hex;
}

static char *_package_body(const char *app_id, const char *package_hex, const char *idem) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    if (app_id) cJSON_AddStringToObject(root, "app_id", app_id);
    cJSON_AddStringToObject(root, "package_hex", package_hex);
    if (idem) cJSON_AddStringToObject(root, "idempotency_key", idem);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return body;
}

static void test_rest_apps_api_endpoints(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    size_t app_mgr_size = edge_app_mgr_storage_size();
    void *app_mgr_mem = malloc(app_mgr_size);
    edge_app_repo_t app_repo = app_repo_sqlite(db);
    edge_app_mgr_t *app_mgr = edge_app_mgr_create_with_repo_in(app_mgr_mem, app_mgr_size, loop,
                                                              &app_repo, NULL);
    assert_non_null(app_mgr);
    edge_app_mgr_set_apps_dir(app_mgr, TEST_APPS_DIR);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    arbiter_t *arb = (arbiter_t *)0x1234;

    service_t *svc = service_new(loop, hub, arb, NULL, NULL);
    assert_non_null(svc);
    rest_test_enable_package_key();
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, app_mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    // 1. Legacy upload is closed by default: 410 points the caller at the signed package endpoint.
    const char *legacy_upload_body = "{\"name\":\"voltage_guard\",\"payload_hex\":\"0061736d01000000\"}";
    int status = 0;
    char *resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps/upload", legacy_upload_body, &status);
    assert_non_null(resp);
    assert_int_equal(status, 410);
    assert_non_null(strstr(resp, "/api/v1/apps/package"));
    free(resp);

    // Enabled explicitly for migration, the unsigned upload is still rejected.
    g_legacy_state.legacy_upload = true;
    unlink(TEST_APPS_DIR "/voltage-guard/app.wasm");
    char *body = _upload_body("voltage-guard", valid_manifest, "0061736d01000000", NULL);
    assert_non_null(body);
    resp = dispatch_legacy(svc, "POST", "/api/v1/apps/upload", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "signed_package_required"));
    free(resp);
    assert_int_not_equal(access(TEST_APPS_DIR "/voltage-guard/app.wasm", F_OK), 0);

    // 1a. Unsigned install and upgrade endpoints return 4xx and never call install_app.
    body = _upload_body("voltage-guard", valid_manifest, "0061736d01000000", NULL);
    assert_non_null(body);
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps", body, &status);
    free(body);
    assert_non_null(resp);
    assert_int_equal(status, 400);
    assert_non_null(strstr(resp, "signed_package_required"));
    free(resp);

    body = _upgrade_body(valid_manifest, "0061736d01000000", NULL);
    assert_non_null(body);
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps/upgrade", body, &status);
    free(body);
    assert_non_null(resp);
    assert_int_equal(status, 400);
    assert_non_null(strstr(resp, "signed_package_required"));
    free(resp);

    // 1b. Signed .eapp install is the single accepted path.
    static const uint8_t wasm[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    char *pkg_hex = _signed_package_hex(valid_manifest, wasm, sizeof(wasm));
    body = _package_body(NULL, pkg_hex, "rest-pkg-install-1");
    free(pkg_hex);
    assert_non_null(body);
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps", body, &status);
    free(body);
    assert_non_null(resp);
    assert_int_equal(status, 200);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(app_mgr, loop);
    assert_int_equal(access(TEST_APPS_DIR "/voltage-guard/app.wasm", F_OK), 0);

    // 2. Test GET /api/v1/apps/list
    resp = rest_dispatch(svc, "GET", "/api/v1/apps/list", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "voltage-guard"));
    assert_non_null(strstr(resp, "\"abi\":"));
    assert_non_null(strstr(resp, "\"capabilities\":"));
    assert_non_null(strstr(resp, "\"health\":"));
    assert_non_null(strstr(resp, "\"data_dir_usage_bytes\":"));
    assert_non_null(strstr(resp, "\"restart_count\":"));
    free(resp);

    // 3. Test POST /api/v1/apps/stop
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/stop", "{\"app_id\":\"voltage-guard\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    _drain_app_jobs(app_mgr, loop);

    // Verify stopped state
    app_manifest_t m;
    int rc = edge_app_mgr_get_app(app_mgr, "voltage-guard", &m);
    assert_int_equal(rc, 0);
    assert_int_equal(m.state, APP_STATE_STOPPED);

    // 4. Test POST /api/v1/apps/start
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/start", "{\"app_id\":\"voltage-guard\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    _drain_app_jobs(app_mgr, loop);

    // Verify running state
    rc = edge_app_mgr_get_app(app_mgr, "voltage-guard", &m);
    assert_int_equal(rc, 0);
    assert_int_equal(m.state, APP_STATE_RUNNING);

    // 4b. An unregistered app id must be rejected at the boundary, not queued
    // as a job that fails after REST already answered ok.
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/start", "{\"app_id\":\"ghost\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"error\""));
    assert_non_null(strstr(resp, "not_found"));
    free(resp);
    assert_int_equal(edge_app_mgr_is_busy(app_mgr), 0);

    // 5. Grant admin API: approve, list, revoke, then revoke again fails.
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grant",
                         "{\"app_id\":\"voltage-guard\",\"capability\":\"tags.read\","
                         "\"scope\":\"[\\\"U_A\\\"]\",\"sensitivity_max\":1,"
                         "\"purpose\":\"display\",\"actor\":\"admin\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grants", "{\"app_id\":\"voltage-guard\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "tags.read"));
    assert_non_null(strstr(resp, "U_A"));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grants", "{}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "tags.read"));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/revoke_grant",
                         "{\"app_id\":\"voltage-guard\",\"capability\":\"tags.read\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    // Revocation is idempotent: the second call succeeds and keeps the first timestamp.
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/revoke_grant",
                         "{\"app_id\":\"voltage-guard\",\"capability\":\"tags.read\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    // Sensitive grants need a purpose; the REST path must surface the rejection.
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grant",
                         "{\"app_id\":\"voltage-guard\",\"capability\":\"tags.read\","
                         "\"scope\":\"[\\\"U_A\\\"]\",\"sensitivity_max\":2}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "grant_rejected"));
    free(resp);

    // 6. Upgrade: grants inherit or go pending, and downgrades are rejected.
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grant",
                         "{\"app_id\":\"voltage-guard\",\"capability\":\"tags.read\","
                         "\"scope\":\"[\\\"U_A\\\"]\",\"purpose\":\"display\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    char *manifest_up = _upgrade_manifest("1.1.0", "[\"U_A\"]");
    pkg_hex = _signed_package_hex(manifest_up, wasm, sizeof(wasm));
    char *upgrade_up = _package_body("voltage-guard", pkg_hex, NULL);
    free(pkg_hex);
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps/upgrade", upgrade_up, &status);
    assert_non_null(resp);
    assert_int_equal(status, 200);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    free(upgrade_up);
    free(manifest_up);
    _drain_app_jobs(app_mgr, loop);

    rc = edge_app_mgr_get_app(app_mgr, "voltage-guard", &m);
    assert_int_equal(rc, 0);
    assert_string_equal(m.version, "1.1.0");

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grants", "{\"app_id\":\"voltage-guard\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"state\":1"));
    free(resp);

    manifest_up = _upgrade_manifest("1.2.0", "[\"U_A\",\"U_B\"]");
    pkg_hex = _signed_package_hex(manifest_up, wasm, sizeof(wasm));
    upgrade_up = _package_body("voltage-guard", pkg_hex, NULL);
    free(pkg_hex);
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps/upgrade", upgrade_up, &status);
    assert_non_null(resp);
    assert_int_equal(status, 200);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    free(upgrade_up);
    free(manifest_up);
    _drain_app_jobs(app_mgr, loop);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grants", "{\"app_id\":\"voltage-guard\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"state\":1"));
    free(resp);

    /* A downgrade is accepted for execution and rejected by the worker; the
     * registry stays on 1.2.0. */
    manifest_up = _upgrade_manifest("1.1.0", "[\"U_A\"]");
    pkg_hex = _signed_package_hex(manifest_up, wasm, sizeof(wasm));
    upgrade_up = _package_body("voltage-guard", pkg_hex, NULL);
    free(pkg_hex);
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps/upgrade", upgrade_up, &status);
    assert_non_null(resp);
    /* Upgrade is synchronous and transactional now: a rejected downgrade is
     * reported to the caller instead of failing after an accepted queue. */
    assert_non_null(strstr(resp, "\"status\":\"error\""));
    assert_int_equal(status, 400);
    free(resp);
    free(upgrade_up);
    free(manifest_up);
    _drain_app_jobs(app_mgr, loop);

    rc = edge_app_mgr_get_app(app_mgr, "voltage-guard", &m);
    assert_int_equal(rc, 0);
    assert_string_equal(m.version, "1.2.0");

    // 7. Task ledger: submit, replay, status, finish, terminal rejection.
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task",
                         "{\"kind\":\"install\",\"idempotency_key\":\"rest-task-1\"}");
    assert_non_null(resp);
    cJSON *task_root = cJSON_Parse(resp);
    assert_non_null(task_root);
    cJSON *task_item = cJSON_GetObjectItem(task_root, "task");
    cJSON *task_id_item = cJSON_GetObjectItem(task_item, "id");
    assert_true(cJSON_IsString(task_id_item));
    char task_id[64];
    snprintf(task_id, sizeof(task_id), "%s", task_id_item->valuestring);
    cJSON_Delete(task_root);
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task",
                         "{\"kind\":\"install\",\"idempotency_key\":\"rest-task-1\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"replayed\":true"));
    assert_non_null(strstr(resp, task_id));
    free(resp);

    char task_status_body[128];
    snprintf(task_status_body, sizeof(task_status_body), "{\"id\":\"%s\"}", task_id);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task/status", task_status_body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"state\":\"pending\""));
    free(resp);

    char task_finish_body[192];
    snprintf(task_finish_body, sizeof(task_finish_body),
             "{\"id\":\"%s\",\"state\":\"succeeded\",\"result_json\":\"{}\"}", task_id);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task/finish", task_finish_body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task/status", task_status_body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"state\":\"succeeded\""));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task/finish", task_finish_body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "task_update_rejected"));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task",
                         "{\"kind\":\"purge\",\"idempotency_key\":\"bad\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "task_rejected"));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task/purge", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    // 8. Registry status and snapshot publication.
    setenv("EDGEC_REGISTRY_DIR", "test_rest_registry", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    resp = rest_dispatch(svc, "GET", "/api/v1/apps/status", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"generation\""));
    assert_non_null(strstr(resp, "\"converged\":null"));
    assert_non_null(strstr(resp, "no_consumers"));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/snapshot", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    assert_non_null(strstr(resp, "gen-"));
    free(resp);
    unsetenv("EDGEC_REGISTRY_DIR");
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(system("rm -rf test_rest_registry"), 0);

    // 9. Consumer heartbeats drive the convergence verdict.
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/consumers/heartbeat",
                         "{\"name\":\"appctl\",\"applied_generation\":0}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    resp = rest_dispatch(svc, "GET", "/api/v1/apps/status", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"name\":\"appctl\""));
    assert_non_null(strstr(resp, "\"converged\":false"));
    free(resp);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/consumers/heartbeat",
                         "{\"name\":\"appctl\",\"applied_generation\":999999}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    resp = rest_dispatch(svc, "GET", "/api/v1/apps/status", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"converged\":true"));
    free(resp);

    rest_test_disable_package_key();
    service_delete(svc);
    edge_app_mgr_destroy(app_mgr);
    free(app_mgr_mem);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

static const char *return_denied_shadow(void *ctx, const char *endpoint) {
    (void)ctx;
    (void)endpoint;
    return "denied_shadow";
}

static const char *allow_control_write(void *ctx, const char *endpoint) {
    (void)ctx;
    (void)endpoint;
    return NULL;
}

static void test_rest_control_write_gate(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    rest_control_port_t control;
    memset(&control, 0, sizeof(control));
    service_set_control_port(svc, &control);

    const char *body =
        "{\"bus_id\":0,\"protocol\":\"ModbusRTU\",\"slave_id\":1,\"control_desc_hex\":\"01\"}";

    /* No denial callback: fail closed with the same error shape as writes. */
    g_edge_api_control_calls = 0;
    int status = 0;
    char *resp = rest_dispatch_ex(svc, "POST", "/api/v1/control", body, &status);
    assert_non_null(resp);
    assert_int_equal(status, 403);
    assert_non_null(strstr(resp, "\"status\":\"error\""));
    assert_non_null(strstr(resp, "\"reason\":\"write_disabled\""));
    assert_int_equal(g_edge_api_control_calls, 0);
    free(resp);

    /* Product policy denial (shadow mode): rejected, driver never invoked. */
    control.control_write_denial = return_denied_shadow;
    g_edge_api_control_calls = 0;
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/control", body, &status);
    assert_non_null(resp);
    assert_int_equal(status, 403);
    assert_non_null(strstr(resp, "\"status\":\"error\""));
    assert_non_null(strstr(resp, "\"reason\":\"denied_shadow\""));
    assert_int_equal(g_edge_api_control_calls, 0);
    free(resp);

    /* Allowed policy still reaches edge_api_control (no regression). */
    control.control_write_denial = allow_control_write;
    g_edge_api_control_calls = 0;
    resp = rest_dispatch(svc, "POST", "/api/v1/control", body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "control_rejected"));
    assert_int_equal(g_edge_api_control_calls, 1);
    free(resp);

    service_delete(svc);
    free(hub);
}

static void test_raw_wasm_and_legacy_abi_rejected(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_reject.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    edge_app_repo_t repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, loop, &repo, NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, TEST_APPS_DIR);

    static stream_engine_storage_t engine_storage;
    stream_engine_t *engine = stream_engine_create_in(&engine_storage, NULL, (edge_loop_t *)loop, NULL, NULL);
    assert_non_null(engine);

    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, mgr, engine, db, NULL);

    const unsigned char wasm[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    char raw_id[64];
    char legacy_id[64];
    snprintf(raw_id, sizeof(raw_id), "raw-wasm-%d", (int)getpid());
    snprintf(legacy_id, sizeof(legacy_id), "legacy-abi-%d", (int)getpid());

    // Raw wasm (no manifest) is rejected before any file write or stage attach.
    assert_int_equal(control.install_app(control.ctx, NULL, raw_id, 1001, "on_event", wasm,
                                         sizeof(wasm), NULL),
                     -1);

    // A manifest without abi=1 is rejected for the same reason.
    char legacy_manifest[512];
    snprintf(legacy_manifest, sizeof(legacy_manifest),
             "{\"id\":\"%s\",\"version\":\"1.0.0\",\"language\":\"c\","
             "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
             "\"limits\":{\"heapKb\":1,\"cpuMsPerSec\":1}}",
             legacy_id);
    assert_int_equal(control.install_app(control.ctx, legacy_manifest, legacy_id, 1001, "on_event",
                                         wasm, sizeof(wasm), NULL),
                     -1);

    char path[256];
    snprintf(path, sizeof(path), TEST_APPS_DIR "/%s/app.wasm", raw_id);
    assert_int_not_equal(access(path, F_OK), 0);
    snprintf(path, sizeof(path), TEST_APPS_DIR "/%s/app.wasm", legacy_id);
    assert_int_not_equal(access(path, F_OK), 0);

    app_manifest_t m;
    assert_int_equal(edge_app_mgr_get_app(mgr, raw_id, &m), -1);
    assert_int_equal(edge_app_mgr_get_app(mgr, legacy_id, &m), -1);

    char *topology = stream_engine_dump_json(engine);
    assert_non_null(topology);
    assert_null(strstr(topology, raw_id));
    assert_null(strstr(topology, legacy_id));
    free(topology);

    stream_engine_destroy(engine);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    sqlite_svc_destroy(db);
    unlink(db_path);
}

static char *_secret_body(const char *app_id, const char *name, const char *hex) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "app_id", app_id);
    if (name) cJSON_AddStringToObject(root, "name", name);
    if (hex) cJSON_AddStringToObject(root, "value", hex);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return body;
}

static void test_rest_apps_secret_admin(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_secret.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    arbiter_t *arb = (arbiter_t *)0x1234;
    service_t *svc = service_new(loop, hub, arb, NULL, NULL);
    assert_non_null(svc);

    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, NULL, NULL, db, NULL);
    service_set_control_port(svc, &control);

    // Set and overwrite the same name: both are writes, neither returns the value.
    char *body = _secret_body("app.demo", "apiKey", "00ff10");
    assert_non_null(body);
    char *resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    body = _secret_body("app.demo", "apiKey", "a1b2c3");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    body = _secret_body("app.demo", "second", "01");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    // List returns names only, never values.
    body = _secret_body("app.demo", NULL, NULL);
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret/list", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "apiKey"));
    assert_non_null(strstr(resp, "second"));
    assert_null(strstr(resp, "00ff10"));
    assert_null(strstr(resp, "a1b2c3"));
    free(resp);

    // There is no admin read-back endpoint.
    resp = rest_dispatch(svc, "GET", "/api/v1/apps/secret/list", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "not_found"));
    free(resp);

    // Over 4 KB is refused.
    size_t hex_len = 4097 * 2;
    char *oversize = malloc(hex_len + 1);
    assert_non_null(oversize);
    memset(oversize, 'a', hex_len);
    oversize[hex_len] = '\0';
    body = _secret_body("app.demo", "tooBig", oversize);
    free(oversize);
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "too_large"));
    free(resp);

    // Odd-length and non-hex payloads are rejected.
    body = _secret_body("app.demo", "bad", "abc");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "invalid_payload"));
    free(resp);

    body = _secret_body("app.demo", "bad", "zz");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "invalid_payload"));
    free(resp);

    // Delete one name, then confirm only the other remains.
    body = _secret_body("app.demo", "apiKey", NULL);
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret/delete", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    body = _secret_body("app.demo", NULL, NULL);
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret/list", body);
    free(body);
    assert_non_null(resp);
    assert_null(strstr(resp, "apiKey"));
    assert_non_null(strstr(resp, "second"));
    free(resp);

    service_delete(svc);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

static char *_manifest_for(const char *id, const char *version) {
    char *buf = malloc(1024);
    if (!buf) return NULL;
    snprintf(buf, 1024,
             "{\"abi\":1,\"id\":\"%s\",\"version\":\"%s\",\"language\":\"c\","
             "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
             "\"limits\":{\"heapKb\":256,\"cpuMsPerSec\":50},"
             "\"capabilities\":{\"tags\":{\"read\":[\"U_A\"],\"write\":[]},\"log\":true}}",
             id, version);
    return buf;
}

static int _read_bytes(const char *path, unsigned char *out, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t len = fread(out, 1, cap, f);
    fclose(f);
    return (int)len;
}

static void test_rest_apps_upgrade_swap_rollback(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_lifecycle.db";
    const char *wasm_path = TEST_APPS_DIR "/swap-app/app.wasm";
    unlink(db_path);
    unlink(wasm_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    edge_app_repo_t app_repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, loop, &app_repo,
                                                           NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, TEST_APPS_DIR);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    rest_test_enable_package_key();
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    const unsigned char bytes_a[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00,
                                     0x00, 0x00, 0x00, 0x01, 'A'};
    const unsigned char bytes_b[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00,
                                     0x00, 0x00, 0x00, 0x01, 'B'};
    const unsigned char bytes_c[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00,
                                     0x00, 0x00, 0x00, 0x01, 'C'};
    unsigned char got[16];

    char *manifest_v1 = _manifest_for("swap-app", "1.0.0");
    assert_non_null(manifest_v1);
    char *pkg_hex = _signed_package_hex(manifest_v1, bytes_a, sizeof(bytes_a));
    char *body = _package_body(NULL, pkg_hex, "install-key-1");
    free(pkg_hex);
    assert_non_null(body);
    char *resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(_read_bytes(wasm_path, got, sizeof(got)), (int)sizeof(bytes_a));
    assert_memory_equal(got, bytes_a, sizeof(bytes_a));

    char *manifest_v2 = _manifest_for("swap-app", "1.1.0");
    pkg_hex = _signed_package_hex(manifest_v2, bytes_b, sizeof(bytes_b));
    body = _package_body("swap-app", pkg_hex, "upgrade-key-1");
    free(pkg_hex);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/swap-app/upgrade", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);

    assert_int_equal(_read_bytes(wasm_path, got, sizeof(got)), (int)sizeof(bytes_b));
    assert_memory_equal(got, bytes_b, sizeof(bytes_b));
    app_manifest_t m;
    assert_int_equal(edge_app_mgr_get_app(mgr, "swap-app", &m), 0);
    assert_string_equal(m.version, "1.1.0");
    assert_string_equal(m.prev_version, "1.0.0");

    /* Replaying the key must not execute the 1.2.0 upgrade again. */
    char *manifest_v3 = _manifest_for("swap-app", "1.2.0");
    pkg_hex = _signed_package_hex(manifest_v3, bytes_c, sizeof(bytes_c));
    body = _package_body("swap-app", pkg_hex, "upgrade-key-1");
    free(pkg_hex);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/swap-app/upgrade", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(edge_app_mgr_get_app(mgr, "swap-app", &m), 0);
    assert_string_equal(m.version, "1.1.0");
    assert_int_equal(_read_bytes(wasm_path, got, sizeof(got)), (int)sizeof(bytes_b));
    assert_memory_equal(got, bytes_b, sizeof(bytes_b));

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/rollback", "{\"app_id\":\"swap-app\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(_read_bytes(wasm_path, got, sizeof(got)), (int)sizeof(bytes_a));
    assert_memory_equal(got, bytes_a, sizeof(bytes_a));
    assert_int_equal(edge_app_mgr_get_app(mgr, "swap-app", &m), 0);
    assert_string_equal(m.version, "1.0.0");
    assert_string_equal(m.prev_version, "");

    /* A task that already failed replays as a failure without rerunning. */
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task",
                         "{\"kind\":\"install\",\"idempotency_key\":\"install-fail-1\"}");
    assert_non_null(resp);
    cJSON *task_root = cJSON_Parse(resp);
    assert_non_null(task_root);
    cJSON *task_id_item = cJSON_GetObjectItem(cJSON_GetObjectItem(task_root, "task"), "id");
    assert_true(cJSON_IsString(task_id_item));
    char failed_task_id[64];
    snprintf(failed_task_id, sizeof(failed_task_id), "%s", task_id_item->valuestring);
    cJSON_Delete(task_root);
    free(resp);

    char finish_body[192];
    snprintf(finish_body, sizeof(finish_body),
             "{\"id\":\"%s\",\"state\":\"failed\",\"result_json\":\"boom\"}", failed_task_id);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/task/finish", finish_body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    pkg_hex = _signed_package_hex(manifest_v1, bytes_a, sizeof(bytes_a));
    body = _package_body(NULL, pkg_hex, "install-fail-1");
    free(pkg_hex);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "package_rejected"));
    free(resp);
    assert_int_equal(edge_app_mgr_get_app(mgr, "swap-app", &m), 0);
    assert_string_equal(m.version, "1.0.0");

    free(manifest_v1);
    free(manifest_v2);
    free(manifest_v3);
    unlink(wasm_path);
    rest_test_disable_package_key();
    service_delete(svc);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

typedef struct {
    uint8_t data[16];
    size_t len;
    char key[32];
    char app_id[64];
    int calls;
    int upgrade_calls;
    int rollback_calls;
} package_capture_t;

static int _capture_install_package(void *ctx, const uint8_t *data, size_t len, const char *key,
                                    const uint8_t expected_pubkey[32]) {
    package_capture_t *capture = (package_capture_t *)ctx;
    (void)expected_pubkey;
    capture->calls++;
    capture->len = len;
    if (len <= sizeof(capture->data)) memcpy(capture->data, data, len);
    snprintf(capture->key, sizeof(capture->key), "%s", key ? key : "");
    return 0;
}

static int _capture_upgrade_package(void *ctx, const char *app_id, const uint8_t *data,
                                    size_t len, const char *key) {
    package_capture_t *capture = (package_capture_t *)ctx;
    capture->upgrade_calls++;
    capture->len = len;
    if (len <= sizeof(capture->data)) memcpy(capture->data, data, len);
    snprintf(capture->key, sizeof(capture->key), "%s", key ? key : "");
    snprintf(capture->app_id, sizeof(capture->app_id), "%s", app_id ? app_id : "");
    return 0;
}

static int _capture_rollback_app(void *ctx, const char *app_id) {
    package_capture_t *capture = (package_capture_t *)ctx;
    capture->rollback_calls++;
    snprintf(capture->app_id, sizeof(capture->app_id), "%s", app_id ? app_id : "");
    return 0;
}

static void test_rest_apps_package(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    datahub_t *hub = calloc(1, sizeof(datahub_t));
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);

    package_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    rest_control_port_t control;
    memset(&control, 0, sizeof(control));
    control.ctx = &capture;
    control.install_package = _capture_install_package;
    control.upgrade_package = _capture_upgrade_package;
    control.rollback_app = _capture_rollback_app;
    service_set_control_port(svc, &control);

    char *resp = rest_dispatch(svc, "POST", "/api/v1/apps/package",
                               "{\"package_hex\":\"45444745\",\"idempotency_key\":\"req-7\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    assert_int_equal(capture.calls, 1);
    assert_int_equal(capture.len, 4);
    assert_memory_equal(capture.data, "EDGE", 4);
    assert_string_equal(capture.key, "req-7");

    /* Canonical per-app upgrade/rollback routes used by the App Store UI. */
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/swap-app/upgrade",
                         "{\"package_hex\":\"45444745\",\"idempotency_key\":\"req-8\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    assert_int_equal(capture.upgrade_calls, 1);
    assert_int_equal(capture.len, 4);
    assert_memory_equal(capture.data, "EDGE", 4);
    assert_string_equal(capture.key, "req-8");
    assert_string_equal(capture.app_id, "swap-app");

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/swap-app/rollback", "{}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    assert_int_equal(capture.rollback_calls, 1);
    assert_string_equal(capture.app_id, "swap-app");

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", "{\"package_hex\":\"zz\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "invalid_payload"));
    free(resp);
    assert_int_equal(capture.calls, 1);

    rest_control_port_t empty;
    memset(&empty, 0, sizeof(empty));
    service_set_control_port(svc, &empty);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", "{\"package_hex\":\"4544\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "app_manager_unavailable"));
    free(resp);

    /* A request-supplied trust anchor is rejected before any install/upgrade
     * callback runs: only the process keyring may authorize a signer. */
    service_set_control_port(svc, &control);
    const char *pubhex =
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
    const uint8_t signed_wasm[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    char *signed_hex = _signed_package_hex(valid_manifest, signed_wasm, sizeof(signed_wasm));
    int status = 0;
    const char *routes[] = {"/api/v1/apps", "/api/v1/apps/package",
                            "/api/v1/apps/swap-app/upgrade"};
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        cJSON *body = cJSON_CreateObject();
        assert_non_null(body);
        if (i == 2) cJSON_AddStringToObject(body, "app_id", "swap-app");
        cJSON_AddStringToObject(body, "package_hex", signed_hex);
        cJSON_AddStringToObject(body, "pubkey_hex", pubhex);
        char *body_json = cJSON_PrintUnformatted(body);
        cJSON_Delete(body);
        assert_non_null(body_json);
        int calls_before = capture.calls;
        int upgrades_before = capture.upgrade_calls;
        status = 0;
        resp = rest_dispatch_ex(svc, "POST", routes[i], body_json, &status);
        free(body_json);
        assert_non_null(resp);
        assert_int_equal(status, 400);
        assert_non_null(strstr(resp, "pubkey_override_rejected"));
        free(resp);
        assert_int_equal(capture.calls, calls_before);
        assert_int_equal(capture.upgrade_calls, upgrades_before);
    }
    cJSON *key_id_req = cJSON_CreateObject();
    assert_non_null(key_id_req);
    cJSON_AddStringToObject(key_id_req, "package_hex", signed_hex);
    cJSON_AddStringToObject(key_id_req, "key_id", "acme");
    char *key_id_body = cJSON_PrintUnformatted(key_id_req);
    cJSON_Delete(key_id_req);
    assert_non_null(key_id_body);
    int calls_before = capture.calls;
    status = 0;
    resp = rest_dispatch_ex(svc, "POST", "/api/v1/apps/package", key_id_body, &status);
    free(key_id_body);
    assert_non_null(resp);
    assert_int_equal(status, 400);
    assert_non_null(strstr(resp, "key_id_not_supported"));
    free(resp);
    assert_int_equal(capture.calls, calls_before);
    free(signed_hex);

    service_delete(svc);
    free(hub);
}

static void test_rest_apps_package_key_env(void **state) {
    (void)state;
    iems_control_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    rest_control_port_t port;
    memset(&port, 0, sizeof(port));

    setenv("EDGEC_PACKAGE_PUBKEY",
           "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    iems_control_port_init(&port, &ctx, NULL, NULL, NULL, NULL);
    assert_int_equal(ctx.package_key_count, 1);
    assert_string_equal(ctx.package_keys[0].publisher_id, "local");
    assert_int_equal(ctx.package_keys[0].public_key[0], 0x00);
    assert_int_equal(ctx.package_keys[0].public_key[15], 0x0f);
    assert_int_equal(ctx.package_keys[0].public_key[31], 0x1f);

    unsetenv("EDGEC_PACKAGE_PUBKEY");
    (void)iems_target_config_load(0, NULL, NULL, 0);
    iems_control_port_init(&port, &ctx, NULL, NULL, NULL, NULL);
    assert_int_equal(ctx.package_key_count, 0);
}

static void test_rest_apps_package_key_file(void **state) {
    (void)state;
    char path[] = "/tmp/edgeos_pub_XXXXXX";
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    const char *hex =
        "1f1e1d1c1b1a191817161514131211100f0e0d0c0b0a09080706050403020100\n";
    assert_int_equal(write(fd, hex, strlen(hex)), (ssize_t)strlen(hex));
    close(fd);

    iems_control_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    rest_control_port_t port;
    memset(&port, 0, sizeof(port));
    unsetenv("EDGEC_PACKAGE_PUBKEY");
    (void)iems_target_config_load(0, NULL, NULL, 0);
    setenv("EDGEC_PACKAGE_PUBKEY_FILE", path, 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    iems_control_port_init(&port, &ctx, NULL, NULL, NULL, NULL);
    assert_int_equal(ctx.package_key_count, 1);
    assert_int_equal(ctx.package_keys[0].public_key[0], 0x1f);
    assert_int_equal(ctx.package_keys[0].public_key[31], 0x00);

    unsetenv("EDGEC_PACKAGE_PUBKEY_FILE");
    (void)iems_target_config_load(0, NULL, NULL, 0);
    unlink(path);
}

static const char *points_manifest =
    "{\"abi\":1,\"id\":\"points-app\",\"version\":\"1.0.0\",\"language\":\"c\","
    "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
    "\"limits\":{\"heapKb\":1,\"cpuMsPerSec\":1},"
    "\"capabilities\":{\"points\":{\"publish\":[\"app.points-app.sag_count\"],"
    "\"reason\":\"own points\"}},"
    "\"contributes\":{\"telemetry\":{\"points\":[{\"name\":\"sag_count\","
    "\"type\":\"number\",\"unit\":\"count\",\"contractVersion\":1}]}}}";

static void test_rest_apps_contributed_points(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_points.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    size_t app_mgr_size = edge_app_mgr_storage_size();
    void *app_mgr_mem = malloc(app_mgr_size);
    edge_app_repo_t app_repo = app_repo_sqlite(db);
    edge_app_mgr_t *app_mgr = edge_app_mgr_create_with_repo_in(app_mgr_mem, app_mgr_size, loop,
                                                              &app_repo, NULL);
    assert_non_null(app_mgr);
    edge_app_mgr_set_apps_dir(app_mgr, TEST_APPS_DIR);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, app_mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    const uint8_t wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    int rc = control.install_app(control.ctx, points_manifest, "points-app", 0, NULL, wasm,
                                 sizeof(wasm), "pt-1");
    assert_int_equal(rc, 0);
    _drain_app_jobs(app_mgr, loop);

    app_point_row_t rows[2];
    size_t count = 0;
    char reason[160];
    assert_int_equal(
        app_points_list(db, "points-app", rows, 2, &count, reason, sizeof(reason)), 0);
    assert_int_equal(count, 1);
    assert_string_equal(rows[0].name, "sag_count");
    assert_int_equal(rows[0].slot, 0);
    assert_string_equal(rows[0].unit, "count");
    assert_int_equal(rows[0].contract_version, 1);

    char *resp = rest_dispatch(svc, "GET", "/api/v1/apps/status/points-app", "");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "sag_count"));
    assert_non_null(strstr(resp, "\"slot\":0"));
    free(resp);

    service_delete(svc);
    edge_app_mgr_destroy(app_mgr);
    free(app_mgr_mem);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

static void test_rest_apps_uninstall_purge(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_purge.db";
    const char *app_dir = TEST_APPS_DIR "/purge-app";
    unlink(db_path);
    unlink(TEST_APPS_DIR "/purge-app/app.wasm");

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    edge_app_repo_t app_repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, loop, &app_repo,
                                                           NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, TEST_APPS_DIR);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    rest_test_enable_package_key();
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    static const uint8_t payload[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00,
                                      0x00, 0x00, 0x00, 0x01, 0x41};
    char *manifest = _manifest_for("purge-app", "1.0.0");
    char *pkg_hex = _signed_package_hex(manifest, payload, sizeof(payload));
    char *body = _package_body(NULL, pkg_hex, "purge-install");
    assert_non_null(body);
    char *resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);

    body = _secret_body("purge-app", "token", "00ff10");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/secret", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    const char *grant =
        "{\"app_id\":\"purge-app\",\"capability\":\"tags.read\","
        "\"scope\":\"[\\\"U_A\\\"]\",\"purpose\":\"purge test\"}";
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/grant", grant);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    /* 33 extra grants force the PURGE loop past the old fixed 32-slot array. */
    sqlite3 *handle = (sqlite3 *)sqlite_svc_get_db_handle(db);
    assert_non_null(handle);
    for (int i = 0; i < 33; i++) {
        char sql[256];
        snprintf(sql, sizeof(sql),
                 "INSERT OR REPLACE INTO app_grant (app_id, capability, scope, granted_at) "
                 "VALUES ('purge-app', 'cap.extra.%02d', 'scope', 1);",
                 i);
        assert_int_equal(sqlite3_exec(handle, sql, NULL, NULL, NULL), SQLITE_OK);
    }

    edge_secret_sqlite_storage_t secrets_storage;
    edge_secret_store_t secrets =
        edge_secret_sqlite(db, test_device_key_path, NULL, &secrets_storage);
    char names[8][EDGE_SECRET_NAME_SIZE];
    size_t secret_count = 0;
    assert_int_equal(edge_secret_list(&secrets, "purge-app", names, 8, &secret_count),
                     EDGE_SECRET_OK);
    assert_int_equal(secret_count, 1);
    edge_authz_store_t authz = edge_authz_sqlite_store(db);
    edge_app_grant_t grants[64];
    size_t grant_count = 0;
    assert_int_equal(authz.list_grants(authz.ctx, "purge-app", grants, 64, &grant_count), 0);
    assert_int_equal(grant_count, 34);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/uninstall",
                         "{\"app_id\":\"purge-app\",\"disposition\":\"purge\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);

    app_manifest_t m;
    assert_int_equal(edge_app_mgr_get_app(mgr, "purge-app", &m), 0);
    assert_int_equal(m.state, APP_STATE_UNINSTALLED);
    secret_count = 0;
    assert_int_equal(edge_secret_list(&secrets, "purge-app", names, 8, &secret_count),
                     EDGE_SECRET_OK);
    assert_int_equal(secret_count, 0);
    grant_count = 0;
    assert_int_equal(authz.list_grants(authz.ctx, "purge-app", grants, 64, &grant_count), 0);
    assert_int_equal(grant_count, 0);
    assert_int_equal(access(app_dir, F_OK), -1);

    const char *export_path = "test_rest_apps_export.tar";
    unlink(export_path);
    body = _package_body(NULL, pkg_hex, "export-install");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    free(pkg_hex);

    char export_body[256];
    snprintf(export_body, sizeof(export_body),
             "{\"app_id\":\"purge-app\",\"disposition\":\"export\","
             "\"export_path\":\"%s\"}",
             export_path);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/uninstall", export_body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(access(export_path, F_OK), 0);
    assert_int_equal(edge_app_mgr_get_app(mgr, "purge-app", &m), 0);
    assert_int_equal(m.state, APP_STATE_UNINSTALLED);
    unlink(export_path);

    rest_test_disable_package_key();
    service_delete(svc);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    free(manifest);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

static void test_rest_apps_uninstall_data_dir(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_data.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    edge_app_repo_t app_repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, loop, &app_repo,
                                                           NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, TEST_APPS_DIR);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    rest_test_enable_package_key();
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    char root_tmpl[] = "/tmp/edgec-iems-appdata-XXXXXX";
    char *data_root = mkdtemp(root_tmpl);
    assert_non_null(data_root);
    assert_int_equal(setenv("EDGEC_APP_DATA_ROOT", data_root, 1), 0);

    static const uint8_t payload[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00,
                                      0x00, 0x00, 0x00, 0x01, 0x41};
    char *manifest = _manifest_for("data-app", "1.0.0");
    char *pkg_hex = _signed_package_hex(manifest, payload, sizeof(payload));
    char *body = _package_body(NULL, pkg_hex, "data-keep-1");
    assert_non_null(body);
    char *resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);

    char appdir[1024];
    char subdir[2048];
    char datafile[2048];
    char outside[512];
    char escape[2048];
    snprintf(appdir, sizeof(appdir), "%s/data-app", data_root);
    snprintf(subdir, sizeof(subdir), "%s/sub", appdir);
    snprintf(datafile, sizeof(datafile), "%s/sub/db.bin", appdir);
    snprintf(outside, sizeof(outside), "%s/outside.txt", data_root);
    snprintf(escape, sizeof(escape), "%s/escape", appdir);
    assert_int_equal(mkdir(appdir, 0755), 0);
    assert_int_equal(mkdir(subdir, 0755), 0);
    int fd = open(datafile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(fd >= 0);
    assert_int_equal((int)write(fd, "DATA", 4), 4);
    close(fd);
    fd = open(outside, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(fd >= 0);
    assert_int_equal((int)write(fd, "KEEP", 4), 4);
    close(fd);
    assert_int_equal(symlink("../outside.txt", escape), 0);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/uninstall",
                         "{\"app_id\":\"data-app\",\"disposition\":\"keep\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(access(datafile, F_OK), 0);
    assert_int_equal(access(outside, F_OK), 0);

    body = _package_body(NULL, pkg_hex, "data-keep-2");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    free(pkg_hex);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/uninstall",
                         "{\"app_id\":\"data-app\",\"disposition\":\"purge\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(access(appdir, F_OK), -1);
    assert_int_equal(access(outside, F_OK), 0);

    char cleanup[600];
    snprintf(cleanup, sizeof(cleanup), "rm -rf %s", data_root);
    assert_int_equal(system(cleanup), 0);
    unsetenv("EDGEC_APP_DATA_ROOT");
    rest_test_disable_package_key();
    service_delete(svc);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    free(manifest);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

static void test_rest_apps_install_requires_trusted_clock(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_clock.db";
    unlink(db_path);
    unlink(TEST_APPS_DIR "/clock-app/app.wasm");

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _force_untrusted_clock(db);

    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    edge_app_repo_t app_repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, loop, &app_repo,
                                                           NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, TEST_APPS_DIR);
    datahub_t *hub = calloc(1, sizeof(datahub_t));
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    rest_test_enable_package_key();
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    static const uint8_t payload[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00,
                                      0x00, 0x00, 0x00, 0x01, 0x41};
    char *manifest = _manifest_for("clock-app", "1.0.0");
    char *pkg_hex = _signed_package_hex(manifest, payload, sizeof(payload));
    char *body = _package_body(NULL, pkg_hex, "clock-key-1");
    assert_non_null(body);
    char *resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"error\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    app_manifest_t m;
    assert_int_not_equal(edge_app_mgr_get_app(mgr, "clock-app", &m), 0);
    assert_int_not_equal(access(TEST_APPS_DIR "/clock-app/app.wasm", F_OK), 0);

    _clear_untrusted_clock(db);
    _trust_clock(db);
    body = _package_body(NULL, pkg_hex, "clock-key-2");
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(edge_app_mgr_get_app(mgr, "clock-app", &m), 0);
    free(pkg_hex);

    const char *storage_manifest =
        "{\"abi\":1,\"id\":\"storage-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":64,\"storageKb\":64,\"cpuMsPerSec\":50},"
        "\"capabilities\":{\"tags\":{\"read\":[\"U_A\"],\"write\":[]},\"log\":true}}";
    pkg_hex = _signed_package_hex(storage_manifest, payload, sizeof(payload));
    body = _package_body(NULL, pkg_hex, "clock-key-3");
    free(pkg_hex);
    assert_non_null(body);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(edge_app_mgr_get_app(mgr, "storage-app", &m), 0);

    rest_test_disable_package_key();
    service_delete(svc);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    free(manifest);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

/* rest_control_port_t.inventory_ctx is the owner for inventory/telemetry
 * readers; it must win over ctx and fall back to ctx when NULL. */
static void *g_last_devices_ctx;
static void *g_last_points_ctx;

static char *inventory_probe_devices(void *ctx) {
    g_last_devices_ctx = ctx;
    return strdup("[]");
}

static char *inventory_probe_points(void *ctx, const char *handles_csv) {
    (void)handles_csv;
    g_last_points_ctx = ctx;
    return strdup("{\"items\":[]}");
}

static void test_rest_server_state_isolation(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    uv_update_time(loop);
    uint64_t now = uv_now(loop);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);

    rest_server_state_t a;
    rest_server_state_t b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.legacy_upload = true;
    a.process_start_ms = now > 5000 ? now - 5000 : (uint64_t)1;
    a.last_raw_rx[0] = 0xAB;
    a.last_raw_rx[1] = 0xCD;
    a.last_raw_rx_len = 2;

    int status = 0;
    char *resp = rest_dispatch_with_state(svc, &a, "POST", "/api/v1/apps/upload", "{}", &status);
    assert_non_null(resp);
    assert_null(strstr(resp, "legacy_upload_disabled"));
    assert_non_null(strstr(resp, "signed_package_required"));
    assert_int_equal(status, 410);
    free(resp);

    resp = rest_dispatch_with_state(svc, &b, "POST", "/api/v1/apps/upload", "{}", &status);
    assert_non_null(resp);
    assert_int_equal(status, 410);
    assert_non_null(strstr(resp, "legacy_upload_disabled"));
    free(resp);

    resp = rest_dispatch_with_state(svc, &a, "GET", "/api/v1/io/raw/latest", "", &status);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"payload\":\"ABCD\""));
    free(resp);
    resp = rest_dispatch_with_state(svc, &b, "GET", "/api/v1/io/raw/latest", "", &status);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"payload\":\"\""));
    free(resp);

    resp = rest_dispatch_with_state(svc, &a, "GET", "/api/v1/system/info", "", &status);
    assert_non_null(resp);
    assert_null(strstr(resp, "\"uptime\":0"));
    free(resp);
    resp = rest_dispatch_with_state(svc, &b, "GET", "/api/v1/system/info", "", &status);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"uptime\":0"));
    free(resp);

    service_delete(svc);
    free(hub);
}

static void test_inventory_ctx_precedence(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);

    int fallback_ctx = 1;
    int inventory_ctx = 2;
    rest_control_port_t control;
    memset(&control, 0, sizeof(control));
    control.ctx = &fallback_ctx;
    control.inventory_ctx = &inventory_ctx;
    control.devices_json = inventory_probe_devices;
    control.points_latest_json = inventory_probe_points;
    service_set_control_port(svc, &control);

    g_last_devices_ctx = NULL;
    g_last_points_ctx = NULL;
    char *resp = rest_dispatch(svc, "GET", "/api/v1/devices", "");
    assert_non_null(resp);
    free(resp);
    assert_ptr_equal(g_last_devices_ctx, &inventory_ctx);
    resp = rest_dispatch(svc, "GET", "/api/v1/points/latest?handles=1", "");
    assert_non_null(resp);
    free(resp);
    assert_ptr_equal(g_last_points_ctx, &inventory_ctx);

    control.inventory_ctx = NULL;
    g_last_devices_ctx = NULL;
    g_last_points_ctx = NULL;
    resp = rest_dispatch(svc, "GET", "/api/v1/devices", "");
    assert_non_null(resp);
    free(resp);
    assert_ptr_equal(g_last_devices_ctx, &fallback_ctx);
    resp = rest_dispatch(svc, "GET", "/api/v1/points/latest?handles=1", "");
    assert_non_null(resp);
    free(resp);
    assert_ptr_equal(g_last_points_ctx, &fallback_ctx);

    service_delete(svc);
    free(hub);
}

static char *hex_of_bytes(const uint8_t *data, size_t len) {
    static const char digits[] = "0123456789abcdef";
    char *out = malloc(len * 2 + 1);
    if (!out) return NULL;
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = digits[data[i] >> 4];
        out[i * 2 + 1] = digits[data[i] & 0x0f];
    }
    out[len * 2] = '\0';
    return out;
}

static void test_rest_apps_package_persist_rollback(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *db_path = "test_rest_apps_pkgstore.db";
    const char *app_dir = TEST_APPS_DIR "/pkg-app";
    char pkg_path[256], prev_path[280], wasm_path[280];
    snprintf(pkg_path, sizeof(pkg_path), "%s/package.eapp", app_dir);
    snprintf(prev_path, sizeof(prev_path), "%s/package.eapp.prev", app_dir);
    snprintf(wasm_path, sizeof(wasm_path), "%s/app.wasm", app_dir);
    unlink(db_path);
    unlink(pkg_path);
    unlink(prev_path);
    unlink(wasm_path);

    static const uint8_t seed[32] = {9,  8,  7,  6,  5,  4,  3,  2,  1,  0,  11,
                                     12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
                                     23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, sizeof(seed));
    assert_non_null(key);
    uint8_t pub[32];
    size_t pub_len = sizeof(pub);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, pub, &pub_len), 1);
    EVP_PKEY_free(key);
    char *pubhex = hex_of_bytes(pub, sizeof(pub));
    assert_non_null(pubhex);
    setenv("EDGEC_PACKAGE_PUBKEY", pubhex, 1);
    free(pubhex);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(loop, &cfg);
    assert_non_null(db);
    _trust_clock(db);

    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    edge_app_repo_t app_repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, loop, &app_repo,
                                                           NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, TEST_APPS_DIR);
    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    service_t *svc = service_new(loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    const uint8_t payload[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    char *manifest1 = _manifest_for("pkg-app", "1.0.0");
    char *manifest2 = _manifest_for("pkg-app", "1.1.0");
    char *manifest3 = _manifest_for("pkg-app", "1.2.0");
    assert_non_null(manifest1);
    assert_non_null(manifest2);
    assert_non_null(manifest3);
    char reason[EDGE_EAPP_REASON_SIZE];
    void *pkg1 = NULL, *pkg2 = NULL, *pkg3 = NULL;
    size_t len1 = 0, len2 = 0, len3 = 0;
    assert_int_equal(edge_eapp_build(manifest1, payload, sizeof(payload), seed, &pkg1, &len1,
                                     reason, sizeof(reason)),
                     0);
    assert_int_equal(edge_eapp_build(manifest2, payload, sizeof(payload), seed, &pkg2, &len2,
                                     reason, sizeof(reason)),
                     0);
    assert_int_equal(edge_eapp_build(manifest3, payload, sizeof(payload), seed, &pkg3, &len3,
                                     reason, sizeof(reason)),
                     0);
    char *hex1 = hex_of_bytes(pkg1, len1);
    char *hex2 = hex_of_bytes(pkg2, len2);
    char *hex3 = hex_of_bytes(pkg3, len3);
    assert_non_null(hex1);
    assert_non_null(hex2);
    assert_non_null(hex3);

    char *body = malloc(strlen(hex1) + 256);
    assert_non_null(body);
    snprintf(body, strlen(hex1) + 256,
             "{\"package_hex\":\"%s\",\"idempotency_key\":\"pkg-install-1\"}", hex1);
    char *resp = rest_dispatch(svc, "POST", "/api/v1/apps/package", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    unsigned char got[4096];
    assert_int_equal(_read_bytes(pkg_path, got, sizeof(got)), (int)len1);
    assert_memory_equal(got, pkg1, len1);

    body = malloc(strlen(hex2) + 256);
    assert_non_null(body);
    snprintf(body, strlen(hex2) + 256,
             "{\"package_hex\":\"%s\",\"idempotency_key\":\"pkg-upgrade-1\"}", hex2);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/pkg-app/upgrade", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(_read_bytes(pkg_path, got, sizeof(got)), (int)len2);
    assert_memory_equal(got, pkg2, len2);
    assert_int_equal(_read_bytes(prev_path, got, sizeof(got)), (int)len1);
    assert_memory_equal(got, pkg1, len1);

    /* Replaying the upgrade key must not overwrite the package with 1.2.0. */
    body = malloc(strlen(hex3) + 256);
    assert_non_null(body);
    snprintf(body, strlen(hex3) + 256,
             "{\"package_hex\":\"%s\",\"idempotency_key\":\"pkg-upgrade-1\"}", hex3);
    resp = rest_dispatch(svc, "POST", "/api/v1/apps/pkg-app/upgrade", body);
    free(body);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    app_manifest_t stored;
    assert_int_equal(edge_app_mgr_get_app(mgr, "pkg-app", &stored), 0);
    assert_string_equal(stored.version, "1.1.0");
    assert_int_equal(_read_bytes(pkg_path, got, sizeof(got)), (int)len2);
    assert_memory_equal(got, pkg2, len2);

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/pkg-app/rollback", "{}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    _drain_app_jobs(mgr, loop);
    assert_int_equal(_read_bytes(pkg_path, got, sizeof(got)), (int)len1);
    assert_memory_equal(got, pkg1, len1);
    assert_int_equal(access(prev_path, F_OK), -1);
    assert_int_equal(edge_app_mgr_get_app(mgr, "pkg-app", &stored), 0);
    assert_string_equal(stored.version, "1.0.0");

    resp = rest_dispatch(svc, "POST", "/api/v1/apps/pkg-app/uninstall",
                         "{\"disposition\":\"purge\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);
    assert_int_equal(access(app_dir, F_OK), -1);

    free(hex1);
    free(hex2);
    free(hex3);
    free(pkg1);
    free(pkg2);
    free(pkg3);
    free(manifest1);
    free(manifest2);
    free(manifest3);
    unlink(pkg_path);
    unlink(prev_path);
    unlink(wasm_path);
    unsetenv("EDGEC_PACKAGE_PUBKEY");
    (void)iems_target_config_load(0, NULL, NULL, 0);
    service_delete(svc);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    sqlite_svc_destroy(db);
    free(hub);
    unlink(db_path);
}

int main(void) {
    (void)iems_target_config_load(0, NULL, NULL, 0);
    test_crypto_register_openssl_gcm();
    /* The export disposition hashes the app payload through the crypto port. */
    assert_int_equal(edge_crypto_openssl_register(), 0);
    char key_path[64];
    assert_int_equal(test_crypto_install_device_key(key_path, sizeof(key_path)), 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_rest_apps_api_endpoints, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_control_write_gate, setup, teardown),
        cmocka_unit_test_setup_teardown(test_raw_wasm_and_legacy_abi_rejected, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_apps_secret_admin, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_apps_upgrade_swap_rollback, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_apps_package, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_apps_package_persist_rollback, setup, teardown),
        cmocka_unit_test(test_rest_apps_package_key_env),
        cmocka_unit_test_setup_teardown(test_rest_apps_uninstall_purge, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_apps_uninstall_data_dir, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_apps_install_requires_trusted_clock, setup,
                                        teardown),
        cmocka_unit_test(test_rest_apps_package_key_file),
        cmocka_unit_test_setup_teardown(test_rest_apps_contributed_points, setup, teardown),
        cmocka_unit_test_setup_teardown(test_inventory_ctx_precedence, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rest_server_state_isolation, setup, teardown),
    };
    int rc = cmocka_run_group_tests(tests, NULL, NULL);
    unlink(key_path);
    return rc;
}
