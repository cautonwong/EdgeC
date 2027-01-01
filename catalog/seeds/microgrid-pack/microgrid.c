/* microgrid-pack: 园区微电网 / 源网荷储 decision core.
 *
 * Evaluation order (fail-closed, documented in one place):
 *   1. invalid config -> all zero, config_error, state untouched
 *   2. NULL/invalid/stale input -> all zero, invalid, state untouched
 *      (bad data never advances island/resync counters)
 *   3. bus de-energized -> BLACK_START_PLACEHOLDER: zero ESS/PV/PCC/VPP,
 *      shed tier2+tier3, counters cleared; never claims a black start
 *   4. bus energized -> mode from carried state (placeholder resolves to
 *      grid_connected if grid_available else islanded):
 *        grid_connected: grid_available resets bad; else bad++;
 *          bad < confirm -> hold in grid_connected, grid numbers,
 *          reason=grid_disturbance_hold; bad >= confirm -> island this
 *          step using island numbers, counters cleared.
 *        islanded: grid_available -> good++ else good=0;
 *          good >= confirm -> grid this step, resync_ready=true,
 *          reason=resync, counters cleared; else island numbers.
 *   5. grid coordination: import limit (ESS discharge -> shed tier3 ->
 *      tier2 -> unresolved), export limit (ESS charge -> PV curtail ->
 *      export_unresolved), else standby; VPP only in grid-connected.
 *   6. island coordination: PCC=0, VPP=0; net > 0 ESS discharge then shed
 *      tier3 -> tier2 (tier1 never shed); net < 0 ESS charge then PV
 *      curtail (reason island_curtail when limit < pv_kw); net=0
 *      balance.
 */
#include "microgrid.h"

#include <math.h>

const microgrid_config_t microgrid_default_config = {
    .pcc_import_limit_kw = 500.0,
    .pcc_export_limit_kw = 100.0,
    .ess_max_charge_kw = 200.0,
    .ess_max_discharge_kw = 200.0,
    .soc_min_pct = 20.0,
    .soc_max_pct = 90.0,
    .pv_capacity_kw = 400.0,
    .grid_bad_confirm_steps = 3u,
    .grid_good_confirm_steps = 5u,
    .stale_limit_ms = 5000u,
};

bool microgrid_config_valid(const microgrid_config_t *cfg) {
    if (!cfg) return false;
    return isfinite(cfg->pcc_import_limit_kw) &&
           cfg->pcc_import_limit_kw > 0.0 &&
           isfinite(cfg->pcc_export_limit_kw) &&
           cfg->pcc_export_limit_kw > 0.0 &&
           isfinite(cfg->ess_max_charge_kw) &&
           cfg->ess_max_charge_kw > 0.0 &&
           isfinite(cfg->ess_max_discharge_kw) &&
           cfg->ess_max_discharge_kw > 0.0 &&
           isfinite(cfg->soc_min_pct) && isfinite(cfg->soc_max_pct) &&
           cfg->soc_min_pct >= 0.0 && cfg->soc_max_pct <= 100.0 &&
           cfg->soc_min_pct < cfg->soc_max_pct &&
           isfinite(cfg->pv_capacity_kw) && cfg->pv_capacity_kw > 0.0 &&
           cfg->grid_bad_confirm_steps >= 1u &&
           cfg->grid_good_confirm_steps >= 1u &&
           cfg->stale_limit_ms > 0u;
}

const char *microgrid_reason_name(microgrid_reason_t reason) {
    switch (reason) {
    case MICROGRID_REASON_STANDBY: return "standby";
    case MICROGRID_REASON_IMPORT_LIMIT: return "import_limit";
    case MICROGRID_REASON_EXPORT_LIMIT: return "export_limit";
    case MICROGRID_REASON_ISLAND_BALANCE: return "island_balance";
    case MICROGRID_REASON_ISLAND_SHED: return "island_shed";
    case MICROGRID_REASON_ISLAND_CURTAIL: return "island_curtail";
    case MICROGRID_REASON_GRID_DISTURBANCE_HOLD:
        return "grid_disturbance_hold";
    case MICROGRID_REASON_RESYNC: return "resync";
    case MICROGRID_REASON_BLACK_START_PLACEHOLDER:
        return "black_start_placeholder";
    case MICROGRID_REASON_OFFLINE: return "offline";
    case MICROGRID_REASON_INVALID: return "invalid";
    case MICROGRID_REASON_CONFIG_ERROR: return "config_error";
    }
    return "unknown";
}

const char *microgrid_mode_name(microgrid_mode_t mode) {
    switch (mode) {
    case MICROGRID_MODE_GRID_CONNECTED: return "grid_connected";
    case MICROGRID_MODE_ISLANDED: return "islanded";
    case MICROGRID_MODE_BLACK_START_PLACEHOLDER:
        return "black_start_placeholder";
    }
    return "unknown";
}

static double min_d(double a, double b) { return a < b ? a : b; }

static double max_d(double a, double b) { return a > b ? a : b; }

static microgrid_state_t effective_state(const microgrid_state_t *state) {
    microgrid_state_t s;
    if (!state) {
        s.mode = MICROGRID_MODE_GRID_CONNECTED;
        s.bad_steps = 0u;
        s.good_steps = 0u;
        return s;
    }
    s = *state;
    if (s.mode != MICROGRID_MODE_GRID_CONNECTED &&
        s.mode != MICROGRID_MODE_ISLANDED &&
        s.mode != MICROGRID_MODE_BLACK_START_PLACEHOLDER) {
        s.mode = MICROGRID_MODE_GRID_CONNECTED;
    }
    return s;
}

static microgrid_decision_t zero_decision(microgrid_reason_t reason,
                                          const microgrid_state_t *state) {
    microgrid_decision_t out;
    out.mode = state->mode;
    out.ess_target_kw = 0.0;
    out.pv_limit_kw = 0.0;
    out.shed_tier2_kw = 0.0;
    out.shed_tier3_kw = 0.0;
    out.pcc_target_kw = 0.0;
    out.vpp_up_kw = 0.0;
    out.vpp_down_kw = 0.0;
    out.resync_ready = false;
    out.deficit_unresolved = false;
    out.export_unresolved = false;
    out.black_start_placeholder = false;
    out.ess_offline = false;
    out.reason = reason;
    out.next_state = *state;
    return out;
}

static void clear_flags(microgrid_decision_t *out) {
    out->resync_ready = false;
    out->deficit_unresolved = false;
    out->export_unresolved = false;
    out->black_start_placeholder = false;
}

/* Grid-connected coordination. Fills all power outputs and reason;
 * caller sets mode/state/flags. */
static void grid_coordination(const microgrid_config_t *cfg,
                              const microgrid_input_t *input,
                              double discharge_cap, double charge_cap,
                              microgrid_decision_t *out) {
    const double load_total = input->load_critical_kw +
                              input->load_tier2_kw + input->load_tier3_kw;
    const double net = load_total - input->pv_kw;
    double ess = 0.0;
    double shed2 = 0.0;
    double shed3 = 0.0;
    double pv_limit = cfg->pv_capacity_kw;
    double pcc = net;
    bool deficit_unresolved = false;
    bool export_unresolved = false;
    microgrid_reason_t reason = MICROGRID_REASON_STANDBY;

    if (net > cfg->pcc_import_limit_kw) {
        const double deficit_need = net - cfg->pcc_import_limit_kw;
        ess = min_d(deficit_need, discharge_cap);
        double rem = deficit_need - ess;
        shed3 = min_d(input->load_tier3_kw, rem);
        rem -= shed3;
        shed2 = min_d(input->load_tier2_kw, rem);
        rem -= shed2;
        deficit_unresolved = rem > 1e-12;
        pv_limit = cfg->pv_capacity_kw;
        pcc = net - ess - shed2 - shed3;
        reason = MICROGRID_REASON_IMPORT_LIMIT;
    } else if (net < -cfg->pcc_export_limit_kw) {
        const double surplus = -net - cfg->pcc_export_limit_kw;
        const double charge = min_d(surplus, charge_cap);
        ess = -charge;
        const double remaining = surplus - charge;
        if (remaining > input->pv_kw) {
            pv_limit = 0.0;
            export_unresolved = true;
        } else {
            pv_limit = input->pv_kw - remaining;
        }
        pcc = load_total - min_d(input->pv_kw, pv_limit) - ess;
        reason = MICROGRID_REASON_EXPORT_LIMIT;
    } else {
        ess = 0.0;
        pv_limit = cfg->pv_capacity_kw;
        pcc = net;
        reason = MICROGRID_REASON_STANDBY;
    }

    const double ess_dis = max_d(ess, 0.0);
    const double ess_chg = max_d(-ess, 0.0);
    out->ess_target_kw = ess;
    out->pv_limit_kw = pv_limit;
    out->shed_tier2_kw = shed2;
    out->shed_tier3_kw = shed3;
    out->pcc_target_kw = pcc;
    out->reason = reason;
    clear_flags(out);
    out->deficit_unresolved = deficit_unresolved;
    out->export_unresolved = export_unresolved;
    out->vpp_up_kw = max_d(0.0, discharge_cap - ess_dis) +
                     (input->load_tier2_kw - shed2) +
                     (input->load_tier3_kw - shed3);
    out->vpp_down_kw = max_d(0.0, charge_cap - ess_chg) + input->pv_kw;
}

/* Islanded coordination: PCC open, no VPP reporting. */
static void island_coordination(const microgrid_config_t *cfg,
                                const microgrid_input_t *input,
                                double discharge_cap, double charge_cap,
                                microgrid_decision_t *out) {
    const double load_total = input->load_critical_kw +
                              input->load_tier2_kw + input->load_tier3_kw;
    const double net = load_total - input->pv_kw;
    double ess = 0.0;
    double shed2 = 0.0;
    double shed3 = 0.0;
    double pv_limit = cfg->pv_capacity_kw;
    bool deficit_unresolved = false;
    microgrid_reason_t reason = MICROGRID_REASON_ISLAND_BALANCE;

    if (net > 0.0) {
        ess = min_d(net, discharge_cap);
        double rem = net - ess;
        shed3 = min_d(input->load_tier3_kw, rem);
        rem -= shed3;
        shed2 = min_d(input->load_tier2_kw, rem);
        rem -= shed2;
        deficit_unresolved = rem > 1e-12;
        pv_limit = cfg->pv_capacity_kw;
        reason = (shed2 + shed3 > 1e-12) ? MICROGRID_REASON_ISLAND_SHED
                                         : MICROGRID_REASON_ISLAND_BALANCE;
    } else if (net < 0.0) {
        const double charge = min_d(-net, charge_cap);
        ess = -charge;
        double limit = input->pv_kw - (-net - charge);
        if (limit < 0.0) limit = 0.0;
        pv_limit = limit;
        reason = limit < input->pv_kw - 1e-12
                     ? MICROGRID_REASON_ISLAND_CURTAIL
                     : MICROGRID_REASON_ISLAND_BALANCE;
    } else {
        ess = 0.0;
        pv_limit = cfg->pv_capacity_kw;
        reason = MICROGRID_REASON_ISLAND_BALANCE;
    }

    out->ess_target_kw = ess;
    out->pv_limit_kw = pv_limit;
    out->shed_tier2_kw = shed2;
    out->shed_tier3_kw = shed3;
    out->pcc_target_kw = 0.0;
    out->vpp_up_kw = 0.0;
    out->vpp_down_kw = 0.0;
    out->deficit_unresolved = deficit_unresolved;
    out->export_unresolved = false;
    out->reason = reason;
    clear_flags(out);
    out->deficit_unresolved = deficit_unresolved;
}

microgrid_decision_t microgrid_evaluate(const microgrid_config_t *cfg,
                                        const microgrid_state_t *state,
                                        const microgrid_input_t *input) {
    const microgrid_state_t state_in = effective_state(state);

    if (!microgrid_config_valid(cfg)) {
        return zero_decision(MICROGRID_REASON_CONFIG_ERROR, &state_in);
    }
    if (!input || !input->inputs_valid ||
        !isfinite(input->pv_kw) || !isfinite(input->soc_pct) ||
        !isfinite(input->load_critical_kw) ||
        !isfinite(input->load_tier2_kw) ||
        !isfinite(input->load_tier3_kw) ||
        input->pv_kw < 0.0 || input->load_critical_kw < 0.0 ||
        input->load_tier2_kw < 0.0 || input->load_tier3_kw < 0.0 ||
        input->soc_pct < 0.0 || input->soc_pct > 100.0 ||
        input->age_ms > cfg->stale_limit_ms) {
        return zero_decision(MICROGRID_REASON_INVALID, &state_in);
    }

    const double discharge_cap =
        (input->ess_online && input->soc_pct > cfg->soc_min_pct)
            ? cfg->ess_max_discharge_kw
            : 0.0;
    const double charge_cap =
        (input->ess_online && input->soc_pct < cfg->soc_max_pct)
            ? cfg->ess_max_charge_kw
            : 0.0;

    microgrid_decision_t out;
    out.mode = state_in.mode;
    out.ess_target_kw = 0.0;
    out.pv_limit_kw = 0.0;
    out.shed_tier2_kw = 0.0;
    out.shed_tier3_kw = 0.0;
    out.pcc_target_kw = 0.0;
    out.vpp_up_kw = 0.0;
    out.vpp_down_kw = 0.0;
    out.resync_ready = false;
    out.deficit_unresolved = false;
    out.export_unresolved = false;
    out.black_start_placeholder = false;
    out.ess_offline = !input->ess_online;
    out.reason = MICROGRID_REASON_STANDBY;
    out.next_state = state_in;

    /* Bus de-energized: black-start placeholder only. No voltage build,
     * no synchronization, no breaker command; counters cleared. */
    if (!input->bus_energized) {
        out.mode = MICROGRID_MODE_BLACK_START_PLACEHOLDER;
        out.ess_target_kw = 0.0;
        out.pv_limit_kw = 0.0;
        out.shed_tier2_kw = input->load_tier2_kw;
        out.shed_tier3_kw = input->load_tier3_kw;
        out.pcc_target_kw = 0.0;
        out.vpp_up_kw = 0.0;
        out.vpp_down_kw = 0.0;
        out.black_start_placeholder = true;
        out.reason = MICROGRID_REASON_BLACK_START_PLACEHOLDER;
        out.next_state.mode = MICROGRID_MODE_BLACK_START_PLACEHOLDER;
        out.next_state.bad_steps = 0u;
        out.next_state.good_steps = 0u;
        return out;
    }

    const bool grid_available = input->grid_voltage_ok &&
                                input->grid_freq_ok &&
                                input->pcc_breaker_closed;

    microgrid_mode_t active_mode = state_in.mode;
    if (active_mode == MICROGRID_MODE_BLACK_START_PLACEHOLDER) {
        active_mode = grid_available ? MICROGRID_MODE_GRID_CONNECTED
                                     : MICROGRID_MODE_ISLANDED;
    }

    if (active_mode == MICROGRID_MODE_GRID_CONNECTED) {
        if (grid_available) {
            grid_coordination(cfg, input, discharge_cap, charge_cap, &out);
            out.mode = MICROGRID_MODE_GRID_CONNECTED;
            out.next_state.mode = MICROGRID_MODE_GRID_CONNECTED;
            out.next_state.bad_steps = 0u;
            out.next_state.good_steps = 0u;
        } else {
            const uint32_t bad = state_in.bad_steps < UINT32_MAX
                                     ? state_in.bad_steps + 1u
                                     : UINT32_MAX;
            if (bad < cfg->grid_bad_confirm_steps) {
                grid_coordination(cfg, input, discharge_cap, charge_cap,
                                  &out);
                out.reason = MICROGRID_REASON_GRID_DISTURBANCE_HOLD;
                out.mode = MICROGRID_MODE_GRID_CONNECTED;
                out.next_state.mode = MICROGRID_MODE_GRID_CONNECTED;
                out.next_state.bad_steps = bad;
                out.next_state.good_steps = 0u;
            } else {
                island_coordination(cfg, input, discharge_cap, charge_cap,
                                    &out);
                out.mode = MICROGRID_MODE_ISLANDED;
                out.next_state.mode = MICROGRID_MODE_ISLANDED;
                out.next_state.bad_steps = 0u;
                out.next_state.good_steps = 0u;
            }
        }
    } else { /* MICROGRID_MODE_ISLANDED */
        if (grid_available) {
            const uint32_t good = state_in.good_steps < UINT32_MAX
                                      ? state_in.good_steps + 1u
                                      : UINT32_MAX;
            if (good >= cfg->grid_good_confirm_steps) {
                grid_coordination(cfg, input, discharge_cap, charge_cap,
                                  &out);
                out.reason = MICROGRID_REASON_RESYNC;
                out.resync_ready = true;
                out.mode = MICROGRID_MODE_GRID_CONNECTED;
                out.next_state.mode = MICROGRID_MODE_GRID_CONNECTED;
                out.next_state.bad_steps = 0u;
                out.next_state.good_steps = 0u;
            } else {
                island_coordination(cfg, input, discharge_cap, charge_cap,
                                    &out);
                out.mode = MICROGRID_MODE_ISLANDED;
                out.next_state.mode = MICROGRID_MODE_ISLANDED;
                out.next_state.bad_steps = 0u;
                out.next_state.good_steps = good;
            }
        } else {
            island_coordination(cfg, input, discharge_cap, charge_cap, &out);
            out.mode = MICROGRID_MODE_ISLANDED;
            out.next_state.mode = MICROGRID_MODE_ISLANDED;
            out.next_state.bad_steps = 0u;
            out.next_state.good_steps = 0u;
        }
    }
    return out;
}
