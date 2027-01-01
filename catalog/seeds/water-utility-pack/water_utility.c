/* water-utility-pack pure decision core.  Contract and evaluation order are
 * documented in water_utility.h; default thresholds in wu_default_config are
 * synthetic placeholders, not regulatory or site-tuned values. */
#include "water_utility.h"

#include <math.h>
#include <string.h>

const wu_config_t wu_default_config = {
    .pressure_setpoint_kpa = 350.0,
    .pressure_deadband_kpa = 20.0,
    .pressure_min_kpa = 0.0,
    .pressure_max_kpa = 1000.0,
    .level_low_low_m = 1.0,
    .turbidity_min_ntu = 0.0,
    .turbidity_max_ntu = 1.0,
    .residual_cl_min_mg_l = 0.3,
    .residual_cl_max_mg_l = 4.0,
    .ph_min = 6.5,
    .ph_max = 8.5,
    .stale_limit_s = 60u,
};

bool wu_config_valid(const wu_config_t *cfg) {
    if (!cfg) return false;
    if (!isfinite(cfg->pressure_setpoint_kpa) ||
        !(cfg->pressure_setpoint_kpa > 0.0)) {
        return false;
    }
    if (!isfinite(cfg->pressure_deadband_kpa) ||
        !(cfg->pressure_deadband_kpa >= 0.0) ||
        !(cfg->pressure_deadband_kpa < cfg->pressure_setpoint_kpa)) {
        return false;
    }
    if (!isfinite(cfg->pressure_min_kpa) ||
        !(cfg->pressure_min_kpa >= 0.0) ||
        !isfinite(cfg->pressure_max_kpa) ||
        !(cfg->pressure_min_kpa < cfg->pressure_max_kpa)) {
        return false;
    }
    if (!isfinite(cfg->level_low_low_m) || !(cfg->level_low_low_m >= 0.0)) {
        return false;
    }
    if (!isfinite(cfg->turbidity_min_ntu) ||
        !(cfg->turbidity_min_ntu >= 0.0) ||
        !isfinite(cfg->turbidity_max_ntu) ||
        !(cfg->turbidity_min_ntu < cfg->turbidity_max_ntu)) {
        return false;
    }
    if (!isfinite(cfg->residual_cl_min_mg_l) ||
        !(cfg->residual_cl_min_mg_l >= 0.0) ||
        !isfinite(cfg->residual_cl_max_mg_l) ||
        !(cfg->residual_cl_min_mg_l < cfg->residual_cl_max_mg_l)) {
        return false;
    }
    if (!isfinite(cfg->ph_min) || !isfinite(cfg->ph_max) ||
        !(cfg->ph_min >= 0.0) || !(cfg->ph_max <= 14.0) ||
        !(cfg->ph_min < cfg->ph_max)) {
        return false;
    }
    if (cfg->stale_limit_s == 0u) return false;
    return true;
}

const char *wu_reason_name(wu_reason_t reason) {
    switch (reason) {
    case WU_REASON_DEADBAND:
        return "deadband";
    case WU_REASON_START_PUMP:
        return "start_pump";
    case WU_REASON_STOP_PUMP:
        return "stop_pump";
    case WU_REASON_PRESSURE_LOW_SATURATED:
        return "pressure_low_saturated";
    case WU_REASON_PRESSURE_HIGH_SATURATED:
        return "pressure_high_saturated";
    case WU_REASON_DRY_RUN:
        return "dry_run";
    case WU_REASON_STALE:
        return "stale";
    case WU_REASON_INVALID:
        return "invalid";
    case WU_REASON_CONFIG_ERROR:
        return "config_error";
    }
    return "unknown";
}

const char *wu_pump_cmd_name(wu_pump_cmd_t cmd) {
    switch (cmd) {
    case WU_PUMP_HOLD:
        return "hold";
    case WU_PUMP_START:
        return "start";
    case WU_PUMP_STOP:
        return "stop";
    }
    return "unknown";
}

/* Fail-closed degraded decision: stop every pump, no dry_run latch, invalid
 * leak sentinel, no quality alarms; leak-invalid is always flagged. */
static wu_decision_t degraded_decision(wu_reason_t reason, uint32_t flag) {
    wu_decision_t d;
    memset(&d, 0, sizeof(d));
    for (int i = 0; i < WU_PUMPS; i++) {
        d.pump_cmd[i] = WU_PUMP_STOP;
    }
    d.target_running = 0;
    d.dry_run = false;
    d.leak_rate_pct = WU_LEAK_INVALID_PCT;
    d.leak_valid = false;
    d.alarm_mask = 0u;
    d.flags = flag | WU_FLAG_LEAK_INVALID;
    d.reason = reason;
    return d;
}

static bool input_values_valid(const wu_config_t *cfg,
                               const wu_input_t *in) {
    if (!isfinite(in->flow_m3h) || !(in->flow_m3h >= 0.0)) return false;
    if (!isfinite(in->pressure_kpa) ||
        !(in->pressure_kpa >= cfg->pressure_min_kpa) ||
        !(in->pressure_kpa <= cfg->pressure_max_kpa)) {
        return false;
    }
    if (!isfinite(in->level_m) || !(in->level_m >= 0.0)) return false;
    if (!isfinite(in->turbidity_ntu) || !(in->turbidity_ntu >= 0.0)) {
        return false;
    }
    if (!isfinite(in->residual_cl_mg_l) || !(in->residual_cl_mg_l >= 0.0)) {
        return false;
    }
    if (!isfinite(in->ph) || !(in->ph >= 0.0) || !(in->ph <= 14.0)) {
        return false;
    }
    if (!isfinite(in->supply_m3) || !isfinite(in->billed_m3)) return false;
    for (int i = 0; i < WU_PUMPS; i++) {
        if (!isfinite(in->pump_runtime_h[i]) ||
            !(in->pump_runtime_h[i] >= 0.0)) {
            return false;
        }
    }
    return true;
}

wu_decision_t wu_evaluate(const wu_config_t *cfg, const wu_input_t *input) {
    if (!cfg || !wu_config_valid(cfg)) {
        return degraded_decision(WU_REASON_CONFIG_ERROR,
                                 WU_FLAG_CONFIG_ERROR);
    }
    if (!input) {
        return degraded_decision(WU_REASON_INVALID, WU_FLAG_INPUT_INVALID);
    }
    if (!input->quality_good || input->age_s > cfg->stale_limit_s) {
        return degraded_decision(WU_REASON_STALE, WU_FLAG_STALE);
    }
    if (!input_values_valid(cfg, input)) {
        return degraded_decision(WU_REASON_INVALID, WU_FLAG_INPUT_INVALID);
    }

    wu_decision_t d;
    memset(&d, 0, sizeof(d));
    for (int i = 0; i < WU_PUMPS; i++) {
        d.pump_cmd[i] = WU_PUMP_HOLD;
    }
    d.leak_rate_pct = WU_LEAK_INVALID_PCT;
    d.leak_valid = false;
    d.flags = WU_FLAG_LEAK_INVALID;

    /* Leak-rate estimate: invalid domain never yields a plausible number. */
    if (input->supply_m3 > 0.0 && input->billed_m3 >= 0.0 &&
        input->billed_m3 <= input->supply_m3) {
        d.leak_rate_pct = (input->supply_m3 - input->billed_m3) /
                          input->supply_m3 * 100.0;
        d.leak_valid = true;
        d.flags &= ~WU_FLAG_LEAK_INVALID;
    }

    /* Quality alarms are advisory only and never change pump commands. */
    if (input->turbidity_ntu < cfg->turbidity_min_ntu ||
        input->turbidity_ntu > cfg->turbidity_max_ntu) {
        d.alarm_mask |= WU_ALARM_TURBIDITY;
    }
    if (input->residual_cl_mg_l < cfg->residual_cl_min_mg_l ||
        input->residual_cl_mg_l > cfg->residual_cl_max_mg_l) {
        d.alarm_mask |= WU_ALARM_RESIDUAL_CL;
    }
    if (input->ph < cfg->ph_min || input->ph > cfg->ph_max) {
        d.alarm_mask |= WU_ALARM_PH;
    }

    int running = 0;
    for (int i = 0; i < WU_PUMPS; i++) {
        if (input->pump_running[i]) running++;
    }

    /* Dry-run protection outranks constant-pressure control. */
    if (input->level_m < cfg->level_low_low_m) {
        for (int i = 0; i < WU_PUMPS; i++) {
            d.pump_cmd[i] = WU_PUMP_STOP;
        }
        d.target_running = 0;
        d.dry_run = true;
        d.flags |= WU_FLAG_DRY_RUN;
        d.reason = WU_REASON_DRY_RUN;
        return d;
    }

    const double low =
        cfg->pressure_setpoint_kpa - cfg->pressure_deadband_kpa;
    const double high =
        cfg->pressure_setpoint_kpa + cfg->pressure_deadband_kpa;
    if (input->pressure_kpa < low) {
        int best = -1;
        for (int i = 0; i < WU_PUMPS; i++) {
            if (input->pump_running[i]) continue;
            if (best < 0 ||
                input->pump_runtime_h[i] < input->pump_runtime_h[best]) {
                best = i; /* strict < keeps the lowest index on ties */
            }
        }
        if (best >= 0) {
            d.pump_cmd[best] = WU_PUMP_START;
            d.target_running = running + 1;
            d.reason = WU_REASON_START_PUMP;
        } else {
            d.target_running = running;
            d.reason = WU_REASON_PRESSURE_LOW_SATURATED;
        }
    } else if (input->pressure_kpa > high) {
        int best = -1;
        for (int i = 0; i < WU_PUMPS; i++) {
            if (!input->pump_running[i]) continue;
            if (best < 0 ||
                input->pump_runtime_h[i] > input->pump_runtime_h[best]) {
                best = i; /* strict > keeps the lowest index on ties */
            }
        }
        if (best >= 0) {
            d.pump_cmd[best] = WU_PUMP_STOP;
            d.target_running = running - 1;
            d.reason = WU_REASON_STOP_PUMP;
        } else {
            d.target_running = running;
            d.reason = WU_REASON_PRESSURE_HIGH_SATURATED;
        }
    } else {
        d.target_running = running;
        d.reason = WU_REASON_DEADBAND;
    }
    return d;
}
