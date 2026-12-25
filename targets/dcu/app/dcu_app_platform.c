/**
 * @file dcu_app_platform.c
 * @brief DCU composition root for the shared app platform.
 */

#include "dcu_app_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cjson/cJSON.h>
#include <sqlite3.h>

#include "app_grant_cache_sqlite.h"
#include "app_host_runtime.h"
#include "app_repo_sqlite.h"
#include "app_settings_sqlite.h"
#include "dcu_app_host_ports.h"
#include "dcu_device_io.h"
#include "dcu_node.h"
#include "dcu_router.h"
#include "edge_app_data.h"
#include "edge_app_platform_common.h"
#include "edge_app_task_sqlite.h"
#include "edge_launcher_client.h"
#include "edge_launcher_env.h"
#include "edge_log.h"
#include "edge_registry_snapshot.h"
#include "edge_time_trust.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_settings.h"
#include "edgeos/app_task.h"
#include "edgeos/edge_app_export.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_authz.h"
#include "edgeos/edge_eapp.h"
#include "edgeos/edge_mcp_bus.h"
#include "point_store.h"
#include "sqlite_service.h"

#include "config_load.h"

#define DCU_APP_PLATFORM_CONSUMERS 8
#define DCU_APP_BASE_DEFAULT (MAX_METERS * DCU_SLOTS_PER_DEVICE)

typedef struct {
    char name[64];
    unsigned long long applied_generation;
    uint64_t last_seen_ms;
} dcu_consumer_t;

struct dcu_app_platform_s {
    uv_loop_t *loop;
    dcu_node_t *node;
    sqlite_svc_t *db;
    edge_app_mgr_t *mgr;
    void *mgr_mem;
    app_host_runtime_t *runtime;
    mcp_bus_hub_t *mcp_hub;
    app_grant_cache_t *grants;
    void *grants_mem;
    dcu_app_host_ctx_t host;
    edge_eapp_key_t keys[EDGE_EAPP_KEYRING_MAX];
    size_t key_count;
    dcu_consumer_t consumers[DCU_APP_PLATFORM_CONSUMERS];
    size_t consumer_count;
    char product_profile[APP_SPEC_PROFILE_SIZE];
    char apps_dir[512];
    char data_root[512];
    char registry_dir[512];
    edge_app_platform_runtime_ops_t runtime_ops;
    edge_app_platform_lifecycle_t lifecycle;
};

static const edge_app_platform_config_t dcu_platform_config = {.get = dcu_config_get};

static const edge_app_platform_keyring_opts_t dcu_keyring_opts = {
    .single_key_trust = 2,
    .allow_pubkey_file = false,
    .clamp_keyring_trust = false,
    .fallback_when_ring_empty = false,
};

static int _dcu_mcp_read_safety_state(void *ctx, mcp_bus_safety_state_t *out) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->node || !out) return -1;
    memset(out, 0, sizeof(*out));
    const edge_latest_value_port_t *lv = dcu_node_get_latest_value_port(platform->node);
    if (!lv || !lv->read_device) return -1;
    PipeMsg msg;
    int any = 0;
    if (lv->read_device(lv->ctx, OAD_CURRENT, 0, &msg) == 0 && isfinite(msg.payload.val.f)) {
        out->load_current_a = msg.payload.val.f;
        out->valid_mask |= MCP_SAFETY_LOAD_CURRENT;
        any = 1;
    }
    if (lv->read_device(lv->ctx, OAD_VOLTAGE, 0, &msg) == 0 && isfinite(msg.payload.val.f)) {
        out->bus_voltage_v = msg.payload.val.f;
        out->valid_mask |= MCP_SAFETY_BUS_VOLTAGE;
        any = 1;
    }
    return any ? 0 : -1;
}

static int _dcu_mcp_verify_supervisor(void *ctx, const char *operator_id, const char *token) {
    (void)ctx;
    (void)operator_id;
    const char *expected = dcu_config_get("EDGEOS_SUPERVISOR_TOKEN");
    if (!expected || !expected[0] || !token || !token[0]) return 0;
    size_t expected_len = strlen(expected);
    size_t token_len = strlen(token);
    size_t n = expected_len > token_len ? expected_len : token_len;
    unsigned char diff = (unsigned char)(expected_len ^ token_len);
    for (size_t i = 0; i < n; i++) {
        unsigned char a = i < expected_len ? (unsigned char)expected[i] : 0;
        unsigned char b = i < token_len ? (unsigned char)token[i] : 0;
        diff |= (unsigned char)(a ^ b);
    }
    return diff == 0 ? 1 : 0;
}

static int init_mcp_hub(dcu_app_platform_t *platform, uv_loop_t *loop) {
    edge_mcp_env_t env;
    memset(&env, 0, sizeof(env));
    env.loop = loop;
    mcp_bus_security_port_t security = {
        .ctx = platform,
        .read_safety_state = _dcu_mcp_read_safety_state,
        .verify_supervisor = _dcu_mcp_verify_supervisor,
    };
    platform->mcp_hub = mcp_bus_hub_create_with_security(&env, &security);
    return platform->mcp_hub ? 0 : -1;
}

app_execution_profile_t dcu_app_platform_execution_profile(const app_manifest_t *m) {
    return edge_app_platform_execution_profile(m);
}

static int64_t dcu_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void dcu_task_finish(dcu_app_platform_t *platform, const char *task_id,
                            edge_app_task_state_t state, const char *reason) {
    if (!task_id || !task_id[0]) return;
    char result[256];
    snprintf(result, sizeof(result), "{\"reason\":\"%s\"}", reason ? reason : "");
    (void)edge_app_platform_task_finish(platform->db, task_id, state, result, dcu_now_ms());
}

static void publish_snapshot(dcu_app_platform_t *platform);

static int start_app(dcu_app_platform_t *platform, const char *app_id) {
    app_manifest_t manifest;
    if (edge_app_mgr_get_app(platform->mgr, app_id, &manifest) != 0) return -ENOENT;
    if (manifest.state == APP_STATE_UNINSTALLED) return -1;
    app_limits_t limits;
    if (edge_app_mgr_get_limits(platform->mgr, app_id, &limits) != 0) return -1;
    uint32_t heap_kb = limits.heap_kb ? limits.heap_kb
                                      : (manifest.heap_limit_kb ? manifest.heap_limit_kb : 64);
    if (platform->runtime) {
        app_host_runtime_stop_now(platform->runtime, app_id);
        if (app_host_runtime_start_ex(platform->runtime, app_id, manifest.wasm_path, heap_kb, 64,
                                      limits.pids_max, limits.cpu_ms_per_sec,
                                      limits.calls_per_sec, limits.publish_per_sec,
                                      manifest.tick_ms,
                                      edge_app_platform_execution_profile(&manifest)) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppPlatform: app-host start failed for %s", app_id);
            return -1;
        }
    }
    int rc = edge_app_mgr_start(platform->mgr, app_id);
    publish_snapshot(platform);
    return rc == 0 ? 0 : -1;
}

static int stop_app(dcu_app_platform_t *platform, const char *app_id) {
    if (platform->runtime) app_host_runtime_stop_now(platform->runtime, app_id);
    int rc = edge_app_mgr_stop(platform->mgr, app_id);
    publish_snapshot(platform);
    return rc == 0 ? 0 : -1;
}

static void publish_snapshot(dcu_app_platform_t *platform) {
    if (!platform || !platform->db) return;
    (void)edge_app_platform_publish_snapshot(platform->db, platform->registry_dir, NULL,
                                             "AppPlatform: snapshot failed");
}

static int refresh_grants(dcu_app_platform_t *platform) {
    if (!platform) return -1;
    int rc = app_grant_cache_sqlite_load(platform->db, platform->grants);
    if (rc == 0 && platform->runtime) app_host_runtime_refresh_contributes(platform->runtime);
    return rc;
}

static int approve_grant(dcu_app_platform_t *platform, const char *app_id, const char *capability,
                         const char *scope_json, const char *purpose, uint64_t expires_at,
                         uint8_t sensitivity_max, const char *actor) {
    int rc = edge_app_platform_approve_grant(platform->db, app_id, capability, scope_json, purpose,
                                             expires_at, sensitivity_max, actor, true, NULL, NULL,
                                             0, NULL, 0);
    if (rc != 0) return -1;
    refresh_grants(platform);
    publish_snapshot(platform);
    return 0;
}

static int revoke_grant(dcu_app_platform_t *platform, const char *app_id,
                        const char *capability) {
    int rc =
        edge_app_platform_revoke_grant(platform->db, app_id, capability, true, NULL, NULL, 0);
    if (rc != 0) return -1;
    refresh_grants(platform);
    publish_snapshot(platform);
    return 0;
}

/* ---- REST control port callbacks ---------------------------------------- */

static const char *dcu_apps_health(void *ctx, const char *app_id) {
    return app_host_runtime_app_health((const app_host_runtime_t *)ctx, app_id);
}

static char *port_apps_json(void *ctx) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    const edge_app_repo_t *repo = edge_app_mgr_get_repo(platform->mgr);
    app_manifest_t apps[64];
    int count = (repo && repo->list_apps) ? repo->list_apps(repo->ctx, apps, 64) : 0;
    const edge_app_platform_apps_json_opts_t opts = {
        .apps_root = platform->apps_dir,
        .data_root = platform->data_root,
        .health = platform->runtime ? dcu_apps_health : NULL,
        .health_ctx = platform->runtime,
        .include_desired_state = true,
    };
    return edge_app_platform_apps_json(apps, count, &opts);
}

static int port_install_package(void *ctx, const uint8_t *data, size_t len,
                                const char *idempotency_key,
                                const uint8_t expected_pubkey[32]) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || platform->key_count == 0) return -1;
    edge_eapp_package_t package;
    char reason[EDGE_EAPP_REASON_SIZE];
    if (edge_eapp_validate(data, len, platform->keys, platform->key_count, &package, reason,
                           sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: package rejected: %s", reason);
        return -1;
    }
    if (expected_pubkey &&
        memcmp(expected_pubkey, package.signer_key, EDGE_EAPP_PUBLIC_KEY_LEN) != 0) {
        edge_eapp_package_free(&package);
        return -1;
    }
    int rc = edge_app_platform_install(&platform->lifecycle, package.manifest_json, package.wasm,
                                       package.wasm_len, idempotency_key, data, len);
    edge_eapp_package_free(&package);
    return rc;
}

static int port_install_app(void *ctx, const char *manifest_json, const char *name,
                            uint32_t trigger_tag, const char *entry_func, const void *wasm,
                            size_t wasm_len, const char *idempotency_key) {
    (void)name;
    (void)trigger_tag;
    (void)entry_func;
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !manifest_json) return -1;
    return edge_app_platform_install(&platform->lifecycle, manifest_json, wasm, wasm_len,
                                     idempotency_key, NULL, 0);
}

static int port_start_app(void *ctx, const char *app_id) {
    return start_app((dcu_app_platform_t *)ctx, app_id);
}

static int port_stop_app(void *ctx, const char *app_id) {
    return stop_app((dcu_app_platform_t *)ctx, app_id);
}

static int port_uninstall_app(void *ctx, const char *app_id, const char *disposition,
                              const char *export_path) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform) return -1;
    return edge_app_platform_uninstall(&platform->lifecycle, app_id, disposition, export_path);
}

static int port_upgrade_app(void *ctx, const char *manifest_json, const void *wasm,
                            size_t wasm_len, const char *idempotency_key) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform) return -1;
    return edge_app_platform_upgrade(&platform->lifecycle, manifest_json, wasm, wasm_len,
                                     idempotency_key, NULL, 0);
}

static int port_upgrade_package(void *ctx, const char *app_id, const uint8_t *data, size_t len,
                                const char *idempotency_key) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    edge_eapp_package_t package;
    char reason[EDGE_EAPP_REASON_SIZE];
    if (edge_eapp_validate(data, len, platform->keys, platform->key_count, &package, reason,
                           sizeof(reason)) != 0) {
        return -1;
    }
    app_manifest_t manifest;
    if (!app_id || edge_app_mgr_parse_manifest_json(package.manifest_json, &manifest) != 0 ||
        strcmp(manifest.id, app_id) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: upgrade package id mismatch for %s",
                 app_id ? app_id : "?");
        edge_eapp_package_free(&package);
        return -1;
    }
    int rc = edge_app_platform_upgrade(&platform->lifecycle, package.manifest_json, package.wasm,
                                       package.wasm_len, idempotency_key, data, len);
    edge_eapp_package_free(&package);
    return rc;
}

static int port_rollback_app(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->mgr || !app_id || !app_id[0]) return -1;
    app_manifest_t current;
    if (edge_app_mgr_get_app(platform->mgr, app_id, &current) != 0 ||
        current.state == APP_STATE_UNINSTALLED || !current.prev_version[0]) {
        return -1;
    }
    return edge_app_platform_rollback_async(&platform->lifecycle, app_id);
}

static int port_approve_grant(void *ctx, const char *app_id, const char *capability,
                              const char *scope_json, const char *purpose, uint64_t expires_at,
                              uint8_t sensitivity_max, const char *actor) {
    return approve_grant((dcu_app_platform_t *)ctx, app_id, capability, scope_json, purpose,
                         expires_at, sensitivity_max, actor);
}

static int port_revoke_grant(void *ctx, const char *app_id, const char *capability) {
    return revoke_grant((dcu_app_platform_t *)ctx, app_id, capability);
}

static const char *device_key_path(void *ctx) {
    (void)ctx;
    return dcu_config_get("EDGEC_DEVICE_KEY_PATH");
}

static int port_secret_set(void *ctx, const char *app_id, const char *name, const void *value,
                           size_t len, char *reason, size_t reason_size) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->db) return -1;
    return edge_app_platform_secret_set(platform->db, device_key_path, NULL, app_id, name, value,
                                        len, reason, reason_size);
}

static int port_secret_delete(void *ctx, const char *app_id, const char *name) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->db) return -1;
    return edge_app_platform_secret_delete(platform->db, device_key_path, NULL, app_id, name);
}

static char *port_secret_list(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->db) return strdup("[]");
    return edge_app_platform_secret_list_json(platform->db, device_key_path, NULL, app_id, true);
}

static char *port_grants_json(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    return edge_app_platform_grants_json(platform->db, app_id, false);
}

static int port_settings_set(void *ctx, const char *app_id, const char *key,
                             const char *value_json, char *reason, size_t reason_size) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    const edge_app_platform_runtime_ops_t *runtime =
        (platform && platform->runtime) ? &platform->runtime_ops : NULL;
    return edge_app_platform_settings_set(platform ? platform->db : NULL, runtime, app_id, key,
                                          value_json, reason, reason_size);
}

static char *port_time_status_json(void *ctx) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    edge_time_info_t info;
    char reason[EDGE_TIME_TRUST_REASON_SIZE];
    if (edge_time_trust_get(platform->db, edge_time_now_wall_ms(),
                            edge_time_now_monotonic_ms(), &info, reason,
                            sizeof(reason)) != 0) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "state", edge_time_state_name(info.state));
    cJSON_AddNumberToObject(o, "wall_ms", (double)info.wall_ms);
    cJSON_AddNumberToObject(o, "monotonic_ms", (double)info.monotonic_ms);
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return json;
}

static int port_time_mark(void *ctx, uint64_t epoch_ms, char *reason, size_t reason_size) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    uint64_t wall = epoch_ms ? epoch_ms : edge_time_now_wall_ms();
    return edge_time_trust_mark(platform->db, wall, edge_time_now_monotonic_ms(), reason,
                                reason_size);
}

static char *port_registry_status_json(void *ctx, const char *app_id) {
    (void)app_id;
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    edge_registry_consumer_t consumers[DCU_APP_PLATFORM_CONSUMERS];
    for (size_t i = 0; i < platform->consumer_count; i++) {
        memset(&consumers[i], 0, sizeof(consumers[i]));
        snprintf(consumers[i].name, sizeof(consumers[i].name), "%s",
                 platform->consumers[i].name);
        consumers[i].applied_generation = platform->consumers[i].applied_generation;
    }
    return edge_registry_status_json(platform->db, consumers, platform->consumer_count);
}

static char *port_registry_snapshot(void *ctx) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    char path[512];
    char reason[160];
    if (edge_registry_snapshot_publish(platform->db, platform->registry_dir, path, sizeof(path),
                                       reason, sizeof(reason)) != 0) {
        return NULL;
    }
    unsigned long long generation = 0;
    (void)edge_app_platform_registry_generation(platform->db, &generation);
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "status", "ok");
    cJSON_AddStringToObject(o, "path", path);
    cJSON_AddNumberToObject(o, "generation", (double)generation);
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return json;
}

static int port_consumer_heartbeat(void *ctx, const char *name,
                                   unsigned long long applied_generation) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!name) return -1;
    for (size_t i = 0; i < platform->consumer_count; i++) {
        if (strcmp(platform->consumers[i].name, name) == 0) {
            platform->consumers[i].applied_generation = applied_generation;
            return 0;
        }
    }
    if (platform->consumer_count >= DCU_APP_PLATFORM_CONSUMERS) return -1;
    dcu_consumer_t *consumer = &platform->consumers[platform->consumer_count++];
    snprintf(consumer->name, sizeof(consumer->name), "%s", name);
    consumer->applied_generation = applied_generation;
    return 0;
}

static const char *port_control_write_denial(void *ctx, const char *endpoint) {
    (void)ctx;
    (void)endpoint;
    return "write_disabled";
}

static void on_app_fault(void *ctx, const char *app_id, int64_t status, int term_signal) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !app_id || !platform->runtime) return;
    char reason[96];
    snprintf(reason, sizeof(reason), "app-host exit status=%lld signal=%d", (long long)status,
             term_signal);
    (void)edge_app_mgr_report_fault(platform->mgr, app_id, reason);
    app_manifest_t manifest;
    app_limits_t limits;
    if (edge_app_mgr_get_app(platform->mgr, app_id, &manifest) != 0) return;
    memset(&limits, 0, sizeof(limits));
    (void)edge_app_mgr_get_limits(platform->mgr, app_id, &limits);
    uint32_t heap_kb = limits.heap_kb ? limits.heap_kb
                                      : (manifest.heap_limit_kb ? manifest.heap_limit_kb : 64);
    (void)app_host_runtime_restart_later_ex(
        platform->runtime, app_id, manifest.wasm_path, 100, heap_kb, 64, limits.pids_max,
        limits.cpu_ms_per_sec, limits.calls_per_sec, limits.publish_per_sec, manifest.tick_ms,
        edge_app_platform_execution_profile(&manifest));
}

static void on_app_restarted(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !app_id) return;
    (void)edge_app_mgr_start(platform->mgr, app_id);
    publish_snapshot(platform);
}

static void dcu_runtime_stop(void *ctx, const char *app_id) {
    app_host_runtime_stop((app_host_runtime_t *)ctx, app_id);
}

static void dcu_runtime_stop_now(void *ctx, const char *app_id) {
    app_host_runtime_stop_now((app_host_runtime_t *)ctx, app_id);
}

static int dcu_runtime_register_json(void *ctx, const char *app_id, const char *manifest_json) {
    return app_host_runtime_register_contributes_json((app_host_runtime_t *)ctx, app_id,
                                                      manifest_json);
}

static int dcu_runtime_restore(void *ctx, const char *app_id) {
    return app_host_runtime_restore_contributes((app_host_runtime_t *)ctx, app_id);
}

static void dcu_runtime_unregister(void *ctx, const char *app_id) {
    app_host_runtime_unregister_contributes((app_host_runtime_t *)ctx, app_id);
}

static int dcu_runtime_notify(void *ctx, const char *app_id, const char *key) {
    return app_host_runtime_notify_settings_changed((app_host_runtime_t *)ctx, app_id, key);
}

static const char *dcu_runtime_health(const void *ctx, const char *app_id) {
    return app_host_runtime_app_health((const app_host_runtime_t *)ctx, app_id);
}

static edge_app_platform_task_begin_t dcu_lifecycle_task_begin(void *ctx,
                                                               edge_app_task_kind_t kind,
                                                               const char *idempotency_key,
                                                               edge_app_task_t *task) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    memset(task, 0, sizeof(*task));
    if (!idempotency_key || !idempotency_key[0]) return EDGE_APP_PLATFORM_TASK_RUN;
    return edge_app_platform_task_begin(platform->db, kind, idempotency_key, dcu_now_ms(), task);
}

static void dcu_lifecycle_task_finish(void *ctx, const char *task_id,
                                      edge_app_task_state_t state, const char *reason) {
    dcu_task_finish((dcu_app_platform_t *)ctx, task_id, state, reason);
}

static void dcu_lifecycle_refresh_grants(void *ctx) {
    (void)refresh_grants((dcu_app_platform_t *)ctx);
}

static int dcu_lifecycle_install_complete(void *ctx, const char *app_id, const char *task_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    int start_rc = start_app(platform, app_id);
    if (start_rc != 0) {
        dcu_task_finish(platform, task_id, EDGE_APP_TASK_FAILED, "start failed");
        return start_rc;
    }
    dcu_task_finish(platform, task_id, EDGE_APP_TASK_SUCCEEDED, NULL);
    return 0;
}

static void dcu_lifecycle_upgrade_complete(void *ctx, const char *app_id, const char *task_id,
                                           bool was_running) {
    (void)was_running;
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    app_manifest_t current;
    if (edge_app_mgr_get_app(platform->mgr, app_id, &current) == 0 &&
        current.state == APP_STATE_RUNNING) {
        start_app(platform, app_id);
    } else {
        publish_snapshot(platform);
    }
    dcu_task_finish(platform, task_id, EDGE_APP_TASK_SUCCEEDED, NULL);
}

static void dcu_lifecycle_upgrade_fail(void *ctx, const char *app_id, const char *task_id,
                                       const char *reason) {
    (void)app_id;
    dcu_task_finish((dcu_app_platform_t *)ctx, task_id, EDGE_APP_TASK_FAILED, reason);
}

static void dcu_lifecycle_rollback_after_restore(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (platform->runtime) {
        app_host_runtime_stop_now(platform->runtime, app_id);
        (void)app_host_runtime_restore_contributes(platform->runtime, app_id);
        (void)refresh_grants(platform);
    }
    publish_snapshot(platform);
    app_manifest_t manifest;
    if (edge_app_mgr_get_app(platform->mgr, app_id, &manifest) == 0 &&
        manifest.state == APP_STATE_RUNNING) {
        if (start_app(platform, app_id) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppPlatform: reload after rollback failed for %s", app_id);
        }
    }
    LOG_INFO(LOG_CAT_CORE, "AppPlatform: rolled back %s", app_id);
}

static void dcu_lifecycle_uninstall_after_commit(void *ctx, const char *app_id,
                                                 app_uninstall_disposition_t disposition) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (disposition == APP_UNINSTALL_PURGE) {
        app_settings_remove(platform->db, app_id);
        if (edge_app_data_purge(edge_app_platform_data_root(&dcu_platform_config), app_id) != 0) {
            LOG_ERROR(LOG_CAT_CORE, "AppPlatform: data_dir purge incomplete for %s", app_id);
        }
    }
    if (platform->runtime) app_host_runtime_unregister_contributes(platform->runtime, app_id);
    char source[96];
    int source_len = snprintf(source, sizeof(source), "app.%s", app_id);
    if (source_len > 0 && (size_t)source_len < sizeof(source)) {
        (void)dcu_node_app_alarm_clear_source(platform->node, source);
    }
    refresh_grants(platform);
    publish_snapshot(platform);
}

/* ---- lifecycle ---------------------------------------------------------- */

dcu_app_platform_t *dcu_app_platform_create(uv_loop_t *loop, const char *db_path, dcu_node_t *node,
                                            char *reason, size_t reason_size) {
    if (!loop || !db_path || !node) return NULL;
    dcu_app_platform_t *platform = calloc(1, sizeof(*platform));
    if (!platform) return NULL;
    platform->loop = loop;
    platform->node = node;
    snprintf(platform->product_profile, sizeof(platform->product_profile), "%s", "dcu@1");
    snprintf(platform->apps_dir, sizeof(platform->apps_dir), "%s",
             edge_app_platform_apps_root(&dcu_platform_config));
    snprintf(platform->data_root, sizeof(platform->data_root), "%s",
             edge_app_platform_data_root(&dcu_platform_config));
    snprintf(platform->registry_dir, sizeof(platform->registry_dir), "%s",
             edge_app_platform_registry_dir(&dcu_platform_config));

    size_t storage_size;
    edge_app_repo_t repo;
    app_host_runtime_config_t runtime_cfg;
    const char *launcher;
    const char *require;

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    platform->db = sqlite_svc_create(loop, &cfg);
    if (!platform->db) {
        snprintf(reason, reason_size, "database unavailable");
        goto fail;
    }

    storage_size = edge_app_mgr_storage_size();
    platform->mgr_mem = malloc(storage_size);
    if (!platform->mgr_mem) goto fail;
    repo = app_repo_sqlite(platform->db);
    platform->mgr =
        edge_app_mgr_create_with_repo_in(platform->mgr_mem, storage_size, loop, &repo, NULL);
    if (!platform->mgr) goto fail;
    edge_app_mgr_set_apps_dir(platform->mgr, platform->apps_dir);
    edge_app_platform_configure_crash_hooks(&dcu_platform_config, platform->mgr, platform->db,
                                            false);

    platform->grants_mem = calloc(1, app_grant_cache_storage_size());
    if (!platform->grants_mem) goto fail;
    platform->grants = app_grant_cache_init_in(platform->grants_mem,
                                               app_grant_cache_storage_size());
    if (!platform->grants) goto fail;

    platform->host = (dcu_app_host_ctx_t){
        .hub = dcu_node_get_datahub(node),
        .store = dcu_node_get_point_store(node),
        .latest_value = *dcu_node_get_latest_value_port(node),
        .db = platform->db,
        .app_base = DCU_APP_BASE_DEFAULT,
        .grants = platform->grants,
    };
    platform->host.node = node;
    dcu_app_host_product_init(&platform->host);
    if (init_mcp_hub(platform, loop) != 0) {
        snprintf(reason, reason_size, "mcp hub unavailable");
        goto fail;
    }

    launcher = edge_launcher_env_bypass_allowed() ? dcu_config_get("EDGEC_LAUNCHER") : NULL;
    require = edge_launcher_env_bypass_allowed()
                  ? dcu_config_get("EDGEC_LAUNCHER_REQUIRE_ISOLATION")
                  : NULL;
    runtime_cfg = (app_host_runtime_config_t){
        .product = &platform->host.product,
        .grants = platform->grants,
        .mcp_hub = platform->mcp_hub,
        .app_host_path = edge_app_platform_config_or(&dcu_platform_config, "EDGEC_APP_HOST_PATH",
                                                     "/usr/libexec/edgeos/app-host"),
        .apps_root = platform->apps_dir,
        .data_dir_root = platform->data_root,
        .prepare_data_dir = edge_app_platform_prepare_data_dir,
        .device_open_port = dcu_device_open_port,
        .device_open_port_ctx = NULL,
        .launcher_socket = dcu_config_get("EDGEC_LAUNCHER_SOCKET"),
        .launcher_ops = &edge_launcher_client_ops,
        .use_launcher = !(launcher && strcmp(launcher, "0") == 0),
        .require_isolation = !(require && strcmp(require, "0") == 0),
        .on_fault = on_app_fault,
        .on_fault_ctx = platform,
        .on_restarted = on_app_restarted,
        .on_restarted_ctx = platform,
    };
    platform->runtime = app_host_runtime_create(loop, &runtime_cfg);
    if (!platform->runtime) {
        snprintf(reason, reason_size, "app-host runtime unavailable");
        goto fail;
    }

    platform->runtime_ops = (edge_app_platform_runtime_ops_t){
        .ctx = platform->runtime,
        .stop = dcu_runtime_stop,
        .stop_now = dcu_runtime_stop_now,
        .register_contributes_json = dcu_runtime_register_json,
        .restore_contributes = dcu_runtime_restore,
        .unregister_contributes = dcu_runtime_unregister,
        .notify_settings_changed = dcu_runtime_notify,
        .health = dcu_runtime_health,
    };
    platform->lifecycle = (edge_app_platform_lifecycle_t){
        .ctx = platform,
        .db = platform->db,
        .mgr = platform->mgr,
        .config = NULL,
        .apps_root = platform->apps_dir,
        .product_profile = platform->product_profile,
        .log_tag = "AppPlatform",
        .runtime = &platform->runtime_ops,
        .precheck = NULL,
        .limits_supported = NULL,
        .task_begin = dcu_lifecycle_task_begin,
        .task_finish = dcu_lifecycle_task_finish,
        .refresh_grants = dcu_lifecycle_refresh_grants,
        .install_complete = dcu_lifecycle_install_complete,
        .upgrade_complete = dcu_lifecycle_upgrade_complete,
        .upgrade_fail = dcu_lifecycle_upgrade_fail,
        .rollback_after_restore = dcu_lifecycle_rollback_after_restore,
        .uninstall_after_commit = dcu_lifecycle_uninstall_after_commit,
        .verbose_upgrade_validation = false,
        .upgrade_mutation_reasons = false,
        .install_points_first = true,
        .export_is_disposition = false,
        .actor_appctl = false,
        .verbose_export_logs = false,
        .verbose_uninstall_rollback_logs = false,
        .package_purge_always = true,
    };

    edge_app_platform_keyring_load(&dcu_platform_config, &dcu_keyring_opts, platform->keys,
                                   &platform->key_count);
    if (refresh_grants(platform) != 0) {
        snprintf(reason, reason_size, "grant cache load failed");
        goto fail;
    }
    return platform;

fail:
    dcu_app_platform_destroy(platform);
    return NULL;
}

void dcu_app_platform_destroy(dcu_app_platform_t *platform) {
    if (!platform) return;
    if (platform->runtime) app_host_runtime_destroy(platform->runtime);
    if (platform->mcp_hub) mcp_bus_hub_destroy(platform->mcp_hub);
    platform->mcp_hub = NULL;
    if (platform->mgr) edge_app_mgr_destroy(platform->mgr);
    free(platform->mgr_mem);
    free(platform->grants_mem);
    if (platform->db) sqlite_svc_destroy(platform->db);
    free(platform);
}

mcp_bus_hub_t *dcu_app_platform_get_mcp_hub(dcu_app_platform_t *platform) {
    return platform ? platform->mcp_hub : NULL;
}

int dcu_app_platform_schedule_count(dcu_app_platform_t *platform, const char *app_id) {
    if (!platform || !platform->runtime) return -1;
    return app_host_runtime_active_schedule_count(platform->runtime, app_id);
}

void dcu_app_platform_fill_port(dcu_app_platform_t *platform, rest_control_port_t *port) {
    if (!platform || !port) return;
    port->ctx = platform;
    port->apps_json = port_apps_json;
    port->start_app = port_start_app;
    port->stop_app = port_stop_app;
    port->uninstall_app = port_uninstall_app;
    port->install_app = port_install_app;
    port->install_package = port_install_package;
    port->upgrade_package = port_upgrade_package;
    port->upgrade_app = port_upgrade_app;
    port->rollback_app = port_rollback_app;
    port->approve_grant = port_approve_grant;
    port->revoke_grant = port_revoke_grant;
    port->grants_json = port_grants_json;
    port->settings_set = port_settings_set;
    port->secret_set = port_secret_set;
    port->secret_delete = port_secret_delete;
    port->secret_list = port_secret_list;
    port->time_status_json = port_time_status_json;
    port->time_mark = port_time_mark;
    port->registry_status_json = port_registry_status_json;
    port->registry_snapshot = port_registry_snapshot;
    port->consumer_heartbeat = port_consumer_heartbeat;
    port->control_write_denial = port_control_write_denial;
}

int dcu_app_platform_restore(dcu_app_platform_t *platform) {
    if (!platform || !platform->mgr) return -1;
    app_manifest_t apps[64];
    int count = 0;
    const edge_app_repo_t *repo = edge_app_mgr_get_repo(platform->mgr);
    if (repo && repo->list_apps) count = repo->list_apps(repo->ctx, apps, 64);
    int started = 0;
    for (int i = 0; i < count; i++) {
        if (!apps[i].desired_state || apps[i].state == APP_STATE_UNINSTALLED) continue;
        if (start_app(platform, apps[i].id) == 0) started++;
    }
    return started;
}
