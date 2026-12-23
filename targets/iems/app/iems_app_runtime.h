/**
 * @file iems_app_runtime.h
 * @brief IEMS shim over the shared app_host_runtime (components/edge_app_host).
 *
 * Per-app app-host supervision lives in app_host_runtime.c and is shared with
 * DCU. This header keeps the IEMS configuration surface (datahub, point store,
 * settings DB) and fills the shared app_host_product_ports_t.
 */
#ifndef IEMS_APP_RUNTIME_H
#define IEMS_APP_RUNTIME_H

#include <stdint.h>

#include "app_host_runtime.h"
#include "contract_data_types.h"
#include "datahub.h"
#include "edge_latest_value_port.h"
#include "iems_app_host_ports.h"
#include "point_store.h"
#include "sqlite_service.h"

typedef struct uv_loop_s uv_loop_t;

#define IEMS_APP_RUNTIME_MAX APP_HOST_RUNTIME_MAX
#define IEMS_APP_RESTART_CAP APP_HOST_RESTART_CAP
#define IEMS_APP_STOP_GRACE_MS APP_HOST_STOP_GRACE_MS

typedef struct {
    datahub_t *hub;
    point_store_t *store;
    edge_latest_value_port_t latest_value;
    sqlite_svc_t *db;
    struct iems_node_s *node;
    iems_alarm_store_t *alarm_store;
    mcp_bus_hub_t *mcp_hub; /**< optional MCP bus for contributes.mcp.tools */
    const edge_tag_meta_t *tags;
    uint32_t tag_count;
    uint32_t app_base;
    app_grant_cache_t *grants; /**< optional shared snapshot; NULL creates one */
    const char *app_host_path; /**< NULL: EDGEC_APP_HOST_PATH, else /usr/libexec/edgeos/app-host */
    void (*on_fault)(void *ctx, const char *app_id, int64_t status, int term_signal);
    void *on_fault_ctx;
    void (*on_restarted)(void *ctx, const char *app_id);
    void *on_restarted_ctx;
} iems_app_runtime_config_t;

typedef struct iems_app_runtime_s iems_app_runtime_t;

iems_app_runtime_t *iems_app_runtime_create(uv_loop_t *loop, const iems_app_runtime_config_t *cfg);
void iems_app_runtime_destroy(iems_app_runtime_t *rt);

int iems_app_runtime_start(iems_app_runtime_t *rt, const char *app_id, const char *wasm_path,
                           uint32_t heap_kb, uint32_t stack_kb);
int iems_app_runtime_start_ex(iems_app_runtime_t *rt, const char *app_id, const char *wasm_path,
                              uint32_t heap_kb, uint32_t stack_kb, uint32_t pids_max,
                              uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                              uint32_t publish_per_sec, uint32_t tick_ms,
                              app_execution_profile_t profile);

void iems_app_runtime_stop(iems_app_runtime_t *rt, const char *app_id);
void iems_app_runtime_stop_now(iems_app_runtime_t *rt, const char *app_id);
void iems_app_runtime_stop_all(iems_app_runtime_t *rt);
int iems_app_runtime_is_running(iems_app_runtime_t *rt, const char *app_id);

void iems_app_runtime_stop_counters(const iems_app_runtime_t *rt, uint64_t *sent,
                                    uint64_t *acked, uint64_t *expired);

int iems_app_runtime_pid(iems_app_runtime_t *rt, const char *app_id);
const char *iems_app_runtime_app_host_path(const iems_app_runtime_t *rt);
/** Health status ("online", "degraded", "offline") for a running app, or NULL. */
const char *iems_app_runtime_health(const iems_app_runtime_t *rt, const char *app_id);

int iems_app_runtime_restart_later(iems_app_runtime_t *rt, const char *app_id,
                                   const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                   uint32_t stack_kb);
int iems_app_runtime_restart_later_ex(iems_app_runtime_t *rt, const char *app_id,
                                      const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                      uint32_t stack_kb, uint32_t pids_max,
                                      uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                                      uint32_t publish_per_sec, uint32_t tick_ms,
                                      app_execution_profile_t profile);

int iems_app_runtime_tick_counters(iems_app_runtime_t *rt, const char *app_id,
                                   uint64_t *enqueued, uint64_t *skipped);

int iems_app_runtime_notify_settings_changed(iems_app_runtime_t *rt, const char *app_id,
                                             const char *key);

/** Reload the in-memory grant snapshot after a committed grant/registry change. */
int iems_app_runtime_refresh_grants(iems_app_runtime_t *rt);

/** Product callbacks shared with the Host ABI server (tests use this). */
const app_host_product_ports_t *iems_app_runtime_product(const iems_app_runtime_t *rt);
iems_app_host_ctx_t *iems_app_runtime_host_ctx(iems_app_runtime_t *rt);

/** Register manifest contributions (MCP tools, cron schedules) with the runtime. */
int iems_app_runtime_register_contributes(iems_app_runtime_t *rt, const char *app_id,
                                          const app_spec_t *spec);
int iems_app_runtime_register_contributes_json(iems_app_runtime_t *rt, const char *app_id,
                                               const char *manifest_json);
int iems_app_runtime_restore_contributes(iems_app_runtime_t *rt, const char *app_id);
void iems_app_runtime_unregister_contributes(iems_app_runtime_t *rt, const char *app_id);

#endif /* IEMS_APP_RUNTIME_H */
