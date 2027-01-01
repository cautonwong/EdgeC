/**
 * @file test_dcu_app_platform.c
 * @brief Behavioral unit tests for the DCU app platform composition root and
 *        its Host ABI ports.
 */

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#include <uv.h>

#include "app_grant_cache.h"
#include "app_grant_cache_sqlite.h"
#include "app_host_product_ports.h"
#include "app_points_sqlite.h"
#include "app_quota_sqlite.h"
#include "app_settings_sqlite.h"
#include "config_load.h"
#include "crypto_backend_test_support.h"
#include "edge_crypto_openssl.h"
#include "datahub.h"
#include "dcu_app_host_ports.h"
#include "bus_orchestrator.h"
#include "dcu_app_platform.h"
#include "dcu_node.h"
#include "dcu_north_adapter.h"
#include "dcu_product_profile.h"
#include "dcu_router.h"
#include "dcu_soe_event_engine.h"
#include "edgeos/edge_app_export.h"
#include "edge_app_host.h"
#include "edge_authz_sqlite.h"
#include "edge_latest_value_port.h"
#include "edge_registry_snapshot.h"
#include "edge_secret_sqlite.h"
#include "edge_time_trust.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_secret.h"
#include "edgeos/edge_mcp_bus.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_authz.h"
#include "edgeos/edge_eapp.h"
#include "point_store.h"
#include "pipe_msg.h"
#include "sqlite_service.h"
#include "test_tmpdir.h"

#define DCU_TAG_VMIN 0x20010200u
#define DCU_TAG_VAVG 0x20010201u
#define DCU_TAG_VMAX 0x20010202u

static const char kSettingsV1[] =
    "{\"schemaVersion\":1,\"fields\":{"
    "\"threshold\":{\"type\":\"number\",\"default\":240},"
    "\"level\":{\"type\":\"integer\",\"default\":5,\"minimum\":0,\"maximum\":10},"
    "\"ro\":{\"type\":\"string\",\"readonly\":true,\"default\":\"fixed\"}}}";

static const char kPointsScalar[] =
    "[{\"name\":\"value\",\"type\":\"number\",\"unit\":\"V\",\"contractVersion\":1}]";

typedef struct {
    uv_loop_t loop;
    dcu_node_t *node;
    void *node_mem;
    dcu_app_platform_t *platform;
    rest_control_port_t port;
    sqlite_svc_t *host_db;
    void *cache_mem;
    app_grant_cache_t *cache;
    dcu_app_host_ctx_t host;
    app_host_ports_t ports;
    char root[256];
    char db_path[400];
    char apps_dir[384];
    char registry_dir[384];
    char data_root[384];
    char key_path[256];
    char shm_name[96];
    test_tmpdir_t tmpdir;
} fixture_t;

static int g_seq;
static int g_crypto_ready;
static int g_teardown_ok = 1;

static void close_walk_cb(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static void write_fake_app_host(const char *path) {
    FILE *file = fopen(path, "w");
    assert_non_null(file);
    fputs("#!/bin/sh\nexec sleep 30\n", file);
    fclose(file);
    assert_int_equal(chmod(path, 0755), 0);
}

static void env_init(fixture_t *f) {
    memset(f, 0, sizeof(*f));
    assert_int_equal(test_tmpdir_create(&f->tmpdir, "dcuplat"), 0);
    snprintf(f->root, sizeof(f->root), "%s", test_tmpdir_path(&f->tmpdir));
    snprintf(f->apps_dir, sizeof(f->apps_dir), "%s/apps", f->root);
    snprintf(f->registry_dir, sizeof(f->registry_dir), "%s/registry", f->root);
    snprintf(f->data_root, sizeof(f->data_root), "%s/app-data", f->root);
    assert_int_equal(mkdir(f->apps_dir, 0755), 0);
    assert_int_equal(mkdir(f->registry_dir, 0755), 0);
    snprintf(f->db_path, sizeof(f->db_path), "%s/platform.db", f->root);

    char host_path[400];
    snprintf(host_path, sizeof(host_path), "%s/fake-app-host", f->root);
    write_fake_app_host(host_path);

    snprintf(f->shm_name, sizeof(f->shm_name), "dcuplat_%d_%d", (int)getpid(), ++g_seq);
    char shm_path[128];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", f->shm_name);
    unlink(shm_path);

    setenv("EDGE_SHM_NAME", f->shm_name, 1);
    setenv("EDGEC_APPS_ROOT", f->apps_dir, 1);
    setenv("EDGEC_REGISTRY_DIR", f->registry_dir, 1);
    setenv("EDGEC_APP_DATA_ROOT", f->data_root, 1);
    setenv("EDGEC_APP_HOST_PATH", host_path, 1);
    setenv("EDGEC_LAUNCHER", "0", 1);
    setenv("EDGEC_LAUNCHER_REQUIRE_ISOLATION", "0", 1);
    unsetenv("EDGEC_PACKAGE_PUBKEY");
    unsetenv("EDGEC_PACKAGE_KEYRING_FILE");
    unsetenv("EDGEC_TEST_CRASH_AFTER_PACKAGE_WRITE");
    unsetenv("EDGEC_TEST_CRASH_AFTER_UPGRADE_SWAP");
    unsetenv("EDGEC_TEST_CRASH_BEFORE_TX_COMMIT");

    if (!g_crypto_ready) {
        assert_int_equal(edge_crypto_openssl_register(), 0);
        g_crypto_ready = 1;
    }
    assert_int_equal(test_crypto_install_device_key(f->key_path, sizeof(f->key_path)), 0);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);
}

static void node_create(fixture_t *f) {
    dcu_node_config_t cfg = {
        .product_name = f->shm_name,
        .db_path = NULL,
        .datahub_capacity = 1024,
        .ring_capacity = 256,
        .poll_interval_ms = 100,
    };
    size_t storage_size = dcu_node_storage_size(&cfg);
    f->node_mem = malloc(storage_size);
    assert_non_null(f->node_mem);
    cfg.point_store = calloc(1, sizeof(point_store_t));
    cfg.point_slots = aligned_alloc(64, (size_t)DCU_SHADOW_CAPACITY * sizeof(point_slot_t));
    assert_non_null(cfg.point_store);
    assert_non_null(cfg.point_slots);
    f->node = dcu_node_create_in(f->node_mem, storage_size, &f->loop, &cfg);
    assert_non_null(f->node);
}

static void platform_open(fixture_t *f) {
    char reason[160] = "";
    f->platform =
        dcu_app_platform_create(&f->loop, f->db_path, f->node, reason, sizeof(reason));
    assert_non_null(f->platform);
    memset(&f->port, 0, sizeof(f->port));
    dcu_app_platform_fill_port(f->platform, &f->port);
    assert_ptr_equal(f->port.ctx, f->platform);
}

static void fixture_open(fixture_t *f, int with_platform) {
    env_init(f);
    assert_int_equal(uv_loop_init(&f->loop), 0);
    node_create(f);
    if (with_platform) platform_open(f);
}

static void pump_loop(fixture_t *f, int iterations) {
    for (int i = 0; i < iterations; i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
        usleep(2000);
    }
}

static void fixture_close(fixture_t *f) {
    if (f->platform) {
        dcu_app_platform_destroy(f->platform);
        f->platform = NULL;
        pump_loop(f, 16);
    }
    if (f->host_db) {
        sqlite_svc_destroy(f->host_db);
        f->host_db = NULL;
    }
    free(f->cache_mem);
    f->cache_mem = NULL;
    if (f->node) {
        dcu_node_destroy(f->node);
        f->node = NULL;
    }
    free(f->node_mem);
    f->node_mem = NULL;
    uv_walk(&f->loop, close_walk_cb, NULL);
    int rc = UV_EBUSY;
    for (int i = 0; i < 200; i++) {
        rc = uv_loop_close(&f->loop);
        if (rc == 0) break;
        uv_run(&f->loop, UV_RUN_NOWAIT);
    }
    if (rc != 0) g_teardown_ok = 0;
    char shm_path[128];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", f->shm_name);
    unlink(shm_path);
    test_tmpdir_finish(&f->tmpdir, 1);
}

static cJSON *parse_json(const char *text) {
    assert_non_null(text);
    cJSON *root = cJSON_Parse(text);
    assert_non_null(root);
    return root;
}

static char *manifest_build(const char *id, const char *version, const char *products_json,
                            const char *read_scopes, const char *publish_scopes,
                            const char *points_json, const char *settings_json) {
    cJSON *root = cJSON_CreateObject();
    assert_non_null(root);
    cJSON_AddNumberToObject(root, "abi", 1);
    cJSON_AddStringToObject(root, "id", id);
    cJSON_AddStringToObject(root, "version", version);
    cJSON_AddStringToObject(root, "language", "c");
    cJSON_AddStringToObject(root, "execution_profile", "wasm");
    cJSON_AddStringToObject(root, "entry", "app.wasm");
    cJSON *limits = cJSON_AddObjectToObject(root, "limits");
    cJSON_AddNumberToObject(limits, "heapKb", 64);
    cJSON_AddNumberToObject(limits, "storageKb", 8);
    cJSON_AddNumberToObject(limits, "cpuMsPerSec", 50);
    cJSON_AddNumberToObject(limits, "callsPerSec", 100);
    cJSON_AddNumberToObject(limits, "publishPerSec", 10);
    cJSON_AddNumberToObject(limits, "pidsMax", 4);

    cJSON *caps = cJSON_AddObjectToObject(root, "capabilities");
    if (read_scopes) {
        cJSON *tags = cJSON_AddObjectToObject(caps, "tags");
        cJSON_AddItemToObject(tags, "read", cJSON_Parse(read_scopes));
        cJSON_AddItemToObject(tags, "write", cJSON_CreateArray());
        cJSON_AddStringToObject(tags, "reason", "test read");
    }
    if (publish_scopes) {
        cJSON *points = cJSON_AddObjectToObject(caps, "points");
        cJSON_AddItemToObject(points, "publish", cJSON_Parse(publish_scopes));
        cJSON_AddStringToObject(points, "reason", "own points");
    }
    cJSON_AddBoolToObject(caps, "log", true);
    if (products_json) {
        cJSON *products = cJSON_CreateArray();
        cJSON *parsed = cJSON_Parse(products_json);
        assert_non_null(parsed);
        for (cJSON *item = parsed->child; item; item = item->next) {
            cJSON_AddItemToArray(products, cJSON_CreateString(item->valuestring));
        }
        cJSON_Delete(parsed);
        cJSON_AddItemToObject(root, "products", products);
    }
    if (points_json) {
        char wrapped[1024];
        snprintf(wrapped, sizeof(wrapped), "{\"telemetry\":{\"points\":%s}}", points_json);
        cJSON_AddItemToObject(root, "contributes", cJSON_Parse(wrapped));
    }
    if (settings_json) {
        cJSON_AddItemToObject(root, "settings", cJSON_Parse(settings_json));
    }
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    assert_non_null(printed);
    return printed;
}

static char *manifest_build_v2(const char *id, const char *version, const char *contributes_json) {
    cJSON *root = cJSON_CreateObject();
    assert_non_null(root);
    cJSON_AddNumberToObject(root, "abi", 2);
    cJSON_AddStringToObject(root, "id", id);
    cJSON_AddStringToObject(root, "version", version);
    cJSON_AddStringToObject(root, "language", "c");
    cJSON_AddStringToObject(root, "execution_profile", "wasm");
    cJSON_AddStringToObject(root, "entry", "app.wasm");
    cJSON *limits = cJSON_AddObjectToObject(root, "limits");
    cJSON_AddNumberToObject(limits, "heapKb", 64);
    cJSON_AddNumberToObject(limits, "storage_kb", 8);
    cJSON_AddNumberToObject(limits, "cpuMsPerSec", 50);
    cJSON_AddNumberToObject(limits, "callsPerSec", 100);
    cJSON_AddNumberToObject(limits, "publishPerSec", 10);
    cJSON_AddNumberToObject(limits, "pidsMax", 4);
    cJSON *caps = cJSON_AddObjectToObject(root, "capabilities");
    cJSON_AddBoolToObject(caps, "mcp.tools", true);
    cJSON_AddBoolToObject(caps, "schedule.cron", true);
    cJSON *products = cJSON_AddArrayToObject(root, "products");
    cJSON_AddItemToArray(products, cJSON_CreateString("dcu@1"));
    cJSON_AddItemToObject(root, "settings", cJSON_Parse(kSettingsV1));
    if (contributes_json) cJSON_AddItemToObject(root, "contributes", cJSON_Parse(contributes_json));
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    assert_non_null(printed);
    return printed;
}

static int hub_has_tool(mcp_bus_hub_t *hub, const char *name) {
    if (!hub) return 0;
    cJSON *tools = edge_mcp_list_tools_json(mcp_bus_get_dispatcher(hub));
    assert_non_null(tools);
    char *text = cJSON_PrintUnformatted(tools);
    cJSON_Delete(tools);
    assert_non_null(text);
    char needle[128];
    snprintf(needle, sizeof(needle), "\"%s\"", name);
    int found = strstr(text, needle) != NULL;
    free(text);
    return found;
}

static char *hub_dispatch_tool(mcp_bus_hub_t *hub, const char *tool, const char *args,
                               mcp_security_level_t level) {
    mcp_security_context_t sec = {.client_id = "test",
                                  .operator_id = "op",
                                  .role_level = level,
                                  .request_timestamp_ns = 1};
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":"
                     "{\"name\":\"%s\",\"arguments\":%s}}",
                     tool, args ? args : "{}");
    assert_true(n > 0 && (size_t)n < sizeof(req));
    return mcp_bus_dispatch_with_security(hub, req, &sec);
}

static const uint8_t kPackageSeed[32] = {
    9,  8,  7,  6,  5,  4,  3,  2,  1,  0,  11, 12, 13, 14, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
};

static void package_public_hex(char out[65]) {
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kPackageSeed, 32);
    uint8_t pub[32];
    size_t len = sizeof(pub);
    assert_non_null(key);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, pub, &len), 1);
    EVP_PKEY_free(key);
    assert_int_equal(len, sizeof(pub));
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(pub); i++) {
        out[i * 2] = digits[pub[i] >> 4];
        out[i * 2 + 1] = digits[pub[i] & 0x0f];
    }
    out[64] = '\0';
}

static int build_signed_package(const char *manifest, void **package, size_t *package_len) {
    const uint8_t wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    char reason[EDGE_EAPP_REASON_SIZE];
    return edge_eapp_build(manifest, wasm, sizeof(wasm), kPackageSeed, package, package_len,
                           reason, sizeof(reason));
}

static void exec_sql(sqlite_svc_t *db, const char *sql) {
    sqlite3 *handle = (sqlite3 *)sqlite_svc_get_db_handle(db);
    assert_non_null(handle);
    char *err = NULL;
    int rc = sqlite3_exec(handle, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        printf("sql error: %s\n", err ? err : "?");
    }
    if (err) sqlite3_free(err);
    assert_int_equal(rc, SQLITE_OK);
}

static void approve_grant_sql(sqlite_svc_t *db, const char *app_id, const char *capability,
                              const char *scopes) {
    edge_authz_store_t store = edge_authz_sqlite_store(db);
    edge_app_grant_t grant;
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "%s", app_id);
    snprintf(grant.capability, sizeof(grant.capability), "%s", capability);
    snprintf(grant.scope_json, sizeof(grant.scope_json), "%s", scopes);
    snprintf(grant.purpose, sizeof(grant.purpose), "test");
    assert_int_equal(edge_authz_approve_grant(&store, &grant, 1000), EDGE_AUTHZ_OK);
}

/* ---- platform lifecycle ------------------------------------------------- */

static void test_platform_create_fail_closed(void **state) {
    (void)state;
    fixture_t f;
    env_init(&f);
    assert_int_equal(uv_loop_init(&f.loop), 0);
    node_create(&f);

    char reason[160] = "";
    assert_null(dcu_app_platform_create(NULL, f.db_path, f.node, reason, sizeof(reason)));
    assert_null(dcu_app_platform_create(&f.loop, NULL, f.node, reason, sizeof(reason)));
    assert_null(dcu_app_platform_create(&f.loop, f.db_path, NULL, reason, sizeof(reason)));
    dcu_app_platform_destroy(NULL);
    rest_control_port_t port;
    memset(&port, 0, sizeof(port));
    dcu_app_platform_fill_port(NULL, &port);
    dcu_app_platform_fill_port((dcu_app_platform_t *)&port, NULL);
    assert_int_equal(dcu_app_platform_restore(NULL), -1);

    char bad_db[420];
    snprintf(bad_db, sizeof(bad_db), "%s/missing/sub/platform.db", f.root);
    assert_null(dcu_app_platform_create(&f.loop, bad_db, f.node, reason, sizeof(reason)));
    assert_string_equal(reason, "database unavailable");

    char missing_host[420];
    snprintf(missing_host, sizeof(missing_host), "%s/no-such-app-host", f.root);
    setenv("EDGEC_APP_HOST_PATH", missing_host, 1);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);
    assert_null(dcu_app_platform_create(&f.loop, f.db_path, f.node, reason, sizeof(reason)));
    assert_string_equal(reason, "app-host runtime unavailable");

    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

static void test_platform_keyring_and_invalid_packages(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 0);

    /* Single-hex public key path. */
    setenv("EDGEC_PACKAGE_PUBKEY",
           "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", 1);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);
    platform_open(&f);
    const uint8_t junk[] = {0x45, 0x44, 0x47, 0x45, 0x00, 0x01};
    uint8_t pubkey[32];
    memset(pubkey, 0, sizeof(pubkey));
    assert_int_equal(f.port.install_package(f.port.ctx, junk, sizeof(junk), "k", NULL), -1);
    assert_int_equal(f.port.install_package(f.port.ctx, junk, sizeof(junk), "k", pubkey), -1);
    assert_int_equal(f.port.upgrade_package(f.port.ctx, "demo", junk, sizeof(junk), "k"), -1);

    dcu_app_platform_destroy(f.platform);
    f.platform = NULL;
    pump_loop(&f, 16);

    /* Keyring file path with one valid and one malformed line. */
    char keyring[400];
    snprintf(keyring, sizeof(keyring), "%s/keyring.txt", f.root);
    FILE *kf = fopen(keyring, "w");
    assert_non_null(kf);
    fputs("acme 2 1 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\n", kf);
    fputs("broken-line\n", kf);
    fputs("beta 9 0 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\n", kf);
    fclose(kf);
    unsetenv("EDGEC_PACKAGE_PUBKEY");
    setenv("EDGEC_PACKAGE_KEYRING_FILE", keyring, 1);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);
    snprintf(f.db_path, sizeof(f.db_path), "%s/platform2.db", f.root);
    platform_open(&f);
    assert_int_equal(f.port.install_package(f.port.ctx, junk, sizeof(junk), "k", pubkey), -1);
    assert_int_equal(f.port.upgrade_package(f.port.ctx, "demo", junk, sizeof(junk), "k"), -1);

    fixture_close(&f);
    unsetenv("EDGEC_PACKAGE_KEYRING_FILE");
    assert_int_equal(g_teardown_ok, 1);
}

static void test_platform_install_settings_lifecycle(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 1);
    rest_control_port_t *p = &f.port;

    char *apps = p->apps_json(p->ctx);
    cJSON *arr = parse_json(apps);
    assert_int_equal(cJSON_GetArraySize(arr), 0);
    cJSON_Delete(arr);
    free(apps);
    assert_string_equal(p->control_write_denial(p->ctx, "/api/v1/io/raw"), "write_disabled");
    assert_int_equal(p->rollback_app(p->ctx, "dcu-demo"), -1);

    /* Invalid installs fail closed. */
    assert_int_equal(p->install_app(p->ctx, NULL, "x", 0, NULL, NULL, 0, "k"), -1);
    assert_int_equal(p->install_app(p->ctx, "not json", "x", 0, NULL, NULL, 0, "k"), -1);
    char *wrong_prod =
        manifest_build("dcu-demo", "1.0.0", "[\"iems@1\"]",
                       "[\"product.dcu.area.voltage.min\"]", "[\"app.dcu-demo.value\"]",
                       kPointsScalar, kSettingsV1);
    assert_int_equal(p->install_app(p->ctx, wrong_prod, "x", 0, NULL, NULL, 0, "k"), -1);
    free(wrong_prod);

    /* Invalid wasm payload fails and rolls the transaction back. */
    char *bad_wasm_app =
        manifest_build("bad-wasm", "1.0.0", NULL, "[\"product.dcu.area.voltage.min\"]",
                       "[\"app.bad-wasm.value\"]", kPointsScalar, NULL);
    const uint8_t not_wasm[4] = {0x00, 0x01, 0x02, 0x03};
    assert_int_equal(
        p->install_app(p->ctx, bad_wasm_app, "x", 0, NULL, not_wasm, sizeof(not_wasm), "k"), -1);
    free(bad_wasm_app);

    char *manifest =
        manifest_build("dcu-demo", "1.0.0", "[\"dcu@1\"]",
                       "[\"product.dcu.area.voltage.min\"]", "[\"app.dcu-demo.value\"]",
                       kPointsScalar, kSettingsV1);
    const uint8_t wasm_ok[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    assert_int_equal(
        p->install_app(p->ctx, manifest, "ignored", 0, "entry", wasm_ok, sizeof(wasm_ok),
                       "idem-1"),
        0);
    free(manifest);

    apps = p->apps_json(p->ctx);
    arr = parse_json(apps);
    assert_int_equal(cJSON_GetArraySize(arr), 1);
    cJSON *app = cJSON_GetArrayItem(arr, 0);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(app, "id")->valuestring, "dcu-demo");
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(app, "version")->valuestring, "1.0.0");
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(app, "execution_profile")->valuestring,
                        "wasm");
    assert_int_equal(cJSON_GetObjectItemCaseSensitive(app, "state")->valueint,
                     APP_STATE_RUNNING);
    assert_true(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(app, "desired_state")));
    assert_true(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(app, "abi")));
    assert_true(cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(app, "capabilities")));
    assert_true(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(app, "health")));
    assert_true(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(app, "data_dir_usage_bytes")));
    assert_true(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(app, "restart_count")));
    cJSON_Delete(arr);
    free(apps);

    /* Settings validate against the installed schema. */
    char reason[160] = "";
    assert_int_equal(p->settings_set(p->ctx, "dcu-demo", "threshold", "150", reason,
                                     sizeof(reason)),
                     0);
    assert_int_equal(
        p->settings_set(p->ctx, "dcu-demo", "ro", "\"x\"", reason, sizeof(reason)), -1);
    assert_string_equal(reason, "readonly");
    assert_int_equal(
        p->settings_set(p->ctx, "dcu-demo", "unknown", "1", reason, sizeof(reason)), -1);
    assert_string_equal(reason, "unknown_key");
    assert_int_equal(p->settings_set(p->ctx, "dcu-demo", "threshold", "\"bad\"", reason,
                                     sizeof(reason)),
                     -1);
    assert_string_equal(reason, "threshold: type_mismatch");
    assert_int_equal(p->settings_set(p->ctx, "dcu-demo", "level", "99", reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "level: out_of_range");
    assert_int_equal(p->settings_set(p->ctx, "ghost", "threshold", "1", reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "no_schema");

    /* Stop/start/restore. */
    assert_int_equal(p->stop_app(p->ctx, "dcu-demo"), 0);
    pump_loop(&f, 8);
    apps = p->apps_json(p->ctx);
    arr = parse_json(apps);
    app = cJSON_GetArrayItem(arr, 0);
    assert_int_equal(cJSON_GetObjectItemCaseSensitive(app, "state")->valueint,
                     APP_STATE_STOPPED);
    assert_false(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(app, "desired_state")));
    cJSON_Delete(arr);
    free(apps);

    assert_int_equal(p->start_app(p->ctx, "dcu-demo"), 0);
    assert_int_equal(dcu_app_platform_restore(f.platform), 1);
    apps = p->apps_json(p->ctx);
    arr = parse_json(apps);
    app = cJSON_GetArrayItem(arr, 0);
    assert_int_equal(cJSON_GetObjectItemCaseSensitive(app, "state")->valueint,
                     APP_STATE_RUNNING);
    cJSON_Delete(arr);
    free(apps);

    assert_int_equal(p->stop_app(p->ctx, "nope"), -1);
    assert_int_not_equal(p->start_app(p->ctx, "nope"), 0);
    assert_int_equal(p->uninstall_app(p->ctx, "nope", "keep", NULL), -1);

    /* Invalid package paths while no signing key is configured. */
    const uint8_t junk[4] = {1, 2, 3, 4};
    assert_int_equal(p->install_package(p->ctx, junk, sizeof(junk), "k", NULL), -1);
    assert_int_equal(p->upgrade_package(p->ctx, "dcu-demo", junk, sizeof(junk), "k"), -1);

    /* Export disposition requires a path, then archives and tombstones. */
    assert_int_equal(p->uninstall_app(p->ctx, "dcu-demo", "export", NULL), -1);
    char export_path[420];
    snprintf(export_path, sizeof(export_path), "%s/dcu-demo.tar", f.root);
    assert_int_equal(p->uninstall_app(p->ctx, "dcu-demo", "export", export_path), 0);
    struct stat st;
    assert_int_equal(stat(export_path, &st), 0);
    assert_true(st.st_size > 0);
    assert_int_equal(p->settings_set(p->ctx, "dcu-demo", "threshold", "111", reason,
                                     sizeof(reason)),
                     0);

    /* Reinstall with a changed point type proves the previous slots were released. */
    const char *points_int =
        "[{\"name\":\"value\",\"type\":\"integer\",\"unit\":\"count\",\"contractVersion\":1}]";
    char *manifest2 =
        manifest_build("dcu-demo", "1.0.0", "[\"dcu@1\"]",
                       "[\"product.dcu.area.voltage.min\"]", "[\"app.dcu-demo.value\"]",
                       points_int, kSettingsV1);
    assert_int_equal(p->install_app(p->ctx, manifest2, "x", 0, NULL, NULL, 0, "idem-2"), 0);
    free(manifest2);

    /* A point contract change is rejected before any transaction starts. */
    const char *points_conflict =
        "[{\"name\":\"value\",\"type\":\"number\",\"unit\":\"V\",\"contractVersion\":2}]";
    char *manifest_conflict =
        manifest_build("dcu-demo", "1.1.0", "[\"dcu@1\"]",
                       "[\"product.dcu.area.voltage.min\"]", "[\"app.dcu-demo.value\"]",
                       points_conflict, kSettingsV1);
    assert_int_equal(
        p->install_app(p->ctx, manifest_conflict, "x", 0, NULL, NULL, 0, "idem-3"), -1);
    free(manifest_conflict);

    assert_int_equal(p->uninstall_app(p->ctx, "dcu-demo", "purge", NULL), 0);
    pump_loop(&f, 8);
    assert_int_equal(p->settings_set(p->ctx, "dcu-demo", "threshold", "120", reason,
                                     sizeof(reason)),
                     -1);
    assert_string_equal(reason, "no_schema");

    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

static void test_platform_uninstall_data_dir_purge(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 1);
    rest_control_port_t *p = &f.port;

    char *manifest =
        manifest_build("dcu-demo", "1.0.0", "[\"dcu@1\"]",
                       "[\"product.dcu.area.voltage.min\"]", "[\"app.dcu-demo.value\"]",
                       kPointsScalar, kSettingsV1);
    const uint8_t wasm_ok[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    assert_int_equal(
        p->install_app(p->ctx, manifest, "x", 0, NULL, wasm_ok, sizeof(wasm_ok), "data-1"), 0);
    free(manifest);

    assert_int_equal(mkdir(f.data_root, 0755), 0);
    char appdir[1024];
    char subdir[2048];
    char datafile[2048];
    char outside[1024];
    char escape[2048];
    snprintf(appdir, sizeof(appdir), "%s/dcu-demo", f.data_root);
    snprintf(subdir, sizeof(subdir), "%s/sub", appdir);
    snprintf(datafile, sizeof(datafile), "%s/sub/db.bin", appdir);
    snprintf(outside, sizeof(outside), "%s/outside.txt", f.data_root);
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

    assert_int_equal(p->uninstall_app(p->ctx, "dcu-demo", "keep", NULL), 0);
    pump_loop(&f, 8);
    assert_int_equal(access(datafile, F_OK), 0);
    assert_int_equal(access(outside, F_OK), 0);

    manifest = manifest_build("dcu-demo", "1.0.0", "[\"dcu@1\"]",
                              "[\"product.dcu.area.voltage.min\"]", "[\"app.dcu-demo.value\"]",
                              kPointsScalar, kSettingsV1);
    assert_int_equal(
        p->install_app(p->ctx, manifest, "x", 0, NULL, wasm_ok, sizeof(wasm_ok), "data-2"), 0);
    free(manifest);
    assert_int_equal(p->uninstall_app(p->ctx, "dcu-demo", "purge", NULL), 0);
    pump_loop(&f, 8);
    assert_int_equal(access(appdir, F_OK), -1);
    assert_int_equal(access(outside, F_OK), 0);

    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

static void test_platform_upgrade_and_grants(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 1);
    rest_control_port_t *p = &f.port;
    const char *read = "[\"product.dcu.area.voltage.min\"]";
    const char *pub = "[\"app.dcu-demo.value\"]";

    char *manifest =
        manifest_build("dcu-demo", "1.0.0", "[\"dcu@1\"]", read, pub, kPointsScalar, kSettingsV1);
    assert_int_equal(p->install_app(p->ctx, manifest, "x", 0, NULL, NULL, 0, "inst"), 0);
    free(manifest);

    assert_int_equal(p->approve_grant(p->ctx, "dcu-demo", "tags.read", read, "test", 0, 1,
                                      "tester"),
                     0);

    assert_int_equal(p->upgrade_app(p->ctx, NULL, NULL, 0, "u-null"), -1);
    char *wrong_prod =
        manifest_build("dcu-demo", "1.1.0", "[\"iems@1\"]", read, pub, kPointsScalar,
                       kSettingsV1);
    assert_int_equal(p->upgrade_app(p->ctx, wrong_prod, NULL, 0, "u-wrong"), -1);
    free(wrong_prod);
    char *same_version =
        manifest_build("dcu-demo", "1.0.0", "[\"dcu@1\"]", read, pub, kPointsScalar,
                       kSettingsV1);
    assert_int_equal(p->upgrade_app(p->ctx, same_version, NULL, 0, "u-same"), -1);
    free(same_version);

    /* Incompatible schema change is rejected before any registry mutation. */
    char *ghost =
        manifest_build("ghost", "1.0.0", "[\"dcu@1\"]", read, pub, kPointsScalar, kSettingsV1);
    assert_int_equal(p->upgrade_app(p->ctx, ghost, NULL, 0, "u-ghost"), -1);
    free(ghost);
    const char *bad_settings =
        "{\"schemaVersion\":1,\"fields\":{\"threshold\":{\"type\":\"string\",\"default\":\"hi\"}}}";
    char *incompatible =
        manifest_build("dcu-demo", "1.1.0", "[\"dcu@1\"]", read, pub, kPointsScalar,
                       bad_settings);
    assert_int_equal(p->upgrade_app(p->ctx, incompatible, NULL, 0, "u-bad"), -1);
    free(incompatible);

    char *valid_upgrade =
        manifest_build("dcu-demo", "1.1.0", "[\"dcu@1\"]", read, pub, kPointsScalar,
                       kSettingsV1);
    assert_int_equal(p->upgrade_app(p->ctx, valid_upgrade, NULL, 0, "u-valid"), 0);
    free(valid_upgrade);
    pump_loop(&f, 8);

    char *apps = p->apps_json(p->ctx);
    cJSON *arr = parse_json(apps);
    assert_int_equal(cJSON_GetArraySize(arr), 1);
    cJSON *app = cJSON_GetArrayItem(arr, 0);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(app, "version")->valuestring, "1.1.0");
    assert_int_equal(cJSON_GetObjectItemCaseSensitive(app, "state")->valueint,
                     APP_STATE_RUNNING);
    cJSON_Delete(arr);
    free(apps);

    /* The unchanged read grant survives the upgrade. */
    char *grants = p->grants_json(p->ctx, "dcu-demo");
    arr = parse_json(grants);
    assert_int_equal(cJSON_GetArraySize(arr), 1);
    cJSON *grant = cJSON_GetArrayItem(arr, 0);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(grant, "capability")->valuestring,
                        "tags.read");
    cJSON_Delete(arr);
    free(grants);

    char reason[160] = "";
    assert_int_equal(p->settings_set(p->ctx, "dcu-demo", "threshold", "151", reason,
                                     sizeof(reason)),
                     0);

    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

static void test_platform_upgrade_package_id_must_match(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 0);
    char pubhex[65];
    package_public_hex(pubhex);
    setenv("EDGEC_PACKAGE_PUBKEY", pubhex, 1);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);
    platform_open(&f);
    rest_control_port_t *p = &f.port;
    const char *read = "[\"product.dcu.area.voltage.min\"]";
    const char *pub = "[\"app.dcu-demo.value\"]";
    const char *pub_other = "[\"app.dcu-other.value\"]";

    char *demo1 =
        manifest_build("dcu-demo", "1.0.0", "[\"dcu@1\"]", read, pub, kPointsScalar, kSettingsV1);
    char *other1 = manifest_build("dcu-other", "1.0.0", "[\"dcu@1\"]", read, pub_other,
                                  kPointsScalar, kSettingsV1);
    assert_int_equal(p->install_app(p->ctx, demo1, "x", 0, NULL, NULL, 0, "inst-demo"), 0);
    assert_int_equal(p->install_app(p->ctx, other1, "x", 0, NULL, NULL, 0, "inst-other"), 0);
    free(demo1);
    free(other1);

    /* A signed package whose manifest targets dcu-other must not upgrade dcu-demo. */
    char *other2 = manifest_build("dcu-other", "1.1.0", "[\"dcu@1\"]", read, pub_other,
                                  kPointsScalar, kSettingsV1);
    void *package = NULL;
    size_t package_len = 0;
    assert_int_equal(build_signed_package(other2, &package, &package_len), 0);
    assert_int_equal(p->upgrade_package(p->ctx, "dcu-demo", package, package_len, "idem-cross"),
                     -1);
    free(package);
    free(other2);

    char *apps = p->apps_json(p->ctx);
    cJSON *arr = parse_json(apps);
    assert_int_equal(cJSON_GetArraySize(arr), 2);
    for (int i = 0; i < 2; i++) {
        cJSON *app = cJSON_GetArrayItem(arr, i);
        char *id = cJSON_GetObjectItemCaseSensitive(app, "id")->valuestring;
        assert_non_null(id);
        assert_string_equal(cJSON_GetObjectItemCaseSensitive(app, "version")->valuestring,
                            "1.0.0");
    }
    cJSON_Delete(arr);
    free(apps);

    /* A package for the requested app still upgrades normally. */
    char *demo2 =
        manifest_build("dcu-demo", "1.1.0", "[\"dcu@1\"]", read, pub, kPointsScalar, kSettingsV1);
    package = NULL;
    package_len = 0;
    assert_int_equal(build_signed_package(demo2, &package, &package_len), 0);
    assert_int_equal(p->upgrade_package(p->ctx, "dcu-demo", package, package_len, "idem-own"), 0);
    free(package);
    free(demo2);
    pump_loop(&f, 8);
    apps = p->apps_json(p->ctx);
    arr = parse_json(apps);
    for (int i = 0; i < 2; i++) {
        cJSON *app = cJSON_GetArrayItem(arr, i);
        const char *id = cJSON_GetObjectItemCaseSensitive(app, "id")->valuestring;
        const char *version = cJSON_GetObjectItemCaseSensitive(app, "version")->valuestring;
        assert_non_null(id);
        assert_non_null(version);
        if (strcmp(id, "dcu-demo") == 0) {
            assert_string_equal(version, "1.1.0");
        } else {
            assert_string_equal(version, "1.0.0");
        }
    }
    cJSON_Delete(arr);
    free(apps);

    fixture_close(&f);
    unsetenv("EDGEC_PACKAGE_PUBKEY");
    assert_int_equal(g_teardown_ok, 1);
}

static int read_whole_file(const char *path, uint8_t **out, size_t *out_len) {
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return -1;
    }
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return -1;
    }
    uint8_t *data = malloc((size_t)size + 1);
    if (!data) {
        fclose(file);
        return -1;
    }
    size_t got = size > 0 ? fread(data, 1, (size_t)size, file) : 0;
    fclose(file);
    if (got != (size_t)size) {
        free(data);
        return -1;
    }
    data[size] = '\0';
    *out = data;
    *out_len = (size_t)size;
    return 0;
}

static void test_platform_execution_profile_native_maps_to_launcher(void **state) {
    (void)state;
    app_manifest_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.execution_profile, sizeof(m.execution_profile), "native");
    assert_int_equal(dcu_app_platform_execution_profile(&m), APP_EXECUTION_PROFILE_SIDECAR);
    snprintf(m.execution_profile, sizeof(m.execution_profile), "sidecar");
    assert_int_equal(dcu_app_platform_execution_profile(&m), APP_EXECUTION_PROFILE_SIDECAR);
    snprintf(m.execution_profile, sizeof(m.execution_profile), "wasm");
    assert_int_equal(dcu_app_platform_execution_profile(&m), APP_EXECUTION_PROFILE_WASM);
    snprintf(m.execution_profile, sizeof(m.execution_profile), "script");
    assert_int_equal(dcu_app_platform_execution_profile(&m), APP_EXECUTION_PROFILE_SCRIPT);
    assert_int_equal(dcu_app_platform_execution_profile(NULL), APP_EXECUTION_PROFILE_WASM);
}

static int wait_app_version(rest_control_port_t *p, fixture_t *f, const char *id,
                            const char *version) {
    for (int i = 0; i < 500; i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
        usleep(2000);
        char *apps = p->apps_json(p->ctx);
        cJSON *arr = apps ? cJSON_Parse(apps) : NULL;
        free(apps);
        if (!arr) continue;
        int matched = 0;
        cJSON *app = NULL;
        cJSON_ArrayForEach(app, arr) {
            cJSON *app_id = cJSON_GetObjectItemCaseSensitive(app, "id");
            cJSON *ver = cJSON_GetObjectItemCaseSensitive(app, "version");
            if (cJSON_IsString(app_id) && cJSON_IsString(ver) && strcmp(app_id->valuestring, id) == 0 &&
                strcmp(ver->valuestring, version) == 0) {
                matched = 1;
                break;
            }
        }
        cJSON_Delete(arr);
        if (matched) return 0;
    }
    return -1;
}

static void test_platform_package_persist_rollback_idempotency(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 0);
    char pubhex[65];
    package_public_hex(pubhex);
    setenv("EDGEC_PACKAGE_PUBKEY", pubhex, 1);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);
    platform_open(&f);
    rest_control_port_t *p = &f.port;
    mcp_bus_hub_t *hub = dcu_app_platform_get_mcp_hub(f.platform);
    assert_non_null(hub);

    const char *contrib_v1 =
        "{\"mcp\":{\"tools\":[{\"name\":\"app.dcu-demo.alpha\",\"description\":\"alpha\","
        "\"action_id\":\"act-alpha\",\"securityLevel\":\"L2\","
        "\"interlockRule\":\"prevent_misclose_breaker\"}]}}";
    const char *contrib_v2 =
        "{\"mcp\":{\"tools\":[{\"name\":\"app.dcu-demo.beta\",\"description\":\"beta\","
        "\"action_id\":\"act-beta\",\"securityLevel\":\"L2\","
        "\"interlockRule\":\"none\"}]}}";
    char *m1 = manifest_build_v2("dcu-demo", "1.0.0", contrib_v1);
    void *pkg1 = NULL;
    size_t len1 = 0;
    assert_int_equal(build_signed_package(m1, &pkg1, &len1), 0);
    free(m1);
    assert_int_equal(p->install_package(p->ctx, pkg1, len1, "idem-install", NULL), 0);
    pump_loop(&f, 8);

    char pkg_path[640];
    snprintf(pkg_path, sizeof(pkg_path), "%s/dcu-demo/package.eapp", f.apps_dir);
    uint8_t *disk = NULL;
    size_t disk_len = 0;
    assert_int_equal(read_whole_file(pkg_path, &disk, &disk_len), 0);
    assert_int_equal(disk_len, len1);
    assert_memory_equal(disk, pkg1, len1);
    free(disk);
    char prev_path[700];
    snprintf(prev_path, sizeof(prev_path), "%s.prev", pkg_path);
    assert_int_equal(access(prev_path, F_OK), -1);

    /* Replaying the same install key returns success without re-running. */
    assert_int_equal(p->install_package(p->ctx, pkg1, len1, "idem-install", NULL), 0);

    assert_int_equal(p->approve_grant(p->ctx, "dcu-demo", "mcp.tools",
                                      "[\"app.dcu-demo.alpha\"]", "test", 0, 1, "tester"),
                     0);
    assert_true(hub_has_tool(hub, "app.dcu-demo.alpha"));

    char *m2 = manifest_build_v2("dcu-demo", "1.1.0", contrib_v2);
    void *pkg2 = NULL;
    size_t len2 = 0;
    assert_int_equal(build_signed_package(m2, &pkg2, &len2), 0);
    free(m2);
    assert_int_equal(p->upgrade_package(p->ctx, "dcu-demo", pkg2, len2, "idem-upgrade"), 0);
    pump_loop(&f, 16);
    assert_int_equal(p->upgrade_package(p->ctx, "dcu-demo", pkg2, len2, "idem-upgrade"), 0);
    assert_int_equal(wait_app_version(p, &f, "dcu-demo", "1.1.0"), 0);

    assert_int_equal(read_whole_file(pkg_path, &disk, &disk_len), 0);
    assert_int_equal(disk_len, len2);
    assert_memory_equal(disk, pkg2, len2);
    free(disk);
    assert_int_equal(read_whole_file(prev_path, &disk, &disk_len), 0);
    assert_int_equal(disk_len, len1);
    assert_memory_equal(disk, pkg1, len1);
    free(disk);
    char manifest_path[640];
    snprintf(manifest_path, sizeof(manifest_path), "%s/dcu-demo/manifest.json", f.apps_dir);
    char manifest_prev_path[700];
    snprintf(manifest_prev_path, sizeof(manifest_prev_path), "%s.prev", manifest_path);
    assert_int_equal(read_whole_file(manifest_path, &disk, &disk_len), 0);
    assert_non_null(strstr((const char *)disk, "app.dcu-demo.beta"));
    free(disk);
    assert_int_equal(read_whole_file(manifest_prev_path, &disk, &disk_len), 0);
    assert_non_null(strstr((const char *)disk, "app.dcu-demo.alpha"));
    free(disk);

    assert_int_equal(p->approve_grant(
                         p->ctx, "dcu-demo", "mcp.tools",
                         "[\"app.dcu-demo.alpha\",\"app.dcu-demo.beta\"]", "test", 0, 1,
                         "tester"),
                     0);
    assert_true(hub_has_tool(hub, "app.dcu-demo.beta"));
    assert_false(hub_has_tool(hub, "app.dcu-demo.alpha"));

    assert_int_equal(p->rollback_app(p->ctx, "dcu-demo"), 0);
    assert_int_equal(wait_app_version(p, &f, "dcu-demo", "1.0.0"), 0);
    pump_loop(&f, 50);
    assert_int_equal(read_whole_file(pkg_path, &disk, &disk_len), 0);
    assert_int_equal(disk_len, len1);
    assert_memory_equal(disk, pkg1, len1);
    free(disk);
    assert_int_equal(access(prev_path, F_OK), -1);
    assert_int_equal(read_whole_file(manifest_path, &disk, &disk_len), 0);
    assert_non_null(strstr((const char *)disk, "app.dcu-demo.alpha"));
    assert_null(strstr((const char *)disk, "app.dcu-demo.beta"));
    free(disk);
    assert_true(hub_has_tool(hub, "app.dcu-demo.alpha"));
    assert_false(hub_has_tool(hub, "app.dcu-demo.beta"));

    assert_int_equal(p->uninstall_app(p->ctx, "dcu-demo", "purge", NULL), 0);
    pump_loop(&f, 8);
    assert_int_equal(access(pkg_path, F_OK), -1);
    assert_int_equal(access(prev_path, F_OK), -1);
    assert_int_equal(access(manifest_path, F_OK), -1);
    char appdir[640];
    snprintf(appdir, sizeof(appdir), "%s/dcu-demo", f.apps_dir);
    assert_int_equal(rmdir(appdir), 0);

    free(pkg1);
    free(pkg2);
    fixture_close(&f);
    unsetenv("EDGEC_PACKAGE_PUBKEY");
    assert_int_equal(g_teardown_ok, 1);
}

static void test_platform_grants_secrets_time_registry(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 1);
    rest_control_port_t *p = &f.port;

    /* Grants: approve, list, validation failures, revoke, idempotent revoke. */
    char *gstatus = p->registry_status_json(p->ctx, NULL);
    cJSON *greg = parse_json(gstatus);
    int gen_before_grant = cJSON_GetObjectItemCaseSensitive(greg, "generation")->valueint;
    assert_int_equal(gen_before_grant, 0);
    cJSON_Delete(greg);
    free(gstatus);

    char *empty = p->grants_json(p->ctx, "demo");
    cJSON *arr = parse_json(empty);
    assert_int_equal(cJSON_GetArraySize(arr), 0);
    cJSON_Delete(arr);
    free(empty);

    assert_int_equal(p->approve_grant(p->ctx, "demo", "tags.read",
                                      "[\"product.dcu.area.voltage.min\",\"product.dcu.area.voltage.avg\"]",
                                      "grid read", 0, 2, "tester"),
                     0);
    gstatus = p->registry_status_json(p->ctx, NULL);
    greg = parse_json(gstatus);
    int gen_after_grant = cJSON_GetObjectItemCaseSensitive(greg, "generation")->valueint;
    assert_true(gen_after_grant > gen_before_grant);
    cJSON_Delete(greg);
    free(gstatus);
    char *grants = p->grants_json(p->ctx, "demo");
    arr = parse_json(grants);
    assert_int_equal(cJSON_GetArraySize(arr), 1);
    cJSON *grant = cJSON_GetArrayItem(arr, 0);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(grant, "app_id")->valuestring, "demo");
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(grant, "capability")->valuestring,
                        "tags.read");
    assert_int_equal(cJSON_GetObjectItemCaseSensitive(grant, "state")->valueint,
                     EDGE_GRANT_GRANTED);
    cJSON *scopes = cJSON_GetObjectItemCaseSensitive(grant, "scopes");
    assert_true(cJSON_IsArray(scopes));
    assert_int_equal(cJSON_GetArraySize(scopes), 2);
    cJSON_Delete(arr);
    free(grants);

    char *all = p->grants_json(p->ctx, "");
    arr = parse_json(all);
    assert_true(cJSON_GetArraySize(arr) >= 1);
    cJSON_Delete(arr);
    free(all);

    assert_int_equal(p->approve_grant(p->ctx, "demo", "points.publish", "[\"a\"]", "", 0, 2,
                                      "tester"),
                     -1);
    assert_int_equal(p->approve_grant(p->ctx, "demo", "points.publish", "notjson", "p", 0, 1,
                                      "tester"),
                     -1);
    assert_int_equal(p->approve_grant(p->ctx, "", "tags.read", "[\"a\"]", "p", 0, 1, "tester"),
                     -1);
    assert_int_equal(p->revoke_grant(p->ctx, "demo", "tags.read"), 0);
    empty = p->grants_json(p->ctx, "demo");
    arr = parse_json(empty);
    assert_int_equal(cJSON_GetArraySize(arr), 0);
    cJSON_Delete(arr);
    free(empty);
    assert_int_equal(p->revoke_grant(p->ctx, "demo", "tags.read"), 0);

    /* Secrets: set, list names only, delete, oversize and invalid rejected. */
    char reason[160] = "";
    assert_int_equal(p->secret_set(p->ctx, "demo", "apiKey", "s3cret", 6, reason,
                                   sizeof(reason)),
                     0);
    assert_int_equal(p->secret_set(p->ctx, "demo", "token", "abcdef", 6, reason,
                                   sizeof(reason)),
                     0);
    char *list = p->secret_list(p->ctx, "demo");
    assert_non_null(strstr(list, "apiKey"));
    assert_non_null(strstr(list, "token"));
    assert_null(strstr(list, "s3cret"));
    free(list);
    char *big = malloc(4097);
    assert_non_null(big);
    memset(big, 'a', 4097);
    assert_int_equal(p->secret_set(p->ctx, "demo", "tooBig", big, 4097, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "too_large");
    free(big);
    assert_int_equal(p->secret_set(p->ctx, "demo", "", "x", 1, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "invalid");
    assert_int_equal(p->secret_delete(p->ctx, "demo", "apiKey"), 0);
    list = p->secret_list(p->ctx, "demo");
    assert_null(strstr(list, "apiKey"));
    assert_non_null(strstr(list, "token"));
    free(list);
    assert_int_equal(p->secret_delete(p->ctx, "demo", "absent"), 0);

    /* Clock trust: stale mark degrades, recent mark trusts, backwards fails. */
    char *status = p->time_status_json(p->ctx);
    cJSON *ts = parse_json(status);
    const char *state_name = cJSON_GetObjectItemCaseSensitive(ts, "state")->valuestring;
    assert_true(strcmp(state_name, "trusted") == 0 || strcmp(state_name, "degraded") == 0 ||
                strcmp(state_name, "untrusted") == 0);
    assert_true(cJSON_GetObjectItemCaseSensitive(ts, "wall_ms")->valuedouble > 0);
    cJSON_Delete(ts);
    free(status);

    assert_int_equal(p->time_mark(p->ctx, 1000, reason, sizeof(reason)), 0);
    status = p->time_status_json(p->ctx);
    ts = parse_json(status);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(ts, "state")->valuestring, "degraded");
    cJSON_Delete(ts);
    free(status);

    uint64_t wall = edge_time_now_wall_ms();
    assert_true(wall > 10000);
    assert_int_equal(p->time_mark(p->ctx, wall - 5000, reason, sizeof(reason)), 0);
    status = p->time_status_json(p->ctx);
    ts = parse_json(status);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(ts, "state")->valuestring, "trusted");
    cJSON_Delete(ts);
    free(status);
    assert_int_equal(p->time_mark(p->ctx, 500, reason, sizeof(reason)), -1);

    /* Registry status, consumer heartbeat table, and atomic snapshot. */
    status = p->registry_status_json(p->ctx, NULL);
    cJSON *reg = parse_json(status);
    int generation = cJSON_GetObjectItemCaseSensitive(reg, "generation")->valueint;
    assert_true(generation >= gen_after_grant);
    assert_true(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(reg, "converged")));
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(reg, "reason")->valuestring,
                        "no_consumers");
    cJSON_Delete(reg);
    free(status);

    static const char *names[8] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7"};
    for (int i = 0; i < 8; i++) {
        assert_int_equal(p->consumer_heartbeat(p->ctx, names[i], 0), 0);
    }
    assert_int_equal(p->consumer_heartbeat(p->ctx, "r9", 0), -1);
    assert_int_equal(p->consumer_heartbeat(p->ctx, "r0", (unsigned long long)generation), 0);
    status = p->registry_status_json(p->ctx, NULL);
    reg = parse_json(status);
    assert_false(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reg, "converged")));
    assert_int_equal(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(reg, "consumers")), 8);
    cJSON_Delete(reg);
    free(status);

    for (int i = 0; i < 8; i++) {
        assert_int_equal(p->consumer_heartbeat(p->ctx, names[i],
                                               (unsigned long long)generation),
                         0);
    }
    status = p->registry_status_json(p->ctx, NULL);
    reg = parse_json(status);
    assert_true(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reg, "converged")));
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(reg, "reason")->valuestring,
                        "converged");
    cJSON_Delete(reg);
    free(status);

    char *snap = p->registry_snapshot(p->ctx);
    cJSON *snapshot = parse_json(snap);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(snapshot, "status")->valuestring, "ok");
    const char *snap_path = cJSON_GetObjectItemCaseSensitive(snapshot, "path")->valuestring;
    assert_non_null(snap_path);
    assert_int_equal(access(snap_path, F_OK), 0);
    assert_true(strstr(snap_path, f.registry_dir) != NULL);
    cJSON_Delete(snapshot);
    free(snap);

    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

/* ---- DCU Host ABI ports ------------------------------------------------ */

static const char kHostSettings[] =
    "{\"schemaVersion\":1,\"fields\":{\"threshold\":{\"type\":\"number\",\"default\":240},"
    "\"level\":{\"type\":\"integer\",\"default\":5,\"minimum\":0,\"maximum\":10}}}";

typedef struct {
    int count;
    uint32_t handle;
    app_host_sample_t last;
} host_event_capture_t;

static void host_event_cb(void *event_ctx, uint32_t handle, const app_host_sample_t *sample) {
    host_event_capture_t *cap = (host_event_capture_t *)event_ctx;
    cap->count++;
    cap->handle = handle;
    cap->last = *sample;
}

static void dummy_hub_cb(datahub_t *hub, const pipe_msg_t *msg, void *user_ctx) {
    (void)hub;
    (void)msg;
    (void)user_ctx;
}

static int failing_latest_write(void *ctx, const PipeMsg *msg) {
    (void)ctx;
    (void)msg;
    return -1;
}

static uint32_t point_slot_of(sqlite_svc_t *db, const char *app_id, const char *name) {
    app_point_row_t rows[4];
    size_t count = 0;
    char reason[160] = "";
    assert_int_equal(app_points_list(db, app_id, rows, 4, &count, reason, sizeof(reason)), 0);
    assert_true(count >= 1);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(rows[i].name, name) == 0) return (uint32_t)rows[i].slot;
    }
    fail_msg("point not found");
    return 0;
}

static void host_open(fixture_t *f) {
    env_init(f);
    assert_int_equal(uv_loop_init(&f->loop), 0);
    node_create(f);
    snprintf(f->db_path, sizeof(f->db_path), "%s/host.db", f->root);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = f->db_path};
    f->host_db = sqlite_svc_create(&f->loop, &cfg);
    assert_non_null(f->host_db);
    exec_sql(f->host_db,
             "INSERT INTO app_registry(id, version, state) VALUES('demo','1.0.0',1);");
    exec_sql(f->host_db,
             "INSERT INTO app_registry(id, version, state) VALUES('other','1.0.0',1);");
    exec_sql(f->host_db,
             "INSERT INTO app_limits(app_id, heap_kb, storage_kb, cpu_ms_per_sec, calls_per_sec, "
             "publish_per_sec, pids_max) VALUES('demo',64,8,50,100,10,4);");

    app_point_spec_t point;
    memset(&point, 0, sizeof(point));
    snprintf(point.name, sizeof(point.name), "value");
    point.type = APP_POINT_NUMBER;
    point.contract_version = 1;
    point.stale_after_ms = 5000;
    char reason[160] = "";
    assert_int_equal(app_points_sync(f->host_db, "demo", &point, 1, reason, sizeof(reason)), 0);
    memset(&point, 0, sizeof(point));
    snprintf(point.name, sizeof(point.name), "other_value");
    point.type = APP_POINT_NUMBER;
    point.contract_version = 1;
    point.stale_after_ms = 5000;
    assert_int_equal(app_points_sync(f->host_db, "other", &point, 1, reason, sizeof(reason)), 0);

    assert_int_equal(app_settings_schema_save(f->host_db, "demo", kHostSettings), 0);
    assert_int_equal(
        app_settings_value_set(f->host_db, "demo", "threshold", "240", reason, sizeof(reason)),
        0);
    approve_grant_sql(f->host_db, "demo", "tags.read", "[\"product.dcu.area.voltage.min\"]");
    approve_grant_sql(f->host_db, "demo", "points.publish", "[\"app.demo.value\"]");
    approve_grant_sql(f->host_db, "demo", "kv", "[\"\"]");

    f->cache_mem = calloc(1, app_grant_cache_storage_size());
    assert_non_null(f->cache_mem);
    f->cache = app_grant_cache_init_in(f->cache_mem, app_grant_cache_storage_size());
    assert_non_null(f->cache);
    assert_int_equal(app_grant_cache_sqlite_load(f->host_db, f->cache), 0);

    const edge_latest_value_port_t *lv = dcu_node_get_latest_value_port(f->node);
    assert_non_null(lv);
    f->host = (dcu_app_host_ctx_t){
        .app_id = "demo",
        .hub = dcu_node_get_datahub(f->node),
        .store = dcu_node_get_point_store(f->node),
        .latest_value = *lv,
        .db = f->host_db,
        .node = f->node,
        .app_base = DCU_APP_BASE,
        .grants = f->cache,
    };
    dcu_app_host_ports_init(&f->ports, &f->host);
}

static void seed_product_point(fixture_t *f, uint32_t tag_id, double value, uint8_t msg_quality,
                               uint64_t ts_ns) {
    edge_latest_value_port_t lv = *dcu_node_get_latest_value_port(f->node);
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, tag_id, value, ts_ns);
    msg.quality = msg_quality;
    assert_int_equal(lv.write(lv.ctx, &msg), 0);
}

static void test_dcu_host_ports_authorized(void **state) {
    (void)state;
    fixture_t f;
    memset(&f, 0, sizeof(f));
    host_open(&f);
    app_host_ports_t *ports = &f.ports;

    assert_ptr_equal(f.host.product.profile, &dcu_product_profile_v1);
    assert_int_equal(f.host.product.tag_count, 3);
    assert_string_equal(f.host.product.tags[0].name, "product.dcu.area.voltage.min");
    assert_non_null(ports->ctx);
    assert_non_null(ports->resolve);
    assert_non_null(ports->read);
    assert_non_null(ports->publish);
    assert_non_null(ports->allow);
    assert_non_null(ports->subscribe);
    assert_non_null(ports->unsubscribe);
    assert_non_null(ports->setting_get);
    assert_non_null(ports->kv_get);
    assert_non_null(ports->kv_set);
    assert_non_null(ports->kv_delete);
    assert_non_null(ports->log);
    assert_non_null(ports->now_ms);
    uint64_t t0 = ports->now_ms(ports->ctx);
    uint64_t t1 = ports->now_ms(ports->ctx);
    assert_true(t0 > 0 && t1 >= t0);
    ports->log(ports->ctx, -5, NULL);
    ports->log(ports->ctx, 9, "dcu host log");

    dcu_app_host_product_init(NULL);
    dcu_app_host_ports_init(NULL, &f.host);
    app_host_ports_t tmp;
    dcu_app_host_ports_init(&tmp, NULL);
    dcu_app_host_ports_init(&tmp, &f.host);
    assert_non_null(tmp.resolve);

    char reason[160] = "";
    uint32_t min_handle = 0, avg_handle = 0, app_handle = 0, other_handle = 0;
    uint8_t access = 0;

    assert_int_equal(ports->resolve(ports->ctx, "product.dcu.area.voltage.min", &min_handle,
                                    &access, reason, sizeof(reason)),
                     0);
    assert_int_equal(min_handle, DCU_TAG_VMIN);
    assert_int_equal(access, APP_HOST_ACCESS_READ);
    assert_int_equal(ports->resolve(ports->ctx, "product.dcu.area.voltage.avg", &avg_handle,
                                    &access, reason, sizeof(reason)),
                     0);
    assert_int_equal(avg_handle, DCU_TAG_VAVG);
    assert_int_equal(ports->resolve(ports->ctx, "no.such.point", &min_handle, &access, reason,
                                    sizeof(reason)),
                     -1);
    assert_string_equal(reason, "not_found");

    uint32_t demo_slot = point_slot_of(f.host_db, "demo", "value");
    uint32_t other_slot = point_slot_of(f.host_db, "other", "other_value");
    assert_int_equal(ports->resolve(ports->ctx, "app.demo.value", &app_handle, &access, reason,
                                    sizeof(reason)),
                     0);
    assert_int_equal(app_handle, DCU_APP_BASE + demo_slot);
    assert_int_equal(access, APP_HOST_ACCESS_PUBLISH);
    assert_int_equal(ports->resolve(ports->ctx, "app.other.other_value", &other_handle, &access,
                                    reason, sizeof(reason)),
                     0);
    assert_int_equal(other_handle, DCU_APP_BASE + other_slot);
    assert_int_equal(access, APP_HOST_ACCESS_READ);

    /* Authorized product read across scalar qualities and stale slots. */
    seed_product_point(&f, DCU_TAG_VMIN, 231.5, 0, 5000000000ULL);
    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    assert_int_equal(ports->read(ports->ctx, DCU_TAG_VMIN, &sample, reason, sizeof(reason)), 0);
    assert_int_equal(sample.kind, APP_HOST_VALUE_FLOAT);
    assert_float_equal(sample.number, 231.5, 1e-9);
    assert_int_equal(sample.quality, APP_HOST_QUALITY_GOOD);
    assert_int_equal(sample.source_ts, 5000);
    assert_int_equal(ports->allow(ports->ctx, DCU_TAG_VMIN, reason, sizeof(reason)), 0);

    seed_product_point(&f, DCU_TAG_VMIN, 231.0, 1, 5000001000ULL);
    assert_int_equal(ports->read(ports->ctx, DCU_TAG_VMIN, &sample, reason, sizeof(reason)), 0);
    assert_int_equal(sample.quality, APP_HOST_QUALITY_BAD);
    seed_product_point(&f, DCU_TAG_VMIN, 231.0, 2, 5000002000ULL);
    assert_int_equal(ports->read(ports->ctx, DCU_TAG_VMIN, &sample, reason, sizeof(reason)), 0);
    assert_int_equal(sample.quality, APP_HOST_QUALITY_UNCERTAIN);

    /* A non-F64 slot is rejected as stale, not coerced. */
    int dense = dcu_tag_map_fn(DCU_TAG_VMIN, 0);
    assert_true(dense >= 0);
    point_slot_t raw;
    memset(&raw, 0, sizeof(raw));
    raw.handle = (uint32_t)dense;
    raw.value_type = (uint8_t)EDGE_VAL_I64;
    raw.flags = EDGE_POINT_FLAG_VALID;
    raw.val.i64 = 5;
    assert_int_equal(point_store_write(f.host.store, (uint32_t)dense, &raw), 0);
    assert_int_equal(ports->read(ports->ctx, DCU_TAG_VMIN, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "stale");
    seed_product_point(&f, DCU_TAG_VMIN, 232.0, 0, 5000003000ULL);

    /* Denied reads: scope miss, app point owned by caller, cross-app point. */
    assert_int_equal(ports->read(ports->ctx, DCU_TAG_VAVG, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports->allow(ports->ctx, DCU_TAG_VAVG, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports->read(ports->ctx, app_handle, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports->read(ports->ctx, other_handle, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");

    /* Authorized publish of own points plus kind/scope/fail-closed matrix. */
    app_host_sample_t out;
    memset(&out, 0, sizeof(out));
    out.kind = APP_HOST_VALUE_FLOAT;
    out.number = 42.25;
    out.quality = APP_HOST_QUALITY_GOOD;
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), 0);
    point_slot_t published;
    bool stale = true;
    assert_int_equal(point_store_read(f.host.store, app_handle, &published, &stale), 0);
    assert_false(stale);
    assert_float_equal(published.val.f64, 42.25, 1e-9);

    out.kind = APP_HOST_VALUE_INTEGER;
    out.integer = 7;
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), 0);
    assert_int_equal(point_store_read(f.host.store, app_handle, &published, &stale), 0);
    assert_float_equal(published.val.f64, 7.0, 1e-9);

    out.kind = APP_HOST_VALUE_BOOLEAN;
    out.boolean = 1;
    out.quality = APP_HOST_QUALITY_BAD;
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), 0);
    assert_int_equal(point_store_read(f.host.store, app_handle, &published, &stale), 0);
    assert_float_equal(published.val.f64, 1.0, 1e-9);
    assert_int_equal(published.quality, (uint8_t)EDGE_QUAL_BAD);
    out.kind = APP_HOST_VALUE_BOOLEAN;
    out.boolean = 0;
    out.quality = APP_HOST_QUALITY_UNCERTAIN;
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), 0);
    assert_int_equal(point_store_read(f.host.store, app_handle, &published, &stale), 0);
    assert_float_equal(published.val.f64, 0.0, 1e-9);
    assert_int_equal(published.quality, (uint8_t)EDGE_QUAL_UNCERTAIN);

    out.kind = APP_HOST_VALUE_TEXT;
    snprintf(out.text, sizeof(out.text), "nope");
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "invalid");
    out.kind = APP_HOST_VALUE_FLOAT;
    out.number = 1.0;
    edge_latest_value_port_t saved_lv = f.host.latest_value;
    f.host.latest_value.write = failing_latest_write;
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "internal");
    f.host.latest_value = saved_lv;
    assert_int_equal(ports->publish(ports->ctx, DCU_TAG_VMIN, &out, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports->publish(ports->ctx, DCU_APP_BASE + 999u, &out, reason,
                                    sizeof(reason)),
                     -1);
    assert_string_equal(reason, "not_found");
    assert_int_equal(ports->publish(ports->ctx, other_handle, &out, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports->publish(ports->ctx, app_handle, NULL, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "internal");

    /* Subscribe / event delivery / unsubscribe. */
    host_event_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    int32_t sub_id = 0;
    assert_int_equal(ports->subscribe(ports->ctx, DCU_TAG_VMIN, host_event_cb, &capture, &sub_id,
                                      reason, sizeof(reason)),
                     0);
    assert_true(sub_id > 0);
    pipe_msg_t evt;
    pipe_msg_init_scalar(&evt, DCU_TAG_VMIN, 240.5, 9000000000ULL);
    evt.quality = 1;
    assert_int_equal(datahub_publish(f.host.hub, &evt), 0);
    pump_loop(&f, 2);
    assert_int_equal(capture.count, 1);
    assert_int_equal(capture.handle, DCU_TAG_VMIN);
    assert_int_equal(capture.last.kind, APP_HOST_VALUE_FLOAT);
    assert_float_equal(capture.last.number, 240.5, 1e-9);
    assert_int_equal(capture.last.quality, APP_HOST_QUALITY_BAD);
    assert_int_equal(capture.last.source_ts, 9000);

    assert_int_equal(ports->unsubscribe(ports->ctx, sub_id), 0);
    pipe_msg_init_scalar(&evt, DCU_TAG_VMIN, 241.5, 9000001000ULL);
    assert_int_equal(datahub_publish(f.host.hub, &evt), 0);
    pump_loop(&f, 2);
    assert_int_equal(capture.count, 1);
    assert_int_equal(ports->unsubscribe(ports->ctx, sub_id), -1);
    assert_int_equal(ports->unsubscribe(ports->ctx, 0), -1);

    /* Subscribe error paths. */
    assert_int_equal(ports->subscribe(ports->ctx, 0, host_event_cb, &capture, &sub_id, reason,
                                      sizeof(reason)),
                     -1);
    assert_string_equal(reason, "invalid");
    assert_int_equal(ports->subscribe(ports->ctx, app_handle, host_event_cb, &capture, &sub_id,
                                      reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports->subscribe(ports->ctx, 12345, host_event_cb, &capture, &sub_id, reason,
                                      sizeof(reason)),
                     -1);
    assert_string_equal(reason, "not_found");
    assert_int_equal(ports->subscribe(ports->ctx, DCU_TAG_VMIN, NULL, &capture, &sub_id, reason,
                                      sizeof(reason)),
                     -1);
    assert_string_equal(reason, "internal");

    /* DataHub capacity: 64 concurrent subscriptions then quota denial. */
    int32_t subs[DATAHUB_MAX_SUBSCRIBERS];
    for (size_t i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        subs[i] = 0;
        assert_int_equal(f.host.product.subscribe(&f.host, DCU_TAG_VMIN, host_event_cb, &capture,
                                                  &subs[i], reason, sizeof(reason)),
                         0);
    }
    assert_int_equal(f.host.product.subscribe(&f.host, DCU_TAG_VMIN, host_event_cb, &capture,
                                              &sub_id, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_quota");
    for (size_t i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        assert_int_equal(f.host.product.unsubscribe(&f.host, subs[i]), 0);
    }
    assert_int_equal(f.host.product.unsubscribe(&f.host, 0), -1);
    assert_int_equal(f.host.product.publish(&f.host, app_handle, NULL, reason, sizeof(reason)),
                     -1);

    /* Raw DataHub exhaustion makes dcu_subscribe free its bridge and fail. */
    datahub_sub_filter_t filter;
    memset(&filter, 0, sizeof(filter));
    filter.tag_id = DCU_TAG_VMIN;
    int32_t raw_ids[DATAHUB_MAX_SUBSCRIBERS];
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        raw_ids[i] = datahub_subscribe_filtered(f.host.hub, &filter, dummy_hub_cb, NULL);
        assert_true(raw_ids[i] > 0);
    }
    assert_int_equal(f.host.product.subscribe(&f.host, DCU_TAG_VMIN, host_event_cb, &capture,
                                              &sub_id, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_quota");
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        assert_int_equal(datahub_unsubscribe(f.host.hub, raw_ids[i]), 0);
    }

    /* Settings and app-private KV through the Host ports. */
    char out_text[128];
    memset(out_text, 0, sizeof(out_text));
    assert_int_equal(ports->setting_get(ports->ctx, "threshold", out_text, sizeof(out_text),
                                        reason, sizeof(reason)),
                     0);
    assert_string_equal(out_text, "240");
    assert_int_equal(ports->setting_get(ports->ctx, "level", out_text, sizeof(out_text), reason,
                                        sizeof(reason)),
                     0);
    assert_string_equal(out_text, "5");
    assert_int_equal(ports->setting_get(ports->ctx, "missing", out_text, sizeof(out_text), reason,
                                        sizeof(reason)),
                     -1);
    assert_int_equal(ports->setting_get(ports->ctx, NULL, out_text, sizeof(out_text), reason,
                                        sizeof(reason)),
                     -1);

    assert_int_equal(ports->kv_set(ports->ctx, "k1", "\"v1\"", reason, sizeof(reason)), 0);
    memset(out_text, 0, sizeof(out_text));
    assert_int_equal(ports->kv_get(ports->ctx, "k1", out_text, sizeof(out_text), reason,
                                   sizeof(reason)),
                     0);
    assert_string_equal(out_text, "\"v1\"");
    assert_int_equal(ports->kv_get(ports->ctx, "nope", out_text, sizeof(out_text), reason,
                                   sizeof(reason)),
                     -1);
    assert_string_equal(reason, "not_found");
    assert_int_equal(ports->kv_get(ports->ctx, "k1", out_text, 0, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "internal");
    assert_int_equal(ports->kv_set(ports->ctx, "k1", NULL, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "internal");
    assert_int_equal(ports->kv_delete(ports->ctx, "k1", reason, sizeof(reason)), 0);
    assert_int_equal(ports->kv_get(ports->ctx, "k1", out_text, sizeof(out_text), reason,
                                   sizeof(reason)),
                     -1);
    assert_string_equal(reason, "not_found");
    assert_int_equal(ports->kv_delete(ports->ctx, "k1", reason, sizeof(reason)), 0);
    assert_int_equal(ports->kv_delete(ports->ctx, "", reason, sizeof(reason)), -1);
    assert_string_equal(reason, "internal");
    char *oversize = malloc(APP_HOST_KV_VALUE_MAX + 2);
    assert_non_null(oversize);
    memset(oversize, 'a', APP_HOST_KV_VALUE_MAX + 1);
    oversize[APP_HOST_KV_VALUE_MAX + 1] = '\0';
    assert_int_equal(ports->kv_set(ports->ctx, "k2", oversize, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "too_large");
    /* Storage quota still rejects cumulative writes under the value cap. */
    memset(oversize, 'b', 1500);
    oversize[1500] = '\0';
    int quota_denied = 0;
    for (int i = 0; i < 16; i++) {
        char key[16];
        snprintf(key, sizeof(key), "q%d", i);
        if (ports->kv_set(ports->ctx, key, oversize, reason, sizeof(reason)) != 0) {
            assert_string_equal(reason, "denied_quota");
            quota_denied = 1;
            break;
        }
    }
    assert_int_equal(quota_denied, 1);
    /* Oversized legacy rows fail closed on kv_get instead of overflowing. */
    sqlite3 *kv_db = (sqlite3 *)sqlite_svc_get_db_handle(f.host_db);
    sqlite3_stmt *raw_stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(
                         kv_db,
                         "INSERT OR REPLACE INTO app_kv(app_id,key,value,updated_at) "
                         "VALUES(?,?,?,1);",
                         -1, &raw_stmt, NULL),
                     SQLITE_OK);
    char *raw_blob = malloc(4096);
    assert_non_null(raw_blob);
    memset(raw_blob, 'z', 4096);
    sqlite3_bind_text(raw_stmt, 1, "demo", -1, SQLITE_STATIC);
    sqlite3_bind_text(raw_stmt, 2, "legacy_big", -1, SQLITE_STATIC);
    sqlite3_bind_blob(raw_stmt, 3, raw_blob, 4096, SQLITE_STATIC);
    assert_int_equal(sqlite3_step(raw_stmt), SQLITE_DONE);
    sqlite3_finalize(raw_stmt);
    free(raw_blob);
    char tiny[16];
    memset(tiny, 0x5a, sizeof(tiny));
    assert_int_equal(ports->kv_get(ports->ctx, "legacy_big", tiny, sizeof(tiny), reason,
                                   sizeof(reason)),
                     -1);
    assert_string_equal(reason, "too_large");
    free(oversize);

    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

static edge_loop_t *test_north_get_loop(void *ctx) {
    return (edge_loop_t *)(void *)ctx;
}

static int test_north_publish(void *ctx, const PipeMsg *msg) {
    (void)ctx;
    (void)msg;
    return 0;
}

static edge_driver_t g_north_fake_driver;

static edge_driver_ctx_t *test_north_driver_create(void *ctx, const char *protocol,
                                                   uint32_t device_id) {
    (void)ctx;
    (void)protocol;
    (void)device_id;
    edge_driver_ctx_t *session = calloc(1, sizeof(edge_driver_ctx_t));
    if (session) session->driver = &g_north_fake_driver;
    return session;
}

static void test_north_driver_destroy(edge_driver_ctx_t *session) {
    free(session);
}

static int count_open_fds(void) {
    DIR *dir = opendir("/proc/self/fd");
    if (!dir) return -1;
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) count++;
    }
    closedir(dir);
    return count;
}

static void test_dcu_north_reconnect_closes_old_handle(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 0);
    char sock_path[400];
    snprintf(sock_path, sizeof(sock_path), "%s/north.sock", f.root);
    setenv("DCU_NORTH_SOCK", sock_path, 1);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);

    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    edge_bus_datahub_port_t bport = {
        .ctx = &f.loop,
        .get_loop = test_north_get_loop,
        .publish = test_north_publish,
    };
    edge_driver_session_port_t drv_port = {
        .ctx = NULL,
        .create = test_north_driver_create,
        .destroy = test_north_driver_destroy,
    };
    bus_orchestrator_t *orch =
        bus_orchestrator_create_in(&storage, &bport, NULL, &drv_port, DCU_NORTH_BUS + 2, 1, 256);
    assert_non_null(orch);
    dcu_north_slave_attach(&f.loop, dcu_node_get_datahub(f.node), orch, NULL);
    int baseline_fds = count_open_fds();
    assert_true(baseline_fds > 0);

    for (int cycle = 0; cycle < 5; cycle++) {
        io_handle_t *prev = bus_orchestrator_get_io(orch, DCU_NORTH_BUS);
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        assert_true(fd >= 0);
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        size_t sock_len = strlen(sock_path);
        assert_true(sock_len < sizeof(addr.sun_path));
        memcpy(addr.sun_path, sock_path, sock_len + 1);
        assert_int_equal(connect(fd, (struct sockaddr *)&addr, sizeof(addr)), 0);
        io_handle_t *now = prev;
        for (int i = 0; i < 500 && (now == NULL || now == prev); i++) {
            uv_run(&f.loop, UV_RUN_NOWAIT);
            now = bus_orchestrator_get_io(orch, DCU_NORTH_BUS);
            if (now == NULL || now == prev) usleep(1000);
        }
        assert_non_null(now);
        assert_true(now != prev);
        close(fd);
        pump_loop(&f, 16);
    }
    int after_fds = count_open_fds();
    /* Only the current connection's handle may stay open; old reconnects are closed. */
    assert_true(after_fds <= baseline_fds + 2);

    io_handle_t *last = bus_orchestrator_get_io(orch, DCU_NORTH_BUS);
    bus_orchestrator_destroy(orch);
    if (last) io_handle_destroy(last);
    pump_loop(&f, 32);
    fixture_close(&f);
    unsetenv("DCU_NORTH_SOCK");
    assert_int_equal(g_teardown_ok, 1);
}

static void test_dcu_host_ports_revocation_fail_closed(void **state) {
    (void)state;
    fixture_t f;
    memset(&f, 0, sizeof(f));
    host_open(&f);
    app_host_ports_t *ports = &f.ports;

    char reason[160] = "";
    uint32_t min_handle = 0, app_handle = 0;
    uint8_t access = 0;
    assert_int_equal(ports->resolve(ports->ctx, "product.dcu.area.voltage.min", &min_handle,
                                    &access, reason, sizeof(reason)),
                     0);
    assert_int_equal(ports->resolve(ports->ctx, "app.demo.value", &app_handle, &access, reason,
                                    sizeof(reason)),
                     0);
    seed_product_point(&f, DCU_TAG_VMIN, 220.0, 0, 5000000000ULL);
    app_host_sample_t sample;
    assert_int_equal(ports->read(ports->ctx, min_handle, &sample, reason, sizeof(reason)), 0);

    edge_authz_store_t store = edge_authz_sqlite_store(f.host_db);
    assert_int_equal(edge_authz_revoke_grant(&store, "demo", "tags.read", 2000),
                     EDGE_AUTHZ_OK);
    assert_int_equal(edge_authz_revoke_grant(&store, "demo", "points.publish", 2000),
                     EDGE_AUTHZ_OK);
    assert_int_equal(app_grant_cache_sqlite_load(f.host_db, f.cache), 0);

    assert_int_equal(ports->read(ports->ctx, min_handle, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_revoked");
    assert_int_equal(ports->allow(ports->ctx, min_handle, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_revoked");
    app_host_sample_t out;
    memset(&out, 0, sizeof(out));
    out.kind = APP_HOST_VALUE_FLOAT;
    out.number = 1.0;
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_revoked");
    int32_t sub_id = 0;
    assert_int_equal(ports->subscribe(ports->ctx, min_handle, host_event_cb, NULL, &sub_id,
                                      reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_revoked");

    /* A handle resolved after the revoke is simply not granted. */
    assert_int_equal(ports->resolve(ports->ctx, "product.dcu.area.voltage.min", &min_handle,
                                    &access, reason, sizeof(reason)),
                     0);
    assert_int_equal(ports->read(ports->ctx, min_handle, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_not_granted");
    assert_int_equal(ports->resolve(ports->ctx, "app.demo.value", &app_handle, &access, reason,
                                    sizeof(reason)),
                     0);
    assert_int_equal(ports->publish(ports->ctx, app_handle, &out, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_not_granted");

    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

static void test_platform_mcp_hub_and_contributes_lifecycle(void **state) {
    (void)state;
    fixture_t f;
    fixture_open(&f, 1);
    rest_control_port_t *p = &f.port;
    mcp_bus_hub_t *hub = dcu_app_platform_get_mcp_hub(f.platform);
    assert_non_null(hub);
    assert_null(dcu_app_platform_get_mcp_hub(NULL));

    const char *contrib_v1 =
        "{\"mcp\":{\"tools\":[{\"name\":\"app.dcu-demo.alpha\",\"description\":\"alpha\","
        "\"action_id\":\"act-alpha\",\"securityLevel\":\"L2\","
        "\"interlockRule\":\"prevent_misclose_breaker\"}]},"
        "\"schedules\":[{\"task_id\":\"task-daily\",\"cron\":\"30 12 * * 1\"}]}";
    char *manifest = manifest_build_v2("dcu-demo", "1.0.0", contrib_v1);
    assert_int_equal(p->install_app(p->ctx, manifest, "x", 0, NULL, NULL, 0, "mcp-1"), 0);
    free(manifest);
    pump_loop(&f, 8);
    assert_false(hub_has_tool(hub, "app.dcu-demo.alpha"));

    assert_int_equal(p->approve_grant(p->ctx, "dcu-demo", "mcp.tools",
                                      "[\"app.dcu-demo.alpha\"]", "test", 0, 1, "tester"),
                     0);
    assert_true(hub_has_tool(hub, "app.dcu-demo.alpha"));
    assert_int_equal(p->approve_grant(p->ctx, "dcu-demo", "schedule.cron",
                                      "[\"task-daily\"]", "test", 0, 1, "tester"),
                     0);
    assert_int_equal(dcu_app_platform_schedule_count(f.platform, "dcu-demo"), 1);

    /* Product hub enforces L0..L3 before any action_invoke reaches the app. */
    char *resp = hub_dispatch_tool(hub, "app.dcu-demo.alpha", "{}", MCP_SEC_L0_SAFE_READ);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    free(resp);
    resp = hub_dispatch_tool(hub, "app.dcu-demo.alpha", "{}", MCP_SEC_L1_PARAM_TUNING);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    free(resp);
    resp = hub_dispatch_tool(hub, "app.dcu-demo.alpha", "{}", MCP_SEC_L2_CRITICAL_ACTION);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32001"));
    assert_non_null(strstr(resp, "interlock fails closed"));
    free(resp);

    /* Upgrade replaces tools and clears/re-adds the same task_id schedule. */
    assert_int_equal(p->approve_grant(p->ctx, "dcu-demo", "mcp.tools",
                                      "[\"app.dcu-demo.beta\"]", "test", 0, 1, "tester"),
                     0);
    const char *contrib_v11 =
        "{\"mcp\":{\"tools\":[{\"name\":\"app.dcu-demo.beta\",\"description\":\"beta\","
        "\"action_id\":\"act-beta\",\"securityLevel\":\"L2\","
        "\"interlockRule\":\"none\"}]},"
        "\"schedules\":[{\"task_id\":\"task-daily\",\"cron\":\"*/5 * * * *\"}]}";
    char *upgrade = manifest_build_v2("dcu-demo", "1.1.0", contrib_v11);
    assert_int_equal(p->upgrade_app(p->ctx, upgrade, NULL, 0, "mcp-up"), 0);
    free(upgrade);
    pump_loop(&f, 16);
    assert_false(hub_has_tool(hub, "app.dcu-demo.alpha"));
    assert_true(hub_has_tool(hub, "app.dcu-demo.beta"));
    assert_int_equal(dcu_app_platform_schedule_count(f.platform, "dcu-demo"), 1);

    /* Revoking grants disarms cron and unregisters MCP tools immediately. */
    assert_int_equal(p->revoke_grant(p->ctx, "dcu-demo", "mcp.tools"), 0);
    assert_false(hub_has_tool(hub, "app.dcu-demo.beta"));
    assert_int_equal(dcu_app_platform_schedule_count(f.platform, "dcu-demo"), 1);
    assert_int_equal(p->revoke_grant(p->ctx, "dcu-demo", "schedule.cron"), 0);
    assert_int_equal(dcu_app_platform_schedule_count(f.platform, "dcu-demo"), 0);

    /* Restore grants, then boot restore from the persisted manifest JSON. */
    assert_int_equal(p->approve_grant(p->ctx, "dcu-demo", "mcp.tools",
                                      "[\"app.dcu-demo.beta\"]", "test", 0, 1, "tester"),
                     0);
    assert_int_equal(p->approve_grant(p->ctx, "dcu-demo", "schedule.cron",
                                      "[\"task-daily\"]", "test", 0, 1, "tester"),
                     0);
    assert_true(hub_has_tool(hub, "app.dcu-demo.beta"));
    dcu_app_platform_destroy(f.platform);
    f.platform = NULL;
    pump_loop(&f, 16);
    platform_open(&f);
    p = &f.port;
    hub = dcu_app_platform_get_mcp_hub(f.platform);
    assert_non_null(hub);
    assert_false(hub_has_tool(hub, "app.dcu-demo.beta"));
    assert_int_equal(dcu_app_platform_restore(f.platform), 1);
    pump_loop(&f, 16);
    assert_true(hub_has_tool(hub, "app.dcu-demo.beta"));
    assert_int_equal(dcu_app_platform_schedule_count(f.platform, "dcu-demo"), 1);

    /* Uninstall clears contributions and alarms; >8 cycles cannot exhaust slots. */
    assert_int_equal(dcu_node_app_alarm_raise(f.node, "app.dcu-demo", "uninstall.alarm",
                                              "warn", "d", 1),
                     0);
    assert_int_equal(p->uninstall_app(p->ctx, "dcu-demo", "purge", NULL), 0);
    pump_loop(&f, 16);
    assert_false(hub_has_tool(hub, "app.dcu-demo.beta"));
    const dcu_soe_event_engine_t *soe = dcu_node_get_soe_engine(f.node);
    assert_non_null(soe);
    assert_int_equal(dcu_soe_app_alarm_active(soe, "app.dcu-demo", "uninstall.alarm"), 0);
    for (int i = 0; i < 10; i++) {
        char id[32];
        char tool[64];
        char scope[80];
        char contrib[512];
        snprintf(id, sizeof(id), "cycle-%d", i);
        snprintf(tool, sizeof(tool), "app.%s.tool", id);
        snprintf(scope, sizeof(scope), "[\"%s\"]", tool);
        snprintf(contrib, sizeof(contrib),
                 "{\"mcp\":{\"tools\":[{\"name\":\"%s\",\"action_id\":\"act\","
                 "\"securityLevel\":\"L0\",\"interlockRule\":\"none\"}]},"
                 "\"schedules\":[{\"task_id\":\"task-%d\",\"cron\":\"* * * * *\"}]}",
                 tool, i);
        char *m = manifest_build_v2(id, "1.0.0", contrib);
        char cyc_key[32];
        snprintf(cyc_key, sizeof(cyc_key), "cyc-%d", i);
        assert_int_equal(p->install_app(p->ctx, m, "x", 0, NULL, NULL, 0, cyc_key), 0);
        free(m);
        pump_loop(&f, 8);
        assert_int_equal(p->approve_grant(p->ctx, id, "mcp.tools", scope, "test", 0, 1,
                                          "tester"),
                         0);
        char task_scope[64];
        snprintf(task_scope, sizeof(task_scope), "[\"task-%d\"]", i);
        assert_int_equal(p->approve_grant(p->ctx, id, "schedule.cron", task_scope, "test", 0, 1,
                                          "tester"),
                         0);
        assert_true(hub_has_tool(hub, tool));
        assert_int_equal(dcu_app_platform_schedule_count(f.platform, id), 1);
        assert_int_equal(p->uninstall_app(p->ctx, id, "purge", NULL), 0);
        pump_loop(&f, 30);
        assert_false(hub_has_tool(hub, tool));
    }
    fixture_close(&f);
    assert_int_equal(g_teardown_ok, 1);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_platform_create_fail_closed),
        cmocka_unit_test(test_platform_keyring_and_invalid_packages),
        cmocka_unit_test(test_platform_install_settings_lifecycle),
        cmocka_unit_test(test_platform_uninstall_data_dir_purge),
        cmocka_unit_test(test_platform_upgrade_and_grants),
        cmocka_unit_test(test_platform_upgrade_package_id_must_match),
        cmocka_unit_test(test_platform_execution_profile_native_maps_to_launcher),
        cmocka_unit_test(test_platform_package_persist_rollback_idempotency),
        cmocka_unit_test(test_platform_grants_secrets_time_registry),
        cmocka_unit_test(test_dcu_host_ports_authorized),
        cmocka_unit_test(test_dcu_host_ports_revocation_fail_closed),
        cmocka_unit_test(test_platform_mcp_hub_and_contributes_lifecycle),
        cmocka_unit_test(test_dcu_north_reconnect_closes_old_handle),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
