/* basestation-energy-pack: 基站市电/油机/蓄电池/光伏混合供电决策核.
 *
 * Evaluation order (fail-closed, documented in one place):
 *   1. invalid config        -> invalid decision, state preserved
 *   2. invalid/stale input   -> invalid decision, state preserved
 *   3. backup estimate       -> usable = max(soc-reserve,0)/100*capacity;
 *                               net = max(load-pv,0);
 *                               net>0 ? min(usable/net, 999) : 999
 *                               (usable==0 -> 0; sentinel always finite)
 *   4. grid available        -> peak: discharge min(net,max_discharge) when
 *                               soc>reserve; valley: charge to
 *                               valley_target (surplus PV first, grid tops
 *                               up); flat: no battery except PV surplus
 *                               charge min(max_charge,surplus) while
 *                               soc<100; never charge in peak.
 *   5. grid absent           -> genset running: mode GENSET, battery 0;
 *                               else battery discharge min(net,max_discharge)
 *                               when soc>reserve, or PV-surplus charge.
 *   6. genset command        -> grid absent, not running: START when
 *                               soc<=start and stopped >= min_off; grid
 *                               absent, running: STOP when soc>=stop and
 *                               run >= min_run; grid present, running:
 *                               STOP after min_run; otherwise HOLD.
 *   7. alarm                 -> grid absent: backup<critical CRITICAL,
 *                               backup<warn WARN, fuel<=fuel_warn at least
 *                               WARN, soc<=reserve at least WARN; grid
 *                               present: soc<=reserve or fuel<=fuel_warn ->
 *                               WARN; else OK.
 *   8. next_state            -> timer follows observed genset_running;
 *                               first valid tick initialises the timer with
 *                               zero elapsed time (conservative).
 *
 * Hour-of-day uses fmod(now_s, 86400.0) so any finite non-negative now_s is
 * safe; callers pass local-shifted seconds if now_s is a UTC epoch.
 */
#include "basestation_energy.h"

#include <math.h>

const basestation_energy_config_t basestation_energy_default_config = {
    .battery_capacity_kwh = 100.0,
    .soc_reserve_pct = 20.0,
    .soc_genset_start_pct = 30.0,
    .soc_genset_stop_pct = 80.0,
    .min_genset_run_s = 1800.0,
    .min_genset_off_s = 300.0,
    .battery_max_charge_kw = 3.0,
    .battery_max_discharge_kw = 4.0,
    .valley_charge_target_soc_pct = 80.0,
    .peak_start_hour = 18u,
    .peak_end_hour = 22u,
    .valley_start_hour = 0u,
    .valley_end_hour = 6u,
    .backup_warn_hours = 6.0,
    .backup_critical_hours = 2.0,
    .max_age_s = 60.0,
    .fuel_warn_pct = 20.0,
};

static bool hour_in_window(uint32_t hour, uint32_t start, uint32_t end) {
    if (start < end) return hour >= start && hour < end;
    return hour >= start || hour < end; /* wrap-around, e.g. 22 -> 6 */
}

static bool window_valid(uint32_t start, uint32_t end) {
    return start < 24u && end < 24u && start != end;
}

bool basestation_energy_config_valid(const basestation_energy_config_t *cfg) {
    if (!cfg) return false;
    if (!isfinite(cfg->battery_capacity_kwh) ||
        cfg->battery_capacity_kwh <= 0.0) {
        return false;
    }
    if (!isfinite(cfg->soc_reserve_pct) ||
        !isfinite(cfg->soc_genset_start_pct) ||
        !isfinite(cfg->soc_genset_stop_pct)) {
        return false;
    }
    if (cfg->soc_reserve_pct < 0.0 ||
        cfg->soc_reserve_pct >= cfg->soc_genset_start_pct ||
        cfg->soc_genset_start_pct >= cfg->soc_genset_stop_pct ||
        cfg->soc_genset_stop_pct > BASESTATION_ENERGY_SOC_MAX_PCT) {
        return false;
    }
    if (!isfinite(cfg->min_genset_run_s) || cfg->min_genset_run_s < 0.0 ||
        !isfinite(cfg->min_genset_off_s) || cfg->min_genset_off_s < 0.0) {
        return false;
    }
    if (!isfinite(cfg->battery_max_charge_kw) ||
        cfg->battery_max_charge_kw <= 0.0 ||
        !isfinite(cfg->battery_max_discharge_kw) ||
        cfg->battery_max_discharge_kw <= 0.0) {
        return false;
    }
    if (!isfinite(cfg->valley_charge_target_soc_pct) ||
        cfg->valley_charge_target_soc_pct < cfg->soc_reserve_pct ||
        cfg->valley_charge_target_soc_pct >
            BASESTATION_ENERGY_SOC_MAX_PCT) {
        return false;
    }
    if (!window_valid(cfg->peak_start_hour, cfg->peak_end_hour) ||
        !window_valid(cfg->valley_start_hour, cfg->valley_end_hour)) {
        return false;
    }
    for (uint32_t h = 0u; h < 24u; h++) {
        if (hour_in_window(h, cfg->peak_start_hour, cfg->peak_end_hour) &&
            hour_in_window(h, cfg->valley_start_hour, cfg->valley_end_hour)) {
            return false;
        }
    }
    if (!isfinite(cfg->backup_warn_hours) || cfg->backup_warn_hours <= 0.0 ||
        !isfinite(cfg->backup_critical_hours) ||
        cfg->backup_critical_hours < 0.0 ||
        cfg->backup_critical_hours > cfg->backup_warn_hours) {
        return false;
    }
    if (!isfinite(cfg->max_age_s) || cfg->max_age_s <= 0.0) return false;
    if (!isfinite(cfg->fuel_warn_pct) || cfg->fuel_warn_pct < 0.0 ||
        cfg->fuel_warn_pct > 100.0) {
        return false;
    }
    return true;
}

bool basestation_energy_init(basestation_energy_state_t *state,
                             const basestation_energy_config_t *cfg) {
    if (!state) return false;
    state->initialized = false;
    state->genset_running = false;
    state->state_since_s = 0.0;
    return basestation_energy_config_valid(
        cfg ? cfg : &basestation_energy_default_config);
}

const char *basestation_energy_mode_name(basestation_energy_mode_t mode) {
    switch (mode) {
    case BASESTATION_MODE_INVALID: return "invalid";
    case BASESTATION_MODE_GRID: return "grid";
    case BASESTATION_MODE_BATTERY: return "battery";
    case BASESTATION_MODE_GENSET: return "genset";
    case BASESTATION_MODE_PV_SURPLUS: return "pv_surplus";
    }
    return "unknown";
}

const char *basestation_energy_genset_cmd_name(
    basestation_energy_genset_cmd_t cmd) {
    switch (cmd) {
    case BASESTATION_GENSET_HOLD: return "hold";
    case BASESTATION_GENSET_START: return "start";
    case BASESTATION_GENSET_STOP: return "stop";
    }
    return "unknown";
}

const char *basestation_energy_alarm_name(basestation_energy_alarm_t alarm) {
    switch (alarm) {
    case BASESTATION_ALARM_OK: return "ok";
    case BASESTATION_ALARM_WARN: return "warn";
    case BASESTATION_ALARM_CRITICAL: return "critical";
    case BASESTATION_ALARM_DATA_INVALID: return "data_invalid";
    }
    return "unknown";
}

static basestation_energy_decision_t invalid_decision(
    const basestation_energy_state_t *state) {
    basestation_energy_decision_t out;
    out.mode = BASESTATION_MODE_INVALID;
    out.backup_hours = BASESTATION_ENERGY_BACKUP_HOURS_INVALID;
    out.usable_kwh = 0.0;
    out.net_load_kw = 0.0;
    out.battery_power_kw = 0.0;
    out.grid_import_kw = 0.0;
    out.genset_cmd = BASESTATION_GENSET_HOLD;
    out.alarm = BASESTATION_ALARM_DATA_INVALID;
    out.valid = false;
    if (state) {
        out.next_state = *state;
    } else {
        out.next_state.initialized = false;
        out.next_state.genset_running = false;
        out.next_state.state_since_s = 0.0;
    }
    return out;
}

static bool input_valid(const basestation_energy_config_t *cfg,
                        const basestation_energy_state_t *state,
                        const basestation_energy_input_t *input) {
    if (!state || !input) return false;
    if (!input->quality_good) return false;
    if (!isfinite(input->load_kw) || input->load_kw < 0.0) return false;
    if (!isfinite(input->pv_kw) || input->pv_kw < 0.0) return false;
    if (!isfinite(input->battery_soc_pct) ||
        input->battery_soc_pct < 0.0 ||
        input->battery_soc_pct > BASESTATION_ENERGY_SOC_MAX_PCT) {
        return false;
    }
    if (!isfinite(input->fuel_pct) || input->fuel_pct < 0.0 ||
        input->fuel_pct > 100.0) {
        return false;
    }
    if (!isfinite(input->now_s) || input->now_s < 0.0) return false;
    if (!isfinite(input->age_s) || input->age_s < 0.0 ||
        input->age_s > cfg->max_age_s) {
        return false;
    }
    if (state->initialized &&
        (!isfinite(state->state_since_s) || state->state_since_s < 0.0)) {
        return false;
    }
    return true;
}

static double elapsed_s(const basestation_energy_state_t *state,
                        bool running, double now_s) {
    if (!state->initialized) return 0.0;
    if (state->genset_running != running) return 0.0;
    double elapsed = now_s - state->state_since_s;
    return elapsed > 0.0 ? elapsed : 0.0;
}

static basestation_energy_alarm_t alarm_max(basestation_energy_alarm_t a,
                                            basestation_energy_alarm_t b) {
    return a > b ? a : b;
}

static uint32_t hour_of_day(double now_s) {
    double second_of_day = fmod(now_s, 86400.0);
    if (second_of_day < 0.0) second_of_day = 0.0;
    uint32_t hour = (uint32_t)(second_of_day / 3600.0);
    return hour < 24u ? hour : 23u;
}

basestation_energy_decision_t basestation_energy_evaluate(
    const basestation_energy_config_t *cfg,
    const basestation_energy_state_t *state,
    const basestation_energy_input_t *input) {
    if (!basestation_energy_config_valid(cfg)) {
        return invalid_decision(state);
    }
    if (!input_valid(cfg, state, input)) {
        return invalid_decision(state);
    }

    const double reserve = cfg->soc_reserve_pct;
    const double soc = input->battery_soc_pct;
    const double usable =
        soc > reserve
            ? (soc - reserve) / 100.0 * cfg->battery_capacity_kwh
            : 0.0;
    const double surplus =
        input->pv_kw > input->load_kw ? input->pv_kw - input->load_kw : 0.0;
    const double net = input->load_kw > input->pv_kw
                           ? input->load_kw - input->pv_kw
                           : 0.0;

    double backup_hours = 0.0;
    if (net <= 0.0) {
        backup_hours = BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED;
    } else if (usable > 0.0) {
        backup_hours = usable / net;
        if (backup_hours > BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED) {
            backup_hours = BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED;
        }
    }

    const uint32_t hour = hour_of_day(input->now_s);
    const bool in_peak =
        hour_in_window(hour, cfg->peak_start_hour, cfg->peak_end_hour);
    const bool in_valley =
        hour_in_window(hour, cfg->valley_start_hour, cfg->valley_end_hour);

    double battery_power = 0.0;
    double grid_import = 0.0;
    basestation_energy_mode_t mode = BASESTATION_MODE_GRID;

    if (input->grid_available) {
        grid_import = net;
        if (input->pv_kw >= input->load_kw) {
            mode = BASESTATION_MODE_PV_SURPLUS;
            const double charge_cap =
                soc < BASESTATION_ENERGY_SOC_MAX_PCT
                    ? cfg->battery_max_charge_kw
                    : 0.0;
            if (in_valley && soc < cfg->valley_charge_target_soc_pct) {
                /* Valley: charge at max_charge; PV surplus supplies first,
                 * grid tops up the remainder. */
                const double charge = charge_cap;
                const double grid_to_battery =
                    charge > surplus ? charge - surplus : 0.0;
                battery_power = -charge;
                grid_import = grid_to_battery;
            } else if (!in_peak) {
                /* Flat (or valley already at target): absorb PV surplus up
                 * to max_charge and the 100% SOC ceiling, never import. */
                const double charge =
                    surplus < charge_cap ? surplus : charge_cap;
                battery_power = -charge;
                grid_import = 0.0;
            } else {
                /* Peak with PV covering the load: no discharge, no charge. */
                battery_power = 0.0;
                grid_import = 0.0;
            }
        } else if (in_peak && soc > reserve) {
            /* Peak shaving: discharge up to net and max_discharge. */
            const double discharge = net < cfg->battery_max_discharge_kw
                                         ? net
                                         : cfg->battery_max_discharge_kw;
            battery_power = discharge;
            grid_import = net - discharge;
        } else if (in_valley && soc < cfg->valley_charge_target_soc_pct) {
            /* Valley arbitrage charging: power cap max_charge while SOC is
             * below target; the host re-evaluates every tick, so no
             * energy/time integration is assumed here. */
            const double charge = cfg->battery_max_charge_kw;
            battery_power = -charge;
            grid_import = net + charge;
        } else {
            mode = BASESTATION_MODE_GRID;
            battery_power = 0.0;
            grid_import = net;
        }
    } else {
        grid_import = 0.0;
        if (input->genset_running) {
            mode = BASESTATION_MODE_GENSET;
            battery_power = 0.0;
        } else if (input->pv_kw >= input->load_kw) {
            mode = BASESTATION_MODE_PV_SURPLUS;
            const double charge_cap =
                soc < BASESTATION_ENERGY_SOC_MAX_PCT
                    ? cfg->battery_max_charge_kw
                    : 0.0;
            const double charge = surplus < charge_cap ? surplus : charge_cap;
            battery_power = -charge;
        } else {
            mode = BASESTATION_MODE_BATTERY;
            if (soc > reserve) {
                battery_power = net < cfg->battery_max_discharge_kw
                                    ? net
                                    : cfg->battery_max_discharge_kw;
            } else {
                battery_power = 0.0;
            }
        }
    }

    const double run_elapsed =
        elapsed_s(state, true, input->now_s);
    const double off_elapsed =
        elapsed_s(state, false, input->now_s);

    basestation_energy_genset_cmd_t genset_cmd = BASESTATION_GENSET_HOLD;
    if (input->grid_available) {
        /* On grid restore, run the genset for at least min_run before
         * stopping to avoid short cycling. Never issue START on grid. */
        if (input->genset_running && run_elapsed >= cfg->min_genset_run_s) {
            genset_cmd = BASESTATION_GENSET_STOP;
        }
    } else if (input->genset_running) {
        if (soc >= cfg->soc_genset_stop_pct &&
            run_elapsed >= cfg->min_genset_run_s) {
            genset_cmd = BASESTATION_GENSET_STOP;
        }
    } else if (soc <= cfg->soc_genset_start_pct &&
               off_elapsed >= cfg->min_genset_off_s) {
        genset_cmd = BASESTATION_GENSET_START;
    }

    basestation_energy_alarm_t alarm = BASESTATION_ALARM_OK;
    if (input->grid_available) {
        if (soc <= reserve) alarm = BASESTATION_ALARM_WARN;
        if (input->fuel_pct <= cfg->fuel_warn_pct) {
            alarm = alarm_max(alarm, BASESTATION_ALARM_WARN);
        }
    } else {
        if (backup_hours < cfg->backup_critical_hours) {
            alarm = BASESTATION_ALARM_CRITICAL;
        } else if (backup_hours < cfg->backup_warn_hours) {
            alarm = BASESTATION_ALARM_WARN;
        }
        if (soc <= reserve) {
            alarm = alarm_max(alarm, BASESTATION_ALARM_WARN);
        }
        if (input->fuel_pct <= cfg->fuel_warn_pct) {
            alarm = alarm_max(alarm, BASESTATION_ALARM_WARN);
        }
    }

    basestation_energy_decision_t out;
    out.mode = mode;
    out.backup_hours = backup_hours;
    out.usable_kwh = usable;
    out.net_load_kw = net;
    out.battery_power_kw = battery_power;
    out.grid_import_kw = grid_import;
    out.genset_cmd = genset_cmd;
    out.alarm = alarm;
    out.valid = true;
    out.next_state = *state;
    if (!state->initialized) {
        out.next_state.initialized = true;
        out.next_state.genset_running = input->genset_running;
        out.next_state.state_since_s = input->now_s;
    } else if (state->genset_running != input->genset_running) {
        out.next_state.genset_running = input->genset_running;
        out.next_state.state_since_s = input->now_s;
    }
    return out;
}
