#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_datahub_adapter.h"
#include "bus_orchestrator.h"
#include "config_load.h"
#include "datahub.h"
#include "driver_manager.h"
#include "edge_api.h"
#include "edge_authz_sqlite.h"
#include "edge_driver_runtime.h"
#include "edge_crypto_openssl.h"
#include "edge_log.h"
#include "edge_north_plane.h"
#include "edge_params.h"
#include "edge_params_sqlite_adapter.h"
#include "edge_service.h"
#include "edge_slave_plane.h"
#include "edge_time_trust.h"
#include "edgeos/edge_app_mgr.h"
#include "iems_alarm_catalog.h"
#include "iems_app_internal.h"
#include "iems_app_manager_adapter.h"
#include "iems_app_runtime.h"
#include "iems_config_loader.h"
#include "iems_coordinator_settings.h"
#include "iems_driver_adapter.h"
#include "iems_execution_adapter.h"
#include "iems_health_monitor.h"
#include "iems_internal_bus_adapter.h"
#include "iems_north_adapter.h"
#include "iems_north_transport.h"
#include "iems_north_listener.h"
#include "iems_pcs_settings.h"
#include "iems_poll_scheduler.h"
#include "iems_pressure_adapter.h"
#include "iems_soc_policy.h"
#include "iems_southbound_adapter.h"
#include "iems_strategy_host_cfg.h"
#include "iems_task_loader.h"
#include "iems_ui_channel.h"
#include "io_executor.h"
#include "latest_value_bridge.h"
#include "modbus_codec.h"
#include "mqtt_json_codec.h"
#include "mqtt_producer.h"
#include "north_driver_adapter.h"
#include "north_source_datahub_adapter.h"
#include "northbound_mgr.h"
#include "rest_server.h"
#include "rest_uds_server.h"
#include "edge_uds_security.h"
#include "sched_time.h"
#include "snf_sqlite_adapter.h"
#include "sqlite_service.h"
#include "stream_bus_datahub_adapter.h"
#include "stream_engine.h"
#include "stream_sqlite_adapter.h"

static void _on_app_fault(void* ctx, const char* app_id, int64_t status, int term_signal) {
    iems_control_app_faulted((iems_control_ctx_t*)ctx, app_id, status, term_signal);
}

static void _on_app_restarted(void* ctx, const char* app_id) {
    iems_control_app_restarted((iems_control_ctx_t*)ctx, app_id);
}

static void _on_pressure_timer(uv_timer_t* timer) {
    iems_app_t* app = (iems_app_t*)timer->data;
    if (!app || !app->pressure_initialized) return;
    iems_pressure_tick(&app->pressure, uv_now(app->loop));
}

/* Synthetic acceptance condition: v3 DIDO.Reg0 shares register 0 with
 * VOLTAGE_PHASE_A on the north wire, and the parity harness drives 3000/100
 * there (300 V / 10 V at scale 0.1). The definition (code 99001) still comes
 * from the loaded alarm_def; without it the evaluator stays inert. */
static const iems_alarm_rule_t s_synthetic_alarm_rules[] = {
    {.tag_id = IEMS_TAG_VOLTAGE_PHASE_A,
     .code = 99001,
     .reason_code = 0,
     .op = IEMS_ALARM_OP_GT,
     .threshold = 264.0},
};

static void _on_alarm_timer(uv_timer_t* timer) {
    iems_app_t* app = (iems_app_t*)timer->data;
    if (!app || !app->alarm_evaluator_ready) return;
    (void)iems_alarm_evaluator_step(&app->alarm_evaluator, &app->latest_value,
                                    uv_hrtime() / 1000000ULL);
}

/* The proposal does not name the severity->level mapping; the mapping below is
 * recorded as an ISSUE in docs/evidence/IEMS-G4/alarm-management.md. */
static const char* _alarm_level_from_severity(const char* severity) {
    if (!severity || !severity[0]) return "info";
    if (strcasecmp(severity, "critical") == 0 || strcmp(severity, "严重") == 0) return "critical";
    if (strcasecmp(severity, "major") == 0 || strcmp(severity, "重要") == 0) return "major";
    if (strcasecmp(severity, "minor") == 0 || strcmp(severity, "一般") == 0) return "minor";
    if (strcasecmp(severity, "warning") == 0 || strcmp(severity, "警告") == 0) return "warning";
    return "info"; /* 提示/Info and unknown severities */
}

static void _alarm_source_for(const iems_alarm_def_t* def, uint32_t tag_id, char* out,
                              size_t cap) {
    if (def && def->entity && def->entity[0]) {
        snprintf(out, cap, "%s", def->entity);
    } else {
        snprintf(out, cap, "%u", tag_id);
    }
}

static void _on_alarm_raised(void* ctx, uint32_t tag_id, uint32_t code, int32_t reason_code,
                             uint64_t now_ms, bool initial) {
    (void)now_ms; /* the management surface timestamps with the wall clock */
    iems_app_t* app = (iems_app_t*)ctx;
    if (!app || !app->alarm_store) return;
    const iems_alarm_registry_t* reg = iems_alarm_catalog_get();
    const iems_alarm_def_t* def =
        reg ? iems_alarm_registry_find_by_code(reg, code, reason_code) : NULL;
    char source[IEMS_ALARM_MGMT_SOURCE_MAX];
    _alarm_source_for(def, tag_id, source, sizeof(source));
    int rc;
    if (initial) {
        /* Startup reconciliation moves lastAt only; a boot while the row is
         * silenced must not double-bump count. */
        rc = iems_alarm_store_reconcile_raise(
            app->alarm_store, source, code, _alarm_level_from_severity(def ? def->severity : NULL),
            def && def->name ? def->name : "", (int64_t)edge_time_now_wall_ms());
    } else {
        rc = iems_alarm_store_raise(
            app->alarm_store, source, code, _alarm_level_from_severity(def ? def->severity : NULL),
            def && def->name ? def->name : "", (int64_t)edge_time_now_wall_ms());
    }
    if (rc != IEMS_ALARM_STORE_OK) {
        LOG_WARN(LOG_CAT_CORE, "IEMS alarm store: raise for code %u rejected (%d)", code, rc);
    }
}

static void _on_alarm_recovered(void* ctx, uint32_t tag_id, uint32_t code, int32_t reason_code,
                                uint64_t now_ms) {
    (void)now_ms;
    iems_app_t* app = (iems_app_t*)ctx;
    if (!app || !app->alarm_store) return;
    const iems_alarm_registry_t* reg = iems_alarm_catalog_get();
    const iems_alarm_def_t* def =
        reg ? iems_alarm_registry_find_by_code(reg, code, reason_code) : NULL;
    char source[IEMS_ALARM_MGMT_SOURCE_MAX];
    _alarm_source_for(def, tag_id, source, sizeof(source));
    (void)iems_alarm_store_recover(app->alarm_store, source, code,
                                   (int64_t)edge_time_now_wall_ms());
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
    const char* path = iems_config_get("EDGEC_TIME_SYNC_FILE");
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
    const char* env = iems_config_get("EDGE_ENV");
    return env && (strcmp(env, "production") == 0 || strcmp(env, "prod") == 0);
}

int iems_app_shadow_mode_parse(const char* raw, bool* out_shadow) {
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

int iems_app_rest_raw_io_parse(const char* raw, bool* out_enabled) {
    if (!out_enabled) return -1;
    *out_enabled = raw != NULL && strcmp(raw, "1") == 0;
    return 0;
}

int iems_app_rest_control_parse(const char* raw, bool* out_enabled) {
    if (!out_enabled) return -1;
    if (!raw || strcmp(raw, "0") == 0) {
        *out_enabled = false;
        return 0;
    }
    if (strcmp(raw, "1") == 0) {
        *out_enabled = true;
        return 0;
    }
    return -1;
}

/* 北向控制写的取数与路由都在产品侧：driver 不认识点位模型。 */
static void _iems_north_bind(iems_north_ctx_t* adapter, void* north, sqlite_svc_t* db) {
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

/* W2-03: SOC defaults come from the one policy header, never from this file. */
static edge_param_info_t g_iems_pipeline_params[] = {
    {.name = "batt_max_soc",
     .type = PARAM_TYPE_FLOAT,
     .def_val.f = IEMS_SOC_POLICY_DEFAULT_SOFT_MAX_PCT,
     .id = 0,
     .tag_id = 1,
     .unit = "%",
     .min = 0.0,
     .max = 100.0,
     .desc = "Battery max SOC"},
    {.name = "batt_min_soc",
     .type = PARAM_TYPE_FLOAT,
     .def_val.f = IEMS_SOC_POLICY_DEFAULT_SOFT_MIN_PCT,
     .id = 1,
     .tag_id = 2,
     .unit = "%",
     .min = 0.0,
     .max = 100.0,
     .desc = "Battery min SOC"},
    {.name = "batt_max_charge",
     .type = PARAM_TYPE_FLOAT,
     .def_val.f = 5000.0,
     .id = 2,
     .tag_id = 3,
     .unit = "W",
     .min = 0.0,
     .max = 1e9,
     .desc = "Battery max charge power"},
    {.name = "batt_max_discharge",
     .type = PARAM_TYPE_FLOAT,
     .def_val.f = 5000.0,
     .id = 3,
     .tag_id = 4,
     .unit = "W",
     .min = 0.0,
     .max = 1e9,
     .desc = "Battery max discharge power"},
};

static double _iems_pipeline_config_double(void* ctx, const char* key, double def_val) {
    return edge_param_get_float((edge_params_t*)ctx, key, def_val);
}

static pipeline_loader_ctx_t _iems_loader_ctx(iems_app_t* app) {
    app->control_write_ctx = (iems_control_write_ctx_t){.node = app->node, .db = app->db_service};
    pipeline_loader_ctx_t ctx = {
        .db = stream_sqlite_port_from_sqlite(app->db_service),
        .control_ops = {.ctx = &app->control_write_ctx,
                        .submit_control = iems_control_submit_by_tag},
        .config = {.ctx = app->pipeline_params, .get_double = _iems_pipeline_config_double},
        .audit_secret = iems_config_get("VPP_AUDIT_SECRET"),
        .production = _iems_production_env()};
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
        if (apps[i].state == APP_STATE_UNINSTALLED || apps[i].state == APP_STATE_FAULTED ||
            apps[i].state == APP_STATE_QUARANTINED) continue;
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

/* 微运行时与北向通信：MQTT 管理器、取数/控制端口。 */
static void _setup_northbound(iems_app_t* app, const iems_app_config_t* cfg) {
    app->north = (northbound_mgr_t*)calloc(1, sizeof(northbound_mgr_t));
    const char* mqtt_url = (cfg && cfg->mqtt_url) ? cfg->mqtt_url : "tcp://localhost:1883";
    nb_transport_ops_t transport = mqtt_producer_create(mqtt_url, "IEMS_EDGE_NODE");
    nb_source_ops_t nb_source = northbound_source_from_datahub(&app->nb_source_ctx, app->hub);
    if (app->db_service && app->db_driver.ops) {
        app->snf_store = snf_sqlite_store_port_driver(&app->db_driver);
    }
    northbound_mgr_init_ex(app->north, nb_source, "IEMS_V4",
                           (app->db_service && app->db_driver.ops) ? &app->snf_store : NULL,
                           transport);
    northbound_mgr_set_driver_port(app->north,
                                   north_driver_adapter_init(&app->north_driver_storage));
    /* 主题身份在这里读一次 env 并交给北向管理器，深层模块不再自己 getenv。 */
    northbound_mgr_set_address(app->north, NULL, iems_config_get("MQTT_GROUP_ID"),
                               iems_config_get("MQTT_NODE_ID"));
    /* 北向取数端口：metric 名与当前值由产品给，驱动不反查 datahub。 */
    _iems_north_bind(&app->north_adapter, app->north, app->db_service);
    northbound_mgr_set_north_source(app->north, iems_north_source_ops(), &app->north_adapter);
    /* 协议可由部署选（E2E 用 MqttJson：载荷是 JSON，平台侧能解；
     * 现场默认仍是 Sparkplug B）。换协议时地址模板跟着换。 */
    const char* nb_proto = iems_config_get("MQTT_PROTOCOL");
    if (nb_proto && *nb_proto && northbound_mgr_set_protocol(app->north, nb_proto) != 0) {
        LOG_WARN(LOG_CAT_NB, "Northbound: unknown protocol '%s', keeping default", nb_proto);
    }
    /* G3: OPC UA 北向族 B。opcua_cfg.json 门控；缺失即不监听，坏文件在
     * iems_app_start 前拒绝启动。点位名取产品 tag 元数据，写入走聚合根。 */
    iems_opcua_service_deps_t opcua_deps = {.config_dir = cfg ? cfg->config_dir : NULL,
                                            .loop = app->loop,
                                            .node = app->node,
                                            .db = app->db_service,
                                            .latest_value = app->latest_value,
                                            .vendor = app->vendor};
    char opcua_err[256];
    if (iems_opcua_service_create(&opcua_deps, &app->opcua, opcua_err, sizeof(opcua_err)) != 0) {
        LOG_ERROR(LOG_CAT_NB, "IEMS OPC UA config refused: %s", opcua_err);
        app->opcua_config_invalid = true;
    }
}

/* P1-07a: per-LC 点位覆盖同样从 EDGE_CONFIG_DIR 读；坏文件拒启，缺失继续。 */
static int _load_lc_user_cfgs(iems_app_t* app, const char* config_dir, char* err, size_t err_size) {
    iems_config_file_source_t lc_source;
    iems_config_file_source_init(&lc_source, config_dir);
    iems_config_source_t lc_port = iems_config_file_source_port(&lc_source);
    return iems_lc_user_cfgs_load(&lc_port, &app->lc_user_cfgs, err, err_size);
}

/* Wire the synthetic rule table to the loaded alarm_def and start the loop
 * timer. A missing definition leaves the evaluator inert (fail-closed). */
static void _start_alarm_evaluator(iems_app_t* app) {
    size_t wired = 0;
    const size_t count = sizeof(s_synthetic_alarm_rules) / sizeof(s_synthetic_alarm_rules[0]);
    if (iems_alarm_evaluator_init(&app->alarm_evaluator, iems_alarm_catalog_get(),
                                  s_synthetic_alarm_rules, count, &wired) != 0) {
        LOG_WARN(LOG_CAT_CORE, "IEMS alarm evaluator: init failed; alarms stay fail-closed");
        return;
    }
    app->alarm_evaluator_ready = true;
    if (app->alarm_store) {
        iems_alarm_evaluator_observer_t observer = {
            .raised = _on_alarm_raised,
            .recovered = _on_alarm_recovered,
            .ctx = app,
        };
        iems_alarm_evaluator_set_observer(&app->alarm_evaluator, &observer);
    }
    LOG_INFO(LOG_CAT_CORE, "IEMS alarm evaluator: %zu rule(s) wired", wired);
    uv_timer_init(app->loop, &app->timer_alarm);
    app->timer_alarm.data = app;
    uv_timer_start(&app->timer_alarm, _on_alarm_timer, 1000, 1000);
    app->alarm_timer_initialized = true;
}

/* P6-04b/P2-02a/P1-07a/P5-04a-1: an explicit EDGE_CONFIG_DIR is fail-closed;
 * any loader error aborts boot so control writes never route from a
 * half-loaded config. */
static int _load_startup_configs(iems_app_t* app, const iems_app_config_t* cfg) {
    const char* config_dir = cfg->config_dir;
    char config_err[256];
    if (iems_config_load_apply_ex(config_dir, app->db_service, &app->config_model, config_err,
                                  sizeof(config_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS config load failed at %s: %s; boot aborted", config_dir,
                  config_err);
        return -1;
    }
    char vendor_err[256];
    if (iems_vendor_control_create(config_dir, &app->config_model, app->node, app->loop,
                                   &app->vendor, vendor_err, sizeof(vendor_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS vendor control refused at %s: %s; boot aborted", config_dir,
                  vendor_err);
        return -1;
    }
    if (iems_vendor_control_enabled(app->vendor)) {
        LOG_INFO(LOG_CAT_CORE, "IEMS vendor control: enabled (expert set/get wired)");
    }
    /* P2-02a: 转换后的 ems/lc 设置已在组合根最早阶段加载（A1 额定须在
     * node 创建前生效）；这里只消费，不再读取第二次。 */
    char soc_err[256];
    if (iems_coordinator_apply_soc_bounds(iems_node_get_coordinator(app->node), &app->pcs_settings,
                                          soc_err, sizeof(soc_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS soc bounds apply failed: %s; boot aborted", soc_err);
        return -1;
    }
    char power_err[256];
    if (iems_coordinator_apply_power_envelope(iems_node_get_coordinator(app->node),
                                              &app->pcs_settings, power_err,
                                              sizeof(power_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS power envelope apply failed: %s; boot aborted", power_err);
        return -1;
    }
    iems_node_sync_pcs_envelope(app->node);
    /* P1-07a: per-LC 点位覆盖；坏文件与 device/port 一样拒启。 */
    char lc_err[256];
    if (_load_lc_user_cfgs(app, config_dir, lc_err, sizeof(lc_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS lc user cfg load failed at %s: %s; boot aborted", config_dir,
                  lc_err);
        return -1;
    }
    /* P5-04a-1: 站点告警定义。缺文件/坏文件/未知语言都拒启；P5-04b 的 tag
     * 映射与告警运行时不在本切片。 */
    char alarm_err[256];
    if (iems_alarm_catalog_load(config_dir, cfg->alarm_lang, alarm_err, sizeof(alarm_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS alarm catalog load failed at %s: %s; boot aborted",
                  config_dir, alarm_err);
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE, "IEMS alarm catalog: lang=%s defs=%u", iems_alarm_catalog_get()->lang,
             iems_alarm_catalog_get()->def_count);
    app->alarm_loaded = true;
    /* Only rules with a definition in this alarm_def can ever raise. */
    _start_alarm_evaluator(app);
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
    /* C2a: no EV/PCS producer is linked yet; the zero port is the empty
     * producer, so the default boot keeps p_ev 0 and the online placeholders. */
    if (iems_observe_init(
            &app->observe, app->observe_host,
            (iems_sample_read_port_t){iems_observe_read_latest,
                                      (void*)iems_node_get_latest_value_port(app->node)},
            (iems_ev_input_port_t){0}, &sample_cfg) != IEMS_OBSERVE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS observe: init rejected the sample config; boot aborted");
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE, "IEMS observe: strategy host assembled");

    /* W2-03: the strategy host now has a closed path: BESS aggregate -> 8005
     * sink -> resolved slave route -> verified driver response. The write gate
     * stays closed unless the schema-validated site config says otherwise and
     * the watchdog/fire interlock are healthy. */
    iems_control_loop_init(&app->control_loop, app->node, app->db_service,
                           app->site.bess_cabinet_count, iems_node_max_pcs_power_kw(app->node));
    (void)iems_control_loop_bind_safety_route(&app->control_loop);
    app->bess = iems_control_loop_bess_create(&app->control_loop, &app->bess_storage, &app->site);
    if (!app->bess) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS control loop: BESS aggregate create failed; boot aborted");
        return -1;
    }
    bool gate_open = iems_control_loop_gate_open(app->node, app->site.pcs_write_enable);
    (void)iems_node_set_write_enable(app->node, gate_open);
    LOG_INFO(LOG_CAT_CORE,
             "IEMS control loop: write_enable=%s (site=%s watchdog/fire healthy=%s) cabinets=%u",
             gate_open ? "true" : "false", app->site.pcs_write_enable ? "true" : "false",
             gate_open ? "true" : "false", (unsigned)app->site.bess_cabinet_count);
    return 0;
}

/* The C product serves the management plane only over the local UDS.
 * edge-webd owns every network-facing listener. */
static const rest_uds_guard_ops_t k_rest_uds_guard_ops = {
    .bind_pipe = edge_uds_bind,
    .peer_allowed = edge_uds_peer_allowed,
};

static int _assemble_management_plane(iems_app_t* app, const iems_app_config_t* cfg) {
    const char* ctl_sock = iems_config_get("EDGE_UDS_SOCK");
    if (!ctl_sock || !ctl_sock[0]) ctl_sock = NULL;
    app->ctl_server = rest_uds_server_start(app->loop, app->svc, ctl_sock, "iems",
                                            iems_config_get("EDGE_ALLOWED_PEER_UIDS"),
                                            &k_rest_uds_guard_ops);
    if (!app->ctl_server) {
        LOG_ERROR(LOG_CAT_CORE, "uds: management socket unavailable; boot aborted");
        return -1;
    }
    /* 旧 raw wasm 上传入口默认关闭；只有显式配置才恢复，供迁移期使用。 */
    rest_uds_server_set_legacy_upload(app->ctl_server, cfg && cfg->rest_legacy_upload);

    const char* ui_path =
        (cfg && cfg->ui_sock && cfg->ui_sock[0]) ? cfg->ui_sock : EDGE_UI_SOCKET_PATH;
    iems_ui_channel_start(&app->ui, app->loop, app->hub, ui_path);
    return 0;
}

/* Phase 1: allocate the caller-owned point_store backing and assemble the
 * aggregate root. Allocation stays in the composition root, not in
 * iems_node_create_in (the caller-allocated guard forbids it there). */
static int _assemble_node(iems_app_t* app, uv_loop_t* loop, const iems_app_config_t* cfg) {
    const char* wal_src = (cfg && cfg->wal_path) ? cfg->wal_path : "/tmp/edgeos_wal.log";
    const char* snap_src = (cfg && cfg->snap_path) ? cfg->snap_path : "/tmp/edgeos_snapshot.bin";
    snprintf(app->wal_path, sizeof(app->wal_path), "%s", wal_src);
    snprintf(app->snap_path, sizeof(app->snap_path), "%s", snap_src);
    iems_node_config_t node_cfg = {
        .product_name = "IEMS",
        .shm_name = (cfg && cfg->shm_name) ? cfg->shm_name : EDGE_SHM_BUS_NAME,
        .wal_path = app->wal_path,
        .snap_path = app->snap_path,
        .point_store = calloc(1, sizeof(point_store_t)),
        .point_slots = aligned_alloc(64, (size_t)IEMS_DATAHUB_CAPACITY * sizeof(point_slot_t)),
        .datahub_capacity = IEMS_DATAHUB_CAPACITY,
        .max_pcs_power_kw = iems_pcs_settings_rating_kw(&app->pcs_settings),
        .transformer_capacity_kva = 630.0,
        .demand_limit_kw = 500.0};
    if (!node_cfg.point_store || !node_cfg.point_slots) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS Assembler: point_store backing allocation failed");
        free(node_cfg.point_slots);
        free(node_cfg.point_store);
        return -1;
    }
    app->node = iems_node_create_in(&app->node_storage, loop, &node_cfg);
    if (!app->node) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS Assembler: Failed to create iems_node aggregate root");
        return -1;
    }
    return 0;
}

/* W2-03: site write gate, BESS count and the one SOC policy. Absent file keeps
 * the safe-boot defaults (writes disabled). G2: the G5 launch config is read
 * here too, before the node/execution port exist, so old/shadow/new is fixed
 * at startup: only `new` leaves the downlink control gate open. */
static int _load_site_config(iems_app_t* app, const iems_app_config_t* cfg) {
    char capability_err[256];
    const char* launch_dir = (cfg && cfg->launch_config_dir && cfg->launch_config_dir[0])
                                 ? cfg->launch_config_dir
                                 : (cfg ? cfg->config_dir : NULL);
    if (iems_capability_launch_load_dir(launch_dir, &app->capability_launch, capability_err,
                                        sizeof(capability_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS capability launch refused at %s: %s; boot aborted",
                  launch_dir ? launch_dir : "(unset)", capability_err);
        return -1;
    }
    iems_capability_state_t states[IEMS_CAPABILITY_LAUNCH_MAX];
    for (size_t i = 0; i < app->capability_launch.count; i++) {
        states[i] = app->capability_launch.entries[i].state;
    }
    (void)iems_capability_coverage(states, app->capability_launch.count,
                                   &app->capability_coverage);
    const iems_capability_state_t pcs_state =
        iems_capability_launch_state(&app->capability_launch, IEMS_CAPABILITY_PCS_CONTROL);
    const bool control_allowed = iems_capability_control_allowed(pcs_state);
    if (!control_allowed) app->exec_config.shadow_mode = true;
    LOG_INFO(LOG_CAT_CORE,
             "IEMS capability start: %s=%s control=%s coverage new=%u/%u (old %u shadow %u)",
             IEMS_CAPABILITY_PCS_CONTROL, iems_capability_state_name(pcs_state),
             control_allowed ? "enabled" : "denied", app->capability_coverage.new_count,
             app->capability_coverage.total, app->capability_coverage.old_count,
             app->capability_coverage.shadow_count);
    /* Site config normally lives in EDGE_CONFIG_DIR; a minimal deployment
     * (or the acceptance bench) may stage only launch + site config, so fall
     * back to the launch dir. Absent file keeps safe-boot defaults; a present
     * file is strict-validated either way (pcs_write_enable=true requires
     * fire_input_tags). */
    const char* site_dir = (cfg && cfg->config_dir && cfg->config_dir[0]) ? cfg->config_dir
                           : launch_dir;
    if (!site_dir || !site_dir[0]) return 0;
    char site_err[256];
    if (iems_site_config_load_dir(site_dir, &app->site, site_err, sizeof(site_err)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS site config refused at %s: %s; boot aborted", site_dir,
                  site_err);
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE,
             "IEMS site config: write_enable=%s cabinets=%u soc(hard %.1f..%.1f soft "
             "%.1f..%.1f keep %.1f)",
             app->site.pcs_write_enable ? "true" : "false", (unsigned)app->site.bess_cabinet_count,
             app->site.soc_policy.hard_min_pct, app->site.soc_policy.hard_max_pct,
             app->site.soc_policy.soft_min_pct, app->site.soc_policy.soft_max_pct,
             app->site.soc_policy.keep_target_pct);
    return 0;
}

/* W2-03: the coordinator holds the one policy instance before any strategy host
 * or stream default is built. */
static int _apply_site_policy(iems_app_t* app) {
    if (iems_coordinator_set_soc_policy(iems_node_get_coordinator(app->node),
                                        &app->site.soc_policy) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS site SOC policy rejected; boot aborted");
        return -1;
    }
    return 0;
}

/* The alarm management store is a dedicated SQLite file beside the product
 * database, so alarm acks never contend with the measurement/control schema. */
static void _iems_alarm_db_path(const char* db_path, char* out, size_t cap) {
    const char* slash = db_path ? strrchr(db_path, '/') : NULL;
    if (!slash) {
        snprintf(out, cap, "iems-alarm.db");
        return;
    }
    snprintf(out, cap, "%.*siems-alarm.db", (int)(slash - db_path + 1), db_path);
}

/* A failed alarm store only disables the management surface; alarms keep
 * running in memory, matching the tolerant main-database path. */
static void _open_alarm_store(iems_app_t* app) {
    char alarm_db[512];
    _iems_alarm_db_path(app->db_path, alarm_db, sizeof(alarm_db));
    char err[160];
    if (iems_alarm_store_open(alarm_db, &app->alarm_store, err, sizeof(err)) != 0) {
        LOG_WARN(LOG_CAT_CORE, "IEMS alarm management store unavailable: %s", err);
        return;
    }
    LOG_INFO(LOG_CAT_CORE, "IEMS alarm management store: %s", alarm_db);
}

/* Instance-owned IO API and the orchestrator binding it submits to. */
static void _init_edge_api(iems_app_t* app) {
    app->edge_api = edge_api_create_in(&app->edge_api_storage, NULL);
    iems_node_set_edge_api(app->node, app->edge_api);
    app->exec_config.edge_api = app->edge_api;
}

static void _bring_up_bus(iems_app_t* app) {
    app->orch = bus_orchestrator_create_hub_default(
        &app->orch_storage, app->hub, app->arb, &app->driver_runtime.session, 256, 256, 2048);
    datahub_bind_io_pool(app->hub, bus_orchestrator_get_pool(app->orch));
    bus_orchestrator_set_guard_port(
        app->orch, edge_composition_root_get_guard_port(iems_node_get_container(app->node)));
    edge_api_set_orchestrator(app->edge_api, app->orch);
}

static int _mcp_read_safety_state(void* ctx, mcp_bus_safety_state_t* out) {
    iems_app_t* app = (iems_app_t*)ctx;
    if (!app || !out) return -1;
    memset(out, 0, sizeof(*out));
    int any = 0;
    PipeMsg msg;
    if (app->latest_value.read &&
        app->latest_value.read(app->latest_value.ctx, IEMS_TAG_CURRENT_PHASE_A, &msg) == 0 &&
        isfinite(msg.payload.val.f)) {
        out->load_current_a = msg.payload.val.f;
        out->valid_mask |= MCP_SAFETY_LOAD_CURRENT;
        any = 1;
    }
    if (app->latest_value.read &&
        app->latest_value.read(app->latest_value.ctx, IEMS_TAG_VOLTAGE_PHASE_A, &msg) == 0 &&
        isfinite(msg.payload.val.f)) {
        out->bus_voltage_v = msg.payload.val.f;
        out->valid_mask |= MCP_SAFETY_BUS_VOLTAGE;
        any = 1;
    }
    return any ? 0 : -1;
}

static int _mcp_verify_supervisor(void* ctx, const char* operator_id, const char* token) {
    (void)ctx;
    (void)operator_id;
    const char* expected = iems_config_get("EDGEOS_SUPERVISOR_TOKEN");
    if (!expected || !expected[0] || !token || !token[0]) return 0;
    size_t expected_len = strlen(expected);
    size_t token_len = strlen(token);
    size_t n = expected_len > token_len ? expected_len : token_len;
    unsigned char diff = (unsigned char)(expected_len ^ token_len);
    for (size_t i = 0; i < n; i++) {
        unsigned char a = i < expected_len ? (unsigned char)expected[i] : 0;
        unsigned char b = i < token_len ? (unsigned char)token[i] : 0;
        diff |= (unsigned char)(a ^ b);
    }
    return diff == 0 ? 1 : 0;
}

static int _init_mcp_hub(iems_app_t* app) {
    if (!app) return -1;
    edge_mcp_env_t env;
    memset(&env, 0, sizeof(env));
    env.loop = app->loop;
    mcp_bus_security_port_t sec = {
        .ctx = app,
        .read_safety_state = _mcp_read_safety_state,
        .verify_supervisor = _mcp_verify_supervisor,
    };
    app->mcp_hub = mcp_bus_hub_create_with_security(&env, &sec);
    return app->mcp_hub ? 0 : -1;
}

static int _assemble_app_runtime(iems_app_t* app, uv_loop_t* loop, const iems_app_config_t* cfg) {
    uint32_t app_tag_count = 0;
    const edge_tag_meta_t* app_tags = iems_get_tag_metadata(&app_tag_count);
    if (_init_mcp_hub(app) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS assembler: MCP hub creation failed");
        return -1;
    }
    iems_app_runtime_config_t runtime_cfg = {
        .hub = app->hub,
        .store = iems_node_get_point_store(app->node),
        .latest_value = app->latest_value,
        .db = app->db_service,
        .node = app->node,
        .alarm_store = app->alarm_store,
        .mcp_hub = app->mcp_hub,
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
        LOG_WARN(LOG_CAT_CORE,
                 "AppHost: runtime unavailable; apps fall back to the in-process stage");
    }
    iems_control_set_app_runtime(&app->control_ctx, app->app_runtime);
    (void)cfg;
    return 0;
}

iems_app_t* iems_app_assemble(uv_loop_t* loop, const iems_app_config_t* cfg) {
    (void)edge_crypto_openssl_register();
    if (!loop) return NULL;
    iems_app_t* app = (iems_app_t*)calloc(1, sizeof(iems_app_t));
    if (!app) return NULL;
    /* The owner check runs before node/DataHub/orchestrator creation: a second
     * boot in the same process must not create or tear down any state. */
    if (!iems_app_owner_claim(app)) {
        LOG_WARN(LOG_CAT_CORE, "IEMS assembler: an app already owns this process; rejected");
        free(app);
        return NULL;
    }

    app->loop = loop;
    app->exec_config.shadow_mode = cfg && cfg->shadow_mode;
    iems_site_config_default(&app->site);
    LOG_INFO(LOG_CAT_CORE, "IEMS startup: IEMS_SHADOW_MODE %s (capability gate follows)",
             app->exec_config.shadow_mode ? "ON" : "OFF");
    // =========================================================================
    // Phase 1: 实例化 IEMS 聚合根 (Aggregate Root)
    // =========================================================================
    /* A1: the typed rating must be loaded before the node is created. */
    if (cfg && cfg->config_dir && cfg->config_dir[0] &&
        iems_pcs_settings_load_dir_logged(cfg->config_dir, &app->pcs_settings) != 0) {
        iems_app_owner_release(app);
        free(app);
        return NULL;
    }
    if (_load_site_config(app, cfg) != 0) {
        iems_app_owner_release(app);
        free(app);
        return NULL;
    }
    if (_assemble_node(app, loop, cfg) != 0 || _apply_site_policy(app) != 0) {
        iems_app_owner_release(app);
        free(app);
        return NULL;
    }
    loop->data = app;
    app->hub = iems_node_get_datahub(app->node);
    app->latest_value = *iems_node_get_latest_value_port(app->node);
    app->north_adapter.node = app->node;
    app->north_adapter.hub = app->hub;
    app->north_adapter.latest_value = app->latest_value;
    app->north_adapter.submit_control = iems_control_submit;
    app->north_adapter.submit_ctx = app->node;
    iems_north_results_reset(&app->north_adapter);
    _init_edge_api(app);
    iems_node_set_execution_port(app->node, iems_execution_port_create(&app->exec_config));

    // =========================================================================
    // Phase 2: DataHub Metrics (ring only). Snapshot/WAL recovery already ran
    // in iems_node_create_in() against the point_store.
    // =========================================================================
    datahub_start_metrics(app->hub);

    // =========================================================================
    // Phase 3: 南向调度总线与驱动管理器 (Bus Orchestrator & Driver Manager)
    // =========================================================================
    arbiter_init(&app->arb, loop);
    if (edge_driver_runtime_init(&app->driver_runtime) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "Failed to create driver runtime");
        iems_app_destroy(app);
        return NULL;
    }
    iems_driver_registry_init(&app->driver_runtime.registry);

    _bring_up_bus(app);

    _setup_buses(app);
    // =========================================================================
    // Phase 4: 本地持久化与流计算引擎 (SQLite & StreamEngine)
    // =========================================================================
    const char* db_file = (cfg && cfg->db_path) ? cfg->db_path : "iems.db";
    app->db_path = strdup(db_file);
    _open_alarm_store(app);
    sqlite_config_t db_conf = {.db_path = app->db_path, .strategy = STRATEGY_LITE};
    app->db_service = sqlite_svc_create(loop, &db_conf);
    if (app->db_service &&
        storage_driver_sqlite_wrap(&app->db_driver, app->db_service) != 0) {
        LOG_WARN(LOG_CAT_CORE, "IEMS: storage_ops wrap failed; SnF metrics unavailable");
    }
    if (app->db_service) {
        app->pipeline_param_store = edge_params_sqlite_store(app->db_service);
        app->pipeline_params =
            edge_params_create_in(&app->pipeline_params_storage, &app->pipeline_param_store, NULL);
        if (app->pipeline_params) {
            /* W2-03: the stream battery guard defaults are the site policy's
             * soft band, not a second literal source. */
            g_iems_pipeline_params[0].def_val.f = app->site.soc_policy.soft_max_pct;
            g_iems_pipeline_params[1].def_val.f = app->site.soc_policy.soft_min_pct;
            edge_params_register_metadata(
                app->pipeline_params, g_iems_pipeline_params,
                (int)(sizeof(g_iems_pipeline_params) / sizeof(g_iems_pipeline_params[0])));
        }
    }
    iems_poll_scheduler_init(&app->poll, loop, app->node, app->db_service);
    app->poll_initialized = true;
    iems_health_linux_source_init(&app->health_linux);
    iems_health_monitor_init(&app->health, app->hub, &app->latest_value,
                             iems_health_linux_source_port(&app->health_linux));

    /* P6-04b: 显式配置了 EDGE_CONFIG_DIR 就 fail closed: 错误路由会把控制写落到错误从站。 */
    if (cfg && cfg->config_dir && cfg->config_dir[0]) {
        if (_load_startup_configs(app, cfg) != 0) {
            iems_app_destroy(app);
            return NULL;
        }
    }

    if (_assemble_observe(app) != 0) {
        iems_app_destroy(app);
        return NULL;
    }

    app->stream_eng = stream_engine_create_datahub_ex(&app->stream_eng_storage, app->hub,
        &app->latest_value, NULL, app->orch, edge_stage_factory_get_registry());
    pipeline_loader_ctx_t loader_ctx = _iems_loader_ctx(app);
    uint32_t pipeline_count = 0;
    const edge_pipeline_def_t* pipelines = iems_get_pipelines(&pipeline_count);
    stream_engine_load_static_metadata(app->stream_eng, pipelines, (int)pipeline_count,
                                       &loader_ctx);
    stream_engine_start(app->stream_eng);

    // =========================================================================
    // Phase 5: 微运行时与北向通信 (WASM & Northbound MQTT)
    // =========================================================================
    _setup_northbound(app, cfg);

    // =========================================================================
    // Phase 6: 系统服务、REST API 与 UI 伴随通道
    // =========================================================================
    app->svc = service_new(loop, app->hub, app->arb, app->stream_eng, NULL);
    service_set_edge_api(app->svc, app->edge_api);
    app->app_mgr =
        iems_app_manager_create(loop, app->db_service, app->stream_eng, &app->app_mgr_mem);
    iems_control_port_init(&app->control, &app->control_ctx, app->app_mgr, app->stream_eng,
                           app->db_service, iems_node_get_point_store(app->node));
    /* REST 下行写策略由组合根在这里注入；适配器只问端口。 */
    app->control_ctx.alarm_store = app->alarm_store;
    app->control_ctx.shadow_mode = app->exec_config.shadow_mode;
    app->control_ctx.rest_raw_io_enabled = cfg && cfg->rest_raw_io_enabled;
    app->control_ctx.rest_control_enabled = cfg && cfg->rest_control_enabled;
    service_set_control_port(app->svc, &app->control);
    if (_assemble_app_runtime(app, loop, cfg) != 0) {
        iems_app_destroy(app);
        return NULL;
    }

    iems_pressure_init(&app->pressure, &app->pressure_port, &app->pressure_ctx, app->app_mgr,
                       app->app_runtime, &app->control);
    app->pressure_initialized = true;
    uv_timer_init(loop, &app->timer_pressure);
    app->timer_pressure.data = app;
    uv_timer_start(&app->timer_pressure, _on_pressure_timer, 3000, 3000);

    uv_timer_init(loop, &app->timer_reconcile);
    app->timer_reconcile.data = app;
    uint64_t reconcile_ms = 30000;
    const char* reconcile_env = iems_config_get("EDGEC_RECONCILE_INTERVAL_MS");
    if (reconcile_env && reconcile_env[0]) {
        unsigned long value = strtoul(reconcile_env, NULL, 10);
        if (value >= 100) reconcile_ms = value;
    }
    uv_timer_start(&app->timer_reconcile, _on_reconcile_timer, reconcile_ms, reconcile_ms);
    app->reconcile_initialized = true;

    if (_assemble_management_plane(app, cfg) != 0) {
        iems_app_destroy(app);
        return NULL;
    }

    /* IEC104 是 TCP 端点；路由与取值依赖 db/聚合根，故在两者就绪后接线。 */
    const char* iec_host = iems_config_get("IEMS_IEC104_HOST");
    const char* iec_port_env = iems_config_get("IEMS_IEC104_PORT");
    if (iems_north_iec104_init(&app->north_iec104, loop, app->hub, &app->latest_value, app->orch,
                               app->node, app->db_service, iec_host ? iec_host : "0.0.0.0",
                               (iec_port_env && *iec_port_env) ? atoi(iec_port_env) : 2404) != 0)
        LOG_ERROR(LOG_CAT_CORE, "IEMS-INIT: IEC104 northbound listener unavailable");

    iems_north_listener_start(&app->north_listener, loop, app->hub, app->orch,
                              (cfg ? cfg->north_sock : NULL), app->wiring.state);

    _start_app_management(app);
    return app;
}

int iems_app_run(iems_app_t* app) {
    if (!app || !app->svc) return -1;
    if (app->north) northbound_mgr_start(app->north);
    return service_run(app->svc);
}

iems_node_t* iems_app_get_node(iems_app_t* app) {
    return app ? app->node : NULL;
}

const iems_pcs_settings_t* iems_app_get_pcs_settings(iems_app_t* app) {
    return app ? &app->pcs_settings : NULL;
}

iems_capability_state_t iems_app_get_capability_state(iems_app_t* app, const char* id) {
    return app ? iems_capability_launch_state(&app->capability_launch, id) : IEMS_CAPABILITY_OLD;
}

iems_capability_coverage_t iems_app_get_capability_coverage(iems_app_t* app) {
    if (!app) return (iems_capability_coverage_t){0};
    return app->capability_coverage;
}

const iems_lc_user_cfgs_t* iems_app_get_lc_user_cfgs(iems_app_t* app) {
    return app ? &app->lc_user_cfgs : NULL;
}

const iems_alarm_registry_t* iems_app_get_alarm_registry(iems_app_t* app) {
    return (app && app->alarm_loaded) ? iems_alarm_catalog_get() : NULL;
}

const iems_observe_ctx_t* iems_app_get_observe(iems_app_t* app) {
    return (app && app->observe_host) ? &app->observe : NULL;
}

int iems_app_get_opcua_port(iems_app_t* app) {
    return (app && app->opcua) ? iems_opcua_service_port(app->opcua) : -1;
}

iems_vendor_control_t* iems_app_get_vendor(iems_app_t* app) {
    return app ? app->vendor : NULL;
}

mcp_bus_hub_t* iems_app_get_mcp_hub(iems_app_t* app) {
    return app ? app->mcp_hub : NULL;
}
