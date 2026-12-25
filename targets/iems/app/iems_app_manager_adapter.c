/**
 * @file iems_app_manager_adapter.c
 * @brief Composition-side wiring for the IEMS app manager and its sqlite repo.
 */
#include "iems_app_manager_adapter.h"
#include "iems_app_manager_adapter_priv.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#include "app_repo_sqlite.h"
#include "app_tx_sqlite.h"
#include "app_points_sqlite.h"
#include "app_settings_sqlite.h"
#include "app_repo_port.h"
#include "app_authz_port.h"
#include "app_secret_port.h"
#include "iems_app_runtime.h"
#include "iems_app_profile.h"
#include "edge_app_package_store.h"
#include "edge_app_task_sqlite.h"
#include "edge_app_data.h"
#include "edge_authz_sqlite.h"
#include "edge_secret_sqlite.h"
#include "edge_log.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_secret.h"
#include "edgeos/app_settings.h"
#include "edgeos/app_task.h"
#include "edge_time_trust.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_authz.h"
#include "edgeos/edge_eapp.h"
#include "sqlite_service.h"
#include "stream_engine.h"
#include "config_load.h"

const edge_app_platform_config_t iems_platform_config = {.get = iems_config_get};

const char *iems_ctrl_device_key_path(void *ctx) {
    (void)ctx;
    return iems_config_get("EDGEC_DEVICE_KEY_PATH");
}

static void iems_app_log(void *ctx, int level, const char *message) {
    (void)ctx;
    edge_log_out(NULL, LOG_CAT_CORE, level, "%s", message);
}

edge_app_mgr_t *iems_app_manager_create(uv_loop_t *loop, sqlite_svc_t *db,
                                        stream_engine_t *engine, void **storage_out) {
    if (storage_out) *storage_out = NULL;
    if (!db) return NULL;
    size_t storage_size = edge_app_mgr_storage_size();
    void *storage = malloc(storage_size);
    if (!storage) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: storage allocation failed; app API disabled");
        return NULL;
    }
    edge_app_repo_t repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr =
        edge_app_mgr_create_with_repo_in(storage, storage_size, loop, &repo, engine);
    if (!mgr) {
        free(storage);
        return NULL;
    }
    edge_app_logger_t logger = {.log = iems_app_log, .ctx = NULL};
    edge_app_mgr_set_logger(mgr, &logger);
    const char *apps_dir = iems_config_get("EDGE_APPS_DIR");
    if (apps_dir && apps_dir[0]) edge_app_mgr_set_apps_dir(mgr, apps_dir);
    edge_app_platform_configure_crash_hooks(&iems_platform_config, mgr, db, true);
    LOG_INFO(LOG_CAT_CORE, "AppMgr: Initialized with repository successfully");
    if (storage_out) *storage_out = storage;
    return mgr;
}

void iems_app_manager_destroy(edge_app_mgr_t *mgr, void *storage) {
    edge_app_mgr_destroy(mgr);
    free(storage);
}

static const char *iems_apps_health(void *ctx, const char *app_id) {
    return iems_app_runtime_health((const iems_app_runtime_t *)ctx, app_id);
}

char *iems_ctrl_apps_json(void *ctx) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr) return strdup("[]");
    const edge_app_repo_t *repo = edge_app_mgr_get_repo(control->mgr);
    app_manifest_t apps[64];
    int count = (repo && repo->list_apps) ? repo->list_apps(repo->ctx, apps, 64) : 0;
    const edge_app_platform_apps_json_opts_t opts = {
        .apps_root = edge_app_platform_apps_root(&iems_platform_config),
        .data_root = edge_app_platform_data_root(&iems_platform_config),
        .health = control->app_runtime ? iems_apps_health : NULL,
        .health_ctx = control->app_runtime,
        .include_desired_state = false,
    };
    char *json = edge_app_platform_apps_json(apps, count, &opts);
    return json ? json : strdup("[]");
}

/* Returns 1 with a canonical schema, 0 when the manifest has no settings,
 * -1 when the schema cannot be normalized. */
int iems_ctrl_manifest_settings_json(const char *manifest_json, char **out, char *reason,
                                     size_t reason_size) {
    return edge_app_platform_manifest_settings_json(manifest_json, out, reason, reason_size);
}

/* 台账终态；无 task_id 表示该请求没有台账行。 */
void iems_ctrl_finish_task(iems_control_ctx_t *control, const char *task_id,
                           edge_app_task_state_t state, const char *reason) {
    if (!control || !control->db || !task_id || !task_id[0]) return;
    char *result = NULL;
    cJSON *root = cJSON_CreateObject();
    if (root) {
        cJSON_AddStringToObject(root, "reason", reason ? reason : "");
        result = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
    }
    (void)edge_app_platform_task_finish(control->db, task_id, state, result,
                                        iems_ctrl_now_ms());
    free(result);
}

/* 提交或重放幂等键；缺省键由适配器生成，保证每次操作都有台账行。 */
task_begin_t iems_ctrl_task_begin(iems_control_ctx_t *control, edge_app_task_kind_t kind,
                                   const char *idempotency_key, edge_app_task_t *task) {
    if (!control || !control->db) return TASK_BEGIN_ERROR;
    static unsigned int auto_counter;
    char generated[EDGE_APP_TASK_KEY_SIZE];
    if (!idempotency_key || !idempotency_key[0]) {
        snprintf(generated, sizeof(generated), "auto-%lld-%ld-%u", (long long)time(NULL),
                 (long)getpid(), ++auto_counter);
        idempotency_key = generated;
    }
    switch (edge_app_platform_task_begin(control->db, kind, idempotency_key,
                                         iems_ctrl_now_ms(), task)) {
    case EDGE_APP_PLATFORM_TASK_RUN: return TASK_BEGIN_RUN;
    case EDGE_APP_PLATFORM_TASK_REPLAY_OK: return TASK_BEGIN_REPLAY_OK;
    case EDGE_APP_PLATFORM_TASK_REPLAY_FAIL: return TASK_BEGIN_REPLAY_FAIL;
    default: return TASK_BEGIN_ERROR;
    }
}

/* Registry snapshots are a cache over the database; a publish failure must not
 * fail the admin operation that triggered it. */
void iems_ctrl_publish_snapshot(iems_control_ctx_t *control) {
    if (!control || !control->db) return;
    (void)edge_app_platform_publish_snapshot(
        control->db, edge_app_platform_registry_dir(&iems_platform_config),
        "Registry: published", "Registry: snapshot publish failed");
}

/* The Host ABI hot path reads only this snapshot; reload it after commit. */
void iems_ctrl_refresh_grants(iems_control_ctx_t *control) {
    if (control && control->app_runtime) {
        (void)iems_app_runtime_refresh_grants(control->app_runtime);
    }
}

void iems_ctrl_start_done(int rc, const char *app_id, const char *reason, void *ctx) {
    iems_start_ctx_t *start = (iems_start_ctx_t *)ctx;
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: async start failed for %s: %s", app_id, reason);
        if (start->task_id[0]) {
            iems_ctrl_finish_task(start->control, start->task_id, EDGE_APP_TASK_FAILED, reason);
        }
        free(start);
        return;
    }
    app_manifest_t manifest;
    if (edge_app_mgr_get_app(start->control->mgr, app_id, &manifest) != 0) {
        if (start->task_id[0]) {
            iems_ctrl_finish_task(start->control, start->task_id, EDGE_APP_TASK_FAILED,
                                  "registry read failed");
        }
        free(start);
        return;
    }
    if (start->control->app_runtime) {
        app_limits_t limits;
        if (edge_app_mgr_get_limits(start->control->mgr, app_id, &limits) != 0) {
            if (start->task_id[0]) {
                iems_ctrl_finish_task(start->control, start->task_id, EDGE_APP_TASK_FAILED,
                                      "limits read failed");
            }
            free(start);
            return;
        }
        uint32_t heap_kb = limits.heap_kb ? limits.heap_kb
                                          : (manifest.heap_limit_kb ? manifest.heap_limit_kb : 64);
        if (iems_app_runtime_start_ex(start->control->app_runtime, app_id, manifest.wasm_path,
                                      heap_kb, 64, limits.pids_max, limits.cpu_ms_per_sec,
                                      limits.calls_per_sec, limits.publish_per_sec,
                                      manifest.tick_ms, iems_app_profile_of(&manifest)) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppHost: start failed for %s", app_id);
            edge_app_mgr_stop(start->control->mgr, app_id);
            if (start->task_id[0]) {
                iems_ctrl_finish_task(start->control, start->task_id, EDGE_APP_TASK_FAILED,
                                      "app-host start failed");
            }
            free(start);
            return;
        }
    }

    iems_ctrl_publish_snapshot(start->control);
    if (start->task_id[0]) {
        iems_ctrl_finish_task(start->control, start->task_id, EDGE_APP_TASK_SUCCEEDED, NULL);
    }
    free(start);
}

static void _start_after_install(iems_control_ctx_t *control, const char *app_id,
                                 const char *task_id) {
    if (control->app_runtime) iems_app_runtime_stop_now(control->app_runtime, app_id);
    iems_start_ctx_t *start = calloc(1, sizeof(*start));
    if (!start) {
        if (task_id[0]) {
            iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_FAILED, "out of memory");
        }
        return;
    }
    start->control = control;
    snprintf(start->app_id, sizeof(start->app_id), "%s", app_id);
    snprintf(start->task_id, sizeof(start->task_id), "%s", task_id);
    if (edge_app_mgr_start_async(control->mgr, app_id, iems_ctrl_start_done, start) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: async start queue failed for %s", app_id);
        if (task_id[0]) {
            iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_FAILED, "start queue failed");
        }
        free(start);
    }
}

static void _iems_state_done(int rc, const char *app_id, const char *reason, void *ctx) {
    (void)ctx;
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: async state change failed for %s: %s", app_id, reason);
    }
}

int iems_ctrl_start_app(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr || !app_id) return -1;

    app_manifest_t manifest;
    if (edge_app_mgr_get_app(control->mgr, app_id, &manifest) != 0) return -ENOENT;

    iems_start_ctx_t *start = calloc(1, sizeof(*start));
    if (!start) return -1;
    start->control = control;
    snprintf(start->app_id, sizeof(start->app_id), "%s", app_id);
    if (edge_app_mgr_start_async(control->mgr, app_id, iems_ctrl_start_done, start) != 0) {
        free(start);
        return -1;
    }
    return 0;
}

int iems_ctrl_stop_app(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr) return -1;
    if (control->app_runtime) iems_app_runtime_stop(control->app_runtime, app_id);
    return edge_app_mgr_stop_async(control->mgr, app_id, _iems_state_done, NULL);
}

/* PURGE 的私有数据层：secrets、授权、包目录。点位槽位在上面的回调里释放；
 * 历史与任务台账按保留策略留下。返回 0 表示私有数据确认清空。 */
static int _purge_private_data(iems_control_ctx_t *control, const char *app_id) {
    int rc = 0;
    edge_secret_sqlite_storage_t secrets_storage;
    edge_secret_store_t secrets =
        edge_secret_sqlite(control->db, iems_ctrl_device_key_path, NULL, &secrets_storage);
    char names[64][EDGE_SECRET_NAME_SIZE];
    size_t count = 0;
    if (edge_secret_list(&secrets, app_id, names, 64, &count) != EDGE_SECRET_OK) {
        rc = -1;
    } else {
        for (size_t i = 0; i < count; i++) {
            if (edge_secret_delete(&secrets, app_id, names[i]) != EDGE_SECRET_OK) rc = -1;
        }
    }

    if (app_settings_remove(control->db, app_id) != 0) rc = -1;

    edge_authz_store_t authz = edge_authz_sqlite_store(control->db);
    if (!authz.list_grants || !authz.delete_grant) {
        rc = -1;
    } else {
        /* SQLite has no per-app grant cap; page until the list is empty. */
        for (int round = 0; round < 64; round++) {
            edge_app_grant_t grants[32];
            size_t grants_count = 0;
            if (authz.list_grants(authz.ctx, app_id, grants, 32, &grants_count) != 0) {
                rc = -1;
                break;
            }
            if (grants_count == 0) break;
            for (size_t i = 0; i < grants_count; i++) {
                if (authz.delete_grant(authz.ctx, app_id, grants[i].capability) != 0) rc = -1;
            }
            if (grants_count < 32) break;
        }
    }

    const char *apps_dir = edge_app_platform_apps_root(&iems_platform_config);
    if (edge_app_package_store_purge(apps_dir, app_id) != 0) rc = -1;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/app-host", apps_dir, app_id);
    if (unlink(path) != 0 && errno != ENOENT) rc = -1;
    snprintf(path, sizeof(path), "%s/%s", apps_dir, app_id);
    if (rmdir(path) != 0 && errno != ENOENT) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: purge left %s: %s", path, strerror(errno));
        rc = -1;
    }
    return rc;
}

static void _iems_uninstall_after_commit(void *ctx, const char *app_id,
                                         app_uninstall_disposition_t disposition) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (control->app_runtime) {
        iems_app_runtime_unregister_contributes(control->app_runtime, app_id);
    }
    if (disposition == APP_UNINSTALL_PURGE) {
        if (edge_app_data_purge(edge_app_platform_data_root(&iems_platform_config), app_id) != 0) {
            LOG_ERROR(LOG_CAT_CORE, "AppMgr: data_dir purge incomplete for %s", app_id);
        }
    }
    iems_ctrl_refresh_grants(control);
    if (disposition == APP_UNINSTALL_PURGE || disposition == APP_UNINSTALL_EXPORT) {
        if (_purge_private_data(control, app_id) != 0) {
            LOG_ERROR(LOG_CAT_CORE,
                      "AppMgr: purge incomplete for %s; uninstall is already committed", app_id);
        }
    }
    iems_ctrl_publish_snapshot(control);
}

int iems_ctrl_uninstall_app(void *ctx, const char *app_id, const char *disposition,
                            const char *export_path) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control) return -1;
    return edge_app_platform_uninstall(&control->lifecycle, app_id, disposition, export_path);
}

static int _clock_allows_install(iems_control_ctx_t *control, char *reason, size_t cap) {
    edge_time_info_t info;
    if (edge_time_trust_get(control->db, edge_time_now_wall_ms(), edge_time_now_monotonic_ms(),
                            &info, reason, cap) != 0) {
        return -1;
    }
    if (info.state == EDGE_TIME_UNTRUSTED) {
        if (reason && cap) snprintf(reason, cap, "clock is untrusted");
        return -1;
    }
    if (info.state == EDGE_TIME_DEGRADED) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: clock is degraded; install proceeds as an admin action");
    }
    return 0;
}

static int _iems_install_precheck(void *ctx, const char *manifest_json, char *reason,
                                  size_t reason_size) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (_clock_allows_install(control, reason, reason_size) != 0) return -1;
    if (!manifest_json || !manifest_json[0]) {
        if (reason && reason_size) {
            snprintf(reason, reason_size, "raw wasm upload has no manifest");
        }
        return -1;
    }
    return 0;
}

static int _iems_limits_supported(void *ctx, const app_limits_t *limits, char *reason,
                                  size_t reason_size) {
    (void)ctx;
    return iems_ctrl_limits_supported(limits, reason, reason_size);
}

char *iems_ctrl_time_status_json(void *ctx) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return NULL;
    edge_time_info_t info;
    char reason[EDGE_TIME_TRUST_REASON_SIZE];
    if (edge_time_trust_get(control->db, edge_time_now_wall_ms(), edge_time_now_monotonic_ms(),
                            &info, reason, sizeof(reason)) != 0) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "state", edge_time_state_name(info.state));
    cJSON_AddBoolToObject(o, "has_rtc", info.has_rtc);
    cJSON_AddNumberToObject(o, "wall_ms", (double)info.wall_ms);
    cJSON_AddNumberToObject(o, "monotonic_ms", (double)info.monotonic_ms);
    cJSON_AddNumberToObject(o, "trusted_floor_ms", (double)info.trusted_floor_ms);
    cJSON_AddNumberToObject(o, "last_sync_ms", (double)info.last_sync_ms);
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return json;
}

int iems_ctrl_time_mark(void *ctx, uint64_t epoch_ms, char *reason, size_t reason_size) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return -1;
    uint64_t wall = epoch_ms ? epoch_ms : edge_time_now_wall_ms();
    int rc = edge_time_trust_mark(control->db, wall, edge_time_now_monotonic_ms(), reason,
                                  reason_size);
    if (rc == 0) {
        LOG_INFO(LOG_CAT_CORE, "AppMgr: clock marked trusted at %llu",
                 (unsigned long long)wall);
    }
    return rc;
}

int iems_ctrl_limits_supported(const app_limits_t *limits, char *reason, size_t cap) {
    (void)limits;
    (void)reason;
    (void)cap;
    return 0; /* storageKb is persisted and enforced by app_kv_put */
}

int iems_ctrl_install_app(void *ctx, const char *manifest_json, const char *name,
                          uint32_t trigger_tag, const char *entry_func, const void *wasm,
                          size_t wasm_len, const char *idempotency_key) {
    (void)name;
    (void)trigger_tag;
    (void)entry_func;
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control) return -1;
    return edge_app_platform_install(&control->lifecycle, manifest_json, wasm, wasm_len,
                                     idempotency_key, NULL, 0);
}

/* Keyring line: <publisher> <trust 0..3> <verified 0|1> <64 hex>. A single
 * EDGEC_PACKAGE_PUBKEY or _FILE entry stays supported for one-publisher units. */
void iems_ctrl_load_package_keyring(iems_control_ctx_t *ctx) {
    static const edge_app_platform_keyring_opts_t opts = {
        .single_key_trust = 1,
        .allow_pubkey_file = true,
        .clamp_keyring_trust = true,
        .fallback_when_ring_empty = true,
    };
    edge_app_platform_keyring_load(&iems_platform_config, &opts, ctx->package_keys,
                                   &ctx->package_key_count);
}

int iems_ctrl_install_package(void *ctx, const uint8_t *data, size_t len,
                              const char *idempotency_key,
                              const uint8_t expected_pubkey[32]) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr || !control->db) return -1;
    if (control->package_key_count == 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: package rejected: no signing key configured");
        return -1;
    }

    edge_eapp_package_t package;
    char reason[EDGE_EAPP_REASON_SIZE];
    if (edge_eapp_validate(data, len, control->package_keys, control->package_key_count, &package,
                           reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: package rejected: %s", reason);
        return -1;
    }
    if (expected_pubkey &&
        memcmp(expected_pubkey, package.signer_key, EDGE_EAPP_PUBLIC_KEY_LEN) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: package rejected: unexpected signer %s",
                 package.publisher_id);
        edge_eapp_package_free(&package);
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE, "AppMgr: package signer %s trust=%u verified=%d",
             package.publisher_id, package.trust_level, package.verified ? 1 : 0);
    app_spec_t signer;
    char signer_reason[160];
    if (edge_app_manifest_parse(package.manifest_json, &signer, signer_reason,
                                sizeof(signer_reason)) == 0) {
        if (signer.publisher_id[0] && package.publisher_id[0] &&
            strcmp(package.publisher_id, "local") != 0 &&
            strcmp(signer.publisher_id, package.publisher_id) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppMgr: package rejected: manifest publisher %s != key %s",
                     signer.publisher_id, package.publisher_id);
            edge_eapp_package_free(&package);
            return -1;
        }
        edge_authz_store_t store = edge_authz_sqlite_store(control->db);
        if (store.set_publisher_trust) {
            store.set_publisher_trust(store.ctx, signer.id, package.trust_level,
                                      package.verified);
        }
    }
    int rc = edge_app_platform_install(&control->lifecycle, package.manifest_json, package.wasm,
                                       package.wasm_len, idempotency_key, data, len);
    edge_eapp_package_free(&package);
    return rc;
}

int iems_ctrl_upgrade_package(void *ctx, const char *app_id, const uint8_t *data, size_t len,
                              const char *idempotency_key) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr || !app_id || !app_id[0]) return -1;
    if (control->package_key_count == 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade rejected: no signing key configured");
        return -1;
    }

    edge_eapp_package_t package;
    char reason[EDGE_EAPP_REASON_SIZE];
    if (edge_eapp_validate(data, len, control->package_keys, control->package_key_count, &package,
                           reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade rejected: %s", reason);
        return -1;
    }
    if (strcmp(package.publisher_id, "local") != 0) {
        app_spec_t signer;
        char signer_reason[160];
        if (edge_app_manifest_parse(package.manifest_json, &signer, signer_reason,
                                    sizeof(signer_reason)) == 0) {
            if (signer.publisher_id[0] && package.publisher_id[0] &&
                strcmp(signer.publisher_id, package.publisher_id) != 0) {
                LOG_WARN(LOG_CAT_CORE,
                         "AppMgr: upgrade rejected: manifest publisher %s != key %s",
                         signer.publisher_id, package.publisher_id);
                edge_eapp_package_free(&package);
                return -1;
            }
            edge_authz_store_t store = edge_authz_sqlite_store(control->db);
            if (store.set_publisher_trust) {
                store.set_publisher_trust(store.ctx, signer.id, package.trust_level,
                                          package.verified);
            }
        }
    }

    app_manifest_t manifest;
    if (edge_app_mgr_parse_manifest_json(package.manifest_json, &manifest) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade rejected: manifest has no usable id");
        edge_eapp_package_free(&package);
        return -1;
    }
    if (strcmp(manifest.id, app_id) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade rejected: package id %s != %s", manifest.id, app_id);
        edge_eapp_package_free(&package);
        return -1;
    }
    int rc = iems_ctrl_upgrade_app_with_package(control, package.manifest_json, package.wasm,
                                                package.wasm_len, idempotency_key, data, len);
    edge_eapp_package_free(&package);
    return rc;
}

static void _iems_runtime_stop(void *ctx, const char *app_id) {
    iems_app_runtime_stop((iems_app_runtime_t *)ctx, app_id);
}

static void _iems_runtime_stop_now(void *ctx, const char *app_id) {
    iems_app_runtime_stop_now((iems_app_runtime_t *)ctx, app_id);
}

static int _iems_runtime_register_json(void *ctx, const char *app_id, const char *manifest_json) {
    return iems_app_runtime_register_contributes_json((iems_app_runtime_t *)ctx, app_id,
                                                      manifest_json);
}

static int _iems_runtime_restore(void *ctx, const char *app_id) {
    return iems_app_runtime_restore_contributes((iems_app_runtime_t *)ctx, app_id);
}

static void _iems_runtime_unregister(void *ctx, const char *app_id) {
    iems_app_runtime_unregister_contributes((iems_app_runtime_t *)ctx, app_id);
}

static int _iems_runtime_notify(void *ctx, const char *app_id, const char *key) {
    return iems_app_runtime_notify_settings_changed((iems_app_runtime_t *)ctx, app_id, key);
}

static const char *_iems_runtime_health(const void *ctx, const char *app_id) {
    return iems_app_runtime_health((const iems_app_runtime_t *)ctx, app_id);
}

static edge_app_platform_task_begin_t _iems_lifecycle_task_begin(void *ctx,
                                                                 edge_app_task_kind_t kind,
                                                                 const char *idempotency_key,
                                                                 edge_app_task_t *task) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    switch (iems_ctrl_task_begin(control, kind, idempotency_key, task)) {
    case TASK_BEGIN_RUN: return EDGE_APP_PLATFORM_TASK_RUN;
    case TASK_BEGIN_REPLAY_OK: return EDGE_APP_PLATFORM_TASK_REPLAY_OK;
    case TASK_BEGIN_REPLAY_FAIL: return EDGE_APP_PLATFORM_TASK_REPLAY_FAIL;
    default: return EDGE_APP_PLATFORM_TASK_ERROR;
    }
}

static void _iems_lifecycle_task_finish(void *ctx, const char *task_id,
                                        edge_app_task_state_t state, const char *reason) {
    iems_ctrl_finish_task((iems_control_ctx_t *)ctx, task_id, state, reason);
}

static void _iems_lifecycle_refresh_grants(void *ctx) {
    iems_ctrl_refresh_grants((iems_control_ctx_t *)ctx);
}

static int _iems_lifecycle_install_complete(void *ctx, const char *app_id, const char *task_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    iems_ctrl_publish_snapshot(control);
    _start_after_install(control, app_id, task_id);
    return 0;
}

static void _iems_lifecycle_upgrade_complete(void *ctx, const char *app_id, const char *task_id,
                                             bool was_running) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (was_running) {
        iems_app_runtime_stop_now(control->app_runtime, app_id);
        iems_start_ctx_t *start = calloc(1, sizeof(*start));
        if (!start) {
            iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_FAILED, "out of memory");
            return;
        }
        start->control = control;
        snprintf(start->app_id, sizeof(start->app_id), "%s", app_id);
        snprintf(start->task_id, sizeof(start->task_id), "%s", task_id);
        if (edge_app_mgr_start_async(control->mgr, app_id, iems_ctrl_start_done, start) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppMgr: reload queue failed for %s", app_id);
            iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_FAILED,
                                  "reload queue failed");
            free(start);
        }
        return;
    }
    LOG_INFO(LOG_CAT_CORE, "AppMgr: upgraded %s", app_id);
    iems_ctrl_publish_snapshot(control);
    iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_SUCCEEDED, NULL);
}

static void _iems_lifecycle_upgrade_fail(void *ctx, const char *app_id, const char *task_id,
                                         const char *reason) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    LOG_WARN(LOG_CAT_CORE, "AppMgr: async upgrade failed for %s: %s", app_id, reason);
    iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_FAILED, reason);
}

static void _iems_lifecycle_rollback_after_restore(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (control->app_runtime) {
        (void)iems_app_runtime_restore_contributes(control->app_runtime, app_id);
        iems_ctrl_refresh_grants(control);
    }
    app_manifest_t manifest;
    iems_ctrl_publish_snapshot(control);
    if (edge_app_mgr_get_app(control->mgr, app_id, &manifest) != 0 ||
        manifest.state != APP_STATE_RUNNING) {
        LOG_INFO(LOG_CAT_CORE, "AppMgr: rolled back %s", app_id);
        return;
    }
    if (control->app_runtime) iems_app_runtime_stop_now(control->app_runtime, app_id);
    iems_start_ctx_t *start = calloc(1, sizeof(*start));
    if (!start) return;
    start->control = control;
    snprintf(start->app_id, sizeof(start->app_id), "%s", app_id);
    if (edge_app_mgr_start_async(control->mgr, app_id, iems_ctrl_start_done, start) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: reload queue after rollback failed for %s", app_id);
        free(start);
    }
}

void iems_ctrl_runtime_sync(iems_control_ctx_t *ctx) {
    if (!ctx) return;
    ctx->runtime_ops.ctx = ctx->app_runtime;
    ctx->lifecycle.runtime = ctx->app_runtime ? &ctx->runtime_ops : NULL;
}

void iems_ctrl_lifecycle_init(iems_control_ctx_t *ctx) {
    if (!ctx) return;
    ctx->runtime_ops = (edge_app_platform_runtime_ops_t){
        .ctx = ctx->app_runtime,
        .stop = _iems_runtime_stop,
        .stop_now = _iems_runtime_stop_now,
        .register_contributes_json = _iems_runtime_register_json,
        .restore_contributes = _iems_runtime_restore,
        .unregister_contributes = _iems_runtime_unregister,
        .notify_settings_changed = _iems_runtime_notify,
        .health = _iems_runtime_health,
    };
    ctx->lifecycle = (edge_app_platform_lifecycle_t){
        .ctx = ctx,
        .db = ctx->db,
        .mgr = ctx->mgr,
        .config = &iems_platform_config,
        .apps_root = NULL,
        .product_profile = "iems@1",
        .log_tag = "AppMgr",
        .runtime = NULL,
        .precheck = _iems_install_precheck,
        .limits_supported = _iems_limits_supported,
        .task_begin = _iems_lifecycle_task_begin,
        .task_finish = _iems_lifecycle_task_finish,
        .refresh_grants = _iems_lifecycle_refresh_grants,
        .install_complete = _iems_lifecycle_install_complete,
        .upgrade_complete = _iems_lifecycle_upgrade_complete,
        .upgrade_fail = _iems_lifecycle_upgrade_fail,
        .rollback_after_restore = _iems_lifecycle_rollback_after_restore,
        .uninstall_after_commit = _iems_uninstall_after_commit,
        .verbose_upgrade_validation = true,
        .upgrade_mutation_reasons = true,
        .install_points_first = false,
        .export_is_disposition = true,
        .actor_appctl = true,
        .verbose_export_logs = true,
        .verbose_uninstall_rollback_logs = true,
        .package_purge_always = false,
    };
    iems_ctrl_runtime_sync(ctx);
}
