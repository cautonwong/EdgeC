#ifndef IEMS_APP_INTERNAL_H
#define IEMS_APP_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_orchestrator.h"
#include "datahub.h"
#include "edge_driver_runtime.h"
#include "edge_latest_value_port.h"
#include "edge_params.h"
#include "edge_api.h"
#include "edge_params_sqlite_adapter.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_mcp_bus.h"
#include "iems_app.h"
#include "iems_app_manager_adapter.h"
#include "iems_app_observe.h"
#include "iems_app_runtime.h"
#include "iems_alarm_evaluator.h"
#include "iems_alarm_management.h"
#include "iems_capability_launch.h"
#include "iems_config_loader.h"
#include "iems_control_loop.h"
#include "iems_execution_adapter.h"
#include "iems_health_monitor.h"
#include "iems_internal_bus_adapter.h"
#include "iems_lc_user_cfg.h"
#include "iems_north_adapter.h"
#include "iems_north_transport.h"
#include "iems_north_listener.h"
#include "iems_opcua_service.h"
#include "iems_pcs_settings.h"
#include "iems_poll_scheduler.h"
#include "iems_pressure_adapter.h"
#include "iems_southbound_adapter.h"
#include "iems_strategy_host.h"
#include "iems_ui_channel.h"
#include "iems_vendor_control.h"
#include "north_driver_adapter.h"
#include "north_source_datahub_adapter.h"
#include "northbound_mgr.h"
#include "rest_control_port.h"
#include "rest_uds_server.h"
#include "snf_sqlite_adapter.h"
#include "sqlite_service.h"
#include "storage_ops.h"
#include "stream_engine.h"

struct iems_app_s {
    uv_loop_t* loop;
    iems_node_t* node;
    iems_node_storage_t node_storage;
    iems_execution_config_t exec_config;
    service_t* svc;
    datahub_t* hub;
    edge_latest_value_port_t latest_value;
    arbiter_t* arb;
    bus_orchestrator_t* orch;
    bus_orchestrator_storage_t orch_storage;
    edge_api_storage_t edge_api_storage;
    edge_api_t* edge_api;
    edge_driver_runtime_t driver_runtime;
    snf_store_port_t snf_store;
    stream_engine_t* stream_eng;
    stream_engine_storage_t stream_eng_storage;
    northbound_mgr_t* north;
    north_source_datahub_ctx_t nb_source_ctx;
    north_driver_adapter_storage_t north_driver_storage;
    iems_north_ctx_t north_adapter;
    sqlite_svc_t* db_service;
    storage_driver_t db_driver;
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
    bool poll_initialized;
    iems_internal_bus_t internal_bus;

    iems_health_monitor_t health;
    iems_health_linux_source_t health_linux;

    iems_pcs_settings_t pcs_settings;

    /* W2-03: schema-validated site config, one SOC policy instance and the
     * closed BESS control loop. */
    iems_site_config_t site;
    /* G2: startup old/shadow/new per capability (missing file = all old). */
    iems_capability_launch_t capability_launch;
    iems_capability_coverage_t capability_coverage;
    /* P6-04b model kept for the vendor binding (device no/template/route). */
    iems_config_model_t config_model;
    iems_vendor_control_t *vendor;
    iems_control_loop_ctx_t control_loop;
    iems_bess_storage_t bess_storage;
    iems_bess_t* bess;
    bool fire_trip_latched; /* W2-03: fire trip is process-lifetime sticky */

    iems_lc_user_cfgs_t lc_user_cfgs;

    bool buses_attempted;
    bool started;
    bool alarm_loaded;
    iems_alarm_evaluator_t alarm_evaluator;
    iems_alarm_store_t *alarm_store; /**< persistent ack/silence rows; NULL disables the surface */
    bool alarm_evaluator_ready;
    bool alarm_timer_initialized;
    uv_timer_t timer_alarm;
    bool destroy_failed;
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
    bool persist_initialized;
    uv_timer_t timer_persist;
    char wal_path[512];
    char snap_path[512];
    uint32_t persist_tick_count;
    iems_strategy_host_storage_t observe_host_storage;
    iems_strategy_host_t* observe_host;
    iems_observe_ctx_t observe;
    uv_timer_t timer_observe;

    iems_ui_channel_t ui;
    iems_north_listener_t north_listener;
    iems_north_iec104_t north_iec104;
    iems_opcua_service_t* opcua;
    bool opcua_config_invalid; /* 配置了但被拒：iems_app_start 拒绝启动 */
    rest_uds_server_t* ctl_server;
    iems_app_runtime_t* app_runtime;
    mcp_bus_hub_t* mcp_hub;
};

/* One live iems_app per process: the adapters behind the aggregate root rebind
 * process-global pointers, so a second owner would corrupt the first. */
bool iems_app_owner_claim(iems_app_t* app);
void iems_app_owner_release(iems_app_t* app);

#endif /* IEMS_APP_INTERNAL_H */
