/**
 * @file iems_app_lifecycle.c
 * @brief P5-03b c13: iems_app process ownership, start and teardown.
 *
 * The assembler (iems_app.c) only builds the app; this module owns what keeps
 * a live process-wide instance and releases every handle the app created.
 */

#include "iems_app_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "edge_log.h"
#include "iems_driver_adapter.h"
#include "sched_time.h"
#include "wasm_mgr.h"

static iems_app_t *g_app_owner;

bool iems_app_owner_claim(iems_app_t *app) {
    if (!app || g_app_owner) return false;
    g_app_owner = app;
    return true;
}

void iems_app_owner_release(iems_app_t *app) {
    if (g_app_owner == app) g_app_owner = NULL;
}

static uint16_t _local_minute_of_day(void) {
    const wall_time_t wall_ms = sched_wall_now();
    if (wall_ms <= 0) return UINT16_MAX;
    const time_t seconds = (time_t)(wall_ms / 1000);
    struct tm local;
    if (localtime_r(&seconds, &local) == NULL) return UINT16_MAX;
    return (uint16_t)(local.tm_hour * 60 + local.tm_min);
}

static void _on_observe_timer(uv_timer_t *timer) {
    iems_app_t *app = (iems_app_t *)timer->data;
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

static void _monitor_shadow_tick(uv_timer_t *handle) {
    iems_app_t *app = (iems_app_t *)handle->data;
    if (app && app->hub && datahub_shadow_ready(app->hub)) {
        pipe_msg_t msg;
        if (datahub_read_shadow(app->hub, IEMS_TAG_VOLTAGE_PHASE_A, &msg) == 0) {
            printf("\033[36m[HEARTBEAT] Shadow Tag 1001 = %.2f\033[0m\n", msg.payload.val.f);
        }
    }
}

int iems_app_start(iems_app_t *app) {
    if (!app || app->started) return -1;

    // 南向总线只由组合根连一次;没走过那一步就启动 = 半装配,拒绝起
    if (!app->buses_attempted) {
        LOG_ERROR(LOG_CAT_CORE,
                  "IEMS start: iems_app_connect_buses() was never called; southbound buses are "
                  "not wired. Boot aborted.");
        return -1;
    }
    if (iems_node_start(app->node) != 0) return -1;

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
    app->started = true;
    LOG_INFO(LOG_CAT_CORE, "IEMS Application started successfully");
    return 0;
}

static void _count_closing_handle(uv_handle_t *handle, void *arg) {
    if (uv_is_closing(handle)) (*(int *)arg)++;
}

/* uv_close only marks a handle; the loop removes it later. App-owned storage
 * holds those handles, so destroy finishes the close callbacks before the
 * caller (or this module) frees that storage. */
static void _drain_closing_handles(uv_loop_t *loop) {
    if (!loop) return;
    for (int i = 0; i < 64; i++) {
        int closing = 0;
        uv_walk(loop, _count_closing_handle, &closing);
        if (closing == 0) return;
        uv_run(loop, UV_RUN_NOWAIT);
    }
}

void iems_app_destroy(iems_app_t *app) {
    /* The process owner is the one live app; a repeated destroy no longer
     * names it and must not touch the released storage. */
    if (!app || g_app_owner != app) return;

    if (app->poll_initialized) iems_poll_scheduler_stop(&app->poll);
    iems_health_monitor_stop(&app->health);

    // timer_monitor 的 uv_init 在 iems_app_start 里;
    // 启动前就调用 destroy 时(组合根在 connect 失败后退场)不能 uv_close 未初始化的 handle。
    if (app->monitor_initialized) {
        uv_timer_stop(&app->timer_monitor);
        uv_close((uv_handle_t *)&app->timer_monitor, NULL);
    }
    if (app->pressure_initialized) {
        uv_timer_stop(&app->timer_pressure);
        uv_close((uv_handle_t *)&app->timer_pressure, NULL);
    }
    if (app->reconcile_initialized) {
        uv_timer_stop(&app->timer_reconcile);
        uv_close((uv_handle_t *)&app->timer_reconcile, NULL);
    }
    if (app->observe_timer_initialized) {
        uv_timer_stop(&app->timer_observe);
        uv_close((uv_handle_t *)&app->timer_observe, NULL);
    }
    iems_internal_bus_stop(&app->internal_bus);

    iems_ui_channel_close(&app->ui);
    iems_north_listener_close(&app->north_listener);
    iems_north_iec104_close(&app->north_iec104);
    rest_uds_server_stop(app->ctl_server);
    app->ctl_server = NULL;
    if (app->rest_server) {
        rest_server_destroy(app->rest_server);
        app->rest_server = NULL;
    }
    /* The engines borrow io handles from the southbound links, so the
     * orchestrator detaches them while those io handles are still alive. */
    if (app->orch) bus_orchestrator_destroy(app->orch);
    app->orch = NULL;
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

    /* Wiring links, health/poll/orchestrator timers and the app_runtime live
     * in this allocation; the loop must finish their closes before it goes. */
    _drain_closing_handles(app->loop);

    iems_app_owner_release(app);
    free(app);
}
