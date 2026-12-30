/**
 * @file iems_control_loop.c
 * @brief W2-03: strategy -> BESS aggregate -> PCS command closed loop.
 */

#include "iems_control_loop.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <uv.h>

#include "edge_log.h"
#include "iems_driver_adapter.h"

/* PCS status fault bits published by this adapter (bits 0..30 are reserved
 * for device-fault sources; bit 31 belongs to the aggregate's command latch). */
#define IEMS_PCS_STATUS_FAULT_WRITE_FAILED (1u << 0)
#define IEMS_PCS_STATUS_FAULT_WRITE_TIMEOUT (1u << 1)
#define IEMS_PCS_STATUS_FAULT_MASK \
    (IEMS_PCS_STATUS_FAULT_WRITE_FAILED | IEMS_PCS_STATUS_FAULT_WRITE_TIMEOUT)
#define IEMS_PCS_STATUS_STALE_MS 3000ULL

static uint64_t _loop_now_ns(void *ctx_v) {
    iems_control_loop_ctx_t *ctx = (iems_control_loop_ctx_t *)ctx_v;
    const uint64_t now = uv_hrtime();
    if (ctx) ctx->last_clock_ns = now;
    return now;
}

static int _resolve_route(iems_control_loop_ctx_t *ctx, iems_device_route_t *out) {
    if (!ctx || !out) return -1;
    if (ctx->route_cached) {
        *out = ctx->route;
        return 0;
    }
    if (!ctx->db) return -1;
    iems_device_route_t route;
    if (iems_poll_task_route(ctx->db, IEMS_TAG_PCS_CONTROL, &route) != 0) return -1;
    if (route.bus_id < 0 || route.slave_id == 0 || route.protocol[0] == '\0') return -1;
    ctx->route = route;
    ctx->route_cached = true;
    *out = route;
    return 0;
}

/* BMS port: one dense sample per cabinet; a missing/offline rack is invalid. */
static iems_bess_port_status_t _bms_read_all(void *ctx_v, iems_bess_bms_sample_t *samples,
                                             uint8_t capacity, uint8_t *out_count,
                                             uint64_t *out_epoch) {
    iems_control_loop_ctx_t *ctx = (iems_control_loop_ctx_t *)ctx_v;
    if (!ctx || !ctx->node || !samples || !out_count || !out_epoch) {
        return IEMS_BESS_PORT_REJECTED;
    }
    iems_bms_cluster_engine_t *bms = iems_node_get_bms(ctx->node);
    if (!bms) return IEMS_BESS_PORT_NO_DATA;

    /* Refresh the cluster from the product sample seam/fresh timestamps before
     * exporting BMS samples; stale racks become offline. */
    (void)iems_node_bms_fresh(ctx->node);

    uint8_t count = ctx->cabinet_count;
    if (count > capacity) count = capacity;
    /* The aggregate took `now` before calling this port; stamping the sample
     * with a later hrtime() would look like a future sample and be rejected as
     * stale. Reuse the clock reading the aggregate just made. */
    const uint64_t now_ns = ctx->last_clock_ns ? ctx->last_clock_ns : uv_hrtime();
    const double per_cabinet_kw =
        ctx->cabinet_count > 0 ? ctx->cabinet_rating_kw / (double)ctx->cabinet_count : 0.0;
    for (uint8_t i = 0; i < count; i++) {
        iems_bess_bms_sample_t *sample = &samples[i];
        memset(sample, 0, sizeof(*sample));
        sample->sample_ts_ns = now_ns;
        if (i + 1u > IEMS_MAX_BMS_RACKS) continue;
        const iems_bms_rack_t *rack = &bms->racks[i];
        if (!rack->is_online) continue;
        if ((rack->valid_fields & BMS_RACK_FIELD_SOC) == 0u) continue;
        if (!rack->sample_valid || !isfinite(rack->soc_pct)) {
            sample->online = true;
            sample->valid = false;
            sample->fault_bits |= 1u;
            continue;
        }
        sample->online = true;
        sample->valid = true;
        sample->soc_pct = rack->soc_pct;
        sample->max_charge_kw = per_cabinet_kw;
        sample->max_discharge_kw = per_cabinet_kw;
        if (rack->alarm_level >= BMS_ALARM_LEVEL_3 || bms->is_emergency_trip) {
            sample->fault_bits |= 1u;
        }
    }
    *out_count = count;
    *out_epoch = now_ns;
    return IEMS_BESS_PORT_OK;
}

/* PCS port: every cabinet setpoint goes through the one 8005 sink, with the
 * slave address resolved from poll_tasks/inventory (never a literal). */
static iems_bess_port_status_t _pcs_submit(void *ctx_v, const iems_bess_pcs_command_t *cmd,
                                           iems_bess_pcs_ack_t *ack) {
    iems_control_loop_ctx_t *ctx = (iems_control_loop_ctx_t *)ctx_v;
    if (!ctx || !ctx->node || !cmd) return IEMS_BESS_PORT_REJECTED;
    iems_device_route_t route;
    if (_resolve_route(ctx, &route) != 0) {
        LOG_WARN(LOG_CAT_CORE, "[IEMS-CTRL] no unique route for tag %u; cabinet %u command refused",
                 IEMS_TAG_PCS_CONTROL, (unsigned)cmd->cabinet_id);
        return IEMS_BESS_PORT_REJECTED;
    }
    iems_pcs_command_t pcs = {
        .source = IEMS_PCS_SOURCE_STRATEGY,
        .seq = cmd->command_seq,
        .ts_ms = uv_hrtime() / 1000000ULL,
        .p_kw = cmd->active_power_kw,
        .valid_mask = IEMS_PCS_COMMAND_VALID_P,
        .ttl_ms = 0,
        .group_result = IEMS_STRAT_OK,
    };
    int rc =
        iems_node_apply_pcs_command(ctx->node, &pcs, route.bus_id, route.slave_id, route.protocol);
    if (rc == 0) {
        if (ack) {
            ack->status = IEMS_BESS_PORT_OK;
            ack->accepted_ts_ns = uv_hrtime();
        }
        return IEMS_BESS_PORT_OK;
    }
    LOG_WARN(LOG_CAT_CORE, "[IEMS-CTRL] cabinet %u command rejected rc=%d",
             (unsigned)cmd->cabinet_id, rc);
    return IEMS_BESS_PORT_REJECTED;
}

static iems_bess_port_status_t _pcs_read_status(void *ctx_v, uint8_t cabinet_id,
                                                iems_bess_pcs_status_t *out) {
    iems_control_loop_ctx_t *ctx = (iems_control_loop_ctx_t *)ctx_v;
    if (!ctx || !ctx->node || !out) return IEMS_BESS_PORT_REJECTED;
    if (cabinet_id == 0 || cabinet_id > ctx->cabinet_count) return IEMS_BESS_PORT_NO_DATA;

    iems_pcs_command_stats_t stats;
    if (iems_node_get_pcs_command_stats(ctx->node, &stats) != 0) {
        return IEMS_BESS_PORT_NO_DATA;
    }
    memset(out, 0, sizeof(*out));
    out->max_charge_kw = ctx->cabinet_rating_kw;
    out->max_discharge_kw = ctx->cabinet_rating_kw;
    /* Report the last value whose driver response was verified; a submit that
     * timed out/failed never becomes "measured". */
    out->measured_active_kw = stats.last_verified_kw;

    const uint64_t now_ns = ctx->last_clock_ns ? ctx->last_clock_ns : uv_hrtime();
    const bool have_verified = stats.last_verified_ts_ms != 0u;
    const uint64_t verified_ns = stats.last_verified_ts_ms * 1000000ULL;
    /* Never stamp "now": the sample timestamp is the verified response time. */
    out->sample_ts_ns = have_verified ? verified_ns : 0u;

    bool failed_newer = false;
    bool timeout_newer = false;
    if (have_verified) {
        if (stats.last_verify_event == IEMS_PCS_VERIFY_EVENT_FAILED &&
            stats.last_failed_ts_ms >= stats.last_verified_ts_ms) {
            failed_newer = true;
        } else if (stats.last_verify_event == IEMS_PCS_VERIFY_EVENT_TIMEOUT &&
                   stats.last_timeout_ts_ms >= stats.last_verified_ts_ms) {
            timeout_newer = true;
        } else {
            failed_newer = stats.last_failed_ts_ms > stats.last_verified_ts_ms;
            timeout_newer = stats.last_timeout_ts_ms > stats.last_verified_ts_ms;
        }
    } else {
        failed_newer = stats.last_failed_ts_ms != 0u;
        timeout_newer = stats.last_timeout_ts_ms != 0u;
    }
    if (failed_newer) out->fault_bits |= IEMS_PCS_STATUS_FAULT_WRITE_FAILED;
    if (timeout_newer) out->fault_bits |= IEMS_PCS_STATUS_FAULT_WRITE_TIMEOUT;

    const bool verified_fresh =
        have_verified && verified_ns <= now_ns &&
        now_ns - verified_ns <= IEMS_PCS_STATUS_STALE_MS * 1000000ULL;
    out->online = have_verified && !(failed_newer || timeout_newer);
    out->onoff_acked = out->online;
    out->valid = verified_fresh;
    return IEMS_BESS_PORT_OK;
}

int iems_control_loop_read_pcs_status(iems_control_loop_ctx_t *ctx, uint8_t cabinet_id,
                                      iems_bess_pcs_status_t *out) {
    if (!ctx || !out) return IEMS_BESS_PORT_REJECTED;
    /* Diagnostics read "now" at call time; a stale cached clock can make a
     * just-verified response look like a future timestamp and report invalid. */
    ctx->last_clock_ns = uv_hrtime();
    return _pcs_read_status((void *)ctx, cabinet_id, out);
}

/* BMS health for recovery probing: fresh valid SOC sample and no level-3
 * alarm / emergency trip on an online rack. */
static bool _bms_probe_healthy(iems_node_t *node) {
    if (!node || !iems_node_bms_fresh(node)) return false;
    const iems_bms_cluster_engine_t *bms = iems_node_get_bms(node);
    if (!bms || bms->is_emergency_trip) return false;
    for (uint8_t i = 0; i < bms->rack_count && i < IEMS_MAX_BMS_RACKS; i++) {
        const iems_bms_rack_t *r = &bms->racks[i];
        if (r->is_online && r->alarm_level >= BMS_ALARM_LEVEL_3) return false;
    }
    return true;
}

/* A recovery probe is a normal STRATEGY control write: it must pass the same
 * shadow gate, write enable, fire/watchdog interlock and BMS health. */
static bool _probe_health_ok(iems_control_loop_ctx_t *ctx) {
    if (!ctx || !ctx->node) return false;
    if (iems_node_shadow_mode(ctx->node)) return false;
    if (!iems_node_write_enabled(ctx->node)) return false;
    if (!iems_control_loop_gate_open(ctx->node, true)) return false;
    return _bms_probe_healthy(ctx->node);
}

/* True only when the PCS status faults come solely from failed/timed-out
 * writes (no other device-fault bits). */
static bool _pcs_fault_only(uint32_t fault_bits) {
    return (fault_bits & IEMS_PCS_STATUS_FAULT_MASK) != 0u &&
           (fault_bits & ~IEMS_PCS_STATUS_FAULT_MASK) == 0u;
}

static bool _probe_due(const iems_control_loop_ctx_t *ctx, uint64_t now_ms, uint64_t retry_ms) {
    return ctx->last_probe_ms == 0u || now_ms >= ctx->last_probe_ms + retry_ms;
}

/* Send one zero-power STRATEGY probe through the one 8005 sink. Throttling is
 * recorded even when the submit is synchronously rejected. Returns 0 when the
 * probe was handed to the sink, or the route refusal code. */
static int _pcs_submit_zero_probe(iems_control_loop_ctx_t *ctx, uint64_t now_ms) {
    iems_device_route_t probe_route;
    if (_resolve_route(ctx, &probe_route) != 0) {
        LOG_WARN(LOG_CAT_CORE, "[IEMS-CTRL] no unique route for tag %u; probe refused",
                 IEMS_TAG_PCS_CONTROL);
        return IEMS_WRITE_DENIED_NO_ROUTE;
    }
    iems_bess_pcs_command_t probe = {
        .cabinet_id = 1u,
        .active_power_kw = 0.0,
        .reactive_power_kvar = 0.0,
        .mode = IEMS_BESS_PCS_MODE_PQ,
        .command_seq = (uint32_t)++ctx->next_request_id,
        .issued_ts_ns = ctx->last_clock_ns,
    };
    iems_bess_pcs_ack_t probe_ack;
    memset(&probe_ack, 0, sizeof(probe_ack));
    iems_bess_port_status_t probe_rc = _pcs_submit((void *)ctx, &probe, &probe_ack);
    ctx->last_probe_ms = now_ms;
    ctx->last_probe_failed = probe_rc != IEMS_BESS_PORT_OK;
    LOG_WARN(LOG_CAT_CORE, "[IEMS-CTRL] PCS unverified; zero-power probe submitted rc=%d",
             (int)probe_rc);
    return 0;
}

void iems_control_loop_init(iems_control_loop_ctx_t *ctx, iems_node_t *node, sqlite_svc_t *db,
                            uint8_t cabinet_count, double site_rating_kw) {
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->node = node;
    ctx->db = db;
    ctx->cabinet_count = cabinet_count > 0 ? cabinet_count : 1;
    ctx->cabinet_rating_kw = site_rating_kw > 0.0 ? site_rating_kw : 0.0;
}

bool iems_control_loop_gate_open(const iems_node_t *node, bool site_write_enable) {
    if (!node || !site_write_enable) return false;
    iems_loop_watchdog_stats_t wd;
    if (iems_node_get_watchdog_stats((iems_node_t *)node, &wd) != 0 || wd.watchdog_degraded) {
        return false;
    }
    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety((iems_node_t *)node);
    if (!fire) return false;
    if (fire->is_pcs_emergency_stop || fire->is_hv_breaker_tripped ||
        fire->current_stage >= FIRE_STAGE_2_ALARM ||
        fire->unavailable_ticks > IEMS_FIRE_UNAVAILABLE_MAX_TICKS) {
        return false;
    }
    return true;
}

int iems_control_loop_bind_safety_route(iems_control_loop_ctx_t *ctx) {
    if (!ctx || !ctx->node || !ctx->db) return -1;
    iems_device_route_t route;
    if (iems_poll_task_route(ctx->db, IEMS_TAG_PCS_CONTROL, &route) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "[IEMS-CTRL] no unique route for tag %u; safety stop will refuse",
                  IEMS_TAG_PCS_CONTROL);
        return -1;
    }
    if (route.bus_id < 0 || route.slave_id == 0 || route.protocol[0] == '\0') return -1;
    ctx->route = route;
    ctx->route_cached = true;
    return iems_node_set_safety_route(ctx->node, route.bus_id, route.slave_id, route.protocol);
}

iems_bess_t *iems_control_loop_bess_create(iems_control_loop_ctx_t *ctx,
                                           iems_bess_storage_t *storage,
                                           const iems_site_config_t *site) {
    if (!ctx || !storage || !site) return NULL;
    uint8_t count = site->bess_cabinet_count;
    if (count == 0) count = 1;
    if (count > IEMS_BESS_MAX_CABINETS) count = IEMS_BESS_MAX_CABINETS;
    /* The one 8005 route resolves a single (bus, slave); per-cabinet destination
     * routing does not exist yet, so multi-cabinet sites refuse startup rather
     * than sending every cabinet's 1/N setpoint to the same PCS N times. */
    if (count > 1) {
        LOG_ERROR(LOG_CAT_CORE,
                  "[IEMS-CTRL] bess_cabinet_count=%u refused: per-cabinet PCS routing not "
                  "implemented",
                  (unsigned)count);
        return NULL;
    }

    iems_bess_config_t cfg = {0};
    cfg.cabinet_count = count;
    for (uint8_t i = 0; i < count; i++) {
        snprintf(cfg.cabinet[i].lc_no, sizeof(cfg.cabinet[i].lc_no), "LC%u", (unsigned)(i + 1));
    }
    cfg.soc_window = (iems_bess_soc_window_t){
        .min = site->soc_policy.hard_min_pct,
        .min_back = site->soc_policy.soft_min_pct,
        .max_back = site->soc_policy.soft_max_pct,
        .max = site->soc_policy.hard_max_pct,
    };
    cfg.low_soc_enable = false;
    cfg.low_soc_threshold_pct = 0.0;
    cfg.low_soc_power_kw = 0.0;
    cfg.heartbeat_ms = 1000.0;
    cfg.deadband_kw = 0.0;
    cfg.bms_stale_ms = 3000.0;
    cfg.command_timeout_ms = 2000.0;
    cfg.command_fail_limit = 3;
    cfg.policy = IEMS_BESS_POLICY_REDISTRIBUTE;

    iems_bess_ports_t ports = {
        .pcs = {.ctx = ctx, .submit = _pcs_submit, .read_status = _pcs_read_status},
        .bms = {.ctx = ctx, .read_all = _bms_read_all},
        .clock = {.ctx = ctx, .now_ns = _loop_now_ns},
    };
    iems_bess_t *bess = iems_bess_create_in(storage, &cfg, ports);
    if (bess && iems_bess_apply_soc_policy(bess, &site->soc_policy) != 0) {
        iems_bess_destroy(bess);
        return NULL;
    }
    return bess;
}

int iems_control_loop_apply(iems_control_loop_ctx_t *ctx, iems_bess_t *bess,
                            const iems_strategy_host_output_t *out) {
    if (!ctx || !bess || !out) return -1;
    /* The gate is re-checked here so a direct caller cannot bypass the fire /
     * watchdog interlock between observe beats. */
    if (!iems_node_write_enabled(ctx->node) || !iems_control_loop_gate_open(ctx->node, true)) {
        return IEMS_WRITE_DENIED_WRITE_DISABLED;
    }
    if (out->group_result != IEMS_STRAT_OK) return -2;
    if (!isfinite(out->pcs_p_kw)) return -3;

    /* PCS bootstrap: the aggregate only dispatches once the PCS status is
     * valid and fresh, while status is valid only after a verified response.
     * Without a first zero-power probe the loop can never leave that
     * deadlock. The probe uses the STRATEGY source: it is an ordinary
     * zero-power control write subject to the same write gate/TTL/deadband
     * rules, not an emergency stop (SAFETY would bypass those gates and
     * pollute the safety-stop counters). It is sent only when the loop is
     * otherwise healthy (fresh BMS, resolvable route) and is throttled: not
     * resent inside the same stale window, and retried at the aggregate's
     * command_timeout cadence after a failed/timed-out attempt. */
    ctx->last_clock_ns = uv_hrtime();
    const uint64_t now_ms = ctx->last_clock_ns / 1000000ULL;
    iems_pcs_command_stats_t pcs_stats;
    iems_bess_pcs_status_t pcs_status;
    bool pcs_status_ok = false;
    if (iems_node_get_pcs_command_stats(ctx->node, &pcs_stats) == 0 &&
        _pcs_read_status((void *)ctx, 1u, &pcs_status) == IEMS_BESS_PORT_OK) {
        pcs_status_ok = true;
    }
    const bool pcs_fault_only =
        pcs_status_ok && _pcs_fault_only(pcs_status.fault_bits);

    if (pcs_fault_only) {
        /* A failed/timed-out write leaves fault bits that previously disabled
         * the zero-power probe forever once the verified snapshot went stale.
         * While every safety gate is healthy, refresh the aggregate's fault
         * view (collection only, no dispatch) and probe on the failed-command
         * retry cadence to re-establish a verified 0 kW response. */
        if (!_probe_health_ok(ctx)) return IEMS_CONTROL_LOOP_NOT_READY;
        bool all_clear = false;
        (void)iems_bess_check_faults_clear(bess, &all_clear);
        if (_probe_due(ctx, now_ms, IEMS_CONTROL_LOOP_PROBE_RETRY_MS)) {
            int probe_err = _pcs_submit_zero_probe(ctx, now_ms);
            if (probe_err != 0) return probe_err;
        }
        return IEMS_CONTROL_LOOP_NOT_READY;
    }

    bool probe_needed = false;
    if (pcs_status_ok && !pcs_status.valid) {
        if (pcs_stats.last_verified_ts_ms == 0u) {
            /* Never verified: bootstrap probe, even after a failed attempt. */
            probe_needed = true;
        } else {
            /* Verified but stale: probe only when no newer failure/timeout is
             * reporting a live fault (fault-only and stale is handled above). */
            probe_needed = (pcs_status.fault_bits & IEMS_PCS_STATUS_FAULT_MASK) == 0u;
        }
    }
    if (probe_needed) {
        const bool failed_recently =
            (pcs_status.fault_bits & IEMS_PCS_STATUS_FAULT_MASK) != 0u || ctx->last_probe_failed;
        const uint64_t retry_ms =
            failed_recently ? IEMS_CONTROL_LOOP_PROBE_RETRY_MS : IEMS_PCS_STATUS_STALE_MS;
        if (_probe_due(ctx, now_ms, retry_ms)) {
            if (!iems_node_bms_fresh(ctx->node)) {
                /* No fresh BMS data: keep failing closed without touching the PCS. */
                return IEMS_CONTROL_LOOP_NOT_READY;
            }
            int probe_err = _pcs_submit_zero_probe(ctx, now_ms);
            if (probe_err != 0) return probe_err;
        }
        /* Never issue a non-zero command in the same beat as the probe: wait
         * until the next beat observes the verified status. */
        return IEMS_CONTROL_LOOP_NOT_READY;
    }

    const uint64_t request_id = ++ctx->next_request_id;
    iems_bess_result_t result;
    int rc = iems_bess_request_power(bess, out->pcs_p_kw, request_id, &result);
    if (rc < 0) {
        LOG_WARN(LOG_CAT_CORE, "[IEMS-CTRL] BESS request %.3f kW refused rc=%d", out->pcs_p_kw, rc);
        return rc;
    }
    if (result.status == IEMS_BESS_SHORTFALL || result.status == IEMS_BESS_PARTIAL) {
        LOG_WARN(LOG_CAT_CORE,
                 "[IEMS-CTRL] BESS partial: requested=%.3f allocated=%.3f shortfall=%.3f",
                 result.requested_kw, result.allocated_kw, result.shortfall_kw);
        if (fabs(out->pcs_p_kw) > 0.0 && result.allocated_kw == 0.0) return -1;
    }
    /* Station-level PF reactive target. It goes through the same 8005 sink but
     * as a Q-only command: the P allocation above has already driven the
     * controller Q to 0, and a Q-only command never writes the 8005 P tag.
     * Send on change only; when the group stops setting the Q bit, send one 0
     * to clear a previously applied target. */
    const bool q_now = out->has_pcs_q || (ctx->q_applied && ctx->last_q_kvar != 0.0);
    const double q_kvar = out->has_pcs_q ? out->pcs_q_kvar : 0.0;
    if (q_now && (!ctx->q_applied || q_kvar != ctx->last_q_kvar)) {
        iems_device_route_t route;
        if (_resolve_route(ctx, &route) == 0) {
            iems_pcs_command_t q_cmd = {
                .source = IEMS_PCS_SOURCE_STRATEGY,
                .seq = ++ctx->next_request_id,
                .ts_ms = uv_hrtime() / 1000000ULL,
                .q_kvar = q_kvar,
                .valid_mask = IEMS_PCS_COMMAND_VALID_Q,
                .ttl_ms = 0,
                .group_result = IEMS_STRAT_OK,
            };
            int q_rc = iems_node_apply_pcs_command(ctx->node, &q_cmd, route.bus_id, route.slave_id,
                                                   route.protocol);
            if (q_rc != 0) {
                LOG_WARN(LOG_CAT_CORE, "[IEMS-CTRL] reactive %.3f kvar refused rc=%d", q_kvar,
                         q_rc);
                return q_rc;
            }
            ctx->last_q_kvar = q_kvar;
            ctx->q_applied = true;
        }
    }
    return 0;
}

void iems_control_loop_site_fault(iems_bess_t *bess, uint32_t fault_bits) {
    if (bess) (void)iems_bess_set_site_fault(bess, fault_bits);
}

int iems_control_loop_reset_faults(iems_control_loop_ctx_t *ctx, iems_bess_t *bess) {
    if (!ctx || !ctx->node || !bess) return -1;
    if (!iems_control_loop_gate_open(ctx->node, true)) {
        LOG_WARN(LOG_CAT_CORE, "[IEMS-AUDIT] kind=fault_reset status=refused reason=unhealthy_gate");
        return -1;
    }
    if (!iems_node_bms_fresh(ctx->node)) {
        LOG_WARN(LOG_CAT_CORE, "[IEMS-AUDIT] kind=fault_reset status=refused reason=stale_bms");
        return -1;
    }
    ctx->last_clock_ns = uv_hrtime();
    iems_bess_pcs_status_t pcs_status;
    if (_pcs_read_status((void *)ctx, 1u, &pcs_status) == IEMS_BESS_PORT_OK &&
        pcs_status.fault_bits != 0u) {
        /* A failed/timed-out PCS write is still the active fault source: the
         * latch may only be released after a verified 0 kW probe refreshed
         * last_verified_ts_ms and cleared the fault bits. */
        LOG_WARN(LOG_CAT_CORE, "[IEMS-AUDIT] kind=fault_reset status=refused reason=active_fault");
        return IEMS_BESS_INVALID;
    }
    if (!iems_bess_has_latched_faults(bess)) return 0;

    bool all_clear = false;
    if (iems_bess_check_faults_clear(bess, &all_clear) != 0 || !all_clear) {
        LOG_WARN(LOG_CAT_CORE,
                 "[IEMS-AUDIT] kind=fault_reset status=refused reason=active_fault");
        return IEMS_BESS_INVALID;
    }

    /* Health is confirmed: clear the site fault mask and trip latch, then the
     * per-cabinet latches. */
    (void)iems_bess_set_site_fault(bess, 0u);
    int rc = iems_bess_reset_site_faults(bess);
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "[IEMS-AUDIT] kind=fault_reset status=refused reason=site rc=%d",
                 rc);
        return rc;
    }
    uint8_t reset_count = 0;
    for (uint8_t id = 1u; id <= ctx->cabinet_count && id <= IEMS_BESS_MAX_CABINETS; id++) {
        int cab_rc = iems_bess_reset_faults(bess, id);
        if (cab_rc != 0) {
            LOG_WARN(LOG_CAT_CORE,
                     "[IEMS-AUDIT] kind=fault_reset status=refused cabinet=%u rc=%d",
                     (unsigned)id, cab_rc);
            return cab_rc;
        }
        reset_count++;
    }
    LOG_INFO(LOG_CAT_CORE, "[IEMS-AUDIT] kind=fault_reset status=ok cabinets=%u",
             (unsigned)reset_count);
    return 0;
}

int iems_control_loop_recovery_tick(iems_control_loop_ctx_t *ctx, iems_bess_t *bess,
                                    bool sample_ok) {
    if (!ctx || !bess) return -1;
    const bool health_ok = sample_ok && iems_control_loop_gate_open(ctx->node, true) &&
                           iems_node_bms_fresh(ctx->node);
    if (!health_ok) {
        ctx->healthy_beats = 0u;
        return 0;
    }
    /* Throttled zero-power probe while the PCS is faulted solely by a failed/
     * timed-out write: re-verify the link so the next collection clears
     * active_faults and reset_faults can release the latch. Never probes when
     * fire/watchdog/BMS are unhealthy, in shadow mode, or with the write gate
     * closed. */
    ctx->last_clock_ns = uv_hrtime();
    const uint64_t now_ms = ctx->last_clock_ns / 1000000ULL;
    iems_bess_pcs_status_t pcs_status;
    if (_probe_health_ok(ctx) &&
        _pcs_read_status((void *)ctx, 1u, &pcs_status) == IEMS_BESS_PORT_OK &&
        _pcs_fault_only(pcs_status.fault_bits) &&
        _probe_due(ctx, now_ms, IEMS_CONTROL_LOOP_PROBE_RETRY_MS)) {
        (void)_pcs_submit_zero_probe(ctx, now_ms);
    }
    if (ctx->healthy_beats < IEMS_CONTROL_LOOP_HEALTHY_RESET_BEATS) {
        ctx->healthy_beats++;
    }
    if (ctx->healthy_beats < IEMS_CONTROL_LOOP_HEALTHY_RESET_BEATS) return 0;
    if (!iems_bess_has_latched_faults(bess)) return 0;
    return iems_control_loop_reset_faults(ctx, bess);
}
