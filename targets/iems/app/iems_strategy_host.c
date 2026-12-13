/**
 * @file iems_strategy_host.c
 * @brief P5-03b c9: app strategy host, the composition root of the five-slot
 * strategy group.
 */

#include "iems_strategy_host.h"

#include <math.h>
#include <string.h>

#include "iems_coordinator_strategies.h"
#include "iems_ev_strategy.h"
#include "iems_pf_strategy.h"
#include "iems_soc_strategy.h"

struct iems_strategy_host_s {
    iems_microgrid_coordinator_t *coord;
    iems_strategy_config_t cfg;
    iems_td_period_t periods[IEMS_MAX_SCHEDULE_SLOTS];
    size_t period_count;
    iems_ev_phase_cfg_t ev_phase;
    uint32_t beat_ms;

    iems_soc_strategy_ctx_t soc;
    iems_strategy_t soc_descriptor;
    iems_pf_strategy_ctx_t pf;
    iems_ev_strategy_ctx_t ev;

    const iems_strategy_t *slot_soc;
    const iems_strategy_t *slot_economic;
    const iems_strategy_t *slot_anti_rev;
    const iems_strategy_t *slot_pf;
    const iems_strategy_t *slot_ev;
    iems_strategy_group_t group;

    uint64_t last_now_ms;
    bool have_last;
};

_Static_assert(sizeof(struct iems_strategy_host_s) <= IEMS_STRATEGY_HOST_STORAGE_BYTES,
               "iems_strategy_host_storage_t is too small");

/* The adapter constructors return process-static descriptors that rebind their
 * self pointer on every call, so one live host is a hard process invariant. */
static iems_strategy_host_t *g_owner;

static iems_strategy_host_t *reject(const char **out_error, const char *code) {
    if (out_error) *out_error = code;
    return NULL;
}

static const char *validate_ev_phase(const iems_ev_phase_cfg_t *phase) {
    const iems_ev_trigger_cfg_t *trigger = &phase->trigger_cfg;
    const iems_ev_active_cfg_t *active = &phase->active_cfg;
    if (!isfinite(trigger->min_limit_kw) || !isfinite(trigger->max_limit_kw) ||
        !isfinite(trigger->ratio)) {
        return "ev_phase";
    }
    if (!isfinite(active->min_limit_kw) || !isfinite(active->max_limit_kw) ||
        !isfinite(active->ratio)) {
        return "ev_phase";
    }
    if (trigger->min_limit_kw < 0.0 || trigger->max_limit_kw < trigger->min_limit_kw) {
        return "ev_phase";
    }
    if (active->min_limit_kw < 0.0 || active->max_limit_kw < active->min_limit_kw) {
        return "ev_phase";
    }
    /* Enabled EV needs a positive ceiling on both phase configs; a zero phase
     * ceiling would be published as has_ev_limit=true with ev_limit=0. */
    if (trigger->max_limit_kw <= 0.0 || active->max_limit_kw <= 0.0) return "ev_phase";
    return NULL;
}

static const char *validate(const iems_strategy_host_config_t *cfg) {
    if (!cfg->coord) return "coord";
    if (cfg->period_count > (size_t)IEMS_MAX_SCHEDULE_SLOTS) return "period_count";
    if (cfg->period_count > 0u && !cfg->periods) return "periods";
    if (cfg->beat_ms != 0u && cfg->beat_ms < 100u) return "beat_ms";

    if (cfg->cfg.u.ev.enable) {
        const char *code = validate_ev_phase(&cfg->ev_phase);
        if (code) return code;
        if (!isfinite(cfg->ev_cp_max_kw) || cfg->ev_cp_max_kw <= 0.0) return "ev_cp_max";
        if (!isfinite(cfg->ev_grid_threshold_kw)) return "ev_threshold";
    }
    if (cfg->cfg.u.soc_keep.enable) {
        const double active = cfg->cfg.u.soc_keep.active_soc;
        const double inactive = cfg->cfg.u.soc_keep.inactive_soc;
        if (!isfinite(active) || !isfinite(inactive) || !isfinite(cfg->cfg.u.soc_keep.charge_kw)) {
            return "soc_keep";
        }
        if (active < 0.0 || active > inactive || inactive > 100.0) return "soc_keep";
    }
    if (cfg->pf_enabled) {
        if (!isfinite(cfg->cfg.u.pf.pf_target)) return "pf_target";
        if (!isfinite(cfg->cfg.u.pf.deadband)) return "pf_deadband";
        if (!isfinite(cfg->cfg.u.pf.p_min_kw)) return "pf_p_min";
    }
    return NULL;
}

iems_strategy_host_t *iems_strategy_host_create_in(iems_strategy_host_storage_t *storage,
                                                   const iems_strategy_host_config_t *cfg,
                                                   const char **out_error) {
    if (out_error) *out_error = NULL;
    if (!storage) return reject(out_error, "config");
    /* The owner guard runs before the memset: a second create on the live
     * host's own storage must not zero that host. */
    if (g_owner) return reject(out_error, "owner");
    memset(storage, 0, sizeof *storage);
    if (!cfg) return reject(out_error, "config");
    const char *code = validate(cfg);
    if (code) return reject(out_error, code);

    iems_strategy_host_t *host = (iems_strategy_host_t *)(void *)storage->raw;
    host->coord = cfg->coord;
    host->cfg = cfg->cfg;
    host->period_count = cfg->period_count;
    if (host->period_count > 0u) {
        memcpy(host->periods, cfg->periods, host->period_count * sizeof host->periods[0]);
    }
    host->ev_phase = cfg->ev_phase;
    host->beat_ms = cfg->beat_ms ? cfg->beat_ms : 100u;

    host->soc.strategy_type = IEMS_SOC_KEEP_STRATEGY_PERIOD_CTRL;
    host->pf.enabled = cfg->pf_enabled;
    host->ev.phase_cfg = host->ev_phase;
    host->ev.grid_threshold_kw = cfg->ev_grid_threshold_kw;
    host->ev.cp_max_kw = cfg->ev_cp_max_kw;
    /* The user switch is cfg.u.ev.enable alone; the adapter's own enable is
     * always true so two switches cannot mask each other. */
    host->ev.enabled = true;

    host->slot_soc = iems_soc_strategy(&host->soc, &host->soc_descriptor);
    host->slot_economic = iems_coordinator_economic_strategy(host->coord);
    host->slot_anti_rev = iems_coordinator_anti_rev_strategy(host->coord);
    host->slot_pf = iems_pf_strategy(&host->pf);
    host->slot_ev = iems_ev_strategy(&host->ev);
    host->group = (iems_strategy_group_t){
        .soc_keep = host->slot_soc,
        .economic = host->slot_economic,
        .anti_rev = host->slot_anti_rev,
        .pf = host->slot_pf,
        .ev = host->slot_ev,
    };

    g_owner = host;
    return host;
}

void iems_strategy_host_destroy(iems_strategy_host_t *host) {
    if (!host) return;
    if (g_owner == host) g_owner = NULL;
    memset(host, 0, sizeof *host);
}

int iems_strategy_host_step(iems_strategy_host_t *host, const iems_strategy_host_tick_t *tick,
                            iems_strategy_host_output_t *out) {
    if (!host || !tick || !out) return -1;
    if (tick->now_ms == 0u || (host->have_last && tick->now_ms <= host->last_now_ms)) return -1;
    if (tick->pf_unit_count > IEMS_PF_ALLOC_MAX_UNITS) return -1;
    if (tick->pf_unit_count > 0u && (!tick->pf_units || !tick->pf_out_units)) return -1;

    host->pf.q_avail_kvar = tick->q_avail_kvar;
    host->pf.units = tick->pf_units;
    host->pf.unit_count = tick->pf_unit_count;
    host->pf.out_units = tick->pf_out_units;
    host->ev.bess_active = tick->ev_bess_active;
    host->ev.grid_power_stable = tick->ev_grid_power_stable;
    host->ev.max_grid_kw = tick->ev_max_grid_kw;

    iems_coordinator_cycle_port_t port = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    port.grid_q_kvar = tick->grid_q_kvar;
    port.grid_pf = tick->grid_pf;
    port.grid_s_kva = tick->grid_s_kva;
    port.grid_online = tick->grid_online;
    port.all_online = tick->all_online;
    port.any_pcs_online = tick->any_pcs_online;
    port.now_ms = tick->now_ms;
    port.cfg = &host->cfg;
    port.group = &host->group;

    uint8_t hour = 24;
    uint8_t minute = 0;
    if (tick->minute_of_day <= 1439u) {
        hour = (uint8_t)(tick->minute_of_day / 60u);
        minute = (uint8_t)(tick->minute_of_day % 60u);
    }

    if (iems_coordinator_evaluate_cycle_periods_port(
            host->coord, tick->p_grid_kw, tick->p_pv_kw, tick->p_load_kw, tick->p_ev_kw,
            tick->soc_pct, hour, minute, host->periods, host->period_count, &port) != 0) {
        return -1;
    }

    out->pcs_p_kw = host->coord->target_pcs_power_kw;
    out->pcs_q_kvar = host->coord->target_pcs_q_kvar;
    out->has_pcs_q = host->coord->has_pcs_q;
    out->pv_limit_kw = host->coord->target_pv_limit_kw;
    out->ev_limit_kw = host->coord->target_ev_limit_kw;
    out->has_ev_limit = host->coord->has_ev_limit;
    out->group_result = host->coord->last_group_result;
    out->anti_reverse_active = host->coord->is_anti_reverse_active;
    out->demand_shaving_active = host->coord->is_demand_shaving_active;
    out->demand_15min_avg_kw = host->coord->demand_15min_avg_kw;
    out->ts_ms = tick->now_ms;

    host->last_now_ms = tick->now_ms;
    host->have_last = true;
    return 0;
}
