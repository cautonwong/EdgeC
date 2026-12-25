/**
 * @file edge_app_platform_lifecycle.c
 * @brief Shared app-platform lifecycle, grant, secret and settings orchestration.
 */
#include "edge_app_platform_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <cjson/cJSON.h>

#include "app_points_sqlite.h"
#include "app_settings_sqlite.h"
#include "app_tx_sqlite.h"
#include "edge_app_package_store.h"
#include "edge_app_task_sqlite.h"
#include "edge_authz_sqlite.h"
#include "edge_log.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "edgeos/app_settings.h"
#include "edgeos/edge_app_export.h"

edge_app_platform_task_begin_t edge_app_platform_task_begin(sqlite_svc_t *db,
                                                            edge_app_task_kind_t kind,
                                                            const char *idempotency_key,
                                                            int64_t now_ms,
                                                            edge_app_task_t *task) {
    if (!db || !idempotency_key || !task) return EDGE_APP_PLATFORM_TASK_ERROR;
    edge_app_task_store_t store = edge_app_task_sqlite(db);
    int replayed = 0;
    if (edge_app_task_submit(&store, kind, idempotency_key, now_ms, task, &replayed) !=
        EDGE_APP_TASK_OK) {
        return EDGE_APP_PLATFORM_TASK_ERROR;
    }
    if (!replayed) return EDGE_APP_PLATFORM_TASK_RUN;
    switch (task->state) {
    case EDGE_APP_TASK_SUCCEEDED: return EDGE_APP_PLATFORM_TASK_REPLAY_OK;
    case EDGE_APP_TASK_FAILED: return EDGE_APP_PLATFORM_TASK_REPLAY_FAIL;
    default: return EDGE_APP_PLATFORM_TASK_REPLAY_OK;
    }
}

int edge_app_platform_task_finish(sqlite_svc_t *db, const char *task_id,
                                  edge_app_task_state_t state, const char *result_json,
                                  int64_t now_ms) {
    if (!db || !task_id) return -1;
    edge_app_task_store_t store = edge_app_task_sqlite(db);
    return edge_app_task_finish(&store, task_id, state, result_json, now_ms) == EDGE_APP_TASK_OK
               ? 0
               : -1;
}

size_t edge_app_platform_build_capability_scopes(const app_spec_t *spec,
                                                 app_capability_scope_t capabilities[2]) {
    memset(capabilities, 0, sizeof(capabilities[0]) * 2);
    size_t count = 0;
    snprintf(capabilities[count].capability, sizeof(capabilities[count].capability), "tags.read");
    edge_app_platform_scopes_to_json(spec->capabilities.read, spec->capabilities.read_count,
                                     capabilities[count].scope_json,
                                     sizeof(capabilities[count].scope_json));
    count++;
    snprintf(capabilities[count].capability, sizeof(capabilities[count].capability),
             "points.publish");
    edge_app_platform_scopes_to_json(spec->capabilities.publish, spec->capabilities.publish_count,
                                     capabilities[count].scope_json,
                                     sizeof(capabilities[count].scope_json));
    count++;
    return count;
}

static const char *lifecycle_apps_root(const edge_app_platform_lifecycle_t *lc) {
    return lc->config ? edge_app_platform_apps_root(lc->config) : lc->apps_root;
}

static void runtime_register_contributes(const edge_app_platform_lifecycle_t *lc,
                                         const char *app_id, const char *manifest_json) {
    if (lc->runtime && lc->runtime->register_contributes_json) {
        (void)lc->runtime->register_contributes_json(lc->runtime->ctx, app_id, manifest_json);
    }
}

int edge_app_platform_install(const edge_app_platform_lifecycle_t *lc, const char *manifest_json,
                              const void *wasm, size_t wasm_len, const char *idempotency_key,
                              const void *package_data, size_t package_len) {
    if (!lc || !lc->mgr || !lc->db) return -1;
    char reason[APP_SPEC_REASON_SIZE];
    if (lc->precheck && lc->precheck(lc->ctx, manifest_json, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: install denied: %s", lc->log_tag, reason);
        return -1;
    }
    if (!manifest_json) return -1;

    app_spec_t *spec = calloc(1, sizeof(*spec));
    if (!spec) return -1;
    if (edge_app_manifest_parse(manifest_json, spec, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: install denied: %s", lc->log_tag, reason);
        free(spec);
        return -1;
    }
    if (lc->limits_supported &&
        lc->limits_supported(lc->ctx, &spec->limits, reason, sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: install denied: %s", lc->log_tag, reason);
        free(spec);
        return -1;
    }
    if (!app_spec_supports_product(spec, lc->product_profile)) {
        LOG_WARN(LOG_CAT_CORE, "%s: install denied: product profile mismatch", lc->log_tag);
        free(spec);
        return -1;
    }
    app_manifest_t manifest;
    if (edge_app_mgr_parse_manifest_json(manifest_json, &manifest) != 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: install denied: manifest has no usable id", lc->log_tag);
        free(spec);
        return -1;
    }
    if (spec->limits.heap_kb > 0) manifest.heap_limit_kb = spec->limits.heap_kb;

    char *settings_json = NULL;
    char settings_reason[APP_SETTING_REASON_SIZE] = "";
    int points_rc = 0;
    int settings_rc = 0;
    if (lc->install_points_first) {
        points_rc = app_points_check(lc->db, manifest.id, spec->points, spec->points_count, reason,
                                     sizeof(reason));
        if (points_rc == 0) {
            settings_rc = edge_app_platform_manifest_settings_json(
                manifest_json, &settings_json, settings_reason, sizeof(settings_reason));
        }
    } else {
        settings_rc = edge_app_platform_manifest_settings_json(
            manifest_json, &settings_json, settings_reason, sizeof(settings_reason));
        if (settings_rc >= 0) {
            points_rc = app_points_check(lc->db, manifest.id, spec->points, spec->points_count,
                                         reason, sizeof(reason));
        }
    }
    if (points_rc != 0 || settings_rc < 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: install denied: %s", lc->log_tag,
                 settings_rc < 0 ? settings_reason : reason);
        free(settings_json);
        free(spec);
        return -1;
    }

    edge_app_task_t task;
    edge_app_platform_task_begin_t begin =
        lc->task_begin(lc->ctx, EDGE_APP_TASK_INSTALL, idempotency_key, &task);
    if (begin == EDGE_APP_PLATFORM_TASK_ERROR || begin == EDGE_APP_PLATFORM_TASK_REPLAY_FAIL) {
        free(settings_json);
        free(spec);
        return -1;
    }
    if (begin == EDGE_APP_PLATFORM_TASK_REPLAY_OK) {
        free(settings_json);
        free(spec);
        return 0;
    }
    char task_id[EDGE_APP_TASK_ID_SIZE];
    snprintf(task_id, sizeof(task_id), "%s", task.id);

    int package_staged = 0;
    if (package_data && package_len > 0) {
        if (edge_app_package_store_stage(lifecycle_apps_root(lc), manifest.id, package_data,
                                         package_len, 1) != 0) {
            LOG_WARN(LOG_CAT_CORE, "%s: cannot persist signed package for %s", lc->log_tag,
                     manifest.id);
            lc->task_finish(lc->ctx, task_id, EDGE_APP_TASK_FAILED, "package persist failed");
            free(settings_json);
            free(spec);
            return -1;
        }
        package_staged = 1;
    }

    int rc = app_tx_begin(lc->db);
    char tx_reason[160] = "";
    if (rc == 0 && edge_app_mgr_install(lc->mgr, &manifest, wasm, wasm_len) != 0) {
        snprintf(tx_reason, sizeof(tx_reason), "install failed");
        rc = -1;
    }
    if (rc == 0 && app_settings_schema_save(lc->db, manifest.id, settings_json) != 0) {
        snprintf(tx_reason, sizeof(tx_reason), "settings schema save failed");
        rc = -1;
    }
    if (rc == 0 && app_points_sync(lc->db, manifest.id, spec->points, spec->points_count,
                                    tx_reason, sizeof(tx_reason)) != 0) {
        rc = -1;
    }
    if (rc == 0 && edge_app_mgr_set_limits(lc->mgr, manifest.id, &spec->limits) != 0) {
        snprintf(tx_reason, sizeof(tx_reason), "limits save failed");
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(lc->db, tx_reason, sizeof(tx_reason)) != 0) rc = -1;
    if (rc != 0) {
        app_tx_rollback(lc->db);
        if (package_staged) (void)edge_app_package_store_abort(lifecycle_apps_root(lc), manifest.id);
        const char *why = tx_reason[0] ? tx_reason : "transaction failed";
        LOG_WARN(LOG_CAT_CORE, "%s: install rolled back for %s: %s", lc->log_tag, manifest.id,
                 why);
        lc->task_finish(lc->ctx, task_id, EDGE_APP_TASK_FAILED, why);
        free(settings_json);
        free(spec);
        return -1;
    }
    if (package_staged) (void)edge_app_package_store_commit(lifecycle_apps_root(lc), manifest.id, 0);
    lc->refresh_grants(lc->ctx);
    runtime_register_contributes(lc, manifest.id, manifest_json);
    free(settings_json);
    free(spec);
    return lc->install_complete(lc->ctx, manifest.id, task_id);
}

int edge_app_platform_upgrade(const edge_app_platform_lifecycle_t *lc, const char *manifest_json,
                              const void *wasm, size_t wasm_len, const char *idempotency_key,
                              const void *package_data, size_t package_len) {
    if (!lc || !lc->mgr || !lc->db || !manifest_json) return -1;
    char reason[APP_SPEC_REASON_SIZE];
    app_spec_t spec;
    if (edge_app_manifest_parse(manifest_json, &spec, reason, sizeof(reason)) != 0) {
        if (lc->verbose_upgrade_validation) {
            LOG_WARN(LOG_CAT_CORE, "%s: upgrade denied: %s", lc->log_tag, reason);
        }
        return -1;
    }
    if (lc->limits_supported &&
        lc->limits_supported(lc->ctx, &spec.limits, reason, sizeof(reason)) != 0) {
        if (lc->verbose_upgrade_validation) {
            LOG_WARN(LOG_CAT_CORE, "%s: upgrade denied: %s", lc->log_tag, reason);
        }
        return -1;
    }
    if (!app_spec_supports_product(&spec, lc->product_profile)) {
        if (lc->verbose_upgrade_validation) {
            LOG_WARN(LOG_CAT_CORE, "%s: upgrade denied: product profile mismatch", lc->log_tag);
        }
        return -1;
    }
    app_manifest_t manifest;
    if (edge_app_mgr_parse_manifest_json(manifest_json, &manifest) != 0) {
        if (lc->verbose_upgrade_validation) {
            LOG_WARN(LOG_CAT_CORE, "%s: upgrade denied: manifest has no usable id", lc->log_tag);
        }
        return -1;
    }
    if (spec.limits.heap_kb > 0) manifest.heap_limit_kb = spec.limits.heap_kb;
    char *settings_json = NULL;
    if (app_points_check(lc->db, manifest.id, spec.points, spec.points_count, reason,
                         sizeof(reason)) != 0 ||
        edge_app_platform_manifest_settings_json(manifest_json, &settings_json, reason,
                                                 sizeof(reason)) < 0 ||
        app_settings_upgrade_check(lc->db, manifest.id, settings_json, reason,
                                   sizeof(reason)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: upgrade denied: %s", lc->log_tag, reason);
        free(settings_json);
        return -1;
    }

    edge_app_task_t task;
    edge_app_platform_task_begin_t begin =
        lc->task_begin(lc->ctx, EDGE_APP_TASK_UPGRADE, idempotency_key, &task);
    if (begin == EDGE_APP_PLATFORM_TASK_ERROR || begin == EDGE_APP_PLATFORM_TASK_REPLAY_FAIL) {
        free(settings_json);
        return -1;
    }
    if (begin == EDGE_APP_PLATFORM_TASK_REPLAY_OK) {
        free(settings_json);
        return 0;
    }
    char task_id[EDGE_APP_TASK_ID_SIZE];
    snprintf(task_id, sizeof(task_id), "%s", task.id);

    app_capability_scope_t capabilities[2];
    size_t capability_count =
        edge_app_platform_build_capability_scopes(&spec, capabilities);
    app_manifest_t current;
    bool was_running = false;
    if (edge_app_mgr_get_app(lc->mgr, manifest.id, &current) == 0) {
        was_running = current.state == APP_STATE_RUNNING;
    }

    if (edge_app_package_store_stage(lifecycle_apps_root(lc), manifest.id, package_data, package_len, 1) !=
        0) {
        LOG_WARN(LOG_CAT_CORE, "%s: cannot persist signed package for %s", lc->log_tag,
                 manifest.id);
        lc->upgrade_fail(lc->ctx, manifest.id, task_id, "package persist failed");
        free(settings_json);
        return -1;
    }

    edge_authz_store_t store = edge_authz_sqlite_store(lc->db);
    int rc = app_tx_begin(lc->db);
    char tx_reason[160] = "";
    if (rc == 0 &&
        edge_app_mgr_upgrade(lc->mgr, &manifest, wasm, wasm_len, capabilities, capability_count,
                             &store, tx_reason, sizeof(tx_reason)) != 0) {
        rc = -1;
    }
    if (rc == 0 && app_settings_schema_save(lc->db, manifest.id, settings_json) != 0) {
        if (lc->upgrade_mutation_reasons) {
            snprintf(tx_reason, sizeof(tx_reason), "settings schema save failed");
        }
        rc = -1;
    }
    if (rc == 0 && app_points_sync(lc->db, manifest.id, spec.points, spec.points_count, tx_reason,
                                    sizeof(tx_reason)) != 0) {
        rc = -1;
    }
    if (rc == 0 && edge_app_mgr_set_limits(lc->mgr, manifest.id, &spec.limits) != 0) {
        if (lc->upgrade_mutation_reasons) {
            snprintf(tx_reason, sizeof(tx_reason), "limits save failed");
        }
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(lc->db, tx_reason, sizeof(tx_reason)) != 0) rc = -1;
    if (rc != 0) {
        app_tx_rollback(lc->db);
        (void)edge_app_package_store_abort(lifecycle_apps_root(lc), manifest.id);
        const char *why = tx_reason[0] ? tx_reason : "upgrade transaction failed";
        lc->upgrade_fail(lc->ctx, manifest.id, task_id, why);
        free(settings_json);
        return -1;
    }
    (void)edge_app_package_store_commit(lifecycle_apps_root(lc), manifest.id, 1);
    lc->refresh_grants(lc->ctx);
    runtime_register_contributes(lc, manifest.id, manifest_json);
    free(settings_json);
    lc->upgrade_complete(lc->ctx, manifest.id, task_id, was_running);
    return 0;
}

int edge_app_platform_uninstall(const edge_app_platform_lifecycle_t *lc, const char *app_id,
                                const char *disposition, const char *export_path) {
    if (!lc || !lc->mgr || !lc->db || !app_id || !app_id[0]) return -1;
    app_uninstall_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    if (disposition && strcmp(disposition, "purge") == 0) {
        opts.disposition = APP_UNINSTALL_PURGE;
    } else if (lc->export_is_disposition && disposition && strcmp(disposition, "export") == 0) {
        opts.disposition = APP_UNINSTALL_EXPORT;
    }
    if (lc->actor_appctl) snprintf(opts.actor, sizeof(opts.actor), "appctl");
    if (disposition && strcmp(disposition, "export") == 0) {
        if (!export_path || !export_path[0]) {
            if (lc->verbose_export_logs) {
                LOG_WARN(LOG_CAT_CORE, "%s: export needs an export path", lc->log_tag);
            }
            return -1;
        }
        char export_reason[EDGE_APP_EXPORT_REASON_SIZE];
        if (edge_app_export_archive(lc->db, app_id, export_path, export_reason,
                                    sizeof(export_reason)) != 0) {
            if (lc->verbose_export_logs) {
                LOG_WARN(LOG_CAT_CORE, "%s: export failed for %s: %s", lc->log_tag, app_id,
                         export_reason);
            }
            return -1;
        }
    }
    if (lc->runtime && lc->runtime->stop_now) lc->runtime->stop_now(lc->runtime->ctx, app_id);

    int rc = app_tx_begin(lc->db);
    char reason_text[160] = "";
    if (rc == 0 && edge_app_mgr_uninstall_ex(lc->mgr, app_id, &opts) != 0) {
        snprintf(reason_text, sizeof(reason_text), "uninstall failed");
        rc = -1;
    }
    if (rc == 0 && app_points_release(lc->db, app_id) != 0) {
        snprintf(reason_text, sizeof(reason_text), "point release failed");
        rc = -1;
    }
    if (rc == 0 && edge_authz_sqlite_delete_all_grants(lc->db, app_id) != 0) {
        snprintf(reason_text, sizeof(reason_text), "grant revoke failed");
        rc = -1;
    }
    if (rc == 0 && app_tx_commit(lc->db, reason_text, sizeof(reason_text)) != 0) rc = -1;
    if (rc != 0) {
        app_tx_rollback(lc->db);
        if (lc->verbose_uninstall_rollback_logs) {
            LOG_WARN(LOG_CAT_CORE, "%s: uninstall rolled back for %s: %s", lc->log_tag, app_id,
                     reason_text[0] ? reason_text : "transaction failed");
        }
        return -1;
    }
    if (lc->package_purge_always) {
        if (edge_app_package_store_purge(lifecycle_apps_root(lc), app_id) != 0) {
            LOG_ERROR(LOG_CAT_CORE, "%s: package purge incomplete for %s", lc->log_tag, app_id);
        }
    }
    if (lc->uninstall_after_commit) {
        lc->uninstall_after_commit(lc->ctx, app_id, opts.disposition);
    }
    return 0;
}

typedef struct {
    const edge_app_platform_lifecycle_t *lifecycle;
    char app_id[64];
} rollback_job_t;

static void rollback_done(int rc, const char *app_id, const char *reason, void *ctx) {
    rollback_job_t *job = (rollback_job_t *)ctx;
    if (!job) return;
    const edge_app_platform_lifecycle_t *lc = job->lifecycle;
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: rollback failed for %s: %s", lc->log_tag, app_id, reason);
        free(job);
        return;
    }
    if (edge_app_package_store_restore(lifecycle_apps_root(lc), job->app_id) != 0) {
        LOG_WARN(LOG_CAT_CORE, "%s: package restore failed for %s", lc->log_tag, job->app_id);
    }
    if (lc->rollback_after_restore) lc->rollback_after_restore(lc->ctx, job->app_id);
    free(job);
}

int edge_app_platform_rollback_async(const edge_app_platform_lifecycle_t *lc,
                                     const char *app_id) {
    if (!lc || !lc->mgr || !app_id || !app_id[0]) return -1;
    rollback_job_t *job = calloc(1, sizeof(*job));
    if (!job) return -1;
    job->lifecycle = lc;
    snprintf(job->app_id, sizeof(job->app_id), "%s", app_id);
    int rc = edge_app_mgr_rollback_async(lc->mgr, app_id, rollback_done, job);
    if (rc != 0) free(job);
    return rc;
}

int edge_app_platform_approve_grant(sqlite_svc_t *db, const char *app_id, const char *capability,
                                    const char *scope_json, const char *purpose,
                                    uint64_t expires_at, uint8_t sensitivity_max,
                                    const char *actor, bool rollback_on_commit_fail,
                                    edge_authz_result_t *authz_rc, char *tx_reason,
                                    size_t tx_reason_size, char *granted_by_out,
                                    size_t granted_by_size) {
    if (!db || !app_id || !capability || !scope_json) return -1;
    edge_app_grant_t grant;
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "%s", app_id);
    snprintf(grant.capability, sizeof(grant.capability), "%s", capability);
    snprintf(grant.scope_json, sizeof(grant.scope_json), "%s", scope_json);
    snprintf(grant.purpose, sizeof(grant.purpose), "%s", purpose ? purpose : "");
    snprintf(grant.granted_by, sizeof(grant.granted_by), "%s", actor ? actor : "admin");
    grant.expires_at = expires_at;
    grant.sensitivity_max = sensitivity_max;
    if (granted_by_out && granted_by_size) {
        snprintf(granted_by_out, granted_by_size, "%s", grant.granted_by);
    }
    if (tx_reason && tx_reason_size) tx_reason[0] = '\0';
    edge_authz_store_t store = edge_authz_sqlite_store(db);
    if (app_tx_begin(db) != 0) {
        if (authz_rc) *authz_rc = EDGE_AUTHZ_STORE_ERROR;
        return -1;
    }
    edge_authz_result_t rc = edge_authz_approve_grant(&store, &grant, (uint64_t)time(NULL));
    if (authz_rc) *authz_rc = rc;
    if (rc != EDGE_AUTHZ_OK) {
        app_tx_rollback(db);
        return -2;
    }
    if (app_tx_commit(db, tx_reason, tx_reason_size) != 0) {
        if (rollback_on_commit_fail) app_tx_rollback(db);
        return -3;
    }
    return 0;
}

int edge_app_platform_revoke_grant(sqlite_svc_t *db, const char *app_id, const char *capability,
                                   bool rollback_on_commit_fail, edge_authz_result_t *authz_rc,
                                   char *tx_reason, size_t tx_reason_size) {
    if (!db || !app_id || !capability) return -1;
    if (tx_reason && tx_reason_size) tx_reason[0] = '\0';
    edge_authz_store_t store = edge_authz_sqlite_store(db);
    if (app_tx_begin(db) != 0) {
        if (authz_rc) *authz_rc = EDGE_AUTHZ_STORE_ERROR;
        return -1;
    }
    edge_authz_result_t rc =
        edge_authz_revoke_grant(&store, app_id, capability, (uint64_t)time(NULL));
    if (rc == EDGE_AUTHZ_DENIED_NOT_GRANTED) rc = EDGE_AUTHZ_OK;
    if (authz_rc) *authz_rc = rc;
    if (rc != EDGE_AUTHZ_OK) {
        app_tx_rollback(db);
        return -2;
    }
    if (app_tx_commit(db, tx_reason, tx_reason_size) != 0) {
        if (rollback_on_commit_fail) app_tx_rollback(db);
        return -3;
    }
    return 0;
}

char *edge_app_platform_grants_json(sqlite_svc_t *db, const char *app_id, bool full) {
    if (!db) return strdup("[]");
    edge_authz_store_t store = edge_authz_sqlite_store(db);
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
        if (full) {
            cJSON_AddStringToObject(item, "scope_json", grants[i].scope_json);
            cJSON_AddNumberToObject(item, "state", (double)grants[i].state);
            cJSON_AddStringToObject(item, "purpose", grants[i].purpose);
            cJSON_AddNumberToObject(item, "expires_at", (double)grants[i].expires_at);
            cJSON_AddNumberToObject(item, "sensitivity_max", (double)grants[i].sensitivity_max);
            cJSON_AddStringToObject(item, "granted_by", grants[i].granted_by);
            cJSON_AddNumberToObject(item, "granted_at", (double)grants[i].granted_at);
            cJSON_AddNumberToObject(item, "revoked_at", (double)grants[i].revoked_at);
        } else {
            cJSON *scopes = cJSON_Parse(grants[i].scope_json);
            if (scopes) cJSON_AddItemToObject(item, "scopes", scopes);
            cJSON_AddNumberToObject(item, "state", grants[i].state);
        }
        cJSON_AddItemToArray(arr, item);
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!json) return full ? strdup("[]") : NULL;
    return json;
}

int edge_app_platform_secret_set(sqlite_svc_t *db, edge_secret_key_path_fn get_key_path,
                                 void *key_path_ctx, const char *app_id, const char *name,
                                 const void *value, size_t len, char *reason,
                                 size_t reason_size) {
    if (!db) return -1;
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store =
        edge_secret_sqlite(db, get_key_path, key_path_ctx, &storage);
    edge_secret_result_t rc =
        edge_secret_set(&store, app_id, name, value, len, reason, reason_size);
    return rc == EDGE_SECRET_OK ? 0 : -1;
}

int edge_app_platform_secret_delete(sqlite_svc_t *db, edge_secret_key_path_fn get_key_path,
                                    void *key_path_ctx, const char *app_id, const char *name) {
    if (!db) return -1;
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store =
        edge_secret_sqlite(db, get_key_path, key_path_ctx, &storage);
    return edge_secret_delete(&store, app_id, name) == EDGE_SECRET_OK ? 0 : -1;
}

char *edge_app_platform_secret_list_json(sqlite_svc_t *db, edge_secret_key_path_fn get_key_path,
                                         void *key_path_ctx, const char *app_id, bool as_objects) {
    if (!db || !app_id) return strdup("[]");
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store =
        edge_secret_sqlite(db, get_key_path, key_path_ctx, &storage);
    char names[EDGE_SECRET_PER_APP_MAX][EDGE_SECRET_NAME_SIZE];
    size_t count = 0;
    if (edge_secret_list(&store, app_id, names, EDGE_SECRET_PER_APP_MAX, &count) !=
        EDGE_SECRET_OK) {
        return strdup("[]");
    }
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return strdup("[]");
    for (size_t i = 0; i < count; i++) {
        if (as_objects) {
            cJSON *item = cJSON_CreateObject();
            if (item) cJSON_AddStringToObject(item, "name", names[i]);
            cJSON_AddItemToArray(arr, item);
        } else {
            cJSON_AddItemToArray(arr, cJSON_CreateString(names[i]));
        }
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!json) return as_objects ? NULL : strdup("[]");
    return json;
}

int edge_app_platform_settings_set(sqlite_svc_t *db, const edge_app_platform_runtime_ops_t *runtime,
                                   const char *app_id, const char *key, const char *value_json,
                                   char *reason, size_t reason_size) {
    if (!db || !app_id || !key || !value_json) return -1;
    int rc = app_settings_value_set(db, app_id, key, value_json, reason, reason_size);
    if (rc == 0 && runtime && runtime->notify_settings_changed) {
        (void)runtime->notify_settings_changed(runtime->ctx, app_id, key);
    }
    return rc;
}
