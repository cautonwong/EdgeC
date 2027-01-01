/* irrigation-pack pure C11 decision core (see irrigation.h for the spec). */
#include "irrigation.h"

#include <limits.h>
#include <string.h>

#define INITIAL_OFF_S 1000000000LL /* initial "long off" sentinel */

const irrigation_config_t irrigation_default_config = {
    .zone_count = 4,
    .start_moisture_dp = 300,      /* 30.0 % */
    .stop_moisture_dp = 600,       /* 60.0 % */
    .confirm_ticks = 3,
    .max_concurrent = 2,
    .max_starts_per_tick = 1,
    .min_on_s = 60,
    .min_off_s = 300,
    .max_run_s = 3600,
    .daily_volume_cap_l = 20000,
    .flow_l_per_min = 20,
    .rain_skip_dmm = 50,           /* 5.0 mm */
    .frost_temp_dc = 20,           /* 2.0 C */
    .pump_rated_w = 1500,
    .pv_min_w = 800,
    .grid_assist = false,
    .no_rise_timeout_s = 600,
    .no_rise_min_dp = 20,          /* 2.0 % expected rise */
    .max_jump_dp = 200             /* 20.0 % jump -> bad sample */
};

bool irrigation_config_valid(const irrigation_config_t *cfg) {
    if (!cfg) return false;
    if (cfg->zone_count < 1 || cfg->zone_count > IRRIGATION_MAX_ZONES)
        return false;
    if (cfg->start_moisture_dp <= 0 ||
        cfg->start_moisture_dp >= cfg->stop_moisture_dp ||
        cfg->stop_moisture_dp > 1000)
        return false;
    if (cfg->confirm_ticks < 1) return false;
    if (cfg->max_concurrent < 1 ||
        cfg->max_concurrent > cfg->zone_count)
        return false;
    if (cfg->max_starts_per_tick < 1 ||
        cfg->max_starts_per_tick > cfg->zone_count)
        return false;
    if (cfg->min_on_s < 0 || cfg->min_off_s < 0) return false;
    if (cfg->max_run_s <= 0) return false;
    if (cfg->daily_volume_cap_l <= 0) return false;
    if (cfg->flow_l_per_min <= 0) return false;
    if (cfg->rain_skip_dmm < 0) return false;
    if (cfg->pump_rated_w <= 0) return false;
    if (cfg->pv_min_w < 0 || cfg->pv_min_w > cfg->pump_rated_w) return false;
    if (cfg->no_rise_timeout_s <= 0) return false;
    if (cfg->no_rise_min_dp < 0) return false;
    if (cfg->max_jump_dp <= 0) return false;
    return true;
}

const char *irrigation_status_name(irrigation_status_t status) {
    switch (status) {
    case IRRIGATION_OK: return "ok";
    case IRRIGATION_ERR_INVALID_ARG: return "invalid_arg";
    case IRRIGATION_ERR_CONFIG: return "config_error";
    case IRRIGATION_ERR_DT: return "invalid_dt";
    }
    return "unknown";
}

irrigation_status_t irrigation_init(irrigation_state_t *state,
                                    const irrigation_config_t *cfg) {
    if (!state || !cfg) return IRRIGATION_ERR_INVALID_ARG;
    memset(state, 0, sizeof(*state));
    state->cfg = *cfg;
    if (!irrigation_config_valid(cfg)) {
        state->config_ok = false;
        return IRRIGATION_ERR_CONFIG;
    }
    state->config_ok = true;
    state->ring_cursor = 0;
    for (int i = 0; i < IRRIGATION_MAX_ZONES; i++) {
        state->zones[i].off_s = INITIAL_OFF_S;
    }
    return IRRIGATION_OK;
}

static void stop_zone(irrigation_zone_state_t *zone) {
    zone->running = false;
    zone->paused = false;
    zone->run_s = 0;
}

static int32_t abs_diff_i32(int32_t a, int32_t b) {
    int64_t d = (int64_t)a - (int64_t)b;
    if (d < 0) d = -d;
    if (d > INT32_MAX) return INT32_MAX;
    return (int32_t)d;
}

void irrigation_new_day(irrigation_state_t *state) {
    if (!state) return;
    state->rain_today_dmm = 0;
    for (int i = 0; i < IRRIGATION_MAX_ZONES; i++) {
        irrigation_zone_state_t *zone = &state->zones[i];
        zone->vol_num = 0;
        zone->blocked = false;
        zone->no_rise_latched = false;
        zone->alarm_episodes = 0;
    }
}

/* 1. Sensor classification and threshold / hysteresis logic. */
static void classify_sensors(irrigation_state_t *state,
                             const irrigation_input_t *input,
                             int64_t dt) {
    const irrigation_config_t *cfg = &state->cfg;
    const int n = cfg->zone_count;
    for (int i = 0; i < n; i++) {
        irrigation_zone_state_t *zone = &state->zones[i];
        const uint32_t bit = 1u << (unsigned)i;
        const bool valid = (input->valid_mask & bit) != 0;
        const int32_t m = input->moisture_dp[i];
        bool bad = !valid || m < 0 || m > 1000;
        if (!bad && zone->has_prev &&
            abs_diff_i32(m, zone->last_valid_moisture_dp) >
                cfg->max_jump_dp) {
            bad = true;
        }
        zone->sensor_bad = bad;
        zone->valve_fault = (input->valve_fault_mask & bit) != 0;
        if (bad) {
            zone->running = false;
            zone->paused = false;
            zone->run_s = 0;
            zone->demand = false;
            zone->dry_confirm = 0;
            zone->bad_s += dt;
            continue;
        }
        zone->last_valid_moisture_dp = m;
        zone->has_prev = true;
        if (m < cfg->start_moisture_dp) {
            if (zone->dry_confirm < cfg->confirm_ticks)
                zone->dry_confirm++;
            if (zone->dry_confirm >= cfg->confirm_ticks)
                zone->demand = true;
        } else if (m >= cfg->stop_moisture_dp) {
            zone->demand = false;
            zone->dry_confirm = 0;
        } else {
            zone->dry_confirm = 0;
            /* demand retained */
        }
        if (!zone->demand) zone->paused = false;
    }
}

/* 2. Protections / forced closures, evaluated before start selection
 * so freed capacity can be reused by other zones in the same tick.
 * Order: valve fault -> pump fault -> frost -> PV gate pause. */
static void apply_protections(const irrigation_input_t *input,
                              irrigation_state_t *state, bool frost,
                              bool pv_gate_ok, bool *alarm_event) {
    const irrigation_config_t *cfg = &state->cfg;
    const int n = cfg->zone_count;
    for (int i = 0; i < n; i++) {
        irrigation_zone_state_t *zone = &state->zones[i];
        if (zone->sensor_bad) continue; /* demand already cleared */
        if (zone->valve_fault) stop_zone(zone);
    }
    if (input->pump_fault) {
        for (int i = 0; i < n; i++) {
            stop_zone(&state->zones[i]);
            alarm_event[i] = true;
        }
    }
    if (frost) {
        for (int i = 0; i < n; i++) {
            irrigation_zone_state_t *zone = &state->zones[i];
            if (zone->running) stop_zone(zone);
            zone->paused = false;
        }
    }
    if (!pv_gate_ok) {
        for (int i = 0; i < n; i++) {
            irrigation_zone_state_t *zone = &state->zones[i];
            if (zone->running) {
                zone->running = false;
                zone->run_s = 0;
                zone->paused = true;
            }
        }
    }
}

/* 3. Forced and normal stops for surviving running zones. */
static void apply_running_stops(irrigation_state_t *state,
                                bool *alarm_event) {
    const irrigation_config_t *cfg = &state->cfg;
    const int n = cfg->zone_count;
    for (int i = 0; i < n; i++) {
        irrigation_zone_state_t *zone = &state->zones[i];
        if (zone->running && zone->run_s >= cfg->max_run_s) {
            stop_zone(zone);
            zone->demand = false;
            zone->dry_confirm = 0;
            zone->alarm_episodes++;
            alarm_event[i] = true;
        }
        if (!zone->blocked &&
            zone->vol_num / 60 >= cfg->daily_volume_cap_l) {
            zone->blocked = true;
            zone->alarm_episodes++;
            alarm_event[i] = true;
            if (zone->running) stop_zone(zone);
        }
        if (zone->running &&
            zone->run_s >= cfg->no_rise_timeout_s &&
            zone->last_valid_moisture_dp <=
                zone->start_moisture_dp + cfg->no_rise_min_dp) {
            stop_zone(zone);
            zone->no_rise_latched = true;
            zone->alarm_episodes++;
            alarm_event[i] = true;
        }
        if (zone->running && !zone->demand &&
            zone->run_s >= cfg->min_on_s) {
            stop_zone(zone);
        }
    }
}

/* 4. Rotation scheduler for new starts. */
static void schedule_starts(irrigation_state_t *state,
                            bool start_forbidden) {
    const irrigation_config_t *cfg = &state->cfg;
    const int n = cfg->zone_count;
    int running_count = 0;
    for (int i = 0; i < n; i++) {
        if (state->zones[i].running) running_count++;
    }
    if (!start_forbidden) {
        int budget = cfg->max_concurrent - running_count;
        if (budget > cfg->max_starts_per_tick)
            budget = cfg->max_starts_per_tick;
        while (budget > 0) {
            int best = -1;
            for (int offset = 0; offset < n; offset++) {
                int idx = (int)((state->ring_cursor + (uint32_t)offset) %
                                (uint32_t)n);
                irrigation_zone_state_t *zone = &state->zones[idx];
                if (zone->running || !zone->demand) continue;
                if (zone->sensor_bad || zone->valve_fault) continue;
                if (zone->blocked || zone->no_rise_latched) continue;
                if (zone->off_s < cfg->min_off_s) continue;
                if (best < 0) {
                    best = idx;
                    continue;
                }
                /* Strictly lower moisture wins; equal keeps the earlier
                 * (closer to ring_cursor) candidate. */
                if (zone->last_valid_moisture_dp <
                    state->zones[best].last_valid_moisture_dp) {
                    best = idx;
                }
            }
            if (best < 0) break;
            irrigation_zone_state_t *zone = &state->zones[best];
            zone->running = true;
            zone->paused = false;
            zone->run_s = 0;
            zone->off_s = 0;
            zone->start_moisture_dp = zone->last_valid_moisture_dp;
            state->ring_cursor = (uint32_t)((best + 1) % n);
            budget--;
        }
    }
}

/* 5. Accounting for this tick; returns the number of running zones. */
static int account_tick(irrigation_state_t *state,
                        const irrigation_input_t *input, int64_t dt) {
    const irrigation_config_t *cfg = &state->cfg;
    const int n = cfg->zone_count;
    int running_after = 0;
    for (int i = 0; i < n; i++) {
        irrigation_zone_state_t *zone = &state->zones[i];
        if (zone->running) {
            zone->run_s += dt;
            zone->off_s = 0;
            zone->vol_num += cfg->flow_l_per_min * dt;
            running_after++;
        } else {
            if (zone->off_s < INITIAL_OFF_S)
                zone->off_s += dt;
        }
    }
    const bool pump_on = running_after > 0;
    if (pump_on) {
        int64_t pv_used = input->pv_power_w < cfg->pump_rated_w
                              ? input->pv_power_w
                              : cfg->pump_rated_w;
        int64_t grid_used = cfg->pump_rated_w - pv_used;
        state->pv_energy_num += pv_used * dt;
        state->grid_energy_num += grid_used * dt;
    }
    return running_after;
}

/* 6. Output projection. */
static void project_output(const irrigation_state_t *state,
                           const irrigation_input_t *input,
                           const bool *alarm_event, bool pump_on,
                           int running_after, irrigation_output_t *out) {
    const irrigation_config_t *cfg = &state->cfg;
    const int n = cfg->zone_count;
    out->pump_on = pump_on;
    out->running_count = running_after;
    out->rain_today_dmm = state->rain_today_dmm;
    out->pv_energy_wh = state->pv_energy_num / 3600;
    out->grid_energy_wh = state->grid_energy_num / 3600;
    for (int i = 0; i < n; i++) {
        const irrigation_zone_state_t *zone = &state->zones[i];
        irrigation_zone_output_t *zo = &out->zones[i];
        const uint32_t bit = 1u << (unsigned)i;
        if (zone->running) out->valve_mask |= bit;
        if (zone->demand) out->demand_mask |= bit;
        if (zone->sensor_bad) out->sensor_bad_mask |= bit;
        if (zone->paused) out->paused_mask |= bit;
        if (zone->blocked) out->blocked_mask |= bit;

        const bool degraded = zone->sensor_bad || zone->valve_fault ||
                              input->pump_fault || zone->no_rise_latched;
        if (degraded) out->degraded_mask |= bit;

        const bool alarm = alarm_event[i] || input->pump_fault ||
                           zone->blocked || zone->no_rise_latched;
        if (alarm) out->alarm_mask |= bit;

        int64_t volume_today_l = zone->vol_num / 60;
        out->volume_total_l += volume_today_l;

        zo->running = zone->running;
        zo->demand = zone->demand;
        zo->sensor_bad = zone->sensor_bad;
        zo->valve_fault = zone->valve_fault;
        zo->paused = zone->paused;
        zo->blocked = zone->blocked;
        zo->no_rise_latched = zone->no_rise_latched;
        zo->dry_confirm = zone->dry_confirm;
        zo->last_valid_moisture_dp = zone->last_valid_moisture_dp;
        zo->run_s = zone->run_s;
        zo->off_s = zone->off_s;
        zo->bad_s = zone->bad_s;
        zo->volume_today_l = volume_today_l;
        zo->alarm_episodes = zone->alarm_episodes;
    }
}

irrigation_status_t irrigation_tick(irrigation_state_t *state,
                                    const irrigation_input_t *input,
                                    irrigation_output_t *out) {
    if (!state || !input || !out) return IRRIGATION_ERR_INVALID_ARG;
    if (!state->config_ok) return IRRIGATION_ERR_CONFIG;
    if (input->dt_s <= 0) return IRRIGATION_ERR_DT;
    if (input->rain_dmm_tick < 0 || input->pv_power_w < 0)
        return IRRIGATION_ERR_INVALID_ARG;

    const irrigation_config_t *cfg = &state->cfg;
    const int64_t dt = input->dt_s;
    bool alarm_event[IRRIGATION_MAX_ZONES] = {false};

    memset(out, 0, sizeof(*out));

    state->rain_today_dmm += input->rain_dmm_tick;
    const bool frost = input->air_temp_dc <= cfg->frost_temp_dc;
    const bool pv_gate_ok =
        (input->pv_power_w >= cfg->pv_min_w) || cfg->grid_assist;
    bool rain_skip = cfg->rain_skip_dmm > 0 &&
                     state->rain_today_dmm >= cfg->rain_skip_dmm;
    if (input->forecast_rain) rain_skip = true;

    classify_sensors(state, input, dt);
    apply_protections(input, state, frost, pv_gate_ok, alarm_event);
    apply_running_stops(state, alarm_event);

    const bool start_forbidden =
        input->pump_fault || frost || !pv_gate_ok || rain_skip;
    schedule_starts(state, start_forbidden);

    const int running_after = account_tick(state, input, dt);
    const bool pump_on = running_after > 0;

    project_output(state, input, alarm_event, pump_on, running_after, out);
    return IRRIGATION_OK;
}
