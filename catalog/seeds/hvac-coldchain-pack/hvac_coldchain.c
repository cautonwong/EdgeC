/* hvac-coldchain-pack seed: cold-chain multi-zone temperature adjudication +
 * AHU energy-saving advisory state machine, pure C11 decision core.
 *
 * Pipeline (all validation is fail-closed and never advances state):
 *   1. config validation (null / finite / ranges / hysteresis fit)
 *   2. state validation (magic, enum, finite accumulators, continuous <=
 *      cumulative)
 *   3. input validation (quality, finite, plausibility range, dt, age)
 *   4. if state.mode == SAFE: invalid -> recovery_count = 0; valid ->
 *      count consecutive ticks and stay SAFE until safe_recovery_ticks,
 *      the threshold tick exits SAFE and runs step 5.
 *   5. zone state transitions with hysteresis, excursion accumulation,
 *      alarm latch, economy latch, mode precedence, SAT reset and DCV.
 */
#include "hvac_coldchain.h"

#include <math.h>
#include <string.h>

#define HVAC_TEMP_MIN_C (-100.0)
#define HVAC_TEMP_MAX_C (150.0)
#define HVAC_CO2_MAX_PPM (10000.0)
#define HVAC_RECOVERY_MAX 1000u

const hvac_config_t hvac_default_config = {
    .zone_count = 4u,
    .zone_low_c = {2.0, 2.0, -25.0, -25.0},
    .zone_high_c = {8.0, 8.0, -18.0, -18.0},
    .zone_hyst_c = {0.5, 0.5, 0.5, 0.5},
    .sat_min_c = 12.0,
    .sat_max_c = 18.0,
    .sat_reset_span_c = 3.0,
    .co2_low_ppm = 600.0,
    .co2_high_ppm = 1200.0,
    .damper_min_pct = 10.0,
    .damper_max_pct = 100.0,
    .excursion_alarm_s = 300.0,
    .economy_co2_enter_ppm = 800.0,
    .economy_co2_exit_ppm = 1000.0,
    .economy_dev_enter_c = 0.5,
    .economy_dev_exit_c = 1.5,
    .max_age_s = 60.0,
    .max_dt_s = 600.0,
    .safe_recovery_ticks = 2u
};

bool hvac_config_valid(const hvac_config_t *cfg) {
    if (!cfg) return false;
    if (cfg->zone_count < 1u || cfg->zone_count > HVAC_MAX_ZONES) {
        return false;
    }
    for (unsigned i = 0; i < cfg->zone_count; i++) {
        const double low = cfg->zone_low_c[i];
        const double high = cfg->zone_high_c[i];
        const double hyst = cfg->zone_hyst_c[i];
        if (!isfinite(low) || !isfinite(high) || !isfinite(hyst)) {
            return false;
        }
        if (!(low < high)) return false;
        if (!(hyst >= 0.0)) return false;
        if (!(high - low > 2.0 * hyst)) return false;
    }
    const double scalars[] = {
        cfg->sat_min_c,      cfg->sat_max_c,
        cfg->sat_reset_span_c,
        cfg->co2_low_ppm,    cfg->co2_high_ppm,
        cfg->damper_min_pct, cfg->damper_max_pct,
        cfg->excursion_alarm_s,
        cfg->economy_co2_enter_ppm, cfg->economy_co2_exit_ppm,
        cfg->economy_dev_enter_c,   cfg->economy_dev_exit_c,
        cfg->max_age_s,      cfg->max_dt_s
    };
    for (size_t i = 0; i < sizeof(scalars) / sizeof(scalars[0]); i++) {
        if (!isfinite(scalars[i])) return false;
    }
    if (!(cfg->sat_min_c < cfg->sat_max_c)) return false;
    if (!(cfg->sat_reset_span_c > 0.0)) return false;
    if (!(cfg->co2_low_ppm >= 0.0)) return false;
    if (!(cfg->co2_low_ppm < cfg->co2_high_ppm)) return false;
    if (!(cfg->damper_min_pct >= 0.0)) return false;
    if (!(cfg->damper_min_pct < cfg->damper_max_pct)) return false;
    if (!(cfg->damper_max_pct <= 100.0)) return false;
    if (!(cfg->excursion_alarm_s > 0.0)) return false;
    if (!(cfg->economy_co2_enter_ppm >= 0.0)) return false;
    if (!(cfg->economy_co2_enter_ppm < cfg->economy_co2_exit_ppm)) {
        return false;
    }
    if (!(cfg->economy_dev_enter_c >= 0.0)) return false;
    if (!(cfg->economy_dev_enter_c < cfg->economy_dev_exit_c)) return false;
    if (!(cfg->max_age_s > 0.0)) return false;
    if (!(cfg->max_dt_s > 0.0)) return false;
    if (cfg->safe_recovery_ticks < 1u ||
        cfg->safe_recovery_ticks > HVAC_RECOVERY_MAX) {
        return false;
    }
    return true;
}

void hvac_state_init(hvac_state_t *state) {
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->magic = HVAC_STATE_MAGIC;
    state->mode = HVAC_MODE_NORMAL;
    for (unsigned i = 0; i < HVAC_MAX_ZONES; i++) {
        state->zone_state[i] = HVAC_ZONE_IN_BAND;
    }
}

static bool zone_state_valid(hvac_zone_state_t s) {
    return s == HVAC_ZONE_IN_BAND || s == HVAC_ZONE_HIGH ||
           s == HVAC_ZONE_LOW;
}

static bool mode_valid(hvac_mode_t m) {
    return m == HVAC_MODE_NORMAL || m == HVAC_MODE_ECONOMY ||
           m == HVAC_MODE_ALARM || m == HVAC_MODE_SAFE;
}

bool hvac_state_valid(const hvac_state_t *state) {
    if (!state) return false;
    if (state->magic != HVAC_STATE_MAGIC) return false;
    if (!mode_valid(state->mode)) return false;
    if (state->recovery_count > HVAC_RECOVERY_MAX) return false;
    for (unsigned i = 0; i < HVAC_MAX_ZONES; i++) {
        if (!zone_state_valid(state->zone_state[i])) return false;
        const double exc = state->excursion_s[i];
        const double cont = state->continuous_excursion_s[i];
        if (!isfinite(exc) || !isfinite(cont)) return false;
        if (exc < 0.0 || cont < 0.0) return false;
        if (cont > exc) return false;
    }
    return true;
}

const char *hvac_zone_state_name(hvac_zone_state_t state) {
    switch (state) {
    case HVAC_ZONE_IN_BAND: return "in_band";
    case HVAC_ZONE_HIGH: return "high";
    case HVAC_ZONE_LOW: return "low";
    }
    return "in_band";
}

const char *hvac_mode_name(hvac_mode_t mode) {
    switch (mode) {
    case HVAC_MODE_NORMAL: return "normal";
    case HVAC_MODE_ECONOMY: return "economy";
    case HVAC_MODE_ALARM: return "alarm";
    case HVAC_MODE_SAFE: return "safe";
    }
    return "safe";
}

const char *hvac_alarm_name(hvac_alarm_t alarm) {
    switch (alarm) {
    case HVAC_ALARM_OK: return "ok";
    case HVAC_ALARM_EXCURSION: return "excursion";
    case HVAC_ALARM_DATA_INVALID: return "data_invalid";
    }
    return "data_invalid";
}

const char *hvac_reason_name(hvac_reason_t reason) {
    switch (reason) {
    case HVAC_REASON_OK: return "ok";
    case HVAC_REASON_QUALITY: return "quality_bad";
    case HVAC_REASON_STALE: return "stale";
    case HVAC_REASON_RANGE: return "range_invalid";
    case HVAC_REASON_CONFIG: return "config_invalid";
    case HVAC_REASON_ARG: return "arg_invalid";
    case HVAC_REASON_SAFE_RECOVERING: return "safe_recovering";
    }
    return "arg_invalid";
}

/* Worst zone from preserved state only (used on ticks without usable input):
 * out-of-band zones outrank in-band; then larger cumulative excursion; then
 * lowest zone index. */
static int worst_from_state(const hvac_state_t *state, unsigned zone_count) {
    int best = 0;
    for (unsigned i = 1; i < zone_count; i++) {
        const int sev_i = state->zone_state[i] != HVAC_ZONE_IN_BAND ? 1 : 0;
        const int sev_b = state->zone_state[best] != HVAC_ZONE_IN_BAND ? 1 : 0;
        if (sev_i > sev_b) {
            best = (int)i;
        } else if (sev_i == sev_b &&
                   state->excursion_s[i] > state->excursion_s[best]) {
            best = (int)i;
        }
    }
    return best;
}

/* Fail-closed on config / argument faults: no usable cfg, so SAT and damper
 * are -1 sentinels. Zone state is preserved when the state itself is valid. */
static hvac_decision_t fail_no_cfg(const hvac_state_t *state, bool state_ok,
                                   hvac_reason_t reason) {
    hvac_decision_t d;
    memset(&d, 0, sizeof(d));
    d.ahu_mode = HVAC_MODE_SAFE;
    d.alarm = HVAC_ALARM_DATA_INVALID;
    d.valid = false;
    d.reason = reason;
    d.sat_setpoint_c = -1.0;
    d.damper_pct = -1.0;
    d.zone_worst_index = 0;
    d.zone_worst_state = HVAC_ZONE_IN_BAND;
    d.excursion_s = 0.0;
    if (state_ok && state) {
        for (unsigned i = 0; i < HVAC_MAX_ZONES; i++) {
            d.zone_states[i] = state->zone_state[i];
        }
        const int worst = worst_from_state(state, HVAC_MAX_ZONES);
        d.zone_worst_index = worst;
        d.zone_worst_state = state->zone_state[worst];
        d.excursion_s = state->excursion_s[worst];
        d.next_state = *state;
        d.next_state.mode = HVAC_MODE_SAFE;
        d.next_state.recovery_count = 0;
    } else {
        memset(&d.next_state, 0, sizeof(d.next_state));
        d.next_state.mode = HVAC_MODE_SAFE;
        for (unsigned i = 0; i < HVAC_MAX_ZONES; i++) {
            d.next_state.zone_state[i] = HVAC_ZONE_IN_BAND;
        }
    }
    return d;
}

/* SAFE hold: state zone/excursion/economy untouched; mode SAFE; SAT at the
 * midpoint of [sat_min, sat_max], damper at damper_min. */
static hvac_decision_t safe_hold(const hvac_config_t *cfg,
                                 const hvac_state_t *state,
                                 hvac_reason_t reason,
                                 bool advance_recovery) {
    hvac_decision_t d;
    memset(&d, 0, sizeof(d));
    const int worst = worst_from_state(state, cfg->zone_count);
    for (unsigned i = 0; i < HVAC_MAX_ZONES; i++) {
        d.zone_states[i] = state->zone_state[i];
    }
    d.zone_worst_index = worst;
    d.zone_worst_state = state->zone_state[worst];
    d.excursion_s = state->excursion_s[worst];
    d.sat_setpoint_c = 0.5 * (cfg->sat_min_c + cfg->sat_max_c);
    d.damper_pct = cfg->damper_min_pct;
    d.ahu_mode = HVAC_MODE_SAFE;
    d.alarm = HVAC_ALARM_DATA_INVALID;
    d.valid = false;
    d.reason = reason;
    d.next_state = *state;
    d.next_state.mode = HVAC_MODE_SAFE;
    if (advance_recovery) {
        d.next_state.recovery_count = state->recovery_count + 1u;
    } else {
        d.next_state.recovery_count = 0u;
    }
    return d;
}

static bool input_valid(const hvac_config_t *cfg, const hvac_input_t *in,
                        hvac_reason_t *reason) {
    if (!in->quality_good) {
        *reason = HVAC_REASON_QUALITY;
        return false;
    }
    for (unsigned i = 0; i < cfg->zone_count; i++) {
        const double t = in->zone_temp_c[i];
        if (!isfinite(t) || t < HVAC_TEMP_MIN_C || t > HVAC_TEMP_MAX_C) {
            *reason = HVAC_REASON_RANGE;
            return false;
        }
    }
    if (!isfinite(in->co2_ppm) || in->co2_ppm < 0.0 ||
        in->co2_ppm > HVAC_CO2_MAX_PPM) {
        *reason = HVAC_REASON_RANGE;
        return false;
    }
    if (!isfinite(in->return_air_temp_c) ||
        in->return_air_temp_c < HVAC_TEMP_MIN_C ||
        in->return_air_temp_c > HVAC_TEMP_MAX_C) {
        *reason = HVAC_REASON_RANGE;
        return false;
    }
    if (!isfinite(in->dt_s) || !(in->dt_s > 0.0) ||
        in->dt_s > cfg->max_dt_s) {
        *reason = HVAC_REASON_RANGE;
        return false;
    }
    if (!isfinite(in->data_age_s) || in->data_age_s < 0.0) {
        *reason = HVAC_REASON_RANGE;
        return false;
    }
    if (in->data_age_s > cfg->max_age_s) {
        *reason = HVAC_REASON_STALE;
        return false;
    }
    return true;
}

static hvac_zone_state_t next_zone_state(hvac_zone_state_t prev,
                                         double temp, double low,
                                         double high, double hyst) {
    switch (prev) {
    case HVAC_ZONE_IN_BAND:
        if (temp > high) return HVAC_ZONE_HIGH;
        if (temp < low) return HVAC_ZONE_LOW;
        return HVAC_ZONE_IN_BAND;
    case HVAC_ZONE_HIGH:
        if (temp < high - hyst) {
            return temp < low ? HVAC_ZONE_LOW : HVAC_ZONE_IN_BAND;
        }
        return HVAC_ZONE_HIGH;
    case HVAC_ZONE_LOW:
        if (temp > low + hyst) {
            return temp > high ? HVAC_ZONE_HIGH : HVAC_ZONE_IN_BAND;
        }
        return HVAC_ZONE_LOW;
    }
    return HVAC_ZONE_IN_BAND;
}

hvac_decision_t hvac_evaluate(const hvac_config_t *cfg,
                              const hvac_state_t *state,
                              const hvac_input_t *input) {
    const bool state_ok = state && hvac_state_valid(state);
    if (!cfg || !hvac_config_valid(cfg)) {
        return fail_no_cfg(state, state_ok, HVAC_REASON_CONFIG);
    }
    if (!state || !input) {
        return fail_no_cfg(state, state_ok, HVAC_REASON_ARG);
    }
    if (!state_ok) {
        return fail_no_cfg(state, false, HVAC_REASON_ARG);
    }
    hvac_reason_t invalid_reason = HVAC_REASON_RANGE;
    if (!input_valid(cfg, input, &invalid_reason)) {
        return safe_hold(cfg, state, invalid_reason, false);
    }
    if (state->mode == HVAC_MODE_SAFE) {
        if (state->recovery_count + 1u < cfg->safe_recovery_ticks) {
            return safe_hold(cfg, state, HVAC_REASON_SAFE_RECOVERING, true);
        }
        /* Threshold reached: this tick exits SAFE and is evaluated below. */
    }

    const double dt = input->dt_s;
    hvac_state_t next = *state;
    next.magic = HVAC_STATE_MAGIC;
    next.recovery_count = 0u;

    bool any_out = false;
    for (unsigned i = 0; i < cfg->zone_count; i++) {
        const hvac_zone_state_t zs = next_zone_state(
            state->zone_state[i], input->zone_temp_c[i], cfg->zone_low_c[i],
            cfg->zone_high_c[i], cfg->zone_hyst_c[i]);
        next.zone_state[i] = zs;
        if (zs != HVAC_ZONE_IN_BAND) {
            next.excursion_s[i] += dt;
            next.continuous_excursion_s[i] += dt;
            any_out = true;
            if (next.continuous_excursion_s[i] >= cfg->excursion_alarm_s) {
                next.alarm_active = true;
            }
        } else {
            next.continuous_excursion_s[i] = 0.0;
        }
    }
    if (!any_out) {
        next.alarm_active = false;
    }

    double hottest_dev = -1e300;
    unsigned hot_zone = 0;
    for (unsigned i = 0; i < cfg->zone_count; i++) {
        const double mid = 0.5 * (cfg->zone_low_c[i] + cfg->zone_high_c[i]);
        const double dev = input->zone_temp_c[i] - mid;
        if (dev > hottest_dev) {
            hottest_dev = dev;
            hot_zone = i;
        }
    }
    const double mid_hot =
        0.5 * (cfg->zone_low_c[hot_zone] + cfg->zone_high_c[hot_zone]);
    const double return_dev = input->return_air_temp_c - mid_hot;
    const double load_dev = hottest_dev > return_dev ? hottest_dev : return_dev;

    int worst = 0;
    double worst_dev = -1e300;
    for (unsigned i = 0; i < cfg->zone_count; i++) {
        const double hi_dev = input->zone_temp_c[i] - cfg->zone_high_c[i];
        const double lo_dev = cfg->zone_low_c[i] - input->zone_temp_c[i];
        const double dev = hi_dev > lo_dev ? hi_dev : lo_dev;
        if (dev > worst_dev) {
            worst_dev = dev;
            worst = (int)i;
        }
    }

    bool economy = state->economy_active;
    if (economy) {
        if (input->co2_ppm >= cfg->economy_co2_exit_ppm ||
            load_dev >= cfg->economy_dev_exit_c) {
            economy = false;
        }
    } else if (input->co2_ppm <= cfg->economy_co2_enter_ppm &&
               load_dev <= cfg->economy_dev_enter_c) {
        economy = true;
    }
    next.economy_active = economy;

    hvac_mode_t mode;
    hvac_alarm_t alarm;
    if (next.alarm_active) {
        mode = HVAC_MODE_ALARM;
        alarm = HVAC_ALARM_EXCURSION;
    } else if (next.economy_active) {
        mode = HVAC_MODE_ECONOMY;
        alarm = HVAC_ALARM_OK;
    } else {
        mode = HVAC_MODE_NORMAL;
        alarm = HVAC_ALARM_OK;
    }
    next.mode = mode;

    double ratio = hottest_dev / cfg->sat_reset_span_c;
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    const double sat =
        cfg->sat_max_c - (cfg->sat_max_c - cfg->sat_min_c) * ratio;

    double damper;
    if (input->co2_ppm <= cfg->co2_low_ppm) {
        damper = cfg->damper_min_pct;
    } else if (input->co2_ppm >= cfg->co2_high_ppm) {
        damper = cfg->damper_max_pct;
    } else {
        const double frac =
            (input->co2_ppm - cfg->co2_low_ppm) /
            (cfg->co2_high_ppm - cfg->co2_low_ppm);
        damper = cfg->damper_min_pct +
                 (cfg->damper_max_pct - cfg->damper_min_pct) * frac;
    }

    hvac_decision_t d;
    memset(&d, 0, sizeof(d));
    for (unsigned i = 0; i < HVAC_MAX_ZONES; i++) {
        d.zone_states[i] = next.zone_state[i];
    }
    d.zone_worst_index = worst;
    d.zone_worst_state = next.zone_state[worst];
    d.excursion_s = next.excursion_s[worst];
    d.sat_setpoint_c = sat;
    d.damper_pct = damper;
    d.ahu_mode = mode;
    d.alarm = alarm;
    d.valid = true;
    d.reason = HVAC_REASON_OK;
    d.next_state = next;
    return d;
}
