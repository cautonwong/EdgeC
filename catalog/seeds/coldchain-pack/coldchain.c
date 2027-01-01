/* coldchain-pack core implementation (pure C11, no heap, no IO). */
#include "coldchain.h"

#include <limits.h>
#include <string.h>

static int64_t sat_add(int64_t a, int64_t b) {
    if (b > 0 && a > INT64_MAX - b) return INT64_MAX;
    if (b < 0 && a < INT64_MIN - b) return INT64_MIN;
    return a + b;
}

const char *coldchain_status_name(coldchain_status_t status) {
    switch (status) {
    case COLDCHAIN_OK: return "OK";
    case COLDCHAIN_ERR_INVALID_ARG: return "INVALID_ARG";
    case COLDCHAIN_ERR_CONFIG: return "CONFIG";
    case COLDCHAIN_ERR_DT: return "DT";
    case COLDCHAIN_ERR_TARIFF: return "TARIFF";
    default: return "UNKNOWN";
    }
}

const char *coldchain_tariff_name(coldchain_tariff_t tariff) {
    switch (tariff) {
    case COLDCHAIN_TARIFF_VALLEY: return "valley";
    case COLDCHAIN_TARIFF_FLAT: return "flat";
    case COLDCHAIN_TARIFF_PEAK: return "peak";
    default: return "unknown";
    }
}

static bool config_valid(const coldchain_config_t *cfg) {
    if (cfg->room_count < 1 || cfg->room_count > COLDCHAIN_MAX_ROOMS) {
        return false;
    }
    if (cfg->band_dc <= 0) return false;
    if (cfg->floor_dc > cfg->setpoint_dc) return false;
    if (cfg->setpoint_dc > cfg->alarm_high_dc) return false;
    if (cfg->precool_delta_dc < 0) return false;
    if (cfg->peak_raise_dc < 0) return false;
    if ((int64_t)cfg->setpoint_dc + (int64_t)cfg->peak_raise_dc >
        (int64_t)cfg->alarm_high_dc) {
        return false;
    }
    if (cfg->max_running < 1 || cfg->max_running > cfg->room_count) {
        return false;
    }
    if (cfg->max_starts_per_tick < 1 ||
        cfg->max_starts_per_tick > cfg->room_count) {
        return false;
    }
    if (cfg->min_on_s < 0 || cfg->min_off_s < 0) return false;
    if (cfg->defrost_interval_s <= 0) return false;
    if (cfg->defrost_duration_s <= 0 ||
        cfg->defrost_duration_s >= cfg->defrost_interval_s) {
        return false;
    }
    if (cfg->defrost_max_defer_s < 0) return false;
    if (cfg->alarm_delay_s < 0 || cfg->door_grace_s < 0) return false;
    return true;
}

int32_t coldchain_eff_setpoint(const coldchain_config_t *cfg,
                               coldchain_tariff_t tariff) {
    if (!cfg) return 0;
    if (tariff == COLDCHAIN_TARIFF_VALLEY) {
        int64_t v = (int64_t)cfg->setpoint_dc - (int64_t)cfg->precool_delta_dc;
        if (v < (int64_t)cfg->floor_dc) v = cfg->floor_dc;
        return (int32_t)v;
    }
    if (tariff == COLDCHAIN_TARIFF_PEAK) {
        int64_t v = (int64_t)cfg->setpoint_dc + (int64_t)cfg->peak_raise_dc;
        return (int32_t)v;
    }
    return cfg->setpoint_dc;
}

coldchain_status_t coldchain_init(coldchain_t *st,
                                  const coldchain_config_t *cfg) {
    if (!st || !cfg) return COLDCHAIN_ERR_INVALID_ARG;
    memset(st, 0, sizeof(*st));
    if (!config_valid(cfg)) return COLDCHAIN_ERR_CONFIG;
    st->cfg = *cfg;
    st->cursor = 0;
    st->excursion_total_s = 0;
    for (int i = 0; i < COLDCHAIN_MAX_ROOMS; i++) {
        coldchain_room_t *r = &st->rooms[i];
        memset(r, 0, sizeof(*r));
        /* Initially considered long stopped so a first demand may start. */
        r->off_s = INT64_MAX / 2;
        r->max_temp_dc = 0;
        r->has_max_temp = false;
    }
    return COLDCHAIN_OK;
}

/* Classify inputs and advance run/off timers from the prior state. */
static void classify_inputs_and_advance_timers(
    coldchain_t *st, const coldchain_room_input_t *inputs, int n,
    int64_t dt_s, bool *bad, bool *fault) {
    for (int i = 0; i < n; i++) {
        coldchain_room_t *r = &st->rooms[i];
        int32_t t = inputs[i].temp_dc;
        bad[i] = !inputs[i].valid || t < -600 || t > 600;
        fault[i] = inputs[i].compressor_fault;
        r->sensor_bad = bad[i];
        r->fault = fault[i];
        if (r->running) {
            r->run_s = sat_add(r->run_s, dt_s);
        } else {
            r->off_s = sat_add(r->off_s, dt_s);
        }
    }
}

/* Forced-off safety handling and defrost timers. Returns true when a
 * defrost cycle ended this tick. */
static bool apply_forced_off_and_defrost_timers(coldchain_t *st, int n,
                                                int64_t dt_s,
                                                const bool *bad,
                                                const bool *fault) {
    bool defrost_ended = false;
    for (int i = 0; i < n; i++) {
        coldchain_room_t *r = &st->rooms[i];
        if (bad[i] || fault[i]) {
            if (r->running) {
                r->running = false;
                r->run_s = 0;
                r->off_s = 0;
            }
            if (r->defrosting) {
                r->defrosting = false;
                r->defrost_left_s = 0;
                r->defrost_elapsed_s = 0;
            }
            continue;
        }
        if (r->defrosting) {
            if (dt_s >= r->defrost_left_s) {
                r->defrosting = false;
                r->defrost_left_s = 0;
                r->defrost_elapsed_s = 0;
                defrost_ended = true;
            } else {
                r->defrost_left_s -= dt_s;
            }
        } else {
            r->defrost_elapsed_s = sat_add(r->defrost_elapsed_s, dt_s);
        }
    }
    return defrost_ended;
}

/* Sensor records, demand hysteresis latch and excursion/alarm surface. */
static void update_sensors_demand_and_alarms(
    coldchain_t *st, const coldchain_config_t *cfg,
    const coldchain_room_input_t *inputs, int n, int64_t dt_s, int32_t eff,
    const bool *bad) {
    for (int i = 0; i < n; i++) {
        coldchain_room_t *r = &st->rooms[i];
        if (bad[i]) {
            r->demand = false;
            r->alarm_high = false;
            r->continuous_over_s = 0;
            r->sensor_bad_s = sat_add(r->sensor_bad_s, dt_s);
            continue;
        }
        int32_t t = inputs[i].temp_dc;
        if (!r->has_max_temp || t > r->max_temp_dc) {
            r->max_temp_dc = t;
            r->has_max_temp = true;
        }
        int64_t upper = (int64_t)eff + (int64_t)cfg->band_dc;
        int64_t lower = (int64_t)eff - (int64_t)cfg->band_dc;
        if ((int64_t)t > upper) {
            r->demand = true;
        } else if ((int64_t)t < lower) {
            r->demand = false;
        }
        if (t > cfg->alarm_high_dc) {
            r->excursion_s = sat_add(r->excursion_s, dt_s);
            st->excursion_total_s = sat_add(st->excursion_total_s, dt_s);
            r->continuous_over_s = sat_add(r->continuous_over_s, dt_s);
            int64_t limit = sat_add(cfg->alarm_delay_s,
                                    inputs[i].door_open ? cfg->door_grace_s : 0);
            if (!r->alarm_high && r->continuous_over_s > limit) {
                r->alarm_high = true;
                r->alarm_episodes = sat_add(r->alarm_episodes, 1);
            }
        } else {
            r->continuous_over_s = 0;
            r->alarm_high = false;
        }
    }
}

/* Defrost start selection: at most one room, most overdue, low index. */
static void select_defrost_start(coldchain_t *st,
                                 const coldchain_config_t *cfg, int n,
                                 coldchain_tariff_t tariff, const bool *bad,
                                 const bool *fault, bool defrost_ended) {
    bool skip_peak_start =
        (tariff == COLDCHAIN_TARIFF_PEAK && defrost_ended);
    if (!skip_peak_start) {
        bool any_defrosting = false;
        for (int i = 0; i < n; i++) {
            if (st->rooms[i].defrosting) {
                any_defrosting = true;
                break;
            }
        }
        if (!any_defrosting) {
            int best = -1;
            int64_t best_elapsed = 0;
            for (int i = 0; i < n; i++) {
                coldchain_room_t *r = &st->rooms[i];
                if (r->defrosting || bad[i] || fault[i]) continue;
                int64_t elapsed = r->defrost_elapsed_s;
                if (elapsed < cfg->defrost_interval_s) continue;
                int64_t overdue = elapsed - cfg->defrost_interval_s;
                if (tariff == COLDCHAIN_TARIFF_PEAK &&
                    overdue < cfg->defrost_max_defer_s) {
                    continue;
                }
                if (best < 0 || elapsed > best_elapsed) {
                    best = i;
                    best_elapsed = elapsed;
                }
            }
            if (best >= 0) {
                coldchain_room_t *r = &st->rooms[best];
                r->defrosting = true;
                r->defrost_left_s = cfg->defrost_duration_s;
                if (r->running) {
                    r->running = false;
                    r->run_s = 0;
                    r->off_s = 0;
                }
            }
        }
    }
}

/* Compressor start selection (priority + rotation cursor). Returns the
 * number of starts commanded this tick. */
static int select_compressor_starts(coldchain_t *st,
                                    const coldchain_config_t *cfg,
                                    const coldchain_room_input_t *inputs,
                                    int n, int32_t eff, const bool *bad,
                                    const bool *fault) {
    int running_count = 0;
    for (int i = 0; i < n; i++) {
        if (st->rooms[i].running) running_count++;
    }
    int starts = 0;
    while (starts < cfg->max_starts_per_tick &&
           running_count < cfg->max_running) {
        int best = -1;
        int64_t best_excess = 0;
        int best_dist = 0;
        for (int i = 0; i < n; i++) {
            coldchain_room_t *r = &st->rooms[i];
            if (r->running || !r->demand || bad[i] || fault[i] ||
                r->defrosting) {
                continue;
            }
            if (r->off_s < cfg->min_off_s) continue;
            int64_t excess = (int64_t)inputs[i].temp_dc -
                             ((int64_t)eff + (int64_t)cfg->band_dc);
            int dist = (i - st->cursor + n) % n;
            if (best < 0 || excess > best_excess ||
                (excess == best_excess && dist < best_dist)) {
                best = i;
                best_excess = excess;
                best_dist = dist;
            }
        }
        if (best < 0) break;
        coldchain_room_t *r = &st->rooms[best];
        r->running = true;
        r->run_s = 0;
        r->off_s = 0;
        starts++;
        running_count++;
        st->cursor = (best + 1) % n;
    }
    return starts;
}

/* Compressor stop selection (demand clear and min_on met). */
static void stop_compressors_on_cleared_demand(coldchain_t *st,
                                               const coldchain_config_t *cfg,
                                               int n) {
    for (int i = 0; i < n; i++) {
        coldchain_room_t *r = &st->rooms[i];
        if (!r->running) continue;
        if (!r->demand && r->run_s >= cfg->min_on_s) {
            r->running = false;
            r->run_s = 0;
            r->off_s = 0;
        }
    }
}

/* Build output masks and counters. */
static void build_output(const coldchain_t *st, int n, const bool *bad,
                         const bool *fault, int starts, int32_t eff,
                         coldchain_output_t *out) {
    uint32_t run_mask = 0;
    uint32_t defrost_mask = 0;
    uint32_t alarm_high_mask = 0;
    uint32_t sensor_bad_mask = 0;
    uint32_t fault_mask = 0;
    uint32_t degraded_mask = 0;
    int32_t final_running = 0;
    for (int i = 0; i < n; i++) {
        const coldchain_room_t *r = &st->rooms[i];
        uint32_t bit = 1u << (unsigned)i;
        if (r->running) {
            run_mask |= bit;
            final_running++;
        }
        if (r->defrosting) defrost_mask |= bit;
        if (r->alarm_high) alarm_high_mask |= bit;
        if (bad[i]) sensor_bad_mask |= bit;
        if (fault[i]) fault_mask |= bit;
        if (bad[i] || fault[i]) degraded_mask |= bit;
    }
    out->run_mask = run_mask;
    out->defrost_mask = defrost_mask;
    out->alarm_high_mask = alarm_high_mask;
    out->sensor_bad_mask = sensor_bad_mask;
    out->fault_mask = fault_mask;
    out->degraded_mask = degraded_mask;
    out->running_count = final_running;
    out->starts_this_tick = starts;
    out->eff_setpoint_dc = eff;
    out->excursion_total_s = st->excursion_total_s;
}

coldchain_status_t coldchain_tick(coldchain_t *st, int64_t dt_s,
                                  coldchain_tariff_t tariff,
                                  const coldchain_room_input_t *inputs,
                                  coldchain_output_t *out) {
    if (!st || !inputs || !out) return COLDCHAIN_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (dt_s <= 0) return COLDCHAIN_ERR_DT;
    if (tariff != COLDCHAIN_TARIFF_VALLEY &&
        tariff != COLDCHAIN_TARIFF_FLAT &&
        tariff != COLDCHAIN_TARIFF_PEAK) {
        return COLDCHAIN_ERR_TARIFF;
    }

    const coldchain_config_t *cfg = &st->cfg;
    const int n = (int)cfg->room_count;
    const int32_t eff = coldchain_eff_setpoint(cfg, tariff);
    bool bad[COLDCHAIN_MAX_ROOMS];
    bool fault[COLDCHAIN_MAX_ROOMS];

    classify_inputs_and_advance_timers(st, inputs, n, dt_s, bad, fault);
    bool defrost_ended =
        apply_forced_off_and_defrost_timers(st, n, dt_s, bad, fault);
    update_sensors_demand_and_alarms(st, cfg, inputs, n, dt_s, eff, bad);
    select_defrost_start(st, cfg, n, tariff, bad, fault, defrost_ended);
    int starts =
        select_compressor_starts(st, cfg, inputs, n, eff, bad, fault);
    stop_compressors_on_cleared_demand(st, cfg, n);
    build_output(st, n, bad, fault, starts, eff, out);
    return COLDCHAIN_OK;
}

coldchain_status_t coldchain_get_room_record(const coldchain_t *st, int room,
                                             coldchain_room_record_t *out) {
    if (!st || !out) return COLDCHAIN_ERR_INVALID_ARG;
    if (room < 0 || room >= (int)st->cfg.room_count) {
        return COLDCHAIN_ERR_INVALID_ARG;
    }
    const coldchain_room_t *r = &st->rooms[room];
    memset(out, 0, sizeof(*out));
    out->excursion_s = r->excursion_s;
    out->alarm_episodes = r->alarm_episodes;
    out->max_temp_dc = r->max_temp_dc;
    out->has_max_temp = r->has_max_temp;
    out->sensor_bad_s = r->sensor_bad_s;
    return COLDCHAIN_OK;
}
