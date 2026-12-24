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
#include "app_points_sqlite.h"
#include "app_quota_sqlite.h"
#include "app_repo_sqlite.h"
#include "app_settings_sqlite.h"
#include "app_tx_sqlite.h"
#include "dcu_app_host_ports.h"
#include "dcu_device_io.h"
#include "dcu_node.h"
#include "dcu_router.h"
#include "edge_launcher_client.h"
#include "edge_launcher_env.h"
#include "edgeos/edge_app_mgr.h"
#include "edge_app_data.h"
#include "edge_app_package_store.h"
#include "edge_app_task_sqlite.h"
#include "edge_authz_sqlite.h"
#include "edgeos/edge_eapp.h"
#include "edgeos/edge_mcp_bus.h"
#include "edgeos/edge_app_export.h"
#include "edgeos/app_settings.h"
#include "edgeos/app_task.h"
#include "edge_log.h"
#include "edge_registry_snapshot.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "edge_time_trust.h"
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
};

static const char *config_or(const char *name, const char *fallback) {
    const char *value = dcu_config_get(name);
    return (value && value[0]) ? value : fallback;
}

static int dcu_prepare_data_dir(void *ctx, const char *root, const char *app_id, uint32_t uid,
                                uint32_t gid) {
    (void)ctx;
    return edge_app_data_prepare(root, app_id, uid, gid);
}

static void scopes_to_json(const char scopes[][APP_SPEC_SCOPE_SIZE], size_t count, char *out,
                           size_t capacity) {
    out[0] = '\0';
    cJSON *array = cJSON_CreateArray();
    if (!array) return;
    for (size_t i = 0; i < count; i++) {
        cJSON_AddItemToArray(array, cJSON_CreateString(scopes[i]));
    }
    char *printed = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (printed) {
        snprintf(out, capacity, "%s", printed);
        free(printed);
    }
}

static int manifest_settings_json(const char *manifest_json, char **out, char *reason,
                                  size_t reason_size) {
    *out = NULL;
    cJSON *root = cJSON_Parse(manifest_json);
    if (!root) return -1;
    int result = 0;
    cJSON *settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    if (cJSON_IsObject(settings)) {
        char *printed = cJSON_PrintUnformatted(settings);
        if (!printed) {
            result = -1;
        } else {
            *out = edge_app_settings_normalize_json(printed, reason, reason_size);
            result = *out ? 1 : -1;
            free(printed);
        }
    }
    cJSON_Delete(root);
    return result;
}

static int parse_hex_key(const char *hex, uint8_t out[32]) {
    if (!hex || strlen(hex) != 64) return -1;
    for (size_t i = 0; i < 32; i++) {
        char pair[3] = {hex[i * 2], hex[i * 2 + 1], '\0'};
        char *end = NULL;
        unsigned long value = strtoul(pair, &end, 16);
        if (end != pair + 2 || value > 0xff) return -1;
        out[i] = (uint8_t)value;
    }
    return 0;
}

static void load_keyring(dcu_app_platform_t *platform) {
    const char *path = config_or("EDGEC_PACKAGE_KEYRING_FILE", "");
    if (!path[0]) {
        const char *single = config_or("EDGEC_PACKAGE_PUBKEY", "");
        if (parse_hex_key(single, platform->keys[0].public_key) == 0) {
            snprintf(platform->keys[0].publisher_id, sizeof(platform->keys[0].publisher_id),
                     "local");
            platform->keys[0].trust_level = 2;
            platform->keys[0].verified = true;
            platform->key_count = 1;
        }
        return;
    }
    FILE *file = fopen(path, "r");
    if (!file) return;
    char line[256];
    while (fgets(line, sizeof(line), file) && platform->key_count < EDGE_EAPP_KEYRING_MAX) {
        char publisher[64];
        unsigned trust = 0;
        int verified = 0;
        char key[80];
        if (sscanf(line, "%63s %u %d %79s", publisher, &trust, &verified, key) != 4) continue;
        if (trust > 3 || parse_hex_key(key, platform->keys[platform->key_count].public_key) != 0) {
            continue;
        }
        edge_eapp_key_t *entry = &platform->keys[platform->key_count++];
        snprintf(entry->publisher_id, sizeof(entry->publisher_id), "%s", publisher);
        entry->trust_level = (uint8_t)trust;
        entry->verified = verified != 0;
    }
    fclose(file);
}

static int registry_generation(dcu_app_platform_t *platform, long long *out) {
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(platform->db);
    sqlite3_stmt *stmt;
    if (!db || sqlite3_prepare_v2(db, "SELECT value FROM registry_meta WHERE key='generation';",
                                  -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) *out = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return rc == SQLITE_ROW ? 0 : -1;
}

static void publish_snapshot(dcu_app_platform_t *platform) {
    if (!platform || !platform->db) return;
    char path[512];
    char reason[160];
    if (edge_registry_snapshot_publish(platform->db, platform->registry_dir, path, sizeof(path),
                                       reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: snapshot failed: %s", reason);
    }
}

static int refresh_grants(dcu_app_platform_t *platform) {
    if (!platform) return -1;
    int rc = app_grant_cache_sqlite_load(platform->db, platform->grants);
    if (rc == 0 && platform->runtime) app_host_runtime_refresh_contributes(platform->runtime);
    return rc;
}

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
    if (m && (strcmp(m->execution_profile, "sidecar") == 0 ||
              strcmp(m->execution_profile, "native") == 0)) {
        return APP_EXECUTION_PROFILE_SIDECAR;
    }
    return APP_EXECUTION_PROFILE_WASM;
}

static app_execution_profile_t execution_profile_of(const app_manifest_t *m) {
    return dcu_app_platform_execution_profile(m);
}

typedef enum {
    DCU_TASK_RUN = 0,
    DCU_TASK_REPLAY_OK,
    DCU_TASK_REPLAY_FAIL,
    DCU_TASK_ERROR,
} dcu_task_begin_t;

static int64_t dcu_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static dcu_task_begin_t dcu_task_begin(dcu_app_platform_t *platform, edge_app_task_kind_t kind,
                                       const char *idempotency_key, edge_app_task_t *task) {
    memset(task, 0, sizeof(*task));
    if (!idempotency_key || !idempotency_key[0]) return DCU_TASK_RUN;
    edge_app_task_store_t store = edge_app_task_sqlite(platform->db);
    int replayed = 0;
    if (edge_app_task_submit(&store, kind, idempotency_key, dcu_now_ms(), task, &replayed) !=
        EDGE_APP_TASK_OK) {
        return DCU_TASK_ERROR;
    }
    if (!replayed) return DCU_TASK_RUN;
    if (task->state == EDGE_APP_TASK_FAILED) return DCU_TASK_REPLAY_FAIL;
    return DCU_TASK_REPLAY_OK;
}

static void dcu_task_finish(dcu_app_platform_t *platform, const char *task_id,
                            edge_app_task_state_t state, const char *reason) {
    if (!task_id || !task_id[0]) return;
    edge_app_task_store_t store = edge_app_task_sqlite(platform->db);
    char result[256];
    snprintf(result, sizeof(result), "{\"reason\":\"%s\"}", reason ? reason : "");
    (void)edge_app_task_finish(&store, task_id, state, result, dcu_now_ms());
}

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
                                      execution_profile_of(&manifest)) != 0) {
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

/* D-60 transactional install: registry row + point slots + settings schema +
 * limits commit as one BEGIN IMMEDIATE ... COMMIT. */
static int install_locked(dcu_app_platform_t *platform, const char *manifest_json,
                          const void *wasm, size_t wasm_len, const char *idempotency_key,
                          const void *package_data, size_t package_len) {
    app_spec_t spec;
    char reason[APP_SPEC_REASON_SIZE];
    if (edge_app_manifest_parse(manifest_json, &spec, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: install denied: %s", reason);
        return -1;
    }
    if (!app_spec_supports_product(&spec, platform->product_profile)) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: install denied: product profile mismatch");
        return -1;
    }
    app_manifest_t manifest;
    if (edge_app_mgr_parse_manifest_json(manifest_json, &manifest) != 0) return -1;
    if (spec.limits.heap_kb > 0) manifest.heap_limit_kb = spec.limits.heap_kb;
    char *settings_json = NULL;
    if (app_points_check(platform->db, manifest.id, spec.points, spec.points_count, reason,
                         sizeof(reason)) != 0 ||
        manifest_settings_json(manifest_json, &settings_json, reason, sizeof(reason)) < 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: install denied: %s", reason);
        free(settings_json);
        return -1;
    }

    edge_app_task_t task;
    dcu_task_begin_t begin =
        dcu_task_begin(platform, EDGE_APP_TASK_INSTALL, idempotency_key, &task);
    if (begin == DCU_TASK_ERROR || begin == DCU_TASK_REPLAY_FAIL) {
        free(settings_json);
        return -1;
    }
    if (begin == DCU_TASK_REPLAY_OK) {
        free(settings_json);
        return 0;
    }

    int package_staged = 0;
    if (package_data && package_len > 0) {
        if (edge_app_package_store_stage(platform->apps_dir, manifest.id, package_data,
                                         package_len, 1) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppPlatform: cannot persist signed package for %s",
                     manifest.id);
            dcu_task_finish(platform, task.id, EDGE_APP_TASK_FAILED, "package persist failed");
            free(settings_json);
            return -1;
        }
        package_staged = 1;
    }

    int rc = app_tx_begin(platform->db);
    char tx_reason[160] = "";
    if (rc == 0 && edge_app_mgr_install(platform->mgr, &manifest, wasm, wasm_len) != 0) {
        snprintf(tx_reason, sizeof(tx_reason), "install failed");
        rc = -1;
    }
    if (rc == 0 &&
        app_settings_schema_save(platform->db, manifest.id, settings_json) != 0) {
        snprintf(tx_reason, sizeof(tx_reason), "settings schema save failed");
        rc = -1;
    }
    if (rc == 0 &&
        app_points_sync(platform->db, manifest.id, spec.points, spec.points_count, tx_reason,
                        sizeof(tx_reason)) != 0) {
        rc = -1;
    }
    if (rc == 0 && edge_app_mgr_set_limits(platform->mgr, manifest.id, &spec.limits) != 0) {
        snprintf(tx_reason, sizeof(tx_reason), "limits save failed");
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(platform->db, tx_reason, sizeof(tx_reason)) != 0) rc = -1;
    free(settings_json);
    if (rc != 0) {
        app_tx_rollback(platform->db);
        if (package_staged) (void)edge_app_package_store_abort(platform->apps_dir, manifest.id);
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: install rolled back for %s: %s", manifest.id,
                 tx_reason[0] ? tx_reason : "transaction failed");
        dcu_task_finish(platform, task.id, EDGE_APP_TASK_FAILED,
                        tx_reason[0] ? tx_reason : "transaction failed");
        return -1;
    }
    if (package_staged) (void)edge_app_package_store_commit(platform->apps_dir, manifest.id, 0);
    refresh_grants(platform);
    if (platform->runtime) {
        (void)app_host_runtime_register_contributes_json(platform->runtime, manifest.id,
                                                         manifest_json);
    }
    publish_snapshot(platform);
    int start_rc = start_app(platform, manifest.id);
    if (start_rc != 0) {
        dcu_task_finish(platform, task.id, EDGE_APP_TASK_FAILED, "start failed");
        return start_rc;
    }
    dcu_task_finish(platform, task.id, EDGE_APP_TASK_SUCCEEDED, NULL);
    return 0;
}

static int approve_grant(dcu_app_platform_t *platform, const char *app_id, const char *capability,
                         const char *scope_json, const char *purpose, uint64_t expires_at,
                         uint8_t sensitivity_max, const char *actor) {
    edge_app_grant_t grant;
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "%s", app_id);
    snprintf(grant.capability, sizeof(grant.capability), "%s", capability);
    snprintf(grant.scope_json, sizeof(grant.scope_json), "%s", scope_json);
    snprintf(grant.purpose, sizeof(grant.purpose), "%s", purpose ? purpose : "");
    snprintf(grant.granted_by, sizeof(grant.granted_by), "%s", actor ? actor : "admin");
    grant.expires_at = expires_at;
    grant.sensitivity_max = sensitivity_max;
    edge_authz_store_t store = edge_authz_sqlite_store(platform->db);
    char reason[128] = "";
    if (app_tx_begin(platform->db) != 0) return -1;
    if (edge_authz_approve_grant(&store, &grant, (uint64_t)time(NULL)) != EDGE_AUTHZ_OK ||
        app_tx_commit(platform->db, reason, sizeof(reason)) != 0) {
        app_tx_rollback(platform->db);
        return -1;
    }
    refresh_grants(platform);
    publish_snapshot(platform);
    return 0;
}

static int revoke_grant(dcu_app_platform_t *platform, const char *app_id,
                        const char *capability) {
    edge_authz_store_t store = edge_authz_sqlite_store(platform->db);
    char reason[128] = "";
    if (app_tx_begin(platform->db) != 0) return -1;
    edge_authz_result_t rc =
        edge_authz_revoke_grant(&store, app_id, capability, (uint64_t)time(NULL));
    if (rc == EDGE_AUTHZ_DENIED_NOT_GRANTED) rc = EDGE_AUTHZ_OK;
    if (rc != EDGE_AUTHZ_OK || app_tx_commit(platform->db, reason, sizeof(reason)) != 0) {
        app_tx_rollback(platform->db);
        return -1;
    }
    refresh_grants(platform);
    publish_snapshot(platform);
    return 0;
}

static int uninstall_app(dcu_app_platform_t *platform, const char *app_id,
                         const char *disposition) {
    app_uninstall_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    if (disposition && strcmp(disposition, "purge") == 0) opts.disposition = APP_UNINSTALL_PURGE;
    if (platform->runtime) app_host_runtime_stop_now(platform->runtime, app_id);
    int rc = app_tx_begin(platform->db);
    char reason[160] = "";
    if (rc == 0 && edge_app_mgr_uninstall_ex(platform->mgr, app_id, &opts) != 0) {
        snprintf(reason, sizeof(reason), "uninstall failed");
        rc = -1;
    }
    if (rc == 0 && app_points_release(platform->db, app_id) != 0) {
        snprintf(reason, sizeof(reason), "point release failed");
        rc = -1;
    }
    if (rc == 0 && edge_authz_sqlite_delete_all_grants(platform->db, app_id) != 0) {
        snprintf(reason, sizeof(reason), "grant revoke failed");
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(platform->db, reason, sizeof(reason)) != 0) rc = -1;
    if (rc != 0) {
        app_tx_rollback(platform->db);
        return -1;
    }
    if (edge_app_package_store_purge(platform->apps_dir, app_id) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "AppPlatform: package purge incomplete for %s", app_id);
    }
    if (opts.disposition == APP_UNINSTALL_PURGE) {
        app_settings_remove(platform->db, app_id);
        if (edge_app_data_purge(config_or("EDGEC_APP_DATA_ROOT", "/var/edgeos/data/apps"),
                                app_id) != 0) {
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
    return 0;
}

/* ---- REST control port callbacks ---------------------------------------- */

static int valid_manifest_app_id(const char *id) {
    if (!id || !id[0] || strlen(id) >= 64 || strcmp(id, ".") == 0 || strchr(id, '/') ||
        strstr(id, "..")) {
        return 0;
    }
    return 1;
}

static void port_manifest_metadata(const char *apps_root, const char *app_id, int *abi,
                                   cJSON **capabilities, double *storage_kb) {
    *abi = 1;
    *capabilities = NULL;
    *storage_kb = 0.0;
    if (!apps_root || !apps_root[0] || !valid_manifest_app_id(app_id)) return;
    char path[512];
    int n = snprintf(path, sizeof(path), "%s/%s/manifest.json", apps_root, app_id);
    if (n <= 0 || (size_t)n >= sizeof(path)) return;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > 65535) {
        close(fd);
        return;
    }
    char *buffer = malloc(65536);
    if (!buffer) {
        close(fd);
        return;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, buffer + got, (size_t)st.st_size - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got == 0) {
        free(buffer);
        return;
    }
    buffer[got] = '\0';
    cJSON *root = cJSON_Parse(buffer);
    free(buffer);
    if (!root) return;
    cJSON *abi_item = cJSON_GetObjectItemCaseSensitive(root, "abi");
    if (cJSON_IsNumber(abi_item)) *abi = abi_item->valueint;
    cJSON *caps = cJSON_GetObjectItemCaseSensitive(root, "capabilities");
    if (cJSON_IsObject(caps)) *capabilities = cJSON_Duplicate(caps, 1);
    cJSON *limits = cJSON_GetObjectItemCaseSensitive(root, "limits");
    cJSON *storage = limits ? cJSON_GetObjectItemCaseSensitive(limits, "storage_kb") : NULL;
    if (!cJSON_IsNumber(storage) && limits) {
        storage = cJSON_GetObjectItemCaseSensitive(limits, "storageKb");
    }
    if (cJSON_IsNumber(storage) && storage->valuedouble > 0.0) *storage_kb = storage->valuedouble;
    cJSON_Delete(root);
}

static char *port_apps_json(void *ctx) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    const edge_app_repo_t *repo = edge_app_mgr_get_repo(platform->mgr);
    app_manifest_t apps[64];
    int count = (repo && repo->list_apps) ? repo->list_apps(repo->ctx, apps, 64) : 0;
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return strdup("[]");
    for (int i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        int abi = 1;
        cJSON *capabilities = NULL;
        double storage_kb = 0.0;
        port_manifest_metadata(platform->apps_dir, apps[i].id, &abi, &capabilities, &storage_kb);
        cJSON_AddStringToObject(item, "id", apps[i].id);
        cJSON_AddStringToObject(item, "name", apps[i].name);
        cJSON_AddStringToObject(item, "version", apps[i].version);
        cJSON_AddStringToObject(item, "author", apps[i].author);
        cJSON_AddStringToObject(item, "wasm_path", apps[i].wasm_path);
        cJSON_AddStringToObject(item, "execution_profile", apps[i].execution_profile);
        cJSON_AddNumberToObject(item, "abi", abi);
        cJSON_AddItemToObject(item, "capabilities",
                              capabilities ? capabilities : cJSON_CreateObject());
        const char *health =
            platform->runtime ? app_host_runtime_app_health(platform->runtime, apps[i].id) : NULL;
        if (!health) health = apps[i].state == APP_STATE_RUNNING ? "unknown" : "offline";
        cJSON_AddStringToObject(item, "health", health);
        uint64_t usage = 0;
        if (edge_app_data_usage(platform->data_root, apps[i].id, &usage) != 0) usage = 0;
        cJSON_AddNumberToObject(item, "data_dir_usage_bytes", (double)usage);
        if (storage_kb > 0.0) cJSON_AddNumberToObject(item, "data_dir_quota_kb", storage_kb);
        cJSON_AddNumberToObject(item, "trigger_tag", apps[i].trigger_tag);
        cJSON_AddStringToObject(item, "entry_func", apps[i].entry_func);
        cJSON_AddStringToObject(
            item, "fault_policy",
            apps[i].fault_policy == FAULT_POLICY_ISOLATE_AND_ALARM ? "isolate_and_alarm"
                                                                  : "auto_restart");
        cJSON_AddNumberToObject(item, "state", apps[i].state);
        cJSON_AddNumberToObject(item, "restart_count", apps[i].restart_count);
        cJSON_AddStringToObject(item, "prev_version", apps[i].prev_version);
        cJSON_AddBoolToObject(item, "desired_state", apps[i].desired_state);
        cJSON_AddItemToArray(arr, item);
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return json;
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
    int rc = install_locked(platform, package.manifest_json, package.wasm, package.wasm_len,
                            idempotency_key, data, len);
    edge_eapp_package_free(&package);
    return rc;
}

static int port_install_app(void *ctx, const char *manifest_json, const char *name,
                            uint32_t trigger_tag, const char *entry_func, const void *wasm,
                            size_t wasm_len, const char *idempotency_key) {
    (void)name;
    (void)trigger_tag;
    (void)entry_func;
    if (!manifest_json) return -1;
    return install_locked((dcu_app_platform_t *)ctx, manifest_json, wasm, wasm_len,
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
    if (disposition && strcmp(disposition, "export") == 0) {
        if (!export_path || !export_path[0]) return -1;
        char reason[EDGE_APP_EXPORT_REASON_SIZE];
        if (edge_app_export_archive(platform->db, app_id, export_path, reason,
                                    sizeof(reason)) != 0) {
            return -1;
        }
    }
    return uninstall_app(platform, app_id, disposition);
}

static int upgrade_app_impl(dcu_app_platform_t *platform, const char *manifest_json,
                            const void *wasm, size_t wasm_len, const char *idempotency_key,
                            const void *package_data, size_t package_len) {
    app_spec_t spec;
    char reason[APP_SPEC_REASON_SIZE];
    if (edge_app_manifest_parse(manifest_json, &spec, reason, sizeof(reason)) != 0) return -1;
    if (!app_spec_supports_product(&spec, platform->product_profile)) return -1;
    app_manifest_t manifest;
    if (edge_app_mgr_parse_manifest_json(manifest_json, &manifest) != 0) return -1;
    if (spec.limits.heap_kb > 0) manifest.heap_limit_kb = spec.limits.heap_kb;
    char *settings_json = NULL;
    if (app_points_check(platform->db, manifest.id, spec.points, spec.points_count, reason,
                         sizeof(reason)) != 0 ||
        manifest_settings_json(manifest_json, &settings_json, reason, sizeof(reason)) < 0 ||
        app_settings_upgrade_check(platform->db, manifest.id, settings_json, reason,
                                   sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: upgrade denied: %s", reason);
        free(settings_json);
        return -1;
    }
    app_capability_scope_t capabilities[2];
    memset(capabilities, 0, sizeof(capabilities));
    size_t count = 0;
    snprintf(capabilities[count].capability, sizeof(capabilities[count].capability), "tags.read");
    scopes_to_json(spec.capabilities.read, spec.capabilities.read_count,
                   capabilities[count].scope_json, sizeof(capabilities[count].scope_json));
    count++;
    snprintf(capabilities[count].capability, sizeof(capabilities[count].capability),
             "points.publish");
    scopes_to_json(spec.capabilities.publish, spec.capabilities.publish_count,
                   capabilities[count].scope_json, sizeof(capabilities[count].scope_json));
    count++;
    edge_app_task_t task;
    dcu_task_begin_t begin =
        dcu_task_begin(platform, EDGE_APP_TASK_UPGRADE, idempotency_key, &task);
    if (begin == DCU_TASK_ERROR || begin == DCU_TASK_REPLAY_FAIL) {
        free(settings_json);
        return -1;
    }
    if (begin == DCU_TASK_REPLAY_OK) {
        free(settings_json);
        return 0;
    }
    if (edge_app_package_store_stage(platform->apps_dir, manifest.id, package_data, package_len,
                                     1) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: cannot persist signed package for %s", manifest.id);
        dcu_task_finish(platform, task.id, EDGE_APP_TASK_FAILED, "package persist failed");
        free(settings_json);
        return -1;
    }

    edge_authz_store_t store = edge_authz_sqlite_store(platform->db);
    int rc = app_tx_begin(platform->db);
    char tx_reason[160] = "";
    if (rc == 0 && edge_app_mgr_upgrade(platform->mgr, &manifest, wasm, wasm_len, capabilities,
                                        count, &store, tx_reason,
                                        sizeof(tx_reason)) != 0) {
        rc = -1;
    }
    if (rc == 0 && app_settings_schema_save(platform->db, manifest.id, settings_json) != 0) {
        rc = -1;
    }
    if (rc == 0 && app_points_sync(platform->db, manifest.id, spec.points, spec.points_count,
                                   tx_reason, sizeof(tx_reason)) != 0) {
        rc = -1;
    }
    if (rc == 0 && edge_app_mgr_set_limits(platform->mgr, manifest.id, &spec.limits) != 0) rc = -1;
    if (rc == 0 && app_tx_commit(platform->db, tx_reason, sizeof(tx_reason)) != 0) rc = -1;
    free(settings_json);
    if (rc != 0) {
        app_tx_rollback(platform->db);
        (void)edge_app_package_store_abort(platform->apps_dir, manifest.id);
        dcu_task_finish(platform, task.id, EDGE_APP_TASK_FAILED,
                        tx_reason[0] ? tx_reason : "upgrade transaction failed");
        return -1;
    }
    (void)edge_app_package_store_commit(platform->apps_dir, manifest.id, 1);
    refresh_grants(platform);
    if (platform->runtime) {
        (void)app_host_runtime_register_contributes_json(platform->runtime, manifest.id,
                                                         manifest_json);
    }
    app_manifest_t current;
    if (edge_app_mgr_get_app(platform->mgr, manifest.id, &current) == 0 &&
        current.state == APP_STATE_RUNNING) {
        start_app(platform, manifest.id);
    } else {
        publish_snapshot(platform);
    }
    dcu_task_finish(platform, task.id, EDGE_APP_TASK_SUCCEEDED, NULL);
    return 0;
}

static int port_upgrade_app(void *ctx, const char *manifest_json, const void *wasm,
                            size_t wasm_len, const char *idempotency_key) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    return upgrade_app_impl(platform, manifest_json, wasm, wasm_len, idempotency_key, NULL, 0);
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
    int rc = upgrade_app_impl(platform, package.manifest_json, package.wasm, package.wasm_len,
                              idempotency_key, data, len);
    edge_eapp_package_free(&package);
    return rc;
}

typedef struct {
    dcu_app_platform_t *platform;
    char app_id[64];
} dcu_rollback_ctx_t;

static void dcu_rollback_done(int rc, const char *app_id, const char *reason, void *ctx) {
    dcu_rollback_ctx_t *job = (dcu_rollback_ctx_t *)ctx;
    if (!job) return;
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: rollback failed for %s: %s", app_id, reason);
        free(job);
        return;
    }
    if (edge_app_package_store_restore(job->platform->apps_dir, job->app_id) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: package restore failed for %s", job->app_id);
    }
    if (job->platform->runtime) {
        app_host_runtime_stop_now(job->platform->runtime, job->app_id);
        (void)app_host_runtime_restore_contributes(job->platform->runtime, job->app_id);
        (void)refresh_grants(job->platform);
    }
    publish_snapshot(job->platform);
    app_manifest_t manifest;
    if (edge_app_mgr_get_app(job->platform->mgr, job->app_id, &manifest) == 0 &&
        manifest.state == APP_STATE_RUNNING) {
        if (start_app(job->platform, job->app_id) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppPlatform: reload after rollback failed for %s", job->app_id);
        }
    }
    LOG_INFO(LOG_CAT_CORE, "AppPlatform: rolled back %s", job->app_id);
    free(job);
}

static int port_rollback_app(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->mgr || !app_id || !app_id[0]) return -1;
    app_manifest_t current;
    if (edge_app_mgr_get_app(platform->mgr, app_id, &current) != 0 ||
        current.state == APP_STATE_UNINSTALLED || !current.prev_version[0]) {
        return -1;
    }
    dcu_rollback_ctx_t *job = calloc(1, sizeof(*job));
    if (!job) return -1;
    job->platform = platform;
    snprintf(job->app_id, sizeof(job->app_id), "%s", app_id);
    int rc = edge_app_mgr_rollback_async(platform->mgr, app_id, dcu_rollback_done, job);
    if (rc != 0) free(job);
    return rc;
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
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store =
        edge_secret_sqlite(platform->db, device_key_path, NULL, &storage);
    edge_secret_result_t rc = edge_secret_set(&store, app_id, name, value, len, reason,
                                              reason_size);
    return rc == EDGE_SECRET_OK ? 0 : -1;
}

static int port_secret_delete(void *ctx, const char *app_id, const char *name) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->db) return -1;
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store =
        edge_secret_sqlite(platform->db, device_key_path, NULL, &storage);
    return edge_secret_delete(&store, app_id, name) == EDGE_SECRET_OK ? 0 : -1;
}

static char *port_secret_list(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !platform->db) return strdup("[]");
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store =
        edge_secret_sqlite(platform->db, device_key_path, NULL, &storage);
    char names[EDGE_SECRET_PER_APP_MAX][EDGE_SECRET_NAME_SIZE];
    size_t count = 0;
    if (edge_secret_list(&store, app_id, names, EDGE_SECRET_PER_APP_MAX, &count) !=
        EDGE_SECRET_OK) {
        return strdup("[]");
    }
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return strdup("[]");
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddStringToObject(item, "name", names[i]);
        cJSON_AddItemToArray(arr, item);
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return json;
}

static char *port_grants_json(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    edge_authz_store_t store = edge_authz_sqlite_store(platform->db);
    edge_app_grant_t grants[64];
    size_t count = 0;
    if (store.list_grants(store.ctx, app_id ? app_id : "", grants, 64, &count) != 0) {
        return strdup("[]");
    }
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return strdup("[]");
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddStringToObject(item, "app_id", grants[i].app_id);
        cJSON_AddStringToObject(item, "capability", grants[i].capability);
        cJSON *scopes = cJSON_Parse(grants[i].scope_json);
        if (scopes) cJSON_AddItemToObject(item, "scopes", scopes);
        cJSON_AddNumberToObject(item, "state", grants[i].state);
        cJSON_AddItemToArray(arr, item);
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return json;
}

static int port_settings_set(void *ctx, const char *app_id, const char *key,
                             const char *value_json, char *reason, size_t reason_size) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    int rc = app_settings_value_set(platform->db, app_id, key, value_json, reason, reason_size);
    if (rc == 0 && platform->runtime) {
        app_host_runtime_notify_settings_changed(platform->runtime, app_id, key);
    }
    return rc;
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
    long long generation = 0;
    (void)registry_generation(platform, &generation);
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
    (void)app_host_runtime_restart_later_ex(platform->runtime, app_id, manifest.wasm_path, 100,
                                            heap_kb, 64, limits.pids_max, limits.cpu_ms_per_sec,
                                            limits.calls_per_sec, limits.publish_per_sec,
                                            manifest.tick_ms, execution_profile_of(&manifest));
}

static void on_app_restarted(void *ctx, const char *app_id) {
    dcu_app_platform_t *platform = (dcu_app_platform_t *)ctx;
    if (!platform || !app_id) return;
    (void)edge_app_mgr_start(platform->mgr, app_id);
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
    snprintf(platform->product_profile, sizeof(platform->product_profile), "%s",
             "dcu@1");
    snprintf(platform->apps_dir, sizeof(platform->apps_dir), "%s",
             config_or("EDGEC_APPS_ROOT", config_or("EDGE_APPS_DIR", "/var/edgeos/apps")));
    snprintf(platform->data_root, sizeof(platform->data_root), "%s",
             config_or("EDGEC_APP_DATA_ROOT", "/var/edgeos/data/apps"));
    snprintf(platform->registry_dir, sizeof(platform->registry_dir), "%s",
             config_or("EDGEC_REGISTRY_DIR", "/run/edgeos/registry"));

    size_t storage_size;
    edge_app_repo_t repo;
    app_host_runtime_config_t runtime_cfg;
    const char *tx_crash;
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
    if (dcu_config_get("EDGEC_TEST_CRASH_AFTER_PACKAGE_WRITE")) {
        edge_app_mgr_set_crash_after_package_write(platform->mgr, true);
    }
    if (dcu_config_get("EDGEC_TEST_CRASH_AFTER_UPGRADE_SWAP")) {
        edge_app_mgr_set_crash_after_upgrade_swap(platform->mgr, true);
    }
    tx_crash = dcu_config_get("EDGEC_TEST_CRASH_BEFORE_TX_COMMIT");
    app_tx_set_crash_before_commit(platform->db,
                                   tx_crash && tx_crash[0] && strcmp(tx_crash, "0") != 0);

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
        .app_host_path = config_or("EDGEC_APP_HOST_PATH", "/usr/libexec/edgeos/app-host"),
        .apps_root = platform->apps_dir,
        .data_dir_root = platform->data_root,
        .prepare_data_dir = dcu_prepare_data_dir,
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

    load_keyring(platform);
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
