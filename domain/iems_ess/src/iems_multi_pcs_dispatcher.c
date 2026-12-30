/**
 * @file iems_multi_pcs_dispatcher.c
 * @brief Production Commercial Multi-PCS Dynamic Load Sharing & Ramp-Rate Limiting Implementation
 */

#include "iems_multi_pcs_dispatcher.h"

#include <math.h>
#include <string.h>

void iems_pcs_dispatcher_init(iems_multi_pcs_dispatcher_t* disp, double ramp_limit_kw_s) {
    if (!disp) return;
    memset(disp, 0, sizeof(iems_multi_pcs_dispatcher_t));
    disp->ramp_rate_limit_kw_per_sec = (ramp_limit_kw_s > 0.0) ? ramp_limit_kw_s : 50.0;
}

int iems_pcs_dispatcher_register_unit(iems_multi_pcs_dispatcher_t* disp, uint8_t pcs_id,
                                      const char* sn, double rated_kw) {
    if (!disp || pcs_id == 0 || pcs_id > IEMS_MAX_PCS_UNITS) return -1;
    uint8_t idx = pcs_id - 1;
    iems_pcs_unit_t* u = &disp->units[idx];
    u->pcs_id = pcs_id;
    if (sn) strncpy(u->pcs_sn, sn, sizeof(u->pcs_sn) - 1);
    u->rated_power_kw = (rated_kw > 0.0) ? rated_kw : 250.0;
    u->derating_factor = 1.0;
    u->is_online = true;
    u->is_fault = false;

    if (pcs_id > disp->unit_count) {
        disp->unit_count = pcs_id;
    }

    // Recompute total capacity
    disp->total_rated_capacity_kw = 0.0;
    for (uint8_t i = 0; i < disp->unit_count; i++) {
        disp->total_rated_capacity_kw += disp->units[i].rated_power_kw;
    }

    return 0;
}

int iems_pcs_dispatcher_update_status(iems_multi_pcs_dispatcher_t* disp, uint8_t pcs_id,
                                      bool is_online, bool is_fault, double cur_p, double temp_c) {
    if (!disp || pcs_id == 0 || pcs_id > IEMS_MAX_PCS_UNITS) return -1;
    uint8_t idx = pcs_id - 1;
    iems_pcs_unit_t* u = &disp->units[idx];
    u->is_online = is_online;
    u->is_fault = is_fault;
    u->current_power_kw = cur_p;
    u->temp_c = temp_c;

    /* A non-finite temperature reading is a sensor/comm fault, not "cool":
     * fail closed to zero derating and mark the unit faulty. */
    if (!isfinite(temp_c) || !isfinite(cur_p)) {
        u->is_fault = true;
        u->derating_factor = 0.0;
        return 0;
    }

    // Thermal Derating Strategy:
    // If IGBT temp > 75C, linearly derate power from 75C (100%) to 85C (0%)
    if (temp_c > 85.0) {
        u->derating_factor = 0.0;
    } else if (temp_c > 75.0) {
        u->derating_factor = 1.0 - (temp_c - 75.0) / 10.0;
    } else {
        u->derating_factor = 1.0;
    }

    return 0;
}

int iems_pcs_dispatcher_dispatch(iems_multi_pcs_dispatcher_t* disp, double total_demand_kw,
                                 double dt_s) {
    if (!disp || disp->unit_count == 0) return -1;
    if (!isfinite(total_demand_kw) || !isfinite(dt_s)) return -1;

    // 1. Compute Total Available Effective Capacity before ramping so the
    //    dispatched target can never exceed what the healthy units can carry.
    double total_effective_capacity = 0.0;
    for (uint8_t i = 0; i < disp->unit_count; i++) {
        iems_pcs_unit_t* u = &disp->units[i];
        if (u->is_online && !u->is_fault && u->derating_factor > 0.0) {
            total_effective_capacity += u->rated_power_kw * u->derating_factor;
        }
    }

    // 2. No units available: clear state and reject.
    if (total_effective_capacity <= 0.001) {
        disp->last_total_dispatched_kw = 0.0;
        for (uint8_t i = 0; i < disp->unit_count; i++) {
            disp->units[i].target_power_kw = 0.0;
        }
        return -2;
    }

    // 3. Ramp-Rate Limiting + capacity clamp:
    //    |dPower| <= ramp_rate * dt and |target| <= total_effective_capacity.
    double max_delta_kw = disp->ramp_rate_limit_kw_per_sec * (dt_s > 0.0 ? dt_s : 0.1);
    double last_kw = isfinite(disp->last_total_dispatched_kw) ? disp->last_total_dispatched_kw : 0.0;
    double target_ramp_kw = total_demand_kw;
    double delta_demand = total_demand_kw - last_kw;

    if (delta_demand > max_delta_kw) {
        target_ramp_kw = last_kw + max_delta_kw;
    } else if (delta_demand < -max_delta_kw) {
        target_ramp_kw = last_kw - max_delta_kw;
    }
    if (target_ramp_kw > total_effective_capacity) {
        target_ramp_kw = total_effective_capacity;
    } else if (target_ramp_kw < -total_effective_capacity) {
        target_ramp_kw = -total_effective_capacity;
    }
    disp->last_total_dispatched_kw = target_ramp_kw;

    // 4. Proportional Dispatch
    for (uint8_t i = 0; i < disp->unit_count; i++) {
        iems_pcs_unit_t* u = &disp->units[i];
        if (u->is_online && !u->is_fault && u->derating_factor > 0.0) {
            double effective_cap = u->rated_power_kw * u->derating_factor;
            double share = effective_cap / total_effective_capacity;
            u->target_power_kw = target_ramp_kw * share;
        } else {
            u->target_power_kw = 0.0;
        }
    }

    return 0;
}
