/**
 * @file app_host_runtime.h
 * @brief Shared per-app app-host processes, Host ABI servers and supervision.
 *
 * One runtime lives in each product loop (IEMS and DCU). start spawns one
 * app-host per app with an inherited socketpair, serves the Host ABI on the
 * parent end, and stops by signalling the process and closing the socket.
 * Product-specific point/store/bus/settings access is injected through
 * app_host_product_ports_t, so the supervision code exists once.
 */
#ifndef APP_HOST_RUNTIME_H
#define APP_HOST_RUNTIME_H

#include <stdint.h>

#include "app_grant_cache.h"
#include "app_host_product_ports.h"
#include "edge_app_host.h"
#include "edge_launcher_port.h"

typedef struct uv_loop_s uv_loop_t;
typedef struct mcp_bus_hub_s mcp_bus_hub_t;

#define APP_HOST_RUNTIME_MAX 8
/** Maximum product-injected device fds passed after fd 3 (launcher fd 4..15). */
#define APP_HOST_DEVICE_IO_MAX 12

/** Request passed to the product device opener before launcher spawn. */
typedef struct {
    const char *app_id;
    const char *apps_root;
    const app_spec_t *manifest;
    const app_grant_cache_t *grants;
    const app_host_product_ports_t *product;
} app_host_device_open_request_t;

typedef int (*app_host_device_open_fn)(void *ctx, const app_host_device_open_request_t *req,
                                       int *out_fds, size_t max_fds, char *reason,
                                       size_t reason_size);

/** Manifest execution profile; the product maps its manifest string here. */
typedef enum {
    APP_EXECUTION_PROFILE_WASM = 0,
    APP_EXECUTION_PROFILE_SIDECAR = 1,
    APP_EXECUTION_PROFILE_SCRIPT = 2,
} app_execution_profile_t;

typedef struct {
    const app_host_product_ports_t *product;
    app_grant_cache_t *grants;
    const char *app_host_path; /**< app-host binary; product decides the default */
    const char *apps_root;     /**< per-app package root, also the launcher target root */
    const char *data_dir_root; /**< optional private data_dir root for launcher apps */
    /** Ensure <data_dir_root>/<app_id> exists for uid/gid before launcher spawn. */
    int (*prepare_data_dir)(void *ctx, const char *data_root, const char *app_id, uint32_t uid,
                            uint32_t gid);
    void *prepare_data_dir_ctx;
    /** Product-injected device_io opener; NULL rejects manifest device_io. */
    app_host_device_open_fn device_open_port;
    void *device_open_port_ctx;
    const char *launcher_socket; /**< NULL lets the launcher client use its default */
    /** Launcher client implementation; required when use_launcher is set. */
    const edge_launcher_client_ops_t *launcher_ops;
    int use_launcher;            /**< 0 spawns app-host directly (degraded; tests only) */
    int require_isolation;       /**< fail closed when the sandbox degrades */
    /** Unexpected app-host exit. Called on the loop before the runtime forgets the app. */
    void (*on_fault)(void *ctx, const char *app_id, int64_t status, int term_signal);
    void *on_fault_ctx;
    /** A scheduled restart spawned the app again. */
    void (*on_restarted)(void *ctx, const char *app_id);
    void *on_restarted_ctx;
    /** Optional real edge_mcp_bus hub for contributes.mcp.tools registration. */
    mcp_bus_hub_t *mcp_hub;
} app_host_runtime_config_t;

#define APP_HOST_RESTART_CAP 5
/** Bounded wait for the app to ack app_will_stop before the stop signals it. */
#define APP_HOST_STOP_GRACE_MS 2000u

typedef struct app_host_runtime_s app_host_runtime_t;

app_host_runtime_t *app_host_runtime_create(uv_loop_t *loop,
                                            const app_host_runtime_config_t *cfg);

/** Stop every app and free the runtime after the loop drains exits. */
void app_host_runtime_destroy(app_host_runtime_t *rt);

int app_host_runtime_start(app_host_runtime_t *rt, const char *app_id, const char *wasm_path,
                           uint32_t heap_kb, uint32_t stack_kb);
/** Start with the manifest resource limits. 0 disables a limit; tick_ms 0 disables ticks.
 * Sidecar ignores heap/stack and spawns the entry at wasm_path with `--fd 3`.
 * Script requires the launcher path (signed package admission + sealed payload
 * memfd); direct spawn is refused. */
int app_host_runtime_start_ex(app_host_runtime_t *rt, const char *app_id, const char *wasm_path,
                              uint32_t heap_kb, uint32_t stack_kb, uint32_t pids_max,
                              uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                              uint32_t publish_per_sec, uint32_t tick_ms,
                              app_execution_profile_t profile);

/**
 * Operator stop: queue app_will_stop {"reason":"operator","deadline_ms":N},
 * then wait up to APP_HOST_STOP_GRACE_MS for the app's ack or exit before
 * signalling it. A second stop while waiting joins the first.
 */
void app_host_runtime_stop(app_host_runtime_t *rt, const char *app_id);
/** Stop immediately without app_will_stop (fault, replacement, shutdown). */
void app_host_runtime_stop_now(app_host_runtime_t *rt, const char *app_id);
void app_host_runtime_stop_all(app_host_runtime_t *rt);
int app_host_runtime_is_running(app_host_runtime_t *rt, const char *app_id);

/** app_will_stop events queued, acked, and expired at the deadline. */
void app_host_runtime_stop_counters(const app_host_runtime_t *rt, uint64_t *sent,
                                    uint64_t *acked, uint64_t *expired);

/** app-host pid for a running app, or -1. */
int app_host_runtime_pid(app_host_runtime_t *rt, const char *app_id);

/** Health status ("online", "degraded", "offline") for a running app, or NULL. */
const char *app_host_runtime_app_health(const app_host_runtime_t *rt, const char *app_id);

/** Platform app-host binary; the installer links it into each app directory. */
const char *app_host_runtime_app_host_path(const app_host_runtime_t *rt);

/** Start the app again after delay_ms. Idempotent per app while pending. */
int app_host_runtime_restart_later(app_host_runtime_t *rt, const char *app_id,
                                   const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                   uint32_t stack_kb);
int app_host_runtime_restart_later_ex(app_host_runtime_t *rt, const char *app_id,
                                      const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                      uint32_t stack_kb, uint32_t pids_max,
                                      uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                                      uint32_t publish_per_sec, uint32_t tick_ms,
                                      app_execution_profile_t profile);

/**
 * Queue an ABI v2 command_write to a running app; cb settles on command_ack,
 * timeout, or disconnect. deadline_ms is absolute CLOCK_MONOTONIC milliseconds.
 */
int app_host_runtime_send_command_write(app_host_runtime_t *rt, const char *app_id,
                                        const char *req_id, uint32_t handle, double value,
                                        uint64_t deadline_ms, app_host_command_done_cb_t cb,
                                        void *ctx);

/** ADR-0024 CPU/I/O 分离计量累计（ns）；应用不存在返回 -1。 */
int app_host_runtime_cpu_counters(app_host_runtime_t *rt, const char *app_id, uint64_t *cpu_ns,
                                  uint64_t *io_wait_ns, uint64_t *over_budget);

/** Tick events queued and periods skipped; counters are 0 when absent. */
int app_host_runtime_tick_counters(app_host_runtime_t *rt, const char *app_id,
                                   uint64_t *enqueued, uint64_t *skipped);

/** Deliver settings_changed to an app that called setting_watch. */
int app_host_runtime_notify_settings_changed(app_host_runtime_t *rt, const char *app_id,
                                             const char *key);

/**
 * Remember an app's manifest contributions (contributes.mcp.tools and
 * contributes.schedules) and apply them to its running server immediately, or
 * when it next starts. Schedules register through ports->schedule_cron and
 * drive schedule_fire from the host libuv timer; MCP tools register only when
 * cfg.mcp_hub is set and mcp.tools grants allow them.
 */
int app_host_runtime_register_contributes(app_host_runtime_t *rt, const char *app_id,
                                          const app_spec_t *spec);
/** Parse manifest_json, persist it beside the app, and register contributions. */
int app_host_runtime_register_contributes_json(app_host_runtime_t *rt, const char *app_id,
                                               const char *manifest_json);
/** Read the persisted manifest for app_id and register its contributions. */
int app_host_runtime_restore_contributes(app_host_runtime_t *rt, const char *app_id);
/** Forget contributions, unregister MCP tools, clear schedules, remove manifest file. */
void app_host_runtime_unregister_contributes(app_host_runtime_t *rt, const char *app_id);
/** Re-apply all remembered contributions (e.g. after grant refresh/revocation). */
void app_host_runtime_refresh_contributes(app_host_runtime_t *rt);
/** Active cron job count on the running app's server, or -1 when not running. */
int app_host_runtime_active_schedule_count(const app_host_runtime_t *rt, const char *app_id);

#endif /* APP_HOST_RUNTIME_H */
