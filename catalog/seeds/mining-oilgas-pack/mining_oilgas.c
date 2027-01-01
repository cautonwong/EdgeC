/* mining-oilgas-pack decision core.  Pure C11: no IO, no clock, no heap, no
 * writable globals.  Evaluation order and fail-closed rules are documented
 * once in mining_oilgas.h.  Gas output is an alarm surface only; this core
 * has no control/interlock/trip path. */
#include "mining_oilgas.h"

const mining_oilgas_config_t mining_oilgas_default_config = {
    .demand_cap_kw = 120.0,
    .ch4_warn_pct_lel = 20.0,
    .ch4_alarm_pct_lel = 40.0,
    .h2s_warn_ppm = 10.0,
    .h2s_alarm_ppm = 20.0,
    .stale_limit_ms = 5000.0,
};

/* True only for finite doubles: NaN and +/-Inf make x - x non-zero (NaN). */
static bool finite_d(double x) {
    return (x - x) == 0.0;
}

bool mining_oilgas_config_valid(const mining_oilgas_config_t *cfg) {
    if (!cfg) return false;
    if (!finite_d(cfg->demand_cap_kw) || cfg->demand_cap_kw <= 0.0) {
        return false;
    }
    if (!finite_d(cfg->ch4_warn_pct_lel) || cfg->ch4_warn_pct_lel < 0.0) {
        return false;
    }
    if (!finite_d(cfg->ch4_alarm_pct_lel) || cfg->ch4_alarm_pct_lel < 0.0) {
        return false;
    }
    if (!finite_d(cfg->h2s_warn_ppm) || cfg->h2s_warn_ppm < 0.0) {
        return false;
    }
    if (!finite_d(cfg->h2s_alarm_ppm) || cfg->h2s_alarm_ppm < 0.0) {
        return false;
    }
    if (!finite_d(cfg->stale_limit_ms) || cfg->stale_limit_ms <= 0.0) {
        return false;
    }
    if (cfg->ch4_warn_pct_lel >= cfg->ch4_alarm_pct_lel) return false;
    if (cfg->h2s_warn_ppm >= cfg->h2s_alarm_ppm) return false;
    if (cfg->ch4_alarm_pct_lel > 100.0) return false;
    if (cfg->h2s_alarm_ppm > 100.0) return false;
    return true;
}

static bool inputs_valid(const mining_oilgas_config_t *cfg,
                         const mining_oilgas_input_t *in) {
    if (!in) return false;
    if (!in->inputs_valid) return false;
    if (!finite_d(in->pumpjack_kw) || !finite_d(in->compressor_kw) ||
        !finite_d(in->vent_fan_kw)) {
        return false;
    }
    if (in->pumpjack_kw < 0.0 || in->compressor_kw < 0.0 ||
        in->vent_fan_kw < 0.0) {
        return false;
    }
    if (!finite_d(in->ch4_pct_lel) || !finite_d(in->h2s_ppm)) return false;
    if (in->ch4_pct_lel < 0.0 || in->h2s_ppm < 0.0) return false;
    if (!finite_d(in->age_ms) || !finite_d(in->dt_s)) return false;
    if (in->age_ms > cfg->stale_limit_ms) return false;
    if (!in->gas_online) return false;
    if (in->dt_s <= 0.0 || in->dt_s > 3600.0) return false;
    return true;
}

static int classify_gas(double value, double warn, double alarm,
                        bool *overrange) {
    if (value > 100.0) {
        /* Overrange fails toward alarm, never toward normal. */
        if (overrange) *overrange = true;
        return MINING_OILGAS_LEVEL_ALARM;
    }
    if (value >= alarm) return MINING_OILGAS_LEVEL_ALARM;
    if (value >= warn) return MINING_OILGAS_LEVEL_WARN;
    return MINING_OILGAS_LEVEL_NORMAL;
}

mining_oilgas_output_t mining_oilgas_evaluate(
    const mining_oilgas_config_t *cfg, const mining_oilgas_input_t *in,
    mining_oilgas_state_t *state) {
    const double frozen_energy = state ? state->energy_kwh : 0.0;
    const double frozen_peak = state ? state->peak_kw : 0.0;
    mining_oilgas_output_t out = {
        .valid = false,
        .total_kw = 0.0,
        .energy_kwh = frozen_energy,
        .peak_kw = frozen_peak,
        .headroom_kw = 0.0,
        .shed_advisory_kw = 0.0,
        .ch4_level = MINING_OILGAS_LEVEL_UNKNOWN,
        .h2s_level = MINING_OILGAS_LEVEL_UNKNOWN,
        .gas_alarm_level = MINING_OILGAS_LEVEL_UNKNOWN,
        .degraded = false,
        .overrange = false,
        .reason = MINING_OILGAS_REASON_CONFIG_ERROR,
    };
    if (!mining_oilgas_config_valid(cfg)) {
        out.reason = MINING_OILGAS_REASON_CONFIG_ERROR;
        return out;
    }
    if (!inputs_valid(cfg, in)) {
        out.reason = MINING_OILGAS_REASON_INVALID;
        return out;
    }

    const double total =
        (in->pumpjack_online ? in->pumpjack_kw : 0.0) +
        (in->compressor_online ? in->compressor_kw : 0.0) +
        (in->vent_fan_online ? in->vent_fan_kw : 0.0);
    const bool degraded = !(in->pumpjack_online && in->compressor_online &&
                            in->vent_fan_online);
    const double energy =
        frozen_energy + total * in->dt_s / 3600.0;
    const double peak = total > frozen_peak ? total : frozen_peak;
    if (state) {
        state->energy_kwh = energy;
        state->peak_kw = peak;
    }

    bool ch4_over = false;
    bool h2s_over = false;
    const int ch4_level = classify_gas(in->ch4_pct_lel,
                                       cfg->ch4_warn_pct_lel,
                                       cfg->ch4_alarm_pct_lel, &ch4_over);
    const int h2s_level = classify_gas(in->h2s_ppm, cfg->h2s_warn_ppm,
                                       cfg->h2s_alarm_ppm, &h2s_over);

    out.valid = true;
    out.total_kw = total;
    out.energy_kwh = energy;
    out.peak_kw = peak;
    out.headroom_kw = cfg->demand_cap_kw - total;
    out.shed_advisory_kw =
        total > cfg->demand_cap_kw ? total - cfg->demand_cap_kw : 0.0;
    out.ch4_level = ch4_level;
    out.h2s_level = h2s_level;
    out.gas_alarm_level = ch4_level > h2s_level ? ch4_level : h2s_level;
    out.degraded = degraded;
    out.overrange = ch4_over || h2s_over;
    out.reason = degraded ? MINING_OILGAS_REASON_DEGRADED_OFFLINE
                          : MINING_OILGAS_REASON_OK;
    return out;
}

const char *mining_oilgas_reason_name(mining_oilgas_reason_t reason) {
    switch (reason) {
        case MINING_OILGAS_REASON_OK:
            return "ok";
        case MINING_OILGAS_REASON_DEGRADED_OFFLINE:
            return "degraded_offline";
        case MINING_OILGAS_REASON_INVALID:
            return "invalid";
        case MINING_OILGAS_REASON_CONFIG_ERROR:
            return "config_error";
    }
    return "unknown";
}
