/* ess-pv-pack: 工商业储能 + 分布式光伏 decision core.
 *
 * Evaluation order (fail-closed, protection wins, documented in one place):
 *   1. invalid config        -> all zero, config_error
 *   2. invalid/stale input   -> all zero, invalid
 *   3. PCS offline           -> zero PCS/VPP/shaved, offline; PV curtail
 *                               still computed with absorbed = 0
 *   4. caps + desired        -> desired from anti-reverse protection
 *                               (grid < margin) else demand shaving else 0,
 *                               bounded by SOC caps and protection_cap
 *   5. deadband + ramp       -> non-protection moves only: deadband acts on
 *                               desired first (|desired| < deadband -> 0)
 *                               so a ramped return to standby still obeys
 *                               the slew limit; then ramp; then re-clamp
 *                               via apply_bounds so a ramped move never
 *                               penetrates protection
 *   6. PV limit              -> needed absorb vs target absorption; leftover
 *                               export is curtailed, never hidden
 *   7. VPP capacity          -> up/down headroom around the emitted target
 *   8. demand_shaved         -> delivered demand reduction (<= target)
 *   9. reason                -> fixed priority, see classify_reason()
 *  10. next_state            -> emitted target becomes next prev_target
 */
#include "ess_pv.h"

#include <math.h>

const ess_pv_config_t ess_pv_default_config = {
    .anti_reverse_margin_kw = 10.0,
    .demand_limit_kw = 400.0,
    .soc_min_pct = 10.0,
    .soc_max_pct = 95.0,
    .max_charge_kw = 100.0,
    .max_discharge_kw = 100.0,
    .ramp_kw_per_step = 50.0,
    .deadband_kw = 2.0,
    .stale_limit_ms = 5000u,
};

bool ess_pv_config_valid(const ess_pv_config_t *cfg) {
    if (!cfg) return false;
    return isfinite(cfg->anti_reverse_margin_kw) &&
           cfg->anti_reverse_margin_kw >= 0.0 &&
           isfinite(cfg->demand_limit_kw) && cfg->demand_limit_kw > 0.0 &&
           isfinite(cfg->soc_min_pct) && isfinite(cfg->soc_max_pct) &&
           cfg->soc_min_pct >= 0.0 && cfg->soc_max_pct <= 100.0 &&
           cfg->soc_min_pct < cfg->soc_max_pct &&
           isfinite(cfg->max_charge_kw) && cfg->max_charge_kw > 0.0 &&
           isfinite(cfg->max_discharge_kw) && cfg->max_discharge_kw > 0.0 &&
           isfinite(cfg->ramp_kw_per_step) && cfg->ramp_kw_per_step > 0.0 &&
           isfinite(cfg->deadband_kw) && cfg->deadband_kw >= 0.0 &&
           cfg->stale_limit_ms > 0u;
}

const char *ess_pv_reason_name(ess_pv_reason_t reason) {
    switch (reason) {
    case ESS_PV_REASON_STANDBY: return "standby";
    case ESS_PV_REASON_DEMAND_SHAVE: return "demand_shave";
    case ESS_PV_REASON_ANTI_REVERSE_ABSORB: return "anti_reverse_absorb";
    case ESS_PV_REASON_ANTI_REVERSE_CAP: return "anti_reverse_cap";
    case ESS_PV_REASON_PV_CURTAIL: return "pv_curtail";
    case ESS_PV_REASON_SOC_LIMIT: return "soc_limit";
    case ESS_PV_REASON_OFFLINE: return "offline";
    case ESS_PV_REASON_INVALID: return "invalid";
    case ESS_PV_REASON_CONFIG_ERROR: return "config_error";
    }
    return "unknown";
}

static double clamp(double value, double low, double high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

/* Clamp a desired target into the SOC range and under the anti-reverse
 * protection ceiling. protection_cap < -cap_chg clamps to -cap_chg. */
static double apply_bounds(double value, double cap_chg, double cap_dis,
                           double protection_cap) {
    double bounded = clamp(value, -cap_chg, cap_dis);
    if (bounded > protection_cap) {
        bounded = protection_cap;
        if (bounded < -cap_chg) bounded = -cap_chg;
    }
    return bounded;
}

static double compute_pv_limit(const ess_pv_config_t *cfg,
                               const ess_pv_input_t *input, double target,
                               bool *export_unresolved) {
    double needed_absorb = cfg->anti_reverse_margin_kw - input->grid_kw;
    if (needed_absorb < 0.0) needed_absorb = 0.0;
    double absorbed = -target > 0.0 ? -target : 0.0;
    double unabsorbed = needed_absorb - absorbed;
    if (unabsorbed > 0.0) {
        double limit = input->pv_kw - unabsorbed;
        *export_unresolved = true;
        return limit > 0.0 ? limit : 0.0;
    }
    *export_unresolved = false;
    return input->pv_kw;
}

static ess_pv_decision_t zero_decision(ess_pv_reason_t reason) {
    ess_pv_decision_t out;
    out.target_kw = 0.0;
    out.pv_limit_kw = 0.0;
    out.vpp_up_kw = 0.0;
    out.vpp_down_kw = 0.0;
    out.demand_shaved_kw = 0.0;
    out.export_unresolved = false;
    out.reason = reason;
    out.next_state.prev_target_kw = 0.0;
    return out;
}

ess_pv_decision_t ess_pv_evaluate(const ess_pv_config_t *cfg,
                                  const ess_pv_state_t *state,
                                  const ess_pv_input_t *input) {
    if (!ess_pv_config_valid(cfg)) {
        return zero_decision(ESS_PV_REASON_CONFIG_ERROR);
    }
    if (!state || !input || !input->inputs_valid ||
        !isfinite(state->prev_target_kw) ||
        !isfinite(input->grid_kw) || !isfinite(input->pv_kw) ||
        !isfinite(input->demand_kw) || !isfinite(input->soc_pct) ||
        input->soc_pct < 0.0 || input->soc_pct > 100.0 ||
        input->pv_kw < 0.0 || input->demand_kw < 0.0 ||
        input->age_ms > cfg->stale_limit_ms) {
        return zero_decision(ESS_PV_REASON_INVALID);
    }

    const double margin = cfg->anti_reverse_margin_kw;
    const double cap_dis =
        input->soc_pct <= cfg->soc_min_pct ? 0.0 : cfg->max_discharge_kw;
    const double cap_chg =
        input->soc_pct >= cfg->soc_max_pct ? 0.0 : cfg->max_charge_kw;

    if (!input->pcs_online) {
        ess_pv_decision_t out = zero_decision(ESS_PV_REASON_OFFLINE);
        bool unresolved = false;
        out.pv_limit_kw = compute_pv_limit(cfg, input, 0.0, &unresolved);
        out.export_unresolved = unresolved;
        return out;
    }

    const bool protection = input->grid_kw < margin;
    const double protection_cap = input->grid_kw - margin;
    const double raw_desired =
        protection ? -(margin - input->grid_kw)
        : input->demand_kw > cfg->demand_limit_kw
            ? input->demand_kw - cfg->demand_limit_kw
            : 0.0;
    const double desired =
        apply_bounds(raw_desired, cap_chg, cap_dis, protection_cap);

    double target = desired;
    if (!protection) {
        const double desired_eff =
            fabs(desired) < cfg->deadband_kw ? 0.0 : desired;
        target = clamp(desired_eff,
                       state->prev_target_kw - cfg->ramp_kw_per_step,
                       state->prev_target_kw + cfg->ramp_kw_per_step);
        target = apply_bounds(target, cap_chg, cap_dis, protection_cap);
    }

    bool unresolved = false;
    const double pv_limit = compute_pv_limit(cfg, input, target, &unresolved);
    const double needed_absorb = margin - input->grid_kw;
    const double absorbed = -target > 0.0 ? -target : 0.0;
    const bool unabsorbed =
        needed_absorb > 0.0 && needed_absorb - absorbed > 0.0;

    const double capacity = cap_dis + cap_chg;
    const double up_base = cap_dis < protection_cap ? cap_dis : protection_cap;
    const double shaved_head = target > 0.0 ? target : 0.0;

    ess_pv_decision_t out;
    out.target_kw = target;
    out.pv_limit_kw = pv_limit;
    out.vpp_up_kw = clamp(up_base - target, 0.0, capacity);
    out.vpp_down_kw = clamp(target + cap_chg, 0.0, capacity);
    out.demand_shaved_kw =
        input->demand_kw > cfg->demand_limit_kw
            ? clamp(input->demand_kw - cfg->demand_limit_kw, 0.0, shaved_head)
            : 0.0;
    out.export_unresolved = unresolved;
    if (unabsorbed) {
        out.reason = ESS_PV_REASON_PV_CURTAIL;
    } else if (protection && target < 0.0) {
        out.reason = ESS_PV_REASON_ANTI_REVERSE_ABSORB;
    } else if (input->demand_kw > cfg->demand_limit_kw &&
               input->soc_pct <= cfg->soc_min_pct) {
        out.reason = ESS_PV_REASON_SOC_LIMIT;
    } else if (!protection && target == protection_cap &&
               raw_desired > protection_cap) {
        out.reason = ESS_PV_REASON_ANTI_REVERSE_CAP;
    } else if (input->demand_kw > cfg->demand_limit_kw && target > 0.0) {
        out.reason = ESS_PV_REASON_DEMAND_SHAVE;
    } else {
        out.reason = ESS_PV_REASON_STANDBY;
    }
    out.next_state.prev_target_kw = target;
    return out;
}
