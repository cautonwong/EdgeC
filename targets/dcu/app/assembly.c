#include "assembly.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_orchestrator.h"
#include "bus_datahub_adapter.h"
#include "datahub.h"
#include "dcu_bus_adapter.h"
#include "dcu_bus_source.h"
#include "dcu_driver_adapter.h"
#include "dcu_heartbeat.h"
#include "dcu_inventory.h"
#include "dcu_app_platform.h"
#include "dcu_management.h"
#include "dcu_node.h"
#include "dcu_north_adapter.h"
#include "dcu_north_source.h"
#include "dcu_pipeline_adapter.h"
#include "dcu_runtime_self_exit.h"
#include "dcu_storage.h"
#include "dcu_twin_source.h"
#include "edge_api.h"
#include "edge_driver_runtime.h"
#include "edge_crypto_openssl.h"
#include "edge_log.h"
#include "edge_sd_notify.h"
#include "edge_service.h"
#include "northbound_mgr.h"
#include "stream_engine.h"
#include "stream_bus_datahub_adapter.h"

#include "config_load.h"

static dcu_node_t *g_dcu_node = NULL;
static dcu_north_snf_store_t g_dcu_snf;
static char g_dcu_snf_path[600];
static void *g_dcu_node_mem = NULL;
static service_t *g_running_svc = NULL;
static edge_api_storage_t g_edge_api_storage;
static edge_api_t *g_edge_api = NULL;
void *g_running_se = NULL; /* Exported for poller */
static uv_timer_t g_watchdog;

static void on_watchdog(uv_timer_t *timer) {
    (void)timer;
    (void)edge_sd_notify_watchdog();
}

static void on_sig_async(uv_signal_t *handle, int sig) {
    (void)handle;
    (void)sig;
    LOG_INFO(LOG_CAT_SCHED, "DCU: Received termination signal via libuv, flushing data...");
    if (g_dcu_node) {
        dcu_storage_flush(dcu_node_get_storage(g_dcu_node));
    }
    if (g_running_svc) service_stop(g_running_svc);
}

static void on_self_exit_timeout(uv_timer_t *handle) {
    (void)handle;
    LOG_INFO(LOG_CAT_SCHED,
             "🏁 [SELF_EXIT] DCU_SELF_EXIT_SECONDS reached, initiating clean shutdown...");
    if (g_dcu_node) {
        dcu_storage_flush(dcu_node_get_storage(g_dcu_node));
    }
    if (g_running_svc) service_stop(g_running_svc);
}

static int _create_dcu_node(uv_loop_t *loop, const dcu_node_config_t *cfg) {
    size_t storage_size = dcu_node_storage_size(cfg);
    dcu_node_config_t node_cfg = *cfg;
    node_cfg.point_store = calloc(1, sizeof(point_store_t));
    node_cfg.point_slots = aligned_alloc(64, (size_t)DCU_SHADOW_CAPACITY * sizeof(point_slot_t));
    if (!node_cfg.point_store || !node_cfg.point_slots) {
        free(node_cfg.point_slots);
        free(node_cfg.point_store);
        return -1;
    }
    g_dcu_node_mem = malloc(storage_size);
    if (!g_dcu_node_mem) {
        free(node_cfg.point_slots);
        free(node_cfg.point_store);
        return -1;
    }
    g_dcu_node = dcu_node_create_in(g_dcu_node_mem, storage_size, loop, &node_cfg);
    if (!g_dcu_node) {
        free(g_dcu_node_mem);
        g_dcu_node_mem = NULL;
        return -1;
    }
    return 0;
}

static int resolve_db_path(const edge_product_config_t *file_cfg, char *out, size_t out_size) {
    const char *env_db = edge_product_config_or(file_cfg->db_path, dcu_config_get("EDGE_DB_PATH"));
    const char *env_data_dir =
        edge_product_config_or(file_cfg->data_dir, dcu_config_get("EDGEC_DATA_DIR"));
    if (env_db && strlen(env_db) > 0) {
        snprintf(out, out_size, "%s", env_db);
        return 0;
    }
    if (env_data_dir && strlen(env_data_dir) > 0) {
        snprintf(out, out_size, "%s/dcu_runtime.db", env_data_dir);
        return 0;
    }
    if (access("build/products/dcu/bin/dcu_runtime.db", F_OK) == 0) {
        snprintf(out, out_size, "%s", "build/products/dcu/bin/dcu_runtime.db");
        return 0;
    }
    snprintf(out, out_size, "%s", "dcu_runtime.db");
    return 0;
}

int dcu_assembly_run(void) {
    (void)edge_crypto_openssl_register();
    uv_loop_t *loop = uv_default_loop();
    char db_resolved_path[512];
    resolve_db_path(&g_dcu_config.file, db_resolved_path, sizeof(db_resolved_path));

    /* 合成数据源仅供孪生演示；默认不接线，让 poller 走真实总线。 */
    poller_source_ops_t src_ops = {0};
    static dcu_bus_source_t *bus_source = NULL;
    const char *env_twin = dcu_config_get("EDGE_DCU_TWIN_SOURCE");
    if (env_twin && strcmp(env_twin, "1") == 0) {
        static dcu_twin_source_t g_twin_source;
        dcu_twin_source_init(&g_twin_source, 220.0, 5.0);
        src_ops = dcu_twin_source_get_ops(&g_twin_source);
        LOG_WARN(LOG_CAT_SCHED,
                 "⚠️ EDGE_DCU_TWIN_SOURCE=1: poller uses synthetic values, bus reads are bypassed");
    }
    dcu_node_config_t node_cfg = {.product_name = "DCU",
                                  .db_path = db_resolved_path,
                                  .datahub_capacity = DCU_SHADOW_CAPACITY,
                                  .poll_interval_ms = 5000,
                                  .source_ops = src_ops};
    if (_create_dcu_node(loop, &node_cfg) != 0) {
        LOG_ERROR(LOG_CAT_SCHED, "❌ FATAL: Failed to initialize DCU node.");
        return -1;
    }

    dcu_inventory_t *inv = dcu_node_get_inventory(g_dcu_node);
    if (!inv || inv->count == 0) {
        LOG_ERROR(LOG_CAT_SCHED, "❌ FATAL: Failed to load meters (Count: %d).",
                  inv ? inv->count : 0);
        dcu_node_destroy(g_dcu_node);
        free(g_dcu_node_mem);
        g_dcu_node_mem = NULL;
        return -2;
    }
    LOG_INFO(LOG_CAT_SCHED, "📖 [ARCHIVE] Loaded %d meters from Digital Twin database.", inv->count);

    /* 表档案必须在第一帧之前注入驱动。 */
    g_edge_api = edge_api_create_in(&g_edge_api_storage, NULL);
    dcu_node_set_edge_api(g_dcu_node, g_edge_api);
    dcu_driver_adapter_set_meters(inv->meters, inv->count, g_edge_api);

    datahub_t *hub = dcu_node_get_datahub(g_dcu_node);
    if (!bus_source && src_ops.submit == NULL) {
        bus_source = dcu_bus_source_start(hub, inv, g_dcu_node, 4000);
        if (!bus_source) {
            LOG_ERROR(LOG_CAT_SCHED, "❌ FATAL: bus source alloc failed");
            dcu_node_destroy(g_dcu_node);
            free(g_dcu_node_mem);
            g_dcu_node_mem = NULL;
            return -1;
        }
        dcu_node_set_source_ops(g_dcu_node, dcu_bus_source_ops(bus_source));
    }
    dcu_storage_t *storage = dcu_node_get_storage(g_dcu_node);

    arbiter_t *arbiter_ctx = NULL;
    arbiter_init(&arbiter_ctx, loop);
    /* 驱动管理器含 32 个 16 KiB 会话槽 + 128 个小会话槽，超 560 KiB：
     * 放静态存储，不占 dcu_assembly_run 的调用栈。 */
    static edge_driver_runtime_t driver_runtime;
    if (edge_driver_runtime_init(&driver_runtime) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "Failed to create driver runtime");
        return -1;
    }
    dcu_driver_registry_init(&driver_runtime.registry);

    static bus_orchestrator_storage_t io_orch_storage;
    bus_orchestrator_t *io_orch = bus_orchestrator_create_hub_default(
        &io_orch_storage, hub, arbiter_ctx, &driver_runtime.session, 64, 8192, 4096);
    datahub_bind_io_pool(hub, bus_orchestrator_get_pool(io_orch));
    bus_orchestrator_set_guard_port(
        io_orch, edge_composition_root_get_guard_port(dcu_node_get_container(g_dcu_node)));
    edge_api_set_orchestrator(g_edge_api, io_orch);
    arbiter_resume(arbiter_ctx);

    dcu_bus_attach_channels(loop, hub, io_orch, driver_runtime.manager, inv);
    dcu_north_slave_attach(loop, hub, io_orch, g_dcu_node);
    /* D-41：北向推送 SnF 用独立 SQLite 队列文件；打不开就诚实传 NULL，不假装有 SnF。 */
    snprintf(g_dcu_snf_path, sizeof(g_dcu_snf_path), "%s.snf", db_resolved_path);
    const snf_store_port_t *snf_store = NULL;
    if (dcu_north_snf_open(loop, g_dcu_snf_path, &g_dcu_snf) == 0) {
        snf_store = &g_dcu_snf.port;
        LOG_INFO(LOG_CAT_NB, "DCU SnF: queue database at %s", g_dcu_snf_path);
    } else {
        LOG_WARN(LOG_CAT_NB, "DCU SnF: cannot open %s; northbound pushes run without store",
                 g_dcu_snf_path);
    }
    dcu_north_cloud_attach(hub, dcu_node_get_latest_value_port(g_dcu_node), snf_store);

    service_t *svc = g_running_svc = service_new(loop, hub, arbiter_ctx, NULL, NULL);
    service_set_edge_api(svc, g_edge_api);
    char app_reason[160] = "";
    dcu_app_platform_t *app_platform =
        dcu_app_platform_create(loop, db_resolved_path, g_dcu_node, app_reason,
                                sizeof(app_reason));
    if (!app_platform) {
        LOG_WARN(LOG_CAT_CORE, "AppPlatform: unavailable: %s", app_reason);
    } else if (dcu_config_get("EDGEC_APP_BOOT_RESTORE") &&
               strcmp(dcu_config_get("EDGEC_APP_BOOT_RESTORE"), "0") == 0) {
        /* Explicitly disabled: leave desired_state=running apps stopped. */
    } else {
        (void)dcu_app_platform_restore(app_platform);
    }
    if (dcu_management_boot(loop, svc, g_dcu_node, app_platform) != 0) {
        return -1;
    }

    static uv_signal_t sig_term, sig_int;
    uv_signal_init(loop, &sig_term);
    uv_signal_start(&sig_term, on_sig_async, SIGTERM);
    uv_signal_init(loop, &sig_int);
    uv_signal_start(&sig_int, on_sig_async, SIGINT);

    static stream_engine_storage_t se_storage;
    stream_engine_t *se = stream_engine_create_datahub_ex(
        &se_storage, hub, dcu_node_get_latest_value_port(g_dcu_node), loop,
        (struct bus_orchestrator_s *)io_orch, NULL);
    g_running_se = se;
    dcu_pipelines_attach(se, hub, inv, g_dcu_node, storage);

    dcu_node_start(g_dcu_node);

    dcu_heartbeat_t heartbeat;
    dcu_heartbeat_start(&heartbeat, loop, g_dcu_node, se, svc);
    dcu_self_exit_start(loop, on_self_exit_timeout);

    bus_orchestrator_run(io_orch);
    {
        northbound_mgr_t *north = dcu_north_mgr();
        if (north) northbound_mgr_start(north);
    }
    uv_timer_init(loop, &g_watchdog);
    uv_timer_start(&g_watchdog, on_watchdog, 5000, 5000);
    (void)edge_sd_notify_ready();

    (void)service_run(svc);
    uv_timer_stop(&g_watchdog);
    dcu_node_stop(g_dcu_node);
    dcu_storage_flush(storage);
    dcu_management_stop();
    dcu_app_platform_destroy(app_platform);
    dcu_north_stop();
    dcu_bus_source_stop(bus_source);
    bus_source = NULL;
    dcu_heartbeat_stop(&heartbeat);
    dcu_node_destroy(g_dcu_node);
    free(g_dcu_node_mem);
    g_dcu_node_mem = NULL;
    dcu_north_destroy();
    edge_driver_runtime_destroy(&driver_runtime);
    return 0;
}
