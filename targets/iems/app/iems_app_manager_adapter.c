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
#include "iems_app_runtime.h"
#include "iems_app_profile.h"
#include "iems_apps_json.h"
#include "iems_app_package_store.h"
#include "edge_app_task_sqlite.h"
#include "edge_app_data.h"
#include "edge_authz_sqlite.h"
#include "edge_registry_snapshot.h"
#include "edge_secret_sqlite.h"
#include "app_repo_port.h"
#include "app_authz_port.h"
#include "app_secret_port.h"
#include "edge_log.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_secret.h"
#include "edgeos/app_settings.h"
#include "edgeos/app_task.h"
#include "edge_time_trust.h"
#include "edgeos/edge_app_export.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_authz.h"
#include "edgeos/edge_eapp.h"
#include "sqlite_service.h"
#include "stream_engine.h"
#include "config_load.h"
const char *iems_ctrl_device_key_path(void *ctx) {
    (void)ctx; return iems_config_get("EDGEC_DEVICE_KEY_PATH");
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
    if (iems_config_get("EDGEC_TEST_CRASH_AFTER_PACKAGE_WRITE")) {
        edge_app_mgr_set_crash_after_package_write(mgr, true);
    }
    if (iems_config_get("EDGEC_TEST_CRASH_AFTER_UPGRADE_SWAP")) {
        edge_app_mgr_set_crash_after_upgrade_swap(mgr, true);
    }
    if (iems_config_get("EDGEC_TEST_CRASH_AFTER_REGISTRY_COMMIT")) {
        edge_app_mgr_set_crash_after_registry_commit(mgr, true);
    }
    const char *tx_crash = iems_config_get("EDGEC_TEST_CRASH_BEFORE_TX_COMMIT");
    app_tx_set_crash_before_commit(db, tx_crash && tx_crash[0] && strcmp(tx_crash, "0") != 0);
    LOG_INFO(LOG_CAT_CORE, "AppMgr: Initialized with repository successfully");
    if (storage_out) *storage_out = storage;
    return mgr;
}
void iems_app_manager_destroy(edge_app_mgr_t *mgr, void *storage) {
    edge_app_mgr_destroy(mgr);
    free(storage);
}
char *iems_ctrl_apps_json(void *ctx) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr) return strdup("[]");
    const edge_app_repo_t *repo = edge_app_mgr_get_repo(control->mgr);
    app_manifest_t apps[64];
    int count = (repo && repo->list_apps) ? repo->list_apps(repo->ctx, apps, 64) : 0;
    const char *apps_root = iems_config_get("EDGEC_APPS_ROOT");
    if (!apps_root || !apps_root[0]) apps_root = iems_config_get("EDGE_APPS_DIR");
    if (!apps_root || !apps_root[0]) apps_root = "/var/edgeos/apps";
    const char *data_root = iems_config_get("EDGEC_APP_DATA_ROOT");
    if (!data_root || !data_root[0]) data_root = "/var/edgeos/data/apps";
    char *json = iems_apps_json(apps, count, apps_root, data_root, control->app_runtime);
    return json ? json : strdup("[]");
}
typedef struct {
    iems_control_ctx_t *control;
    app_manifest_t manifest;
    app_spec_t spec;
    char task_id[EDGE_APP_TASK_ID_SIZE];
    char *settings_json; /**< canonical schema, NULL when the manifest has none */
} iems_install_job_ctx_t;
/* Returns 1 with a canonical schema, 0 when the manifest has no settings,
 * -1 when the schema cannot be normalized. */
int iems_ctrl_manifest_settings_json(const char *manifest_json, char **out, char *reason,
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
static void _install_job_free(iems_install_job_ctx_t *job) {
    if (!job) return;
    free(job->settings_json);
    free(job);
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
    edge_app_task_store_t store = edge_app_task_sqlite(control->db);
    edge_app_task_finish(&store, task_id, state, result, iems_ctrl_now_ms());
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
    edge_app_task_store_t store = edge_app_task_sqlite(control->db);
    int replayed = 0;
    if (edge_app_task_submit(&store, kind, idempotency_key, iems_ctrl_now_ms(), task, &replayed) !=
        EDGE_APP_TASK_OK)
        return TASK_BEGIN_ERROR;
    if (!replayed) return TASK_BEGIN_RUN;
    switch (task->state) {
    case EDGE_APP_TASK_SUCCEEDED: return TASK_BEGIN_REPLAY_OK;
    case EDGE_APP_TASK_FAILED: return TASK_BEGIN_REPLAY_FAIL;
    default: return TASK_BEGIN_REPLAY_OK; /* PENDING/RUNNING: already in progress */
    }
}
/* Registry snapshots are a cache over the database; a publish failure must not
 * fail the admin operation that triggered it. */
void iems_ctrl_publish_snapshot(iems_control_ctx_t *control) {
    if (!control || !control->db) return;
    const char *dir = iems_config_get("EDGEC_REGISTRY_DIR");
    if (!dir || !dir[0]) dir = "/run/edgeos/registry";
    char path[512];
    char reason[160];
    if (edge_registry_snapshot_publish(control->db, dir, path, sizeof(path), reason,
                                       sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "Registry: snapshot publish failed: %s", reason);
        return;
    }
    LOG_INFO(LOG_CAT_CORE, "Registry: published %s", path);
}
/* The Host ABI hot path reads only this snapshot; reload it after commit. */
void iems_ctrl_refresh_grants(iems_control_ctx_t *control) {
    if (control && control->app_runtime) (void)iems_app_runtime_refresh_grants(control->app_runtime);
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
        if (task_id[0]) iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_FAILED, "out of memory");
        return;
    }
    start->control = control;
    snprintf(start->app_id, sizeof(start->app_id), "%s", app_id);
    snprintf(start->task_id, sizeof(start->task_id), "%s", task_id);
    if (edge_app_mgr_start_async(control->mgr, app_id, iems_ctrl_start_done, start) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: async start queue failed for %s", app_id);
        if (task_id[0]) iems_ctrl_finish_task(control, task_id, EDGE_APP_TASK_FAILED, "start queue failed");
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

    if (iems_app_package_purge(app_id) != 0) rc = -1;
    const char *apps_dir = iems_config_get("EDGEC_APPS_ROOT");
    if (!apps_dir || !apps_dir[0]) apps_dir = iems_config_get("EDGE_APPS_DIR");
    if (!apps_dir || !apps_dir[0]) apps_dir = "/var/edgeos/apps";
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

int iems_ctrl_uninstall_app(void *ctx, const char *app_id, const char *disposition,
                                  const char *export_path) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr || !app_id || !app_id[0]) return -1;

    app_uninstall_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    if (disposition && strcmp(disposition, "purge") == 0) {
        opts.disposition = APP_UNINSTALL_PURGE;
    } else if (disposition && strcmp(disposition, "export") == 0) {
        opts.disposition = APP_UNINSTALL_EXPORT;
    }
    snprintf(opts.actor, sizeof(opts.actor), "appctl");
    if (opts.disposition == APP_UNINSTALL_EXPORT) {
        char reason[EDGE_APP_EXPORT_REASON_SIZE];
        if (!export_path || !export_path[0]) {
            LOG_WARN(LOG_CAT_CORE, "AppMgr: export needs an export path");
            return -1;
        }
        if (edge_app_export_archive(control->db, app_id, export_path, reason, sizeof(reason)) !=
            0) {
            LOG_WARN(LOG_CAT_CORE, "AppMgr: export failed for %s: %s", app_id, reason);
            return -1;
        }
    }
    if (control->app_runtime) iems_app_runtime_stop_now(control->app_runtime, app_id);
    /* D-60: registry tombstone + point-slot release + grant rows commit in one
     * transaction; private data (secrets/settings/package dir) is purged only
     * after the commit so a failed uninstall leaves the app intact. */
    int rc = app_tx_begin(control->db);
    char reason_text[160] = "";
    if (rc == 0 && edge_app_mgr_uninstall_ex(control->mgr, app_id, &opts) != 0) {
        snprintf(reason_text, sizeof(reason_text), "uninstall failed");
        rc = -1;
    }
    if (rc == 0 && app_points_release(control->db, app_id) != 0) {
        snprintf(reason_text, sizeof(reason_text), "point release failed");
        rc = -1;
    }
    if (rc == 0 && edge_authz_sqlite_delete_all_grants(control->db, app_id) != 0) {
        snprintf(reason_text, sizeof(reason_text), "grant revoke failed");
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(control->db, reason_text, sizeof(reason_text)) != 0) rc = -1;
    if (rc != 0) {
        app_tx_rollback(control->db);
        LOG_WARN(LOG_CAT_CORE, "AppMgr: uninstall rolled back for %s: %s", app_id,
                 reason_text[0] ? reason_text : "transaction failed");
        return -1;
    }
    if (control->app_runtime) iems_app_runtime_unregister_contributes(control->app_runtime, app_id);
    if (opts.disposition == APP_UNINSTALL_PURGE) {
        const char *data_root = iems_config_get("EDGEC_APP_DATA_ROOT");
        if (!data_root || !data_root[0]) data_root = "/var/edgeos/data/apps";
        if (edge_app_data_purge(data_root, app_id) != 0) {
            LOG_ERROR(LOG_CAT_CORE, "AppMgr: data_dir purge incomplete for %s", app_id);
        }
    }
    iems_ctrl_refresh_grants(control);
    if (opts.disposition == APP_UNINSTALL_PURGE ||
        opts.disposition == APP_UNINSTALL_EXPORT) {
        if (_purge_private_data(control, app_id) != 0) {
            LOG_ERROR(LOG_CAT_CORE,
                      "AppMgr: purge incomplete for %s; uninstall is already committed", app_id);
        }
    }
    iems_ctrl_publish_snapshot(control);
    return 0;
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

static int _install_app_impl(iems_control_ctx_t *control, const char *manifest_json,
                             const char *name, uint32_t trigger_tag, const char *entry_func,
                             const void *wasm, size_t wasm_len, const char *idempotency_key,
                             const void *package_data, size_t package_len) {
    if (!control || !control->mgr || !control->db) return -1;

    char clock_reason[EDGE_TIME_TRUST_REASON_SIZE];
    if (_clock_allows_install(control, clock_reason, sizeof(clock_reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: %s", clock_reason);
        return -1;
    }

    /* T0: raw wasm has no manifest. Legacy request fields only existed for the
     * removed default-manifest path; the manifest is the sole install entry. */
    (void)name;
    (void)trigger_tag;
    (void)entry_func;

    if (!manifest_json || !manifest_json[0]) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: raw wasm upload has no manifest");
        return -1;
    }

    iems_install_job_ctx_t *job = calloc(1, sizeof(*job));
    if (!job) return -1;
    job->control = control;

    char reason[160];
    if (edge_app_manifest_parse(manifest_json, &job->spec, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: %s", reason);
        _install_job_free(job);
        return -1;
    }
    if (iems_ctrl_limits_supported(&job->spec.limits, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: %s", reason);
        _install_job_free(job);
        return -1;
    }
    if (!app_spec_supports_product(&job->spec, "iems@1")) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: product profile mismatch");
        _install_job_free(job);
        return -1;
    }

    if (edge_app_mgr_parse_manifest_json(manifest_json, &job->manifest) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: manifest has no usable id");
        _install_job_free(job);
        return -1;
    }
    char settings_reason[APP_SETTING_REASON_SIZE] = "";
    if (iems_ctrl_manifest_settings_json(manifest_json, &job->settings_json, settings_reason,
                                sizeof(settings_reason)) < 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: %s", settings_reason);
        _install_job_free(job);
        return -1;
    }
    if (job->spec.limits.heap_kb > 0) job->manifest.heap_limit_kb = job->spec.limits.heap_kb;
    if (app_points_check(control->db, job->manifest.id, job->spec.points, job->spec.points_count,
                         reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install denied: %s", reason);
        _install_job_free(job);
        return -1;
    }

    edge_app_task_t task;
    task_begin_t begin = iems_ctrl_task_begin(control, EDGE_APP_TASK_INSTALL, idempotency_key, &task);
    if (begin == TASK_BEGIN_ERROR) {
        _install_job_free(job);
        return -1;
    }
    if (begin == TASK_BEGIN_REPLAY_FAIL) {
        _install_job_free(job);
        return -1;
    }
    if (begin == TASK_BEGIN_REPLAY_OK) {
        _install_job_free(job);
        return 0;
    }
    snprintf(job->task_id, sizeof(job->task_id), "%s", task.id);

    int package_staged = 0;
    if (package_data && package_len > 0) {
        if (iems_app_package_stage(job->manifest.id, package_data, package_len, 1) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppMgr: cannot persist signed package for %s",
                     job->manifest.id);
            iems_ctrl_finish_task(control, job->task_id, EDGE_APP_TASK_FAILED,
                                  "package persist failed");
            _install_job_free(job);
            return -1;
        }
        package_staged = 1;
    }

    /* D-60: registry + points + settings + limits commit as ONE transaction.
     * The async worker path cannot own that transaction, so install runs on
     * this thread; package bytes are still fsynced by edge_app_mgr first. */
    int rc = app_tx_begin(control->db);
    char reason_text[160] = "";
    if (rc == 0) {
        if (edge_app_mgr_install(control->mgr, &job->manifest, wasm, wasm_len) != 0) {
            snprintf(reason_text, sizeof(reason_text), "install failed");
            rc = -1;
        }
    }
    if (rc == 0 &&
        app_settings_schema_save(control->db, job->manifest.id, job->settings_json) != 0) {
        snprintf(reason_text, sizeof(reason_text), "settings schema save failed");
        rc = -1;
    }
    if (rc == 0 &&
        app_points_sync(control->db, job->manifest.id, job->spec.points, job->spec.points_count,
                        reason_text, sizeof(reason_text)) != 0) {
        rc = -1;
    }
    if (rc == 0 && edge_app_mgr_set_limits(control->mgr, job->manifest.id, &job->spec.limits) != 0) {
        snprintf(reason_text, sizeof(reason_text), "limits save failed");
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(control->db, reason_text, sizeof(reason_text)) != 0) rc = -1;
    if (rc != 0) {
        app_tx_rollback(control->db);
        if (package_staged) (void)iems_app_package_abort(job->manifest.id);
        LOG_WARN(LOG_CAT_CORE, "AppMgr: install rolled back for %s: %s", job->manifest.id,
                 reason_text[0] ? reason_text : "transaction failed");
        iems_ctrl_finish_task(control, job->task_id, EDGE_APP_TASK_FAILED,
                     reason_text[0] ? reason_text : "transaction failed");
        _install_job_free(job);
        return -1;
    }
    if (package_staged) (void)iems_app_package_commit(job->manifest.id, 0);
    iems_ctrl_refresh_grants(control);
    if (control->app_runtime) {
        (void)iems_app_runtime_register_contributes_json(control->app_runtime, job->manifest.id,
                                                         manifest_json);
    }
    iems_ctrl_publish_snapshot(control);
    _start_after_install(control, job->manifest.id, job->task_id);
    _install_job_free(job);
    return 0;
}

int iems_ctrl_install_app(void *ctx, const char *manifest_json, const char *name,
                          uint32_t trigger_tag, const char *entry_func, const void *wasm,
                          size_t wasm_len, const char *idempotency_key) {
    return _install_app_impl((iems_control_ctx_t *)ctx, manifest_json, name, trigger_tag,
                             entry_func, wasm, wasm_len, idempotency_key, NULL, 0);
}

static int _parse_hex_key(const char *hex, uint8_t out[32]) {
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

static void _keyring_add(iems_control_ctx_t *ctx, const char *publisher,
                         const uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN], uint8_t trust,
                         bool verified) {
    if (ctx->package_key_count >= EDGE_EAPP_KEYRING_MAX) return;
    edge_eapp_key_t *entry = &ctx->package_keys[ctx->package_key_count++];
    snprintf(entry->publisher_id, sizeof(entry->publisher_id), "%s", publisher);
    memcpy(entry->public_key, key, EDGE_EAPP_PUBLIC_KEY_LEN);
    entry->trust_level = trust;
    entry->verified = verified;
}

/* Keyring line: <publisher> <trust 0..3> <verified 0|1> <64 hex>. A single
 * EDGEC_PACKAGE_PUBKEY or _FILE entry stays supported for one-publisher units. */
void iems_ctrl_load_package_keyring(iems_control_ctx_t *ctx) {
    ctx->package_key_count = 0;
    const char *ring = iems_config_get("EDGEC_PACKAGE_KEYRING_FILE");
    if (ring && ring[0]) {
        FILE *f = fopen(ring, "r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                char publisher[EDGE_EAPP_PUBLISHER_SIZE];
                char hex[65];
                unsigned trust = 0;
                unsigned verified = 0;
                char *p = line;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '#' || *p == '\n' || *p == '\0') continue;
                if (sscanf(p, "%63s %u %u %64s", publisher, &trust, &verified, hex) != 4) continue;
                uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN];
                if (_parse_hex_key(hex, key) != 0) continue;
                _keyring_add(ctx, publisher, key, (uint8_t)(trust > 3 ? 3 : trust),
                             verified != 0);
            }
            fclose(f);
        }
        if (ctx->package_key_count > 0) return;
    }

    const char *hex = iems_config_get("EDGEC_PACKAGE_PUBKEY");
    if (hex && hex[0]) {
        uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN];
        if (_parse_hex_key(hex, key) == 0) _keyring_add(ctx, "local", key, 1, true);
        return;
    }
    const char *path = iems_config_get("EDGEC_PACKAGE_PUBKEY_FILE");
    if (!path || !path[0]) return;

    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t raw[65];
    size_t n = fread(raw, 1, sizeof(raw), f);
    fclose(f);
    uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN];
    if (n == 32) {
        memcpy(key, raw, 32);
        _keyring_add(ctx, "local", key, 1, true);
    } else if (n == 64 || (n == 65 && raw[64] == '\n')) {
        char text[65];
        memcpy(text, raw, 64);
        text[64] = '\0';
        if (_parse_hex_key(text, key) == 0) _keyring_add(ctx, "local", key, 1, true);
    }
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
    int rc = _install_app_impl(control, package.manifest_json, NULL, 0, NULL, package.wasm,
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
