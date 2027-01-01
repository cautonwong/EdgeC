/* marine-pack seed: vessel hybrid power pure decision core.
 *
 * Pipeline (all validation is fail-closed):
 *   1. config validation (null / range / non-finite)
 *   2. state validation (all four accumulators finite and >= 0)
 *   3. input validation (quality, finite, ranges, exact 0/1 flags,
 *      shore and fuel-flow interlock consistency)
 *   4. optional voyage reset, then trapezoid-free rectangular integration
 *      of fuel / load energy / genset energy / distance over dt
 *   5. mode, advisory battery power, advisory load-shed tier, alarm
 *
 * Fuel/SFC are estimate-basis values: fuel volume comes from the flow
 * meter sample and mass from fuel_density_kg_per_l (placeholder config).
 */
#include "marine.h"

#include <math.h>
#include <string.h>

const marine_config_t marine_default_config = {
    .genset_rated_kw = 1000.0,
    .shore_capacity_kw = 500.0,
    .soc_reserve_pct = 30.0,
    .soc_charge_target_pct = 80.0,
    .battery_max_charge_kw = 100.0,
    .battery_max_discharge_kw = 150.0,
    .assist_load_pct = 85.0,
    .shed_load_pct = 95.0,
    .fuel_density_kg_per_l = 0.85,
    .max_age_s = 60.0,
    .max_dt_s = 3600.0
};

static bool finite_all_config(const marine_config_t *cfg) {
    return isfinite(cfg->genset_rated_kw) &&
           isfinite(cfg->shore_capacity_kw) &&
           isfinite(cfg->soc_reserve_pct) &&
           isfinite(cfg->soc_charge_target_pct) &&
           isfinite(cfg->battery_max_charge_kw) &&
           isfinite(cfg->battery_max_discharge_kw) &&
           isfinite(cfg->assist_load_pct) &&
           isfinite(cfg->shed_load_pct) &&
           isfinite(cfg->fuel_density_kg_per_l) &&
           isfinite(cfg->max_age_s) && isfinite(cfg->max_dt_s);
}

bool marine_config_valid(const marine_config_t *cfg) {
    if (!cfg || !finite_all_config(cfg)) return false;
    if (!(cfg->genset_rated_kw > 0.0)) return false;
    if (!(cfg->shore_capacity_kw > 0.0)) return false;
    if (cfg->soc_reserve_pct < 0.0) return false;
    if (!(cfg->soc_reserve_pct < cfg->soc_charge_target_pct)) return false;
    if (cfg->soc_charge_target_pct > 100.0) return false;
    if (!(cfg->battery_max_charge_kw > 0.0)) return false;
    if (!(cfg->battery_max_discharge_kw > 0.0)) return false;
    if (!(cfg->assist_load_pct > 0.0)) return false;
    if (!(cfg->assist_load_pct < cfg->shed_load_pct)) return false;
    if (cfg->shed_load_pct > 110.0) return false;
    if (!(cfg->fuel_density_kg_per_l > 0.0)) return false;
    if (!(cfg->max_age_s > 0.0)) return false;
    if (!(cfg->max_dt_s > 0.0)) return false;
    return true;
}

void marine_state_init(marine_state_t *state) {
    if (state) memset(state, 0, sizeof(*state));
}

const char *marine_mode_name(marine_mode_t mode) {
    switch (mode) {
    case MARINE_MODE_INVALID: return "invalid";
    case MARINE_MODE_SHORE: return "shore";
    case MARINE_MODE_GENSET: return "genset";
    case MARINE_MODE_HYBRID_ASSIST: return "hybrid_assist";
    case MARINE_MODE_BATTERY_ONLY: return "battery_only";
    case MARINE_MODE_SHORE_GENSET: return "shore_genset";
    }
    return "invalid";
}

const char *marine_alarm_name(marine_alarm_t alarm) {
    switch (alarm) {
    case MARINE_ALARM_OK: return "ok";
    case MARINE_ALARM_WARN: return "warn";
    case MARINE_ALARM_CRITICAL: return "critical";
    case MARINE_ALARM_DATA_INVALID: return "data_invalid";
    }
    return "data_invalid";
}

static marine_decision_t fail_closed(const marine_state_t *state) {
    marine_decision_t d;
    memset(&d, 0, sizeof(d));
    d.mode = MARINE_MODE_INVALID;
    d.alarm = MARINE_ALARM_DATA_INVALID;
    d.valid = false;
    d.load_shed_tier = 0;
    d.fuel_per_nm = -1.0;
    d.sfc_g_per_kwh = -1.0;
    if (state) {
        d.voyage_fuel_l = state->voyage_fuel_l;
        d.voyage_energy_kwh = state->voyage_load_energy_kwh;
        d.voyage_distance_nm = state->voyage_distance_nm;
        d.next_state = *state;
    }
    return d;
}

static bool state_valid(const marine_state_t *state) {
    const double values[4] = {
        state->voyage_fuel_l,
        state->voyage_load_energy_kwh,
        state->voyage_genset_energy_kwh,
        state->voyage_distance_nm
    };
    for (int i = 0; i < 4; i++) {
        if (!isfinite(values[i]) || values[i] < 0.0) return false;
    }
    return true;
}

static bool input_valid(const marine_config_t *cfg,
                        const marine_input_t *in) {
    const double values[10] = {
        in->genset_kw,       in->shore_connected, in->shore_kw,
        in->load_kw,         in->battery_soc_pct, in->fuel_flow_lph,
        in->speed_kn,        in->dt_s,            in->voyage_reset,
        in->data_age_s
    };
    for (int i = 0; i < 10; i++) {
        if (!isfinite(values[i])) return false;
    }
    if (!in->quality_good) return false;
    if (in->genset_kw < 0.0 ||
        in->genset_kw > cfg->genset_rated_kw * 1.5) return false;
    if (in->shore_kw < 0.0) return false;
    if (in->load_kw < 0.0) return false;
    if (in->battery_soc_pct < 0.0 || in->battery_soc_pct > 100.0) return false;
    if (in->fuel_flow_lph < 0.0 || in->fuel_flow_lph > 10000.0) return false;
    if (in->speed_kn < 0.0 || in->speed_kn > 50.0) return false;
    if (!(in->dt_s > 0.0) || in->dt_s > cfg->max_dt_s) return false;
    if (in->data_age_s < 0.0 || in->data_age_s > cfg->max_age_s) return false;
    if (!(in->shore_connected == 0.0 || in->shore_connected == 1.0)) {
        return false;
    }
    if (!(in->voyage_reset == 0.0 || in->voyage_reset == 1.0)) return false;
    if (in->shore_connected == 0.0 && in->shore_kw > 0.0) return false;
    if (in->genset_kw == 0.0 && in->fuel_flow_lph > 0.0) return false;
    return true;
}

marine_decision_t marine_evaluate(const marine_config_t *cfg,
                                  const marine_state_t *state,
                                  const marine_input_t *input) {
    if (!cfg || !marine_config_valid(cfg)) return fail_closed(state);
    if (!state || !input) return fail_closed(state);
    if (!state_valid(state)) return fail_closed(state);
    if (!input_valid(cfg, input)) return fail_closed(state);

    const double genset = input->genset_kw;
    const double load = input->load_kw;
    const double soc = input->battery_soc_pct;
    const double flow = input->fuel_flow_lph;
    const double speed = input->speed_kn;
    const double dt = input->dt_s;
    const double hours = dt / 3600.0;
    const bool shore_connected = input->shore_connected == 1.0;

    marine_state_t next = *state;
    if (input->voyage_reset == 1.0) {
        next.voyage_fuel_l = 0.0;
        next.voyage_load_energy_kwh = 0.0;
        next.voyage_genset_energy_kwh = 0.0;
        next.voyage_distance_nm = 0.0;
    }
    next.voyage_fuel_l += flow * hours;
    next.voyage_load_energy_kwh += load * hours;
    next.voyage_genset_energy_kwh += genset * hours;
    next.voyage_distance_nm += speed * hours;

    const double load_pct = genset / cfg->genset_rated_kw * 100.0;
    const double assist_kw =
        cfg->genset_rated_kw * cfg->assist_load_pct / 100.0;

    marine_mode_t mode;
    if (shore_connected && genset == 0.0) {
        mode = MARINE_MODE_SHORE;
    } else if (shore_connected && genset > 0.0) {
        mode = load_pct > cfg->assist_load_pct ? MARINE_MODE_HYBRID_ASSIST
                                               : MARINE_MODE_SHORE_GENSET;
    } else if (genset > 0.0) {
        mode = load_pct > cfg->assist_load_pct ? MARINE_MODE_HYBRID_ASSIST
                                               : MARINE_MODE_GENSET;
    } else {
        mode = MARINE_MODE_BATTERY_ONLY;
    }

    double battery_power_kw = 0.0;
    switch (mode) {
    case MARINE_MODE_HYBRID_ASSIST:
        if (soc > cfg->soc_reserve_pct) {
            double discharge = genset - assist_kw;
            if (discharge < 0.0) discharge = 0.0;
            if (discharge > cfg->battery_max_discharge_kw) {
                discharge = cfg->battery_max_discharge_kw;
            }
            battery_power_kw = discharge;
        }
        break;
    case MARINE_MODE_SHORE:
        if (load > cfg->shore_capacity_kw) {
            if (soc > cfg->soc_reserve_pct) {
                double discharge = load - cfg->shore_capacity_kw;
                if (discharge > cfg->battery_max_discharge_kw) {
                    discharge = cfg->battery_max_discharge_kw;
                }
                battery_power_kw = discharge;
            }
        } else if (soc < cfg->soc_charge_target_pct) {
            double charge = cfg->shore_capacity_kw - load;
            if (charge > cfg->battery_max_charge_kw) {
                charge = cfg->battery_max_charge_kw;
            }
            if (charge > 0.0) battery_power_kw = -charge;
        }
        break;
    case MARINE_MODE_GENSET:
        if (soc < cfg->soc_charge_target_pct) {
            double headroom = assist_kw - genset;
            if (headroom > 0.0) {
                double charge = headroom;
                if (charge > cfg->battery_max_charge_kw) {
                    charge = cfg->battery_max_charge_kw;
                }
                battery_power_kw = -charge;
            }
        }
        break;
    case MARINE_MODE_SHORE_GENSET:
        battery_power_kw = 0.0;
        break;
    case MARINE_MODE_BATTERY_ONLY:
        if (soc > cfg->soc_reserve_pct) {
            double discharge = load;
            if (discharge > cfg->battery_max_discharge_kw) {
                discharge = cfg->battery_max_discharge_kw;
            }
            battery_power_kw = discharge;
        }
        break;
    case MARINE_MODE_INVALID:
        break;
    }

    int load_shed_tier = 0;
    if (mode == MARINE_MODE_GENSET || mode == MARINE_MODE_HYBRID_ASSIST ||
        mode == MARINE_MODE_SHORE_GENSET) {
        if (load_pct >= cfg->shed_load_pct) {
            load_shed_tier = 2;
        } else if (load_pct > cfg->assist_load_pct) {
            load_shed_tier = 1;
        }
    } else if (mode == MARINE_MODE_SHORE) {
        if (load > cfg->shore_capacity_kw +
                       cfg->battery_max_discharge_kw) {
            load_shed_tier = 2;
        } else if (load > cfg->shore_capacity_kw) {
            load_shed_tier = 1;
        }
    } else if (mode == MARINE_MODE_BATTERY_ONLY) {
        if (load > cfg->battery_max_discharge_kw ||
            soc <= cfg->soc_reserve_pct) {
            load_shed_tier = 2;
        } else if (soc <= cfg->soc_reserve_pct + 10.0) {
            load_shed_tier = 1;
        }
    }

    marine_alarm_t alarm;
    if (load_shed_tier == 2 || load_pct > 100.0 ||
        (mode == MARINE_MODE_BATTERY_ONLY &&
         soc <= cfg->soc_reserve_pct)) {
        alarm = MARINE_ALARM_CRITICAL;
    } else if (load_shed_tier == 1 || mode == MARINE_MODE_BATTERY_ONLY ||
               soc <= cfg->soc_reserve_pct ||
               (genset > 0.0 && flow == 0.0)) {
        alarm = MARINE_ALARM_WARN;
    } else {
        alarm = MARINE_ALARM_OK;
    }

    marine_decision_t d;
    memset(&d, 0, sizeof(d));
    d.mode = mode;
    d.genset_load_pct = load_pct;
    d.battery_power_kw = battery_power_kw;
    d.shore_import_kw = shore_connected ? input->shore_kw : 0.0;
    d.load_shed_tier = load_shed_tier;
    d.voyage_fuel_l = next.voyage_fuel_l;
    d.voyage_energy_kwh = next.voyage_load_energy_kwh;
    d.voyage_distance_nm = next.voyage_distance_nm;
    d.fuel_per_nm = next.voyage_distance_nm > 0.0
                        ? next.voyage_fuel_l / next.voyage_distance_nm
                        : -1.0;
    d.sfc_g_per_kwh = next.voyage_genset_energy_kwh > 0.0
                          ? next.voyage_fuel_l *
                                cfg->fuel_density_kg_per_l * 1000.0 /
                                next.voyage_genset_energy_kwh
                          : -1.0;
    d.alarm = alarm;
    d.valid = true;
    d.next_state = next;
    return d;
}
