/**
 * @file iems_control_port.c
 * @brief REST control port handlers for the IEMS app manager (split from iems_app_manager_adapter.c).
 */
#include "iems_app_manager_adapter.h"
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
#include "iems_app_manager_adapter_priv.h"

static char *_control_stream_topology_json(void *ctx) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->engine) return NULL;
    return stream_engine_dump_json(control->engine);
}

static int _control_approve_grant(void *ctx, const char *app_id, const char *capability,
                                  const char *scope_json, const char *purpose, uint64_t expires_at,
                                  uint8_t sensitivity_max, const char *actor) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !app_id || !capability || !scope_json) return -1;

    edge_app_grant_t grant;
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "%s", app_id);
    snprintf(grant.capability, sizeof(grant.capability), "%s", capability);
    snprintf(grant.scope_json, sizeof(grant.scope_json), "%s", scope_json);
    snprintf(grant.purpose, sizeof(grant.purpose), "%s", purpose ? purpose : "");
    snprintf(grant.granted_by, sizeof(grant.granted_by), "%s", actor ? actor : "admin");
    grant.expires_at = expires_at;
    grant.sensitivity_max = sensitivity_max;

    edge_authz_store_t store = edge_authz_sqlite_store(control->db);
    char tx_reason[128] = "";
    if (app_tx_begin(control->db) != 0) return -1;
    edge_authz_result_t rc = edge_authz_approve_grant(&store, &grant, (uint64_t)time(NULL));
    if (rc != EDGE_AUTHZ_OK) {
        app_tx_rollback(control->db);
        LOG_WARN(LOG_CAT_CORE, "AppMgr: grant rejected for %s/%s: %s", app_id, capability,
                 edge_authz_result_code(rc));
        return -1;
    }
    if (app_tx_commit(control->db, tx_reason, sizeof(tx_reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: grant commit failed for %s/%s: %s", app_id, capability,
                 tx_reason);
        return -1;
    }
    iems_ctrl_refresh_grants(control);
    LOG_INFO(LOG_CAT_CORE, "AppMgr: grant approved for %s/%s by %s", app_id, capability,
             grant.granted_by);
    iems_ctrl_publish_snapshot(control);
    return 0;
}

static int _control_revoke_grant(void *ctx, const char *app_id, const char *capability) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !app_id || !capability) return -1;

    edge_authz_store_t store = edge_authz_sqlite_store(control->db);
    char tx_reason[128] = "";
    if (app_tx_begin(control->db) != 0) return -1;
    edge_authz_result_t rc =
        edge_authz_revoke_grant(&store, app_id, capability, (uint64_t)time(NULL));
    /* Idempotent: revoking an absent capability is already the desired state. */
    if (rc == EDGE_AUTHZ_DENIED_NOT_GRANTED) rc = EDGE_AUTHZ_OK;
    if (rc != EDGE_AUTHZ_OK) {
        app_tx_rollback(control->db);
        LOG_WARN(LOG_CAT_CORE, "AppMgr: revoke rejected for %s/%s: %s", app_id, capability,
                 edge_authz_result_code(rc));
        return -1;
    }
    if (app_tx_commit(control->db, tx_reason, sizeof(tx_reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: revoke commit failed for %s/%s: %s", app_id, capability,
                 tx_reason);
        return -1;
    }
    iems_ctrl_refresh_grants(control);
    LOG_INFO(LOG_CAT_CORE, "AppMgr: grant revoked for %s/%s", app_id, capability);
    iems_ctrl_publish_snapshot(control);
    return 0;
}

static char *_control_grants_json(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return strdup("[]");

    edge_authz_store_t store = edge_authz_sqlite_store(control->db);
    edge_app_grant_t grants[64];
    size_t count = 0;
    if (store.list_grants(store.ctx, app_id ? app_id : "", grants, 64, &count) != 0)
        return strdup("[]");

    cJSON *arr = cJSON_CreateArray();
    if (!arr) return strdup("[]");
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddStringToObject(item, "app_id", grants[i].app_id);
        cJSON_AddStringToObject(item, "capability", grants[i].capability);
        cJSON_AddStringToObject(item, "scope_json", grants[i].scope_json);
        cJSON_AddNumberToObject(item, "state", (double)grants[i].state);
        cJSON_AddStringToObject(item, "purpose", grants[i].purpose);
        cJSON_AddNumberToObject(item, "expires_at", (double)grants[i].expires_at);
        cJSON_AddNumberToObject(item, "sensitivity_max", (double)grants[i].sensitivity_max);
        cJSON_AddStringToObject(item, "granted_by", grants[i].granted_by);
        cJSON_AddNumberToObject(item, "granted_at", (double)grants[i].granted_at);
        cJSON_AddNumberToObject(item, "revoked_at", (double)grants[i].revoked_at);
        cJSON_AddItemToArray(arr, item);
    }

    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return json ? json : strdup("[]");
}

static void _scopes_to_json(const char scopes[][APP_SPEC_SCOPE_SIZE], size_t count, char *out,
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

typedef struct {
    iems_control_ctx_t *control;
    char task_id[EDGE_APP_TASK_ID_SIZE];
    app_manifest_t manifest;
    app_spec_t spec;
    bool was_running;
    char *settings_json; /**< canonical schema, NULL when the manifest has none */
} iems_upgrade_job_ctx_t;

static void _upgrade_job_free(iems_upgrade_job_ctx_t *job) {
    if (!job) return;
    free(job->settings_json);
    free(job);
}

static void _iems_upgrade_done(int rc, const char *app_id, const char *reason, void *ctx) {
    iems_upgrade_job_ctx_t *job = (iems_upgrade_job_ctx_t *)ctx;
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: async upgrade failed for %s: %s", app_id, reason);
        iems_ctrl_finish_task(job->control, job->task_id, EDGE_APP_TASK_FAILED, reason);
        _upgrade_job_free(job);
        return;
    }

    if (job->was_running) {
        iems_app_runtime_stop_now(job->control->app_runtime, app_id);
        iems_start_ctx_t *start = calloc(1, sizeof(*start));
        if (!start) {
            iems_ctrl_finish_task(job->control, job->task_id, EDGE_APP_TASK_FAILED, "out of memory");
            _upgrade_job_free(job);
            return;
        }
        start->control = job->control;
        snprintf(start->app_id, sizeof(start->app_id), "%s", app_id);
        snprintf(start->task_id, sizeof(start->task_id), "%s", job->task_id);
        if (edge_app_mgr_start_async(job->control->mgr, app_id, iems_ctrl_start_done, start) != 0) {
            LOG_WARN(LOG_CAT_CORE, "AppMgr: reload queue failed for %s", app_id);
            iems_ctrl_finish_task(job->control, job->task_id, EDGE_APP_TASK_FAILED, "reload queue failed");
            free(start);
        }
        _upgrade_job_free(job);
        return;
    }
    LOG_INFO(LOG_CAT_CORE, "AppMgr: upgraded %s", app_id);
    iems_ctrl_publish_snapshot(job->control);
    iems_ctrl_finish_task(job->control, job->task_id, EDGE_APP_TASK_SUCCEEDED, NULL);
    _upgrade_job_free(job);
}

typedef struct {
    iems_control_ctx_t *control;
    char app_id[64];
} iems_rollback_ctx_t;

static void _iems_rollback_done(int rc, const char *app_id, const char *reason, void *ctx) {
    iems_rollback_ctx_t *job = (iems_rollback_ctx_t *)ctx;
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: rollback failed for %s: %s", app_id, reason);
        free(job);
        return;
    }

    if (iems_app_package_restore(job->app_id) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: package restore failed for %s", job->app_id);
    }
    if (job->control->app_runtime) {
        (void)iems_app_runtime_restore_contributes(job->control->app_runtime, job->app_id);
        iems_ctrl_refresh_grants(job->control);
    }

    app_manifest_t manifest;
    iems_ctrl_publish_snapshot(job->control);
    if (edge_app_mgr_get_app(job->control->mgr, job->app_id, &manifest) != 0 ||
        manifest.state != APP_STATE_RUNNING) {
        LOG_INFO(LOG_CAT_CORE, "AppMgr: rolled back %s", app_id);
        free(job);
        return;
    }
    if (job->control->app_runtime) iems_app_runtime_stop_now(job->control->app_runtime, app_id);
    iems_start_ctx_t *start = calloc(1, sizeof(*start));
    if (!start) {
        free(job);
        return;
    }
    start->control = job->control;
    snprintf(start->app_id, sizeof(start->app_id), "%s", job->app_id);
    if (edge_app_mgr_start_async(job->control->mgr, job->app_id, iems_ctrl_start_done, start) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: reload queue after rollback failed for %s", app_id);
        free(start);
    }
    free(job);
}

static int _upgrade_app_impl(iems_control_ctx_t *control, const char *manifest_json,
                             const void *wasm, size_t wasm_len, const char *idempotency_key,
                             const void *package_data, size_t package_len) {
    if (!control || !control->mgr || !control->db || !manifest_json) return -1;

    char reason[160];
    if (edge_app_manifest_validate_json(manifest_json, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade denied: %s", reason);
        return -1;
    }
    app_spec_t spec;
    if (edge_app_manifest_parse(manifest_json, &spec, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade denied: %s", reason);
        return -1;
    }
    if (iems_ctrl_limits_supported(&spec.limits, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade denied: %s", reason);
        return -1;
    }
    if (!app_spec_supports_product(&spec, "iems@1")) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade denied: product profile mismatch");
        return -1;
    }
    app_manifest_t manifest;
    if (edge_app_mgr_parse_manifest_json(manifest_json, &manifest) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade denied: manifest has no usable id");
        return -1;
    }
    if (spec.limits.heap_kb > 0) manifest.heap_limit_kb = spec.limits.heap_kb;
    char *settings_json = NULL;
    if (app_points_check(control->db, manifest.id, spec.points, spec.points_count, reason,
                         sizeof(reason)) != 0 ||
        iems_ctrl_manifest_settings_json(manifest_json, &settings_json, reason, sizeof(reason)) < 0 ||
        app_settings_upgrade_check(control->db, manifest.id, settings_json, reason,
                                   sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: upgrade denied: %s", reason);
        free(settings_json);
        return -1;
    }

    edge_app_task_t task;
    task_begin_t begin = iems_ctrl_task_begin(control, EDGE_APP_TASK_UPGRADE, idempotency_key, &task);
    if (begin == TASK_BEGIN_ERROR) {
        free(settings_json);
        return -1;
    }
    if (begin == TASK_BEGIN_REPLAY_FAIL) {
        free(settings_json);
        return -1;
    }
    if (begin == TASK_BEGIN_REPLAY_OK) {
        free(settings_json);
        return 0;
    }

    app_capability_scope_t capabilities[2];
    memset(capabilities, 0, sizeof(capabilities));
    size_t count = 0;
    snprintf(capabilities[count].capability, sizeof(capabilities[count].capability), "tags.read");
    _scopes_to_json(spec.capabilities.read, spec.capabilities.read_count,
                    capabilities[count].scope_json, sizeof(capabilities[count].scope_json));
    count++;
    snprintf(capabilities[count].capability, sizeof(capabilities[count].capability),
             "points.publish");
    _scopes_to_json(spec.capabilities.publish, spec.capabilities.publish_count,
                    capabilities[count].scope_json, sizeof(capabilities[count].scope_json));
    count++;

    app_manifest_t current;
    bool was_running = false;
    if (edge_app_mgr_get_app(control->mgr, manifest.id, &current) == 0) {
        was_running = current.state == APP_STATE_RUNNING;
    }

    iems_upgrade_job_ctx_t *job = calloc(1, sizeof(*job));
    if (!job) {
        free(settings_json);
        iems_ctrl_finish_task(control, task.id, EDGE_APP_TASK_FAILED, "out of memory");
        return -1;
    }
    job->control = control;
    job->manifest = manifest;
    job->spec = spec;
    job->was_running = was_running;
    job->settings_json = settings_json;
    snprintf(job->task_id, sizeof(job->task_id), "%s", task.id);

    if (iems_app_package_stage(manifest.id, package_data, package_len, 1) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: cannot persist signed package for %s", manifest.id);
        _iems_upgrade_done(-1, manifest.id, "package persist failed", job);
        return -1;
    }

    edge_authz_store_t store = edge_authz_sqlite_store(control->db);
    /* D-60: package swap + registry row + points + grant inheritance + limits
     * commit together; any failure rolls the database back and the edge_app_mgr
     * package-swap recovery restores the previous wasm. */
    int rc = app_tx_begin(control->db);
    char reason_text[160] = "";
    if (rc == 0 &&
        edge_app_mgr_upgrade(control->mgr, &manifest, wasm, wasm_len, capabilities, count,
                             &store, reason_text, sizeof(reason_text)) != 0) {
        rc = -1;
    }
    if (rc == 0 &&
        app_settings_schema_save(control->db, manifest.id, settings_json) != 0) {
        snprintf(reason_text, sizeof(reason_text), "settings schema save failed");
        rc = -1;
    }
    if (rc == 0 &&
        app_points_sync(control->db, manifest.id, spec.points, spec.points_count, reason_text,
                        sizeof(reason_text)) != 0) {
        rc = -1;
    }
    if (rc == 0 && edge_app_mgr_set_limits(control->mgr, manifest.id, &spec.limits) != 0) {
        snprintf(reason_text, sizeof(reason_text), "limits save failed");
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(control->db, reason_text, sizeof(reason_text)) != 0) rc = -1;
    if (rc != 0) {
        app_tx_rollback(control->db);
        (void)iems_app_package_abort(manifest.id);
        _iems_upgrade_done(-1, manifest.id,
                           reason_text[0] ? reason_text : "upgrade transaction failed", job);
        return -1;
    }
    (void)iems_app_package_commit(manifest.id, 1);
    iems_ctrl_refresh_grants(control);
    if (control->app_runtime) {
        (void)iems_app_runtime_register_contributes_json(control->app_runtime, manifest.id,
                                                         manifest_json);
    }
    _iems_upgrade_done(0, manifest.id, "", job);
    return 0;
}

int iems_ctrl_upgrade_app(void *ctx, const char *manifest_json, const void *wasm,
                          size_t wasm_len, const char *idempotency_key) {
    return _upgrade_app_impl((iems_control_ctx_t *)ctx, manifest_json, wasm, wasm_len,
                             idempotency_key, NULL, 0);
}

int iems_ctrl_upgrade_app_with_package(void *ctx, const char *manifest_json, const void *wasm,
                                       size_t wasm_len, const char *idempotency_key,
                                       const void *package_data, size_t package_len) {
    return _upgrade_app_impl((iems_control_ctx_t *)ctx, manifest_json, wasm, wasm_len,
                             idempotency_key, package_data, package_len);
}

static int _control_rollback_app(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr || !app_id || !app_id[0]) return -1;
    iems_rollback_ctx_t *job = calloc(1, sizeof(*job));
    if (!job) return -1;
    job->control = control;
    snprintf(job->app_id, sizeof(job->app_id), "%s", app_id);
    int rc = edge_app_mgr_rollback_async(control->mgr, app_id, _iems_rollback_done, job);
    if (rc != 0) free(job);
    return rc;
}

static int _control_secret_set(void *ctx, const char *app_id, const char *name,
                               const void *value, size_t len, char *reason,
                               size_t reason_size) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return -1;
    edge_secret_sqlite_storage_t store_storage;
    edge_secret_store_t store =
        edge_secret_sqlite(control->db, iems_ctrl_device_key_path, NULL, &store_storage);
    edge_secret_result_t rc =
        edge_secret_set(&store, app_id, name, value, len, reason, reason_size);
    return rc == EDGE_SECRET_OK ? 0 : -1;
}

static int _control_secret_delete(void *ctx, const char *app_id, const char *name) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return -1;
    edge_secret_sqlite_storage_t store_storage;
    edge_secret_store_t store =
        edge_secret_sqlite(control->db, iems_ctrl_device_key_path, NULL, &store_storage);
    return edge_secret_delete(&store, app_id, name) == EDGE_SECRET_OK ? 0 : -1;
}

static char *_control_secret_list(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !app_id) return strdup("[]");

    edge_secret_sqlite_storage_t store_storage;
    edge_secret_store_t store =
        edge_secret_sqlite(control->db, iems_ctrl_device_key_path, NULL, &store_storage);
    char names[EDGE_SECRET_PER_APP_MAX][EDGE_SECRET_NAME_SIZE];
    size_t count = 0;
    if (edge_secret_list(&store, app_id, names, EDGE_SECRET_PER_APP_MAX, &count) !=
        EDGE_SECRET_OK)
        return strdup("[]");

    cJSON *arr = cJSON_CreateArray();
    if (!arr) return strdup("[]");
    for (size_t i = 0; i < count; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(names[i]));
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return json ? json : strdup("[]");
}

static int _control_settings_set(void *ctx, const char *app_id, const char *key,
                                 const char *value_json, char *reason, size_t reason_size) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !app_id || !key || !value_json) return -1;
    int rc = app_settings_value_set(control->db, app_id, key, value_json, reason, reason_size);
    /* The appctl response describes the store write, not whether the app heard it. */
    if (rc == 0 && control->app_runtime) {
        (void)iems_app_runtime_notify_settings_changed(control->app_runtime, app_id, key);
    }
    return rc;
}

int64_t iems_ctrl_now_ms(void) {
    return (int64_t)time(NULL) * 1000;
}

static const char *_task_kind_name(edge_app_task_kind_t kind) {
    switch (kind) {
    case EDGE_APP_TASK_INSTALL: return "install";
    case EDGE_APP_TASK_UPGRADE: return "upgrade";
    case EDGE_APP_TASK_BACKUP: return "backup";
    default: return "unknown";
    }
}

static const char *_task_state_name(edge_app_task_state_t state) {
    switch (state) {
    case EDGE_APP_TASK_PENDING: return "pending";
    case EDGE_APP_TASK_RUNNING: return "running";
    case EDGE_APP_TASK_SUCCEEDED: return "succeeded";
    case EDGE_APP_TASK_FAILED: return "failed";
    default: return "unknown";
    }
}

static int _task_kind_from(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "install") == 0) return EDGE_APP_TASK_INSTALL;
    if (strcmp(name, "upgrade") == 0) return EDGE_APP_TASK_UPGRADE;
    if (strcmp(name, "backup") == 0) return EDGE_APP_TASK_BACKUP;
    return -1;
}

static int _task_state_from(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "running") == 0) return EDGE_APP_TASK_RUNNING;
    if (strcmp(name, "succeeded") == 0) return EDGE_APP_TASK_SUCCEEDED;
    if (strcmp(name, "failed") == 0) return EDGE_APP_TASK_FAILED;
    return -1;
}

static cJSON *_task_object(const edge_app_task_t *task) {
    cJSON *item = cJSON_CreateObject();
    if (!item) return NULL;
    cJSON_AddStringToObject(item, "id", task->id);
    cJSON_AddStringToObject(item, "kind", _task_kind_name(task->kind));
    cJSON_AddStringToObject(item, "idempotency_key", task->idempotency_key);
    cJSON_AddStringToObject(item, "state", _task_state_name(task->state));
    cJSON_AddNumberToObject(item, "created_at", (double)task->created_at);
    cJSON_AddNumberToObject(item, "updated_at", (double)task->updated_at);
    cJSON_AddStringToObject(item, "result_json", task->result_json);
    return item;
}

static char *_control_task_submit(void *ctx, const char *kind, const char *idempotency_key) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !kind || !idempotency_key) return NULL;
    int kind_value = _task_kind_from(kind);
    if (kind_value < 0) return NULL;

    edge_app_task_store_t store = edge_app_task_sqlite(control->db);
    edge_app_task_t task;
    int replayed = 0;
    if (edge_app_task_submit(&store, (edge_app_task_kind_t)kind_value, idempotency_key, iems_ctrl_now_ms(),
                             &task, &replayed) != EDGE_APP_TASK_OK)
        return NULL;

    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "status", "ok");
    cJSON_AddBoolToObject(root, "replayed", replayed != 0);
    cJSON_AddItemToObject(root, "task", _task_object(&task));
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

static char *_control_task_status(void *ctx, const char *id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !id) return NULL;

    edge_app_task_store_t store = edge_app_task_sqlite(control->db);
    edge_app_task_t task;
    if (store.get(store.ctx, id, &task) != 1) return NULL;

    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "status", "ok");
    cJSON_AddItemToObject(root, "task", _task_object(&task));
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

static int _control_task_finish(void *ctx, const char *id, const char *state,
                                const char *result_json) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !id) return -1;
    int state_value = _task_state_from(state);
    if (state_value < 0) return -1;

    edge_app_task_store_t store = edge_app_task_sqlite(control->db);
    return edge_app_task_finish(&store, id, (edge_app_task_state_t)state_value, result_json,
                                iems_ctrl_now_ms()) == EDGE_APP_TASK_OK
               ? 0
               : -1;
}

static char *_control_task_purge(void *ctx) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return NULL;

    edge_app_task_store_t store = edge_app_task_sqlite(control->db);
    if (edge_app_task_purge(&store, iems_ctrl_now_ms()) != EDGE_APP_TASK_OK) return NULL;
    return strdup("{\"status\":\"ok\"}");
}

static char *_control_registry_status(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return NULL;

    edge_registry_consumer_t view[IEMS_REGISTRY_CONSUMERS_MAX];
    uint64_t now = (uint64_t)iems_ctrl_now_ms();
    for (size_t i = 0; i < control->consumer_count; i++) {
        memset(&view[i], 0, sizeof(view[i]));
        snprintf(view[i].name, sizeof(view[i].name), "%s", control->consumers[i].name);
        view[i].applied_generation = control->consumers[i].applied_generation;
        if (now > control->consumers[i].last_seen_ms) {
            view[i].stale = now - control->consumers[i].last_seen_ms > IEMS_CONSUMER_STALE_MS;
        }
    }
    return edge_registry_status_json_for(control->db, view, control->consumer_count, app_id);
}

static int _control_consumer_heartbeat(void *ctx, const char *name,
                                       unsigned long long applied_generation) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !name || !name[0]) return -1;

    uint64_t now = (uint64_t)iems_ctrl_now_ms();
    for (size_t i = 0; i < control->consumer_count; i++) {
        if (strcmp(control->consumers[i].name, name) == 0) {
            control->consumers[i].applied_generation = applied_generation;
            control->consumers[i].last_seen_ms = now;
            return 0;
        }
    }
    if (control->consumer_count >= IEMS_REGISTRY_CONSUMERS_MAX) return -1;
    iems_registry_consumer_t *slot = &control->consumers[control->consumer_count++];
    memset(slot, 0, sizeof(*slot));
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    slot->applied_generation = applied_generation;
    slot->last_seen_ms = now;
    return 0;
}

static char *_control_registry_snapshot(void *ctx) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return NULL;

    const char *dir = iems_config_get("EDGEC_REGISTRY_DIR");
    if (!dir || !dir[0]) dir = "/run/edgeos/registry";
    char path[512];
    char reason[160];
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    unsigned long long generation = 0;
    if (edge_registry_generation(control->db, &generation) == 0) {
        cJSON_AddNumberToObject(root, "generation", (double)generation);
    }
    if (edge_registry_snapshot_publish(control->db, dir, path, sizeof(path), reason,
                                       sizeof(reason)) == 0) {
        cJSON_AddStringToObject(root, "status", "ok");
        cJSON_AddStringToObject(root, "path", path);
    } else {
        cJSON_AddStringToObject(root, "status", "error");
        cJSON_AddStringToObject(root, "reason", reason);
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/* REST 下行写策略：影子优先；raw IO 还要组合根显式开启；其余入口保持关闭。 */
static const char *_control_write_denial(void *ctx_v, const char *endpoint) {
    const iems_control_ctx_t *ctx = (const iems_control_ctx_t *)ctx_v;
    if (!ctx) return "write_disabled";
    if (ctx->shadow_mode) return "denied_shadow";
    if (ctx->rest_raw_io_enabled && endpoint &&
        strcmp(endpoint, "/api/v1/io/raw") == 0) {
        return NULL;
    }
    return "write_disabled";
}

void iems_control_port_init(rest_control_port_t *port, iems_control_ctx_t *ctx,
                            edge_app_mgr_t *mgr, stream_engine_t *engine, sqlite_svc_t *db,
                            point_store_t *store) {
    if (!port || !ctx) return;
    memset(port, 0, sizeof(*port));
    ctx->mgr = mgr;
    ctx->engine = engine;
    ctx->db = db;
    ctx->store = store;
    ctx->alarm_store = NULL; /* the composition root injects it after init */
    ctx->app_runtime = NULL;
    ctx->shadow_mode = false;
    ctx->rest_raw_io_enabled = false;
    memset(ctx->consumers, 0, sizeof(ctx->consumers));
    ctx->consumer_count = 0;
    iems_ctrl_load_package_keyring(ctx);
    if (db) {
        size_t released = 0;
        char reason[160];
        if (app_points_reconcile(db, &released, reason, sizeof(reason)) == 0 && released > 0) {
            LOG_INFO(LOG_CAT_CORE, "AppMgr: released %zu stale app point rows", released);
        }
    }
    port->ctx = ctx;
    port->control_write_denial = _control_write_denial;
    port->apps_json = iems_ctrl_apps_json;
    port->devices_json = iems_control_devices_json;
    port->points_latest_json = iems_control_points_latest_json;
    port->time_status_json = iems_ctrl_time_status_json;
    port->time_mark = iems_ctrl_time_mark;
    port->start_app = iems_ctrl_start_app;
    port->stop_app = iems_ctrl_stop_app;
    port->uninstall_app = iems_ctrl_uninstall_app;
    port->install_app = iems_ctrl_install_app;
    port->install_package = iems_ctrl_install_package;
    port->upgrade_package = iems_ctrl_upgrade_package;
    port->stream_topology_json = _control_stream_topology_json;
    port->approve_grant = _control_approve_grant;
    port->revoke_grant = _control_revoke_grant;
    port->grants_json = _control_grants_json;
    port->upgrade_app = iems_ctrl_upgrade_app;
    port->rollback_app = _control_rollback_app;
    port->secret_set = _control_secret_set;
    port->secret_delete = _control_secret_delete;
    port->secret_list = _control_secret_list;
    port->settings_set = _control_settings_set;
    port->task_submit = _control_task_submit;
    port->task_status = _control_task_status;
    port->task_finish = _control_task_finish;
    port->task_purge = _control_task_purge;
    port->registry_status_json = _control_registry_status;
    port->registry_snapshot = _control_registry_snapshot;
    port->consumer_heartbeat = _control_consumer_heartbeat;
    port->alarms_json = iems_control_alarms_json;
    port->alarm_ack = iems_control_alarm_ack;
    port->alarm_silence = iems_control_alarm_silence;
    port->alarm_unsilence = iems_control_alarm_unsilence;
}

void iems_control_set_app_runtime(iems_control_ctx_t *ctx, iems_app_runtime_t *runtime) {
    if (ctx) ctx->app_runtime = runtime;
}

void iems_control_app_faulted(iems_control_ctx_t *ctx, const char *app_id, int64_t status,
                              int term_signal) {
    if (!ctx || !ctx->mgr || !app_id) return;
    char reason[96];
    snprintf(reason, sizeof(reason), "app-host exit status=%lld signal=%d", (long long)status,
             term_signal);
    if (edge_app_mgr_report_fault(ctx->mgr, app_id, reason) != 0) return;

    app_manifest_t manifest;
    if (ctx->app_runtime && edge_app_mgr_get_app(ctx->mgr, app_id, &manifest) == 0 &&
        manifest.fault_policy == FAULT_POLICY_AUTO_RESTART &&
        manifest.restart_count <= IEMS_APP_RESTART_CAP) {
        static const uint32_t k_delays_ms[IEMS_APP_RESTART_CAP] = {1000, 2000, 4000, 8000, 16000};
        uint32_t base = 1000;
        const char *env = iems_config_get("EDGEC_APP_RESTART_DELAY_MS");
        if (env && env[0]) base = (uint32_t)strtoul(env, NULL, 10);
        uint32_t index = manifest.restart_count ? manifest.restart_count - 1u : 0u;
        if (index >= IEMS_APP_RESTART_CAP) index = IEMS_APP_RESTART_CAP - 1u;
        uint32_t delay = (uint32_t)((uint64_t)k_delays_ms[index] * base / 1000u);
        /* +/-20% so a host restart cannot bring every app up in the same tick */
        delay = (uint32_t)((uint64_t)delay * (80u + (uint32_t)rand() % 41u) / 100u);
        uint32_t heap_kb = manifest.heap_limit_kb > 0 ? manifest.heap_limit_kb : 64;
        app_limits_t limits;
        if (edge_app_mgr_get_limits(ctx->mgr, app_id, &limits) != 0) {
            memset(&limits, 0, sizeof(limits));
        }
        if (limits.heap_kb > 0) heap_kb = limits.heap_kb;
        if (iems_app_runtime_restart_later_ex(ctx->app_runtime, app_id, manifest.wasm_path, delay,
                                              heap_kb, 64, limits.pids_max,
                                              limits.cpu_ms_per_sec, limits.calls_per_sec,
                                              limits.publish_per_sec, manifest.tick_ms,
                                              iems_app_profile_of(&manifest)) == 0) {
            LOG_INFO(LOG_CAT_CORE, "AppHost: restarting %s in %u ms (attempt %d)", app_id, delay,
                     manifest.restart_count);
        } else {
            LOG_WARN(LOG_CAT_CORE, "AppHost: restart scheduling failed for %s", app_id);
        }
    }
    iems_ctrl_publish_snapshot(ctx);
}

void iems_control_app_restarted(iems_control_ctx_t *ctx, const char *app_id) {
    if (!ctx || !ctx->mgr || !app_id) return;
    if (edge_app_mgr_start(ctx->mgr, app_id) == 0) {
        iems_ctrl_publish_snapshot(ctx);
    } else if (ctx->app_runtime) {
        iems_app_runtime_stop_now(ctx->app_runtime, app_id);
    }
}
