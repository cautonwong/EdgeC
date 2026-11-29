/**
 * @file iems_app.c
 * @brief IEMS Application Assembler and Lifecycle Implementation (AEP-406 & AEP-400)
 */

#include "iems_app.h"

#include <errno.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_orchestrator.h"
#include "bus_datahub_adapter.h"
#include "datahub.h"
#include "edge_north_plane.h"
#include "edge_slave_plane.h"
#include "driver_manager.h"
#include "edge_api.h"
#include "edge_authz_sqlite.h"
#include "edge_driver_runtime.h"
#include "edge_log.h"
#include "edgeos/edge_app_mgr.h"
#include "mqtt_json_codec.h"
#include "edge_service.h"
#include "edge_params_sqlite_adapter.h"
#include "edge_params.h"
#include "iems_app_manager_adapter.h"
#include "iems_app_runtime.h"
#include "iems_config_loader.h"
#include "iems_coordinator_settings.h"
#include "iems_driver_adapter.h"
#include "iems_execution_adapter.h"
#include "iems_internal_bus_adapter.h"
#include "iems_north_adapter.h"
#include "iems_north_iec104.h"
#include "iems_task_loader.h"
#include "iems_north_listener.h"
#include "iems_health_monitor.h"
#include "iems_pcs_settings.h"
#include "iems_poll_scheduler.h"
#include "iems_pressure_adapter.h"
#include "iems_southbound_adapter.h"
#include "iems_strategy_host_cfg.h"
#include "iems_ui_channel.h"
#include "stream_bus_datahub_adapter.h"
#include "stream_sqlite_adapter.h"
#include "io_executor.h"
#include "modbus_codec.h"
#include "mqtt_producer.h"
#include "northbound_mgr.h"
#include "north_driver_adapter.h"
#include "north_source_datahub_adapter.h"
#include "snf_sqlite_adapter.h"
#include "rest_server.h"
#include "rest_uds_server.h"
#include "sched_time.h"
#include "sqlite_service.h"
#include "stream_engine.h"
#include "wasm_mgr.h"

static void _on_app_fault(void* ctx, const char* app_id, int64_t status, int term_signal) {
    iems_control_app_faulted((iems_control_ctx_t*)ctx, app_id, status, term_signal);
}

static void _on_app_restarted(void* ctx, const char* app_id) {
    iems_control_app_restarted((iems_control_ctx_t*)ctx, app_id);
}

struct iems_app_s {
    uv_loop_t* loop;
    iems_node_t* node;
    iems_node_storage_t node_storage;
    iems_execution_config_t exec_config;
    service_t* svc;
    datahub_t* hub;
    arbiter_t* arb;
    bus_orchestrator_t* orch;
    edge_driver_runtime_t driver_runtime;
    snf_store_port_t snf_store;
    stream_engine_t* stream_eng;
    northbound_mgr_t* north;
    north_driver_adapter_storage_t north_driver_storage;
    iems_north_ctx_t north_adapter;
    sqlite_svc_t* db_service;
    char* db_path;
    edge_app_mgr_t* app_mgr;
    void* app_mgr_mem;
    edge_params_t* pipeline_params;
    edge_params_storage_t pipeline_params_storage;
    edge_params_store_t pipeline_param_store;
    iems_control_ctx_t control_ctx;
    iems_control_write_ctx_t control_write_ctx;
    rest_control_port_t control;

    iems_poll_scheduler_t poll;
    iems_internal_bus_t internal_bus;

    /* P6-02b: 硬件健康门控（1s 读 /proc/stat、/proc/meminfo、statvfs） */
    iems_health_monitor_t health;
    iems_health_linux_source_t health_linux;

    /* P2-02a: 转换后的 PCS/EMS 设置（启动期加载，只读 getter 暴露） */
    iems_pcs_settings_t pcs_settings;

    /* P1-07a: per-LC 点位覆盖（与 device/port 同一个 EDGE_CONFIG_DIR） */
    iems_lc_user_cfgs_t lc_user_cfgs;

    bool buses_attempted;
    iems_bus_wiring_t wiring;
    bool monitor_initialized;
    uv_timer_t timer_monitor;

    bool pressure_initialized;
    app_pressure_t pressure;
    app_pressure_port_t pressure_port;
    iems_pressure_ctx_t pressure_ctx;
    uv_timer_t timer_pressure;

    bool reconcile_initialized;
    uv_timer_t timer_reconcile;
    uint64_t last_time_sync_ms;

    bool observe_timer_initialized;
    iems_strategy_host_storage_t observe_host_storage;
    iems_strategy_host_t *observe_host;
    iems_observe_ctx_t observe;
    uv_timer_t timer_observe;

    iems_ui_channel_t ui;
    iems_north_listener_t north_listener;
    iems_north_iec104_t north_iec104;
    rest_uds_server_t* ctl_server;
    iems_app_runtime_t* app_runtime;
};

static void _on_pressure_timer(uv_timer_t* timer) {
    iems_app_t* app = (iems_app_t*)timer->data;
    if (!app || !app->pressure_initialized) return;
    iems_pressure_tick(&app->pressure, uv_now(app->loop));
}

static uint16_t _local_minute_of_day(void) {
    const wall_time_t wall_ms = sched_wall_now();
    if (wall_ms <= 0) return UINT16_MAX;
    const time_t seconds = (time_t)(wall_ms / 1000);
    struct tm local;
    if (localtime_r(&seconds, &local) == NULL) return UINT16_MAX;
    return (uint16_t)(local.tm_hour * 60 + local.tm_min);
}

static void _on_observe_timer(uv_timer_t* timer) {
    iems_app_t* app = (iems_app_t*)timer->data;
    if (!app || !app->observe_host) return;
    const uint64_t now_ms = (uint64_t)sched_mono_now();
    iems_observe_result_t result;
    if (iems_observe_tick(&app->observe, now_ms, _local_minute_of_day(), &result) ==
        IEMS_OBSERVE_BAD_INPUT) {
        return;
    }
    if (!result.log_now) return;
    /* The tick carries load, not the raw battery sample; with p_ev 0 the
     * battery power is load - grid - pv, so the line keeps the ticket fields
     * without stashing a stale raw value. */
    const double batt_kw = result.tick.p_load_kw - result.tick.p_grid_kw - result.tick.p_pv_kw;
    LOG_INFO(LOG_CAT_CORE,
             "[IEMS-OBSERVE] ticks=%llu sample_ok=%llu sample_invalid=%llu host_rejected=%llu "
             "logs=%llu grid=%.3f pv=%.3f batt=%.3f soc=%.3f pcs_p=%.3f group_result=%d",
             (unsigned long long)app->observe.counters.ticks,
             (unsigned long long)app->observe.counters.sample_ok,
             (unsigned long long)app->observe.counters.sample_invalid,
             (unsigned long long)app->observe.counters.host_rejected,
             (unsigned long long)app->observe.counters.logs, result.tick.p_grid_kw,
             result.tick.p_pv_kw, batt_kw, result.tick.soc_pct, result.output.pcs_p_kw,
             (int)result.output.group_result);
}

static int _reconcile_app_running(void* ctx, const char* app_id) {
    iems_app_t* app = (iems_app_t*)ctx;
    if (!app->app_runtime) return 1; /* without a runtime the registry is all we have */
    return iems_app_runtime_is_running(app->app_runtime, app_id);
}

static int _reconcile_app_start(void* ctx, const char* app_id) {
    iems_app_t* app = (iems_app_t*)ctx;
    return app->control.start_app ? app->control.start_app(app->control.ctx, app_id) : -1;
}

static int _reconcile_app_stop(void* ctx, const char* app_id) {
    iems_app_t* app = (iems_app_t*)ctx;
    return app->control.stop_app ? app->control.stop_app(app->control.ctx, app_id) : -1;
}

/* The OS time daemon reports a completed sync by writing the epoch to a small
 * file (EDGEC_TIME_SYNC_FILE, default /run/edgeos/time_sync). The product only
 * consumes it; it never talks to NTP itself. */
static void _poll_time_sync(iems_app_t* app) {
    if (!app || !app->control.time_mark) return;
    const char* path = getenv("EDGEC_TIME_SYNC_FILE");
    if (!path || !path[0]) path = "/run/edgeos/time_sync";
    FILE* f = fopen(path, "r");
    if (!f) return;
    unsigned long long value = 0;
    int fields = fscanf(f, "%llu", &value);
    fclose(f);
    if (fields != 1 || value == 0) return;
    uint64_t epoch_ms = value < 100000000000ull ? (uint64_t)value * 1000ull : (uint64_t)value;
    if (epoch_ms <= app->last_time_sync_ms) return;
    if (app->control.time_mark(app->control.ctx, epoch_ms, NULL, 0) == 0) {
        app->last_time_sync_ms = epoch_ms;
        LOG_INFO(LOG_CAT_CORE, "time: synced at %llu", (unsigned long long)epoch_ms);
    }
}

static void _on_reconcile_timer(uv_timer_t* timer) {
    iems_app_t* app = (iems_app_t*)timer->data;
    if (!app) return;
    _poll_time_sync(app);
    if (!app->app_mgr || edge_app_mgr_is_busy(app->app_mgr)) return;
    int acted = 0;
    if (edge_app_mgr_reconcile(app->app_mgr, _reconcile_app_running, _reconcile_app_start,
                               _reconcile_app_stop, app, &acted) == 0 &&
        acted > 0) {
        LOG_INFO(LOG_CAT_CORE, "reconcile: converged %d app(s)", acted);
    }
}

/**
 * @brief [Domain Boundary Guard] 控制写路径强制经聚合根 (Issue #400)
 */
static bool _iems_production_env(void) {
    const char *env = getenv("EDGE_ENV");
    return env && (strcmp(env, "production") == 0 || strcmp(env, "prod") == 0);
}

int iems_app_shadow_mode_parse(const char *raw, bool *out_shadow) {
    if (!out_shadow) return -1;
    if (!raw || strcmp(raw, "0") == 0) {
        *out_shadow = false;
        return 0;
    }
    if (strcmp(raw, "1") == 0) {
        *out_shadow = true;
        return 0;
    }
    return -1;
}

int iems_app_rest_raw_io_parse(const char *raw, bool *out_enabled) {
    if (!out_enabled) return -1;
    *out_enabled = raw != NULL && strcmp(raw, "1") == 0;
    return 0;
}

/* 北向控制写的取数与路由都在产品侧：driver 不认识点位模型。 */
static void _iems_north_bind(iems_north_ctx_t *adapter, void *north, sqlite_svc_t *db) {
    atomic_store_explicit(&adapter->north, north, memory_order_release);
    adapter->route_for_tag = iems_control_route_for_tag;
    adapter->route_ctx = db;
}

int iems_app_connect_buses(iems_app_t* app, int* configured) {
    if (configured) *configured = 0;
    if (!app) return -1;
    int rc = iems_southbound_connect_in(app->loop, app->hub, app->orch, app->wiring.state,
                                        app->wiring.link, NULL, configured);
    app->buses_attempted = (rc >= 0);  // 只在装配契约可用时才算「连过了」
    return rc;
}

static void _monitor_shadow_tick(uv_timer_t* handle) {
    iems_app_t* app = (iems_app_t*)handle->data;
    if (app && app->hub && datahub_shadow_ready(app->hub)) {
        pipe_msg_t msg;
        if (datahub_read_shadow(app->hub, IEMS_TAG_VOLTAGE_PHASE_A, &msg) == 0) {
            printf("\033[36m[HEARTBEAT] Shadow Tag 1001 = %.2f\033[0m\n", msg.payload.val.f);
        }
    }
}

static const edge_param_info_t k_iems_pipeline_params[] = {    {.name = "batt_max_soc", .type = PARAM_TYPE_FLOAT, .def_val.f = 95.0, .id = 0, .tag_id = 1,
     .unit = "%", .min = 0.0, .max = 100.0, .desc = "Battery max SOC"},
    {.name = "batt_min_soc", .type = PARAM_TYPE_FLOAT, .def_val.f = 10.0, .id = 1, .tag_id = 2,
     .unit = "%", .min = 0.0, .max = 100.0, .desc = "Battery min SOC"},
    {.name = "batt_max_charge", .type = PARAM_TYPE_FLOAT, .def_val.f = 5000.0, .id = 2, .tag_id = 3,
     .unit = "W", .min = 0.0, .max = 1e9, .desc = "Battery max charge power"},
    {.name = "batt_max_discharge", .type = PARAM_TYPE_FLOAT, .def_val.f = 5000.0, .id = 3, .tag_id = 4,
     .unit = "W", .min = 0.0, .max = 1e9, .desc = "Battery max discharge power"},
};

static double _iems_pipeline_config_double(void *ctx, const char *key, double def_val) {
    return edge_param_get_float((edge_params_t *)ctx, key, def_val);
}

static pipeline_loader_ctx_t _iems_loader_ctx(iems_app_t* app) {
    app->control_write_ctx = (iems_control_write_ctx_t){.node = app->node, .db = app->db_service};
    pipeline_loader_ctx_t ctx = {
        .db = stream_sqlite_port_from_sqlite(app->db_service),
        .control_ops = {.ctx = &app->control_write_ctx,
                        .submit_control = iems_control_submit_by_tag},
        .config = {.ctx = app->pipeline_params,
                   .get_double = _iems_pipeline_config_double},
        .audit_secret = getenv("VPP_AUDIT_SECRET"),
        .production = _iems_production_env()
    };
    return ctx;
}

static void _reactivate_desired_apps(iems_app_t* app);

static void _start_app_management(iems_app_t* app) {
    _poll_time_sync(app);
    edge_authz_store_t grants = edge_authz_sqlite_store(app->db_service);
    int recovered = edge_app_mgr_recover_packages(app->app_mgr, &grants);
    if (recovered > 0) {
        LOG_WARN(LOG_CAT_CORE, "reconcile: recovered %d package(s) from interrupted upgrades",
                 recovered);
    }
    _reactivate_desired_apps(app);
}

/* desired_state survives a host restart; bring those apps back without a manual start. */
static void _reactivate_desired_apps(iems_app_t* app) {
    if (!app || !app->app_mgr || !app->control.start_app) return;
    const edge_app_repo_t* repo = edge_app_mgr_get_repo(app->app_mgr);
    if (!repo || !repo->list_apps) return;
    app_manifest_t apps[64];
    int count = repo->list_apps(repo->ctx, apps, 64);
    for (int i = 0; i < count; i++) {
        if (!apps[i].desired_state) continue;
        if (apps[i].state == APP_STATE_UNINSTALLED || apps[i].state == APP_STATE_FAULTED) continue;
        app->control.start_app(app->control.ctx, apps[i].id);
    }
}

/* 南向主站与 Modbus 北向从站；IEC104 北向需要 db 路由，由 iems_north_iec104_init 接线。 */
static void _setup_buses(iems_app_t* app) {
    uint32_t conn_count = 0;
    const edge_connectivity_t* conns = iems_get_connectivity(&conn_count);
    for (uint32_t i = 0; i < conn_count; i++) {
        const edge_connectivity_t* conn = &conns[i];
        if (strcmp(conn->category, "SOUTHBOUND") == 0) {
            bus_orchestrator_setup_master(app->orch, conn->id, "ModbusRTU", (uint32_t)conn->id);
        } else if (strcmp(conn->category, "NORTHBOUND") == 0) {
            if (conn->type && strcmp(conn->type, "IEC104") == 0) continue;
            bus_orchestrator_setup_slave(app->orch, conn->id, "ModbusRTU", 1);
            /* 从站应答的"当前值"由产品给：驱动不认识点位模型 */
            bus_orchestrator_set_slave_source(app->orch, conn->id, iems_north_slave_ops(),
                                              &app->north_adapter);
        }
    }
}

/* 微运行时与北向通信：WASM 总线、MQTT 管理器、取数/控制端口。 */
static void _setup_northbound(iems_app_t* app, const iems_app_config_t* cfg) {
    stream_bus_port_t wasm_bus = stream_bus_datahub_port(app->hub);
    wasm_mgr_init(&wasm_bus);

    app->north = (northbound_mgr_t*)calloc(1, sizeof(northbound_mgr_t));
    const char* mqtt_url = (cfg && cfg->mqtt_url) ? cfg->mqtt_url : "tcp://localhost:1883";
    nb_transport_ops_t transport = mqtt_producer_create(mqtt_url, "IEMS_EDGE_NODE");
    nb_source_ops_t nb_source = northbound_source_from_datahub(app->hub);
    if (app->db_service) app->snf_store = snf_sqlite_store_port(app->db_service);
    northbound_mgr_init_ex(app->north, nb_source, "IEMS_V4",
                           app->db_service ? &app->snf_store : NULL, transport);
    northbound_mgr_set_driver_port(app->north,
                                   north_driver_adapter_init(&app->north_driver_storage));
    /* 主题身份在这里读一次 env 并交给北向管理器，深层模块不再自己 getenv。 */
    northbound_mgr_set_address(app->north, NULL, getenv("MQTT_GROUP_ID"), getenv("MQTT_NODE_ID"));
    /* 北向取数端口：metric 名与当前值由产品给，驱动不反查 datahub。 */
    _iems_north_bind(&app->north_adapter, app->north, app->db_service);
    northbound_mgr_set_north_source(app->north, iems_north_source_ops(), &app->north_adapter);
    /* 协议可由部署选（E2E 用 MqttJson：载荷是 JSON，平台侧能解；
     * 现场默认仍是 Sparkplug B）。换协议时地址模板跟着换。 */
    const char* nb_proto = getenv("MQTT_PROTOCOL");
    if (nb_proto && *nb_proto && northbound_mgr_set_protocol(app->north, nb_proto) != 0) {
        LOG_WARN(LOG_CAT_NB, "Northbound: unknown protocol '%s', keeping default", nb_proto);
    }
}

/* P2-02a: ems/lc 设置从同一个 EDGE_CONFIG_DIR 读；失败信息交给启动链拒启。 */
static int _load_pcs_settings(iems_app_t *app, const char *config_dir, char *err,
                              size_t err_size) {
    iems_config_file_source_t pcs_source;
    iems_config_file_source_init(&pcs_source, config_dir);
    iems_config_source_t pcs_port = iems_config_file_source_port(&pcs_source);
    return iems_pcs_settings_load(&pcs_port, &app->pcs_settings, err, err_size);
}

/* P1-07a: per-LC 点位覆盖同样从 EDGE_CONFIG_DIR 读；坏文件拒启，缺失继续。 */
static int _load_lc_user_cfgs(iems_app_t *app, const char *config_dir, char *err,
                              size_t err_size) {
    iems_config_file_source_t lc_source;
    iems_config_file_source_init(&lc_source, config_dir);
    iems_config_source_t lc_port = iems_config_file_source_port(&lc_source);
    return iems_lc_user_cfgs_load(&lc_port, &app->lc_user_cfgs, err, err_size);
}

/* P6-04b/P2-02a/P1-07a: an explicit EDGE_CONFIG_DIR is fail-closed; any loader
 * error aborts boot so control writes never route from a half-loaded config. */
static int _load_startup_configs(iems_app_t* app, const char* config_dir) {
    char config_err[256];
    if (iems_config_load_apply(config_dir, app->db_service, config_err, sizeof(config_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS config load failed at %s: %s; boot aborted", config_dir,
                  config_err);
        return -1;
    }
    /* P2-02a: 转换后的 ems/lc 设置；坏文件与 device/port 一样拒启。 */
    char pcs_err[256];
    if (_load_pcs_settings(app, config_dir, pcs_err, sizeof(pcs_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS pcs settings load failed at %s: %s; boot aborted",
                  config_dir, pcs_err);
        return -1;
    }
    char soc_err[256];
    if (iems_coordinator_apply_soc_bounds(iems_node_get_coordinator(app->node),
                                          &app->pcs_settings, soc_err, sizeof(soc_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS soc bounds apply failed: %s; boot aborted", soc_err);
        return -1;
    }
    /* P1-07a: per-LC 点位覆盖；坏文件与 device/port 一样拒启。 */
    char lc_err[256];
    if (_load_lc_user_cfgs(app, config_dir, lc_err, sizeof(lc_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS lc user cfg load failed at %s: %s; boot aborted",
                  config_dir, lc_err);
        return -1;
    }
    return 0;
}

/* c10-observe: build the one strategy host and its read port. The caller
 * aborts boot on failure; observe never writes control. */
static int _assemble_observe(iems_app_t* app) {
    if (!app->pcs_settings.ems_present) {
        LOG_INFO(LOG_CAT_CORE, "IEMS observe: ems absent; observe disabled");
        return 0;
    }
    iems_td_period_t periods[IEMS_MAX_SCHEDULE_SLOTS];
    size_t period_count = 0;
    iems_strategy_host_config_t host_cfg;
    if (iems_strategy_host_cfg_from_ems(
            iems_node_get_coordinator(app->node), &app->pcs_settings.ems, true, periods,
            IEMS_MAX_SCHEDULE_SLOTS, &period_count, &host_cfg) != IEMS_HOST_CFG_OK) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS observe: EMS to host config failed; boot aborted");
        return -1;
    }
    const char* host_err = NULL;
    app->observe_host =
        iems_strategy_host_create_in(&app->observe_host_storage, &host_cfg, &host_err);
    if (!app->observe_host) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS observe: strategy host create failed (%s); boot aborted",
                  host_err ? host_err : "unknown");
        return -1;
    }
    const iems_sample_cfg_t sample_cfg = iems_observe_sample_cfg_default();
    if (iems_observe_init(&app->observe, app->observe_host,
                          (iems_sample_read_port_t){iems_observe_read_shadow, app->hub},
                          &sample_cfg) != IEMS_OBSERVE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS observe: init rejected the sample config; boot aborted");
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE, "IEMS observe: strategy host assembled (observe only)");
    return 0;
}

iems_app_t* iems_app_assemble(uv_loop_t* loop, const iems_app_config_t* cfg) {
    if (!loop) return NULL;

    iems_app_t* app = (iems_app_t*)calloc(1, sizeof(iems_app_t));
    if (!app) return NULL;

    app->loop = loop;
    loop->data = app;

    app->exec_config.shadow_mode = cfg && cfg->shadow_mode;
    LOG_INFO(LOG_CAT_CORE, "IEMS startup: shadow mode %s (downlink control writes %s)",
             app->exec_config.shadow_mode ? "ON" : "OFF",
             app->exec_config.shadow_mode ? "DENIED" : "enabled");

    // =========================================================================
    // Phase 1: 实例化 IEMS 聚合根 (Aggregate Root)
    // =========================================================================
    iems_node_config_t node_cfg = {
        .product_name = "IEMS",
        .shm_name = (cfg && cfg->shm_name) ? cfg->shm_name : EDGE_SHM_BUS_NAME,
        .datahub_capacity = IEMS_DATAHUB_CAPACITY,
        .max_pcs_power_kw = 500.0,
        .transformer_capacity_kva = 630.0,
        .demand_limit_kw = 500.0
    };
    app->node = iems_node_create_in(&app->node_storage, loop, &node_cfg);
    if (!app->node) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS Assembler: Failed to create iems_node aggregate root");
        free(app);
        return NULL;
    }
    app->hub = iems_node_get_datahub(app->node);
    app->north_adapter.node = app->node;
    app->north_adapter.hub = app->hub;
    app->north_adapter.submit_control = iems_control_submit;
    app->north_adapter.submit_ctx = app->node;
    iems_north_results_reset(&app->north_adapter);
    iems_node_set_execution_port(app->node, iems_execution_port_create(&app->exec_config));

    // =========================================================================
    // Phase 2: DataHub 高可靠服务 (Metrics, WAL, Snapshots, Compaction)
    // =========================================================================
    datahub_start_metrics(app->hub);
    const char* wal_path = (cfg && cfg->wal_path) ? cfg->wal_path : "/tmp/edgeos_wal.log";
    const char* snap_path = (cfg && cfg->snap_path) ? cfg->snap_path : "/tmp/edgeos_snapshot.bin";
    datahub_load_snapshot(app->hub, snap_path);
    (void)iems_app_wal_start(app->hub, wal_path);
    datahub_start_compaction(app->hub, 300000, snap_path);

    // =========================================================================
    // Phase 3: 南向调度总线与驱动管理器 (Bus Orchestrator & Driver Manager)
    // =========================================================================
    arbiter_init(&app->arb, loop);
    if (edge_driver_runtime_init(&app->driver_runtime) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "Failed to create driver runtime");
        return NULL;
    }
    iems_driver_registry_init(&app->driver_runtime.registry);

    app->orch = bus_orchestrator_create_hub_default(app->hub, app->arb, &app->driver_runtime.session, 256,
                                        256, 2048);
    datahub_bind_io_pool(app->hub, bus_orchestrator_get_pool(app->orch));
    edge_api_init(app->orch);

    _setup_buses(app);

    // =========================================================================
    // Phase 4: 本地持久化与流计算引擎 (SQLite & StreamEngine)
    // =========================================================================
    const char* db_file = (cfg && cfg->db_path) ? cfg->db_path : "iems.db";
    app->db_path = strdup(db_file);
    sqlite_config_t db_conf = {.db_path = app->db_path, .strategy = STRATEGY_LITE};
    app->db_service = sqlite_svc_create(loop, &db_conf);
    if (app->db_service) {
        app->pipeline_param_store = edge_params_sqlite_store(app->db_service);
        app->pipeline_params = edge_params_create_in(&app->pipeline_params_storage, &app->pipeline_param_store, NULL);
        if (app->pipeline_params) {
            edge_params_register_metadata(app->pipeline_params, k_iems_pipeline_params,
                                          (int)(sizeof(k_iems_pipeline_params) /
                                                sizeof(k_iems_pipeline_params[0])));
        }
    }
    iems_poll_scheduler_init(&app->poll, loop, app->node, app->db_service);
    iems_health_linux_source_init(&app->health_linux);
    iems_health_monitor_init(&app->health, app->hub,
                             iems_health_linux_source_port(&app->health_linux));

    /* P6-04b: 显式配置了 EDGE_CONFIG_DIR 就 fail closed: 错误路由会把控制写落到错误从站。 */
    if (cfg && cfg->config_dir && cfg->config_dir[0]) {
        if (_load_startup_configs(app, cfg->config_dir) != 0) {
            iems_app_destroy(app);
            return NULL;
        }
    }

    if (_assemble_observe(app) != 0) {
        iems_app_destroy(app);
        return NULL;
    }

    app->stream_eng =
        stream_engine_create_datahub(app->hub, NULL, app->orch, edge_stage_factory_get_registry());
    pipeline_loader_ctx_t loader_ctx = _iems_loader_ctx(app);
    uint32_t pipeline_count = 0;
    const edge_pipeline_def_t* pipelines = iems_get_pipelines(&pipeline_count);
    stream_engine_load_static_metadata(app->stream_eng, pipelines, (int)pipeline_count, &loader_ctx);
    stream_engine_start(app->stream_eng);

    // =========================================================================
    // Phase 5: 微运行时与北向通信 (WASM & Northbound MQTT)
    // =========================================================================
    _setup_northbound(app, cfg);

    // =========================================================================
    // Phase 6: 系统服务、REST API 与 UI 伴随通道
    // =========================================================================
    app->svc = service_new(loop, app->hub, app->arb, app->stream_eng, NULL);
    app->app_mgr = iems_app_manager_create(loop, app->db_service, app->stream_eng,
                                           &app->app_mgr_mem);
    iems_control_port_init(&app->control, &app->control_ctx, app->app_mgr,
                           app->stream_eng, app->db_service);
    /* REST 下行写策略由组合根在这里注入；适配器只问端口。 */
    app->control_ctx.shadow_mode = app->exec_config.shadow_mode;
    app->control_ctx.rest_raw_io_enabled = cfg && cfg->rest_raw_io_enabled;
    service_set_control_port(app->svc, &app->control);

    uint32_t app_tag_count = 0;
    const edge_tag_meta_t* app_tags = iems_get_tag_metadata(&app_tag_count);
    iems_app_runtime_config_t runtime_cfg = {
        .hub = app->hub,
        .db = app->db_service,
        .tags = app_tags,
        .tag_count = app_tag_count,
        .app_base = IEMS_APP_BASE,
        .on_fault = _on_app_fault,
        .on_fault_ctx = &app->control_ctx,
        .on_restarted = _on_app_restarted,
        .on_restarted_ctx = &app->control_ctx,
    };
    app->app_runtime = iems_app_runtime_create(loop, &runtime_cfg);
    if (!app->app_runtime) {
        LOG_WARN(LOG_CAT_CORE, "AppHost: runtime unavailable; apps fall back to the in-process stage");
    }
    iems_control_set_app_runtime(&app->control_ctx, app->app_runtime);

    iems_pressure_init(&app->pressure, &app->pressure_port, &app->pressure_ctx, app->app_mgr,
                       app->app_runtime, &app->control);
    app->pressure_initialized = true;
    uv_timer_init(loop, &app->timer_pressure);
    app->timer_pressure.data = app;
    uv_timer_start(&app->timer_pressure, _on_pressure_timer, 3000, 3000);

    uv_timer_init(loop, &app->timer_reconcile);
    app->timer_reconcile.data = app;
    uint64_t reconcile_ms = 30000;
    const char* reconcile_env = getenv("EDGEC_RECONCILE_INTERVAL_MS");
    if (reconcile_env && reconcile_env[0]) {
        unsigned long value = strtoul(reconcile_env, NULL, 10);
        if (value >= 100) reconcile_ms = value;
    }
    uv_timer_start(&app->timer_reconcile, _on_reconcile_timer, reconcile_ms, reconcile_ms);
    app->reconcile_initialized = true;

    int rest_port = (cfg && cfg->rest_port > 0) ? cfg->rest_port : 9091;
    rest_limits_t rest_limits;
    rest_limits_default(&rest_limits);
    if (cfg && cfg->rest_bind) rest_limits.bind_addr = cfg->rest_bind;
    /* 旧 raw wasm 上传入口默认关闭；只有显式配置才恢复，供迁移期使用。 */
    rest_server_set_legacy_upload(cfg && cfg->rest_legacy_upload);
    if (!rest_server_create_in_ex(NULL, loop, app->svc, rest_port, &rest_limits)) {
        /* 管理面起不来就是启动失败;具体绑定错误已由 rest_server 打印。 */
        iems_app_destroy(app);
        return NULL;
    }

    const char* ctl_sock = getenv("EDGEC_APPCTL_SOCK");
    if (!ctl_sock || !ctl_sock[0]) ctl_sock = "/tmp/edgeos_appctl.sock";
    app->ctl_server = rest_uds_server_start(loop, app->svc, ctl_sock);
    if (!app->ctl_server) {
        LOG_WARN(LOG_CAT_CORE, "appctl: management socket unavailable at %s", ctl_sock);
    }

    const char* ui_path =
        (cfg && cfg->ui_sock && cfg->ui_sock[0]) ? cfg->ui_sock : EDGE_UI_SOCKET_PATH;
    iems_ui_channel_start(&app->ui, loop, app->hub, ui_path);

    /* IEC104 是 TCP 端点；路由与取值依赖 db/聚合根，故在两者就绪后接线。 */
    const char* iec_host = getenv("IEMS_IEC104_HOST");
    const char* iec_port_env = getenv("IEMS_IEC104_PORT");
    if (iems_north_iec104_init(&app->north_iec104, loop, app->hub, app->orch, app->node,
                               app->db_service, iec_host ? iec_host : "0.0.0.0",
                               (iec_port_env && *iec_port_env) ? atoi(iec_port_env) : 2404) != 0)
        LOG_ERROR(LOG_CAT_CORE, "IEMS-INIT: IEC104 northbound listener unavailable");

    iems_north_listener_start(&app->north_listener, loop, app->hub, app->orch,
                              (cfg ? cfg->north_sock : NULL), app->wiring.state);

    _start_app_management(app);
    return app;
}

int iems_app_start(iems_app_t* app) {
    if (!app) return -1;

    // 南向总线只由组合根连一次;没走过那一步就启动 = 半装配,拒绝起
    if (!app->buses_attempted) {
        LOG_ERROR(LOG_CAT_CORE,
                  "IEMS start: iems_app_connect_buses() was never called; southbound buses are "
                  "not wired. Boot aborted.");
        return -1;
    }

    iems_node_start(app->node);

    if (app->observe_host) {
        uv_timer_init(app->loop, &app->timer_observe);
        app->timer_observe.data = app;
        app->observe_timer_initialized = true;
        uv_timer_start(&app->timer_observe, _on_observe_timer, 100, 100);
    }

    iems_poll_scheduler_start(&app->poll);
    iems_health_monitor_start(&app->health, app->loop, 1000);

    uv_timer_init(app->loop, &app->timer_monitor);
    app->timer_monitor.data = app;
    app->monitor_initialized = true;  // 此刻起 destroy 必须关掉这个已 uv_init 的 timer
    uv_timer_start(&app->timer_monitor, _monitor_shadow_tick, 1000, 1000);

    iems_internal_bus_start(&app->internal_bus, app->loop, app->hub);

    arbiter_resume(app->arb);
    LOG_INFO(LOG_CAT_CORE, "IEMS Application started successfully");
    return 0;
}

int iems_app_run(iems_app_t* app) {
    if (!app || !app->svc) return -1;
    if (app->north) northbound_mgr_start(app->north);
    return service_run(app->svc);
}

void iems_app_destroy(iems_app_t* app) {
    if (!app) return;

    iems_poll_scheduler_stop(&app->poll);
    iems_health_monitor_stop(&app->health);

    // timer_monitor 的 uv_init 在 iems_app_start 里;
    // 启动前就调用 destroy 时(组合根在 connect 失败后退场)不能 uv_close 未初始化的 handle。
    if (app->monitor_initialized) {
        uv_timer_stop(&app->timer_monitor);
        uv_close((uv_handle_t*)&app->timer_monitor, NULL);
    }
    if (app->pressure_initialized) {
        uv_timer_stop(&app->timer_pressure);
        uv_close((uv_handle_t*)&app->timer_pressure, NULL);
    }
    if (app->reconcile_initialized) {
        uv_timer_stop(&app->timer_reconcile);
        uv_close((uv_handle_t*)&app->timer_reconcile, NULL);
    }
    if (app->observe_timer_initialized) {
        uv_timer_stop(&app->timer_observe);
        uv_close((uv_handle_t*)&app->timer_observe, NULL);
    }
    iems_internal_bus_stop(&app->internal_bus);

    iems_ui_channel_close(&app->ui);
    iems_north_listener_close(&app->north_listener);
    iems_north_iec104_close(&app->north_iec104);
    rest_uds_server_stop(app->ctl_server);
    app->ctl_server = NULL;
    iems_tcp_link_close_all(app->wiring.link, IEMS_MAX_VBUS);
    uv_run(app->loop, UV_RUN_NOWAIT);

    /* 异步 app 任务完成回调还会用 app_mgr 与 stream_engine，先排空再拆。 */
    while (edge_app_mgr_is_busy(app->app_mgr)) uv_run(app->loop, UV_RUN_ONCE);

    iems_app_runtime_destroy(app->app_runtime);
    app->app_runtime = NULL;

    iems_internal_bus_join(&app->internal_bus);

    if (app->stream_eng) stream_engine_destroy(app->stream_eng);
    wasm_mgr_cleanup();
    iems_app_manager_destroy(app->app_mgr, app->app_mgr_mem);
    /* 先清在途结果上下文并断开 ctx->north，再停北向线程：停后迟到的完成回调只能丢弃。 */
    iems_north_results_reset(&app->north_adapter);
    if (app->north) northbound_mgr_stop(app->north);
    if (app->svc) service_delete(app->svc);
    if (app->pipeline_params) edge_params_destroy(app->pipeline_params);
    if (app->db_service) sqlite_svc_destroy(app->db_service);
    if (app->orch) bus_orchestrator_destroy(app->orch);
    if (app->arb) arbiter_destroy(app->arb);
    edge_driver_runtime_destroy(&app->driver_runtime);
    if (app->north) free(app->north);
    if (app->db_path) free(app->db_path);

    /* The host borrows the node's coordinator, so it dies before the node. */
    iems_strategy_host_destroy(app->observe_host);
    app->observe_host = NULL;

    if (app->node) {
        iems_node_destroy(app->node);
        app->node = NULL;
        app->hub = NULL;
    }

    free(app);
}

iems_node_t* iems_app_get_node(iems_app_t* app) {
    return app ? app->node : NULL;
}

const iems_pcs_settings_t *iems_app_get_pcs_settings(iems_app_t *app) {
    return app ? &app->pcs_settings : NULL;
}

const iems_lc_user_cfgs_t *iems_app_get_lc_user_cfgs(iems_app_t *app) {
    return app ? &app->lc_user_cfgs : NULL;
}

const iems_observe_ctx_t *iems_app_get_observe(iems_app_t *app) {
    return (app && app->observe_host) ? &app->observe : NULL;
}
