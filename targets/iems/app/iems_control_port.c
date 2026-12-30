/**
 * @file iems_control_port.c
 * @brief REST control port handlers for the IEMS app manager (split from iems_app_manager_adapter.c).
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

#include "app_points_sqlite.h"
#include "app_settings_sqlite.h"
#include "iems_app_runtime.h"
#include "iems_app_profile.h"
#include "edge_app_task_sqlite.h"
#include "edge_registry_snapshot.h"
#include "edge_log.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_settings.h"
#include "edgeos/app_task.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_authz.h"
#include "sqlite_service.h"
#include "stream_engine.h"
#include "config_load.h"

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
    char tx_reason[128] = "";
    char granted_by[EDGE_AUTHZ_ACTOR_SIZE] = "";
    edge_authz_result_t authz_rc = EDGE_AUTHZ_OK;
    int rc = edge_app_platform_approve_grant(control->db, app_id, capability, scope_json, purpose,
                                             expires_at, sensitivity_max, actor, false, &authz_rc,
                                             tx_reason, sizeof(tx_reason), granted_by,
                                             sizeof(granted_by));
    if (rc == -2) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: grant rejected for %s/%s: %s", app_id, capability,
                 edge_authz_result_code(authz_rc));
        return -1;
    }
    if (rc == -3) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: grant commit failed for %s/%s: %s", app_id, capability,
                 tx_reason);
        return -1;
    }
    if (rc != 0) return -1;
    iems_ctrl_refresh_grants(control);
    LOG_INFO(LOG_CAT_CORE, "AppMgr: grant approved for %s/%s by %s", app_id, capability,
             granted_by);
    iems_ctrl_publish_snapshot(control);
    return 0;
}

static int _control_revoke_grant(void *ctx, const char *app_id, const char *capability) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !app_id || !capability) return -1;
    char tx_reason[128] = "";
    edge_authz_result_t authz_rc = EDGE_AUTHZ_OK;
    int rc = edge_app_platform_revoke_grant(control->db, app_id, capability, false, &authz_rc,
                                            tx_reason, sizeof(tx_reason));
    if (rc == -2) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: revoke rejected for %s/%s: %s", app_id, capability,
                 edge_authz_result_code(authz_rc));
        return -1;
    }
    if (rc == -3) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: revoke commit failed for %s/%s: %s", app_id, capability,
                 tx_reason);
        return -1;
    }
    if (rc != 0) return -1;
    iems_ctrl_refresh_grants(control);
    LOG_INFO(LOG_CAT_CORE, "AppMgr: grant revoked for %s/%s", app_id, capability);
    iems_ctrl_publish_snapshot(control);
    return 0;
}

static char *_control_grants_json(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return strdup("[]");
    char *json = edge_app_platform_grants_json(control->db, app_id, true);
    return json ? json : strdup("[]");
}

int iems_ctrl_upgrade_app(void *ctx, const char *manifest_json, const void *wasm,
                          size_t wasm_len, const char *idempotency_key) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control) return -1;
    return edge_app_platform_upgrade(&control->lifecycle, manifest_json, wasm, wasm_len,
                                     idempotency_key, NULL, 0);
}

int iems_ctrl_upgrade_app_with_package(void *ctx, const char *manifest_json, const void *wasm,
                                       size_t wasm_len, const char *idempotency_key,
                                       const void *package_data, size_t package_len) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control) return -1;
    return edge_app_platform_upgrade(&control->lifecycle, manifest_json, wasm, wasm_len,
                                     idempotency_key, package_data, package_len);
}

static int _control_rollback_app(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->mgr || !app_id || !app_id[0]) return -1;
    return edge_app_platform_rollback_async(&control->lifecycle, app_id);
}

static int _control_secret_set(void *ctx, const char *app_id, const char *name,
                               const void *value, size_t len, char *reason,
                               size_t reason_size) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return -1;
    return edge_app_platform_secret_set(control->db, iems_ctrl_device_key_path, NULL, app_id,
                                        name, value, len, reason, reason_size);
}

static int _control_secret_delete(void *ctx, const char *app_id, const char *name) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db) return -1;
    return edge_app_platform_secret_delete(control->db, iems_ctrl_device_key_path, NULL, app_id,
                                           name);
}

static char *_control_secret_list(void *ctx, const char *app_id) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !app_id) return strdup("[]");
    char *json = edge_app_platform_secret_list_json(control->db, iems_ctrl_device_key_path, NULL,
                                                    app_id, false);
    return json ? json : strdup("[]");
}

static int _control_settings_set(void *ctx, const char *app_id, const char *key,
                                 const char *value_json, char *reason, size_t reason_size) {
    iems_control_ctx_t *control = (iems_control_ctx_t *)ctx;
    if (!control || !control->db || !app_id || !key || !value_json) return -1;
    const edge_app_platform_runtime_ops_t *runtime =
        control->app_runtime ? &control->runtime_ops : NULL;
    return edge_app_platform_settings_set(control->db, runtime, app_id, key, value_json, reason,
                                          reason_size);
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
    if (edge_app_task_submit(&store, (edge_app_task_kind_t)kind_value, idempotency_key,
                             iems_ctrl_now_ms(), &task, &replayed) != EDGE_APP_TASK_OK) {
        return NULL;
    }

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
    return edge_app_platform_task_finish(control->db, id, (edge_app_task_state_t)state_value,
                                         result_json, iems_ctrl_now_ms());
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

    const char *dir = edge_app_platform_registry_dir(&iems_platform_config);
    char path[512];
    char reason[160];
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    unsigned long long generation = 0;
    if (edge_app_platform_registry_generation(control->db, &generation) == 0) {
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

/* REST 下行写策略：影子优先；raw IO / control 还要组合根显式开启；其余入口保持关闭。 */
static const char *_control_write_denial(void *ctx_v, const char *endpoint) {
    const iems_control_ctx_t *ctx = (const iems_control_ctx_t *)ctx_v;
    if (!ctx) return "write_disabled";
    if (ctx->shadow_mode) return "denied_shadow";
    if (ctx->rest_raw_io_enabled && endpoint &&
        strcmp(endpoint, "/api/v1/io/raw") == 0) {
        return NULL;
    }
    if (ctx->rest_control_enabled && endpoint &&
        strcmp(endpoint, "/api/v1/control") == 0) {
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
    ctx->rest_control_enabled = false;
    memset(ctx->consumers, 0, sizeof(ctx->consumers));
    ctx->consumer_count = 0;
    iems_ctrl_load_package_keyring(ctx);
    iems_ctrl_lifecycle_init(ctx);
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
    if (!ctx) return;
    ctx->app_runtime = runtime;
    iems_ctrl_runtime_sync(ctx);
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
