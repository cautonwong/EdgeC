/**
 * @file iems_app_lifecycle.c
 * @brief P5-03b c13: iems_app process ownership, start and teardown.
 *
 * The assembler (iems_app.c) only builds the app; this module owns what keeps
 * a live process-wide instance and releases every handle the app created.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "config_load.h"
#include "edge_log.h"
#include "edge_loop_drain.h"
#include "iems_app_internal.h"
#include "iems_driver_adapter.h"
#include "sched_time.h"

static iems_app_t *g_app_owner;

/* LC1..LC10 PCS.SmokeDetectStatus/TempDetectStatus 输入表来自 schema-validated
 * 站点配置 (system_cfg.json fire_input_tags)。缺配时全 0: 每一位都不可用,
 * tick 按 fail-closed 策略在超过阈值后锁存急停，而不是放行。 */
static void _fire_inputs_read(iems_app_t *app, uint64_t now_ms, iems_fire_inputs_t *inputs) {
    inputs->valid_mask = 0u;
    inputs->active_mask = 0u;
    for (uint32_t i = 0u; i < IEMS_FIRE_INPUT_COUNT; i++) {
        const uint32_t tag_id = app->site.fire_input_tags[i];
        if (tag_id == 0u) continue;
        pipe_msg_t msg;
        if (app->latest_value.read(app->latest_value.ctx, tag_id, &msg) != 0) {
            continue;
        }
        if (msg.ts == 0u) continue;
        const uint64_t ts_ms = msg.ts / 1000000ULL;
        if (ts_ms > now_ms || now_ms - ts_ms > 3000ULL) continue;
        inputs->valid_mask |= 1u << i;
        if (msg.payload.val.f != 0.0) inputs->active_mask |= 1u << i;
    }
}

static void _fire_tick(iems_app_t *app, uint64_t now_ms) {
    if (!app->node || !app->hub) return;
    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(app->node);
    if (!fire) return;

    iems_fire_inputs_t inputs;
    _fire_inputs_read(app, now_ms, &inputs);

    const bool prev_trip = fire->is_pcs_emergency_stop;
    const uint64_t prev_unavailable = fire->unavailable_ticks;
    if (iems_fire_interlock_tick(fire, &inputs, now_ms) != 0) return;

    /* W2-03: a valid fire trip is latched for the process lifetime and
     * unconditionally overrides every strategy/northbound PCS command. The
     * mandatory stop goes through the SAFETY source of the one 8005 sink, which
     * bypasses write_enable; its completion callback reports the verified
     * driver response. The interlock tick recomputes the raw flag every beat,
     * so re-assert the latch after it. */
    /* Latch only a *valid* trip (a live sensor reporting danger). Sensor
     * unavailability also sets the emergency-stop flag (fail-closed gate),
     * but latching it process-lifetime would brick writes forever after a
     * boot transient: 20 inputs polled at 1s cannot all be fresh within the
     * 3-tick unavailable budget. While unavailable the gate stays closed via
     * iems_control_loop_gate_open; when inputs complete all-clear the
     * interlock clears the flag. */
    const bool danger = (fire->last_valid_mask & fire->last_active_mask) != 0u;
    if (danger && fire->is_pcs_emergency_stop && !app->fire_trip_latched) {
        app->fire_trip_latched = true;
        LOG_ERROR(LOG_CAT_CORE,
                  "[IEMS-AUDIT] kind=fire_trip valid=0x%08x active=0x%08x action=emergency_stop",
                  fire->last_valid_mask, fire->last_active_mask);
        (void)iems_node_emergency_trip(app->node, "fire interlock trip");
        iems_control_loop_site_fault(app->bess, IEMS_BESS_SITE_FAULT_FIRE);
    }
    if (app->fire_trip_latched) {
        fire->is_pcs_emergency_stop = true;
        fire->is_hv_breaker_tripped = true;
        fire->current_stage = FIRE_STAGE_3_RELEASE;
        (void)iems_node_set_write_enable(app->node, false);
    }

    if (fire->is_pcs_emergency_stop != prev_trip) {
        LOG_INFO(LOG_CAT_CORE, "[IEMS-FIRE] trip=%d valid=0x%08x active=0x%08x",
                 fire->is_pcs_emergency_stop ? 1 : 0, fire->last_valid_mask,
                 fire->last_active_mask);
    }
    if (fire->unavailable_ticks != prev_unavailable && fire->unavailable_ticks % 300u == 0u) {
        LOG_WARN(LOG_CAT_CORE, "[IEMS-FIRE] inputs unavailable mask=0x%08x",
                 ~fire->last_valid_mask & IEMS_FIRE_INPUT_MASK_ALL);
    }
    if (fire->tick_count % 300u == 0u) {
        LOG_INFO(LOG_CAT_CORE, "[IEMS-FIRE] heartbeat trip=%d valid=0x%08x active=0x%08x",
                 fire->is_pcs_emergency_stop ? 1 : 0, fire->last_valid_mask,
                 fire->last_active_mask);
    }
}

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

static void _on_persist_timer(uv_timer_t *timer) {
    iems_app_t *app = (iems_app_t *)timer->data;
    if (!app || !app->node) return;
    (void)iems_node_wal_tick(app->node);
    app->persist_tick_count++;
    if (app->persist_tick_count % 300u != 0) return;
    point_store_t *store = iems_node_get_point_store(app->node);
    (void)iems_app_persist_compact(store, app->snap_path, app->wal_path);
}

static bool _fire_healthy(iems_app_t *app) {
    if (!app || !app->node || app->fire_trip_latched) return false;
    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(app->node);
    if (!fire) return false;
    if (fire->is_pcs_emergency_stop || fire->is_hv_breaker_tripped ||
        fire->current_stage >= FIRE_STAGE_2_ALARM) {
        return false;
    }
    return fire->unavailable_ticks <= IEMS_FIRE_UNAVAILABLE_MAX_TICKS;
}

static bool _watchdog_healthy(iems_app_t *app) {
    if (!app || !app->node) return false;
    iems_loop_watchdog_stats_t wd;
    if (iems_node_get_watchdog_stats(app->node, &wd) != 0) return false;
    return !wd.watchdog_degraded;
}

static void _on_observe_timer(uv_timer_t *timer) {
    iems_app_t *app = (iems_app_t *)timer->data;
    if (!app) return;
    const uint64_t now_ms = (uint64_t)sched_mono_now();
    /* Fire safety runs even when no EMS config produced an observe host. */
    _fire_tick(app, now_ms);

    iems_observe_result_t result;
    memset(&result, 0, sizeof(result));
    iems_observe_status_t observe_status = IEMS_OBSERVE_OK;
    if (app->observe_host) {
        /* BAD_INPUT is not an early return: the same-beat fire/watchdog
         * fail-closed check below must still run (observe_ok stays false, so
         * the beat lands in the fault branch). */
        observe_status = iems_observe_tick(&app->observe, now_ms, _local_minute_of_day(), &result);
    }

    /* W2-03 fail-closed: any health failure (fire unavailable/trip, watchdog,
     * observe sample invalid) must revoke the existing PCS target on the same
     * beat through the SAFETY zero sink, not merely close the write gate.
     * iems_node_safety_zero is edge-latched so sustained conditions do not
     * re-send every beat; a healthy beat re-arms it. */
    const bool fire_ok = _fire_healthy(app);
    const bool watchdog_ok = _watchdog_healthy(app);
    const bool observe_ok = observe_status == IEMS_OBSERVE_OK;
    const bool health_ok = fire_ok && watchdog_ok && observe_ok;
    const bool gate_open = iems_control_loop_gate_open(app->node, app->site.pcs_write_enable);
    if (!health_ok) {
        const char *reason = !fire_ok        ? "fire_unavailable_or_trip"
                             : !watchdog_ok  ? "watchdog_degraded"
                                             : "observe_invalid";
        (void)iems_node_set_write_enable(app->node, false);
        (void)iems_node_safety_zero(app->node, reason);
    } else {
        iems_node_safety_zero_reset(app->node);
        (void)iems_node_set_write_enable(app->node, gate_open);
        if (gate_open && observe_ok && app->observe_host && app->bess) {
            (void)iems_control_loop_apply(&app->control_loop, app->bess, &result.output);
        }
    }
    if (app->bess) {
        (void)iems_control_loop_recovery_tick(&app->control_loop, app->bess, observe_ok);
    }
    if (!app->observe_host) return;
    if (!result.log_now) return;
    /* The tick carries load, not the raw battery sample; battery power is
     * load - grid - pv + p_ev, so the line keeps the ticket fields without
     * stashing a stale raw value. */
    const double batt_kw =
        result.tick.p_load_kw - result.tick.p_grid_kw - result.tick.p_pv_kw + result.tick.p_ev_kw;
    LOG_INFO(LOG_CAT_CORE,
             "[IEMS-OBSERVE] ticks=%llu sample_ok=%llu sample_invalid=%llu host_rejected=%llu "
             "logs=%llu grid=%.3f pv=%.3f batt=%.3f soc=%.3f q=%.3f s=%.3f pf=%.3f "
             "p_ev=%.3f pcs_p=%.3f group_result=%d",
             (unsigned long long)app->observe.counters.ticks,
             (unsigned long long)app->observe.counters.sample_ok,
             (unsigned long long)app->observe.counters.sample_invalid,
             (unsigned long long)app->observe.counters.host_rejected,
             (unsigned long long)app->observe.counters.logs, result.tick.p_grid_kw,
             result.tick.p_pv_kw, batt_kw, result.tick.soc_pct, result.tick.grid_q_kvar,
             result.tick.grid_s_kva, result.tick.grid_pf, result.tick.p_ev_kw,
             result.output.pcs_p_kw, (int)result.output.group_result);
}

static void _monitor_latest_tick(uv_timer_t *handle) {
    iems_app_t *app = (iems_app_t *)handle->data;
    if (app && app->hub) {
        pipe_msg_t msg;
        if (app->latest_value.read &&
            app->latest_value.read(app->latest_value.ctx, IEMS_TAG_VOLTAGE_PHASE_A, &msg) == 0) {
            printf("\033[36m[HEARTBEAT] point_store Tag 1001 = %.2f\033[0m\n", msg.payload.val.f);
        }
    }
}

int iems_app_start(iems_app_t *app) {
    if (!app || app->started) return -1;

    if (app->site.bess_cabinet_count > 1) {
        LOG_ERROR(LOG_CAT_CORE,
                  "IEMS start: bess_cabinet_count=%u refused; per-cabinet PCS routing not "
                  "implemented",
                  (unsigned)app->site.bess_cabinet_count);
        return -1;
    }

    if (!app->buses_attempted) {
        LOG_ERROR(LOG_CAT_CORE,
                  "IEMS start: iems_app_connect_buses() was never called; southbound buses are "
                  "not wired. Boot aborted.");
        return -1;
    }

    /* 下行应用层身份：未配置即 fail-closed，所有 MQTT 下行写被拒。
     * iems_app_run 启动 northbound 之前读取，env 只在这里读一次。 */
    app->north_adapter.downlink_token = iems_config_get("IEMS_NORTH_DOWNLINK_TOKEN");

    if (iems_node_start(app->node) != 0) return -1;

    /* G3: OPC UA 北向服务端。坏配置在装配期已标记；此时拒绝启动。 */
    if (app->opcua_config_invalid) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS OPC UA: configured but rejected; boot aborted");
        return -1;
    }
    if (iems_opcua_service_start(app->opcua) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS OPC UA: server start failed; boot aborted");
        return -1;
    }
    if (iems_vendor_control_start(app->vendor) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS vendor control: template polling start failed");
        return -1;
    }

    /* Assembly migrations run after uv_loop_init() set loop->time; refresh the
     * cached clock before arming timers so their deadlines start from now. */
    uv_update_time(app->loop);

    uv_timer_init(app->loop, &app->timer_observe);
    app->timer_observe.data = app;
    app->observe_timer_initialized = true;
    uv_timer_start(&app->timer_observe, _on_observe_timer, 100, 100);

    uv_timer_init(app->loop, &app->timer_persist);
    app->timer_persist.data = app;
    app->persist_initialized = true;
    uv_timer_start(&app->timer_persist, _on_persist_timer, 1000, 1000);

    iems_poll_scheduler_start(&app->poll);
    iems_health_monitor_start(&app->health, app->loop, 1000);

    uv_timer_init(app->loop, &app->timer_monitor);
    app->timer_monitor.data = app;
    app->monitor_initialized = true;
    uv_timer_start(&app->timer_monitor, _monitor_latest_tick, 1000, 1000);

    iems_internal_bus_start(&app->internal_bus, app->loop, app->hub);

    arbiter_resume(app->arb);
    app->started = true;
    LOG_INFO(LOG_CAT_CORE, "IEMS Application started successfully");
    return 0;
}

void iems_app_destroy(iems_app_t *app) {
    /* The process owner is the one live app; a repeated destroy no longer
     * names it and must not touch the released storage. */
    if (!app || g_app_owner != app || app->destroy_failed) return;

    if (app->poll_initialized) iems_poll_scheduler_stop(&app->poll);
    iems_health_monitor_stop(&app->health);
    /* Ordered shutdown: polling stopped, so flush the pending batch and WAL
     * before the management UDS below stops accepting new work. */
    if (app->db_service && app->db_driver.ops && app->db_driver.ops->flush &&
        app->db_driver.ops->flush(&app->db_driver) != 0) {
        LOG_WARN(LOG_CAT_CORE, "IEMS destroy: SQLite flush failed; close still proceeds");
    }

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
    if (app->alarm_timer_initialized) {
        uv_timer_stop(&app->timer_alarm);
        uv_close((uv_handle_t *)&app->timer_alarm, NULL);
    }
    if (app->persist_initialized) {
        uv_timer_stop(&app->timer_persist);
        uv_close((uv_handle_t *)&app->timer_persist, NULL);
    }
    iems_internal_bus_stop(&app->internal_bus);

    /* Stop the OPC UA thread (its main-loop handoff) and the vendor polling
     * timer before the orchestrator detaches the io handles they borrow, so no
     * callback can run against a half-dismantled bus. */
    iems_opcua_service_destroy(app->opcua);
    app->opcua = NULL;
    iems_vendor_control_stop(app->vendor);

    /* The engines borrow io handles from the north/south planes. Detach them
     * while those io handles are still open; closing a listener or link first
     * would leave detach calling uv_poll_stop on an already-closing handle.
     * bus_orchestrator_destroy clears the arbiter executor and detaches every
     * engine, so pending vendor read completions can no longer fire; only then
     * is it safe to free vc (its callbacks carry a raw vc pointer). */
    if (app->orch) bus_orchestrator_destroy(app->orch);
    app->orch = NULL;
    iems_vendor_control_destroy(app->vendor);
    app->vendor = NULL;

    iems_ui_channel_close(&app->ui);
    iems_north_listener_close(&app->north_listener);
    iems_north_iec104_close(&app->north_iec104);
    rest_uds_server_stop(app->ctl_server);
    app->ctl_server = NULL;
    iems_alarm_store_close(app->alarm_store);
    app->alarm_store = NULL;
    iems_tcp_link_close_all(app->wiring.link, IEMS_MAX_VBUS);
    uv_run(app->loop, UV_RUN_NOWAIT);

    /* Async app tasks still use app_mgr and stream_engine; bound the wait like
     * the app_runtime child drain so a stuck job cannot hang shutdown. */
    for (int attempt = 0; edge_app_mgr_is_busy(app->app_mgr) && attempt < 200; attempt++) {
        uv_run(app->loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    if (edge_app_mgr_is_busy(app->app_mgr)) {
        /* The in-flight job still holds app_mgr and stream_engine; freeing them
         * here would be a use-after-free. Keep the storage, as the drain path. */
        LOG_ERROR(LOG_CAT_CORE,
                  "IEMS destroy: app manager still busy after 200 loop turns; storage kept");
        app->destroy_failed = true;
        return;
    }

    iems_app_runtime_destroy(app->app_runtime);
    app->app_runtime = NULL;
    mcp_bus_hub_destroy(app->mcp_hub);
    app->mcp_hub = NULL;

    iems_internal_bus_join(&app->internal_bus);

    if (app->stream_eng) stream_engine_destroy(app->stream_eng);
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

    /* The BESS aggregate borrows the node ports, so it dies before the node. */
    if (app->bess) {
        iems_bess_destroy(app->bess);
        app->bess = NULL;
    }
    /* The host borrows the node's coordinator, so it dies before the node. */
    iems_strategy_host_destroy(app->observe_host);
    app->observe_host = NULL;

    if (app->node) {
        iems_node_destroy(app->node);
        app->node = NULL;
        app->hub = NULL;
    }

    /* Threadpool requests (fs/getaddrinfo from north/MQTT/SQLite paths) are
     * not handles: the walk can be empty while uv_loop_close still returns
     * UV_EBUSY, and their completion callbacks carry pointers into the
     * storage freed below. Under parallel load they finish after destroy
     * would otherwise return — the teardown flaky (EBUSY assert, and a
     * segfault if the caller then runs the loop). Drain bounded like the
     * app_mgr wait above; if requests still pend, keep the storage. */
    for (int attempt = 0; uv_loop_alive(app->loop) && attempt < 200; attempt++) {
        uv_run(app->loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    if (uv_loop_alive(app->loop)) {
        LOG_ERROR(LOG_CAT_CORE,
                  "IEMS destroy: loop still alive after 200 turns; app storage kept");
        app->destroy_failed = true;
        return;
    }

    /* App storage holds the timers closed above; finish their close callbacks
     * before the block goes. If they do not finish, keep the block: freeing it
     * would be a use-after-free in the pending callbacks. */
    if (!edge_loop_drain_closing((edge_loop_t *)app->loop, 64)) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS destroy: close callbacks still pending; app storage kept");
        app->destroy_failed = true;
        return;
    }

    iems_app_owner_release(app);
    free(app);
}
