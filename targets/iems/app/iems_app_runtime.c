/**
 * @file iems_app_runtime.c
 * @brief IEMS composition shim for the shared app_host_runtime.
 *
 * All supervision, spawning and Host ABI server lifecycle lives in
 * components/edge_app_host; this file only supplies IEMS configuration and the
 * IEMS product backends, so DCU can share the same implementation.
 */

#include "iems_app_runtime.h"

#include "iems_device_io.h"

#include <stdlib.h>
#include <string.h>

#include "app_grant_cache_sqlite.h"
#include "config_load.h"
#include "edge_app_data.h"
#include "edge_launcher_client.h"
#include "edge_launcher_env.h"
#include "edge_log.h"

struct iems_app_runtime_s {
    app_host_runtime_t *inner;
    iems_app_host_ctx_t host;
    app_grant_cache_t *owned_grants;
    app_point_history_port_t *history;
};

int iems_app_runtime_register_contributes(iems_app_runtime_t *rt, const char *app_id,
                                          const app_spec_t *spec) {
    return rt ? app_host_runtime_register_contributes(rt->inner, app_id, spec) : -1;
}

int iems_app_runtime_register_contributes_json(iems_app_runtime_t *rt, const char *app_id,
                                               const char *manifest_json) {
    return rt ? app_host_runtime_register_contributes_json(rt->inner, app_id, manifest_json) : -1;
}

void iems_app_runtime_unregister_contributes(iems_app_runtime_t *rt, const char *app_id) {
    if (rt) app_host_runtime_unregister_contributes(rt->inner, app_id);
}

int iems_app_runtime_restore_contributes(iems_app_runtime_t *rt, const char *app_id) {
    return rt ? app_host_runtime_restore_contributes(rt->inner, app_id) : -1;
}

static const char *config_or(const char *name, const char *fallback) {
    const char *value = iems_config_get(name);
    return (value && value[0]) ? value : fallback;
}

static int iems_prepare_data_dir(void *ctx, const char *root, const char *app_id, uint32_t uid,
                                 uint32_t gid) {
    (void)ctx;
    return edge_app_data_prepare(root, app_id, uid, gid);
}

iems_app_runtime_t *iems_app_runtime_create(uv_loop_t *loop,
                                            const iems_app_runtime_config_t *cfg) {
    if (!loop || !cfg) return NULL;
    iems_app_runtime_t *rt = calloc(1, sizeof(*rt));
    if (!rt) return NULL;

    rt->host = (iems_app_host_ctx_t){
        .hub = cfg->hub,
        .store = cfg->store,
        .latest_value = cfg->latest_value,
        .db = cfg->db,
        .node = cfg->node,
        .alarm_store = cfg->alarm_store,
        .product_tags = cfg->tags,
        .product_tag_count = cfg->tag_count,
        .app_base = cfg->app_base,
    };
    if (cfg->grants) {
        rt->host.grants = cfg->grants;
    } else {
        rt->owned_grants = calloc(1, app_grant_cache_storage_size());
        if (!rt->owned_grants ||
            !app_grant_cache_init_in(rt->owned_grants, app_grant_cache_storage_size())) {
            free(rt->owned_grants);
            free(rt);
            return NULL;
        }
        rt->host.grants = rt->owned_grants;
    }
    const char *control_db_path = sqlite_svc_db_path(cfg->db);
    if (control_db_path && strcmp(control_db_path, ":memory:") != 0) {
        char history_path[512];
        size_t path_len = strlen(control_db_path);
        if (path_len + sizeof(".history") <= sizeof(history_path)) {
            memcpy(history_path, control_db_path, path_len);
            memcpy(history_path + path_len, ".history", sizeof(".history"));
            char reason[128];
            if (app_point_history_sqlite_open(history_path, NULL, &rt->history, reason,
                                              sizeof(reason)) == 0) {
                rt->host.point_history = rt->history;
            } else {
                edge_log_out(NULL, LOG_CAT_CORE, 2, "AppHost: point history unavailable: %s",
                             reason);
            }
        }
    }
    iems_app_host_product_init(&rt->host);
    if (rt->host.db) (void)iems_app_host_ports_refresh(&rt->host);

    const bool allow_env_bypass = edge_launcher_env_bypass_allowed();
    const char *launcher = allow_env_bypass ? iems_config_get("EDGEC_LAUNCHER") : NULL;
    const char *require = allow_env_bypass ? iems_config_get("EDGEC_LAUNCHER_REQUIRE_ISOLATION") : NULL;
    app_host_runtime_config_t shared = {
        .product = &rt->host.product,
        .grants = rt->host.grants,
        .app_host_path = cfg->app_host_path ? cfg->app_host_path
                                            : config_or("EDGEC_APP_HOST_PATH",
                                                        "/usr/libexec/edgeos/app-host"),
        .apps_root = config_or("EDGEC_APPS_ROOT", config_or("EDGE_APPS_DIR", "/var/edgeos/apps")),
        .data_dir_root = config_or("EDGEC_APP_DATA_ROOT", "/var/edgeos/data/apps"),
        .prepare_data_dir = iems_prepare_data_dir,
        .device_open_port = iems_device_open_port,
        .device_open_port_ctx = NULL,
        .launcher_socket = iems_config_get("EDGEC_LAUNCHER_SOCKET"),
        .launcher_ops = &edge_launcher_client_ops,
        .use_launcher = !(launcher && strcmp(launcher, "0") == 0),
        .require_isolation = !(require && strcmp(require, "0") == 0),
        .mcp_hub = cfg->mcp_hub,
        .on_fault = cfg->on_fault,
        .on_fault_ctx = cfg->on_fault_ctx,
        .on_restarted = cfg->on_restarted,
        .on_restarted_ctx = cfg->on_restarted_ctx,
    };
    rt->inner = app_host_runtime_create(loop, &shared);
    if (!rt->inner) {
        app_point_history_sqlite_close(rt->history);
        free(rt->owned_grants);
        free(rt);
        return NULL;
    }
    return rt;
}

void iems_app_runtime_destroy(iems_app_runtime_t *rt) {
    if (!rt) return;
    app_host_runtime_destroy(rt->inner);
    app_point_history_sqlite_close(rt->history);
    free(rt->owned_grants);
    free(rt);
}

int iems_app_runtime_start(iems_app_runtime_t *rt, const char *app_id, const char *wasm_path,
                           uint32_t heap_kb, uint32_t stack_kb) {
    return rt ? app_host_runtime_start(rt->inner, app_id, wasm_path, heap_kb, stack_kb) : -1;
}

int iems_app_runtime_start_ex(iems_app_runtime_t *rt, const char *app_id, const char *wasm_path,
                              uint32_t heap_kb, uint32_t stack_kb, uint32_t pids_max,
                              uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                              uint32_t publish_per_sec, uint32_t tick_ms,
                              app_execution_profile_t profile) {
    return rt ? app_host_runtime_start_ex(rt->inner, app_id, wasm_path, heap_kb, stack_kb,
                                          pids_max, cpu_ms_per_sec, calls_per_sec,
                                          publish_per_sec, tick_ms, profile)
              : -1;
}

void iems_app_runtime_stop(iems_app_runtime_t *rt, const char *app_id) {
    if (rt) app_host_runtime_stop(rt->inner, app_id);
}

void iems_app_runtime_stop_now(iems_app_runtime_t *rt, const char *app_id) {
    if (rt) app_host_runtime_stop_now(rt->inner, app_id);
}

void iems_app_runtime_stop_all(iems_app_runtime_t *rt) {
    if (rt) app_host_runtime_stop_all(rt->inner);
}

int iems_app_runtime_is_running(iems_app_runtime_t *rt, const char *app_id) {
    return rt ? app_host_runtime_is_running(rt->inner, app_id) : 0;
}

void iems_app_runtime_stop_counters(const iems_app_runtime_t *rt, uint64_t *sent,
                                    uint64_t *acked, uint64_t *expired) {
    if (rt) app_host_runtime_stop_counters(rt->inner, sent, acked, expired);
}

int iems_app_runtime_pid(iems_app_runtime_t *rt, const char *app_id) {
    return rt ? app_host_runtime_pid(rt->inner, app_id) : -1;
}

const char *iems_app_runtime_app_host_path(const iems_app_runtime_t *rt) {
    return rt ? app_host_runtime_app_host_path(rt->inner) : NULL;
}

const char *iems_app_runtime_health(const iems_app_runtime_t *rt, const char *app_id) {
    return rt ? app_host_runtime_app_health(rt->inner, app_id) : NULL;
}

int iems_app_runtime_restart_later(iems_app_runtime_t *rt, const char *app_id,
                                   const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                   uint32_t stack_kb) {
    return rt ? app_host_runtime_restart_later(rt->inner, app_id, wasm_path, delay_ms, heap_kb,
                                               stack_kb)
              : -1;
}

int iems_app_runtime_restart_later_ex(iems_app_runtime_t *rt, const char *app_id,
                                      const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                      uint32_t stack_kb, uint32_t pids_max,
                                      uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                                      uint32_t publish_per_sec, uint32_t tick_ms,
                                      app_execution_profile_t profile) {
    return rt ? app_host_runtime_restart_later_ex(rt->inner, app_id, wasm_path, delay_ms, heap_kb,
                                                  stack_kb, pids_max, cpu_ms_per_sec,
                                                  calls_per_sec, publish_per_sec, tick_ms, profile)
              : -1;
}

int iems_app_runtime_tick_counters(iems_app_runtime_t *rt, const char *app_id,
                                   uint64_t *enqueued, uint64_t *skipped) {
    return rt ? app_host_runtime_tick_counters(rt->inner, app_id, enqueued, skipped) : -1;
}

int iems_app_runtime_notify_settings_changed(iems_app_runtime_t *rt, const char *app_id,
                                             const char *key) {
    return rt ? app_host_runtime_notify_settings_changed(rt->inner, app_id, key) : -1;
}

int iems_app_runtime_refresh_grants(iems_app_runtime_t *rt) {
    if (!rt) return -1;
    int rc = iems_app_host_ports_refresh(&rt->host);
    if (rc == 0) app_host_runtime_refresh_contributes(rt->inner);
    return rc;
}

const app_host_product_ports_t *iems_app_runtime_product(const iems_app_runtime_t *rt) {
    return rt ? &rt->host.product : NULL;
}

iems_app_host_ctx_t *iems_app_runtime_host_ctx(iems_app_runtime_t *rt) {
    return rt ? &rt->host : NULL;
}
