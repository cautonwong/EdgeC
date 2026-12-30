/* iems-demand-control: 需量控制 + 防逆流 + 峰谷调度 decision core.
 *
 * Evaluation order (protection last-wins, economics first):
 *   1. invalid input            -> standby 0, immediate (no ramp)
 *   2. TOU baseline             -> period target (first match wins)
 *   3. demand overlay           -> discharge at least the over-limit
 *                                  amount; latched with a release band;
 *                                  charging inhibited near the limit
 *   4. caps, deadband, ramp     -> economics move is shaped first, so
 *                                  a ramped-down discharge cannot slip
 *                                  past the protection gates below
 *   5. anti-reverse cap         -> predicted grid import after the PCS
 *                                  move stays >= anti_reverse_kw; an
 *                                  already-exporting site is pulled
 *                                  back by forced absorption
 *   6. SOC gates                -> no discharge at/below soc_min, no
 *                                  charge at/above soc_max; an export
 *                                  that then cannot be absorbed is
 *                                  flagged export_unresolved, not hidden;
 *                                  protection moves (1, 5, 6) apply at
 *                                  once, bypassing the ramp
 */
#include "demand_control.h"

#include <math.h>

static const idc_period_t kDefaultPeriods[] = {
    {0u, 7u * 3600u, -60.0, IDC_PRICE_VALLEY},
    {7u * 3600u, 8u * 3600u, 0.0, IDC_PRICE_FLAT},
    {8u * 3600u, 11u * 3600u, 80.0, IDC_PRICE_PEAK},
    {11u * 3600u, 13u * 3600u, 0.0, IDC_PRICE_FLAT},
    {13u * 3600u, 17u * 3600u, 80.0, IDC_PRICE_PEAK},
    {17u * 3600u, 19u * 3600u, 0.0, IDC_PRICE_FLAT},
    {19u * 3600u, 21u * 3600u, 100.0, IDC_PRICE_TOP},
    {21u * 3600u, 23u * 3600u, 0.0, IDC_PRICE_FLAT},
    {23u * 3600u, 24u * 3600u, -60.0, IDC_PRICE_VALLEY},
};

const idc_config_t idc_default_config = {
    .periods = kDefaultPeriods,
    .period_count = sizeof(kDefaultPeriods) / sizeof(kDefaultPeriods[0]),
    .demand_limit_kw = 400.0,
    .demand_release_kw = 20.0,
    .anti_reverse_kw = 10.0,
    .soc_min_pct = 10.0,
    .soc_max_pct = 95.0,
    .max_charge_kw = 100.0,
    .max_discharge_kw = 100.0,
    .ramp_kw_per_step = 100.0,
    .deadband_kw = 2.0,
};

const char *idc_reason_name(idc_reason_t reason) {
    switch (reason) {
    case IDC_REASON_TOU_CHARGE: return "tou_charge";
    case IDC_REASON_TOU_DISCHARGE: return "tou_discharge";
    case IDC_REASON_TOU_STANDBY: return "tou_standby";
    case IDC_REASON_DEMAND_DISCHARGE: return "demand_discharge";
    case IDC_REASON_DEMAND_CHARGE_INHIBIT: return "demand_charge_inhibit";
    case IDC_REASON_ANTI_REVERSE: return "anti_reverse";
    case IDC_REASON_SOC_LIMIT: return "soc_limit";
    case IDC_REASON_NO_PERIOD: return "no_period";
    case IDC_REASON_INVALID: return "invalid";
    case IDC_REASON_NONE: return "none";
    }
    return "unknown";
}

static double clamp(double value, double low, double high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

static const idc_period_t *find_period(const idc_config_t *cfg, uint32_t second_of_day) {
    for (size_t i = 0; i < cfg->period_count; i++) {
        const idc_period_t *period = &cfg->periods[i];
        if (period->start_sec == period->end_sec) continue; /* invalid row */
        bool match = period->end_sec > period->start_sec
                         ? (second_of_day >= period->start_sec &&
                            second_of_day < period->end_sec)
                         : (second_of_day >= period->start_sec ||
                            second_of_day < period->end_sec);
        if (match) return period;
    }
    return NULL;
}

static bool config_valid(const idc_config_t *cfg) {
    return cfg && cfg->periods && cfg->period_count > 0 &&
           isfinite(cfg->demand_limit_kw) && cfg->demand_limit_kw >= 0.0 &&
           isfinite(cfg->demand_release_kw) && cfg->demand_release_kw >= 0.0 &&
           cfg->demand_release_kw <= cfg->demand_limit_kw &&
           isfinite(cfg->anti_reverse_kw) && cfg->anti_reverse_kw >= 0.0 &&
           isfinite(cfg->soc_min_pct) && isfinite(cfg->soc_max_pct) &&
           cfg->soc_min_pct >= 0.0 && cfg->soc_max_pct <= 100.0 &&
           cfg->soc_min_pct < cfg->soc_max_pct && isfinite(cfg->max_charge_kw) &&
           cfg->max_charge_kw >= 0.0 && isfinite(cfg->max_discharge_kw) &&
           cfg->max_discharge_kw >= 0.0 && isfinite(cfg->ramp_kw_per_step) &&
           cfg->ramp_kw_per_step > 0.0 && isfinite(cfg->deadband_kw) &&
           cfg->deadband_kw >= 0.0;
}

idc_decision_t idc_evaluate(const idc_config_t *cfg, const idc_state_t *state,
                            const idc_input_t *input) {
    idc_decision_t out;
    out.target_kw = 0.0;
    out.reason = IDC_REASON_INVALID;
    out.price_class = IDC_PRICE_NONE;
    out.demand_active = false;
    out.export_unresolved = false;
    out.next_state.prev_target_kw = 0.0;
    out.next_state.demand_latched = state ? state->demand_latched : false;

    if (!config_valid(cfg) || !state || !input || !input->inputs_valid ||
        input->second_of_day >= 86400u || !isfinite(input->grid_kw) ||
        !isfinite(input->demand_kw) || !isfinite(input->soc_pct) ||
        input->soc_pct < 0.0 || input->soc_pct > 100.0 ||
        !isfinite(state->prev_target_kw)) {
        /* Fail-safe standby, applied immediately: a PCS holding its last
         * target on stale/bad measurements is the unsafe outcome. The
         * demand latch is preserved so recovery does not re-trigger. */
        return out;
    }

    const idc_period_t *period = find_period(cfg, input->second_of_day);
    if (!period) {
        out.reason = IDC_REASON_NO_PERIOD;
        out.next_state.prev_target_kw = 0.0;
        return out;
    }
    out.price_class = period->price_class;
    double target = period->target_kw;
    out.reason = target < 0.0 ? IDC_REASON_TOU_CHARGE
                 : target > 0.0 ? IDC_REASON_TOU_DISCHARGE
                                : IDC_REASON_TOU_STANDBY;

    /* Demand overlay: the metric is the worse of instantaneous grid and
     * the windowed demand statistic, so a spike the window has not yet
     * averaged in still discharges in time. */
    double metric = input->grid_kw > input->demand_kw ? input->grid_kw : input->demand_kw;
    bool latched = state->demand_latched;
    if (metric > cfg->demand_limit_kw) {
        latched = true;
        double required = metric - cfg->demand_limit_kw;
        if (required > target) {
            target = required;
            out.reason = IDC_REASON_DEMAND_DISCHARGE;
        }
    } else if (latched && metric > cfg->demand_limit_kw - cfg->demand_release_kw) {
        double required = metric - (cfg->demand_limit_kw - cfg->demand_release_kw);
        if (required > target) {
            target = required;
            out.reason = IDC_REASON_DEMAND_DISCHARGE;
        }
    } else {
        latched = false;
        if (target < 0.0 && metric > cfg->demand_limit_kw - cfg->demand_release_kw) {
            target = 0.0;
            out.reason = IDC_REASON_DEMAND_CHARGE_INHIBIT;
        }
    }
    out.demand_active = latched;
    out.next_state.demand_latched = latched;

    /* Shape the economics move first (caps, deadband, ramp).  Protection
     * gates below then see the actual output: previously the ramp ran
     * last, so prev=80 -> flat 0 with ramp=20 emitted 60 kW straight
     * through the anti-reverse cap and the SOC floor. */
    target = clamp(target, -cfg->max_charge_kw, cfg->max_discharge_kw);
    if (fabs(target) < cfg->deadband_kw) target = 0.0;
    {
        double delta = target - state->prev_target_kw;
        if (delta > cfg->ramp_kw_per_step) {
            target = state->prev_target_kw + cfg->ramp_kw_per_step;
        } else if (delta < -cfg->ramp_kw_per_step) {
            target = state->prev_target_kw - cfg->ramp_kw_per_step;
        }
        target = clamp(target, -cfg->max_charge_kw, cfg->max_discharge_kw);
    }

    /* Anti-reverse cap: predicted import = grid - target (discharge
     * reduces import, charge increases it). The cap is a protection
     * move: it also forces absorption when already exporting. */
    double target_cap = input->grid_kw - cfg->anti_reverse_kw;
    if (target > target_cap) {
        target = target_cap;
        out.reason = IDC_REASON_ANTI_REVERSE;
    }
    target = clamp(target, -cfg->max_charge_kw, cfg->max_discharge_kw);

    /* SOC gates are hard battery protection and win over the cap; an
     * export that survives because the battery is full is surfaced. */
    if (target > 0.0 && input->soc_pct <= cfg->soc_min_pct) {
        target = 0.0;
        out.reason = IDC_REASON_SOC_LIMIT;
    } else if (target < 0.0 && input->soc_pct >= cfg->soc_max_pct) {
        target = 0.0;
        out.reason = IDC_REASON_SOC_LIMIT;
    }
    if (input->grid_kw - target < 0.0) out.export_unresolved = true;

    out.target_kw = target;
    out.next_state.prev_target_kw = target;
    return out;
}
