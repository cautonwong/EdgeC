/**
 * @file iems_ev_run.c
 * @brief P5-03c: two-step pure EV run entry. See the header for the contract.
 */

#include "iems_ev_run.h"

#include <math.h>

#include "iems_ev_alloc_plan.h"
#include "iems_ev_setpoints.h"

/* Zero at most the 30 entries the two stages can index, so a rejected caller
 * that claims count > 30 is never written past its own cap. */
static void zero_outputs(const iems_ev_run_io_t *io) {
    if (io == NULL) return;
    const size_t bounded = io->count < IEMS_EV_RUN_MAX_PILES ? io->count : IEMS_EV_RUN_MAX_PILES;
    if (io->assigned_kw != NULL) {
        for (size_t i = 0; i < bounded; i++) io->assigned_kw[i] = 0.0;
    }
    if (io->write != NULL) {
        for (size_t i = 0; i < bounded; i++) io->write[i] = false;
    }
    if (io->value_kw != NULL) {
        for (size_t i = 0; i < bounded; i++) io->value_kw[i] = 0.0;
    }
    if (io->remaining_kw != NULL) *io->remaining_kw = 0.0;
    if (io->idle_count != NULL) *io->idle_count = 0;
    if (io->no_weight != NULL) *io->no_weight = false;
}

static iems_ev_run_status_t reject(const iems_ev_run_io_t *io) {
    zero_outputs(io);
    return IEMS_EV_RUN_BAD_CONFIG;
}

/* The plan stage owns every allocation field; this entry adds only the output
 * pointers and the one field that belongs to setpoints. */
static bool run_valid(const iems_ev_run_io_t *io) {
    if (io == NULL || io->piles == NULL || io->assigned_kw == NULL || io->write == NULL ||
        io->value_kw == NULL || io->count > IEMS_EV_RUN_MAX_PILES) {
        return false;
    }
    for (size_t i = 0; i < io->count; i++) {
        if (!isfinite(io->piles[i].offline_power_kw) || io->piles[i].offline_power_kw < 0.0) {
            return false;
        }
    }
    return true;
}

iems_ev_run_status_t iems_ev_alloc_run(const iems_ev_run_io_t *io) {
    if (!run_valid(io)) return reject(io);

    iems_ev_plan_pile_t plan_piles[IEMS_EV_RUN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        plan_piles[i].valid = io->piles[i].valid;
        plan_piles[i].offline = io->piles[i].offline;
        plan_piles[i].need_kw = io->piles[i].need_kw;
        plan_piles[i].rated_kw = io->piles[i].rated_kw;
        plan_piles[i].min_kw = io->piles[i].min_kw;
        plan_piles[i].real_power_kw = io->piles[i].real_power_kw;
        plan_piles[i].charge_time_a_s = io->piles[i].charge_time_a_s;
        plan_piles[i].charge_time_b_s = io->piles[i].charge_time_b_s;
    }
    iems_ev_plan_io_t plan_io = {0};
    plan_io.strategy = io->strategy;
    plan_io.piles = plan_piles;
    plan_io.count = io->count;
    plan_io.limit_kw = io->limit_kw;
    plan_io.offline_total_kw = io->offline_total_kw;
    plan_io.assigned_kw = io->assigned_kw;
    plan_io.remaining_kw = io->remaining_kw;
    plan_io.idle_count = io->idle_count;
    plan_io.no_weight = io->no_weight;
    if (iems_ev_alloc_plan(&plan_io) != IEMS_EV_PLAN_OK) return reject(io);

    iems_ev_setpoint_pile_t setpoint_piles[IEMS_EV_RUN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        setpoint_piles[i].valid = io->piles[i].valid;
        setpoint_piles[i].offline = io->piles[i].offline;
        setpoint_piles[i].assigned_kw = io->assigned_kw[i];
        setpoint_piles[i].rated_kw = io->piles[i].rated_kw;
        setpoint_piles[i].offline_power_kw = io->piles[i].offline_power_kw;
    }
    iems_ev_setpoints_io_t setpoint_io = {0};
    setpoint_io.control_enabled = io->control_enabled;
    setpoint_io.piles = setpoint_piles;
    setpoint_io.count = io->count;
    setpoint_io.write = io->write;
    setpoint_io.value_kw = io->value_kw;
    if (iems_ev_setpoints_plan(&setpoint_io) != IEMS_EV_SETPOINTS_OK) return reject(io);

    return IEMS_EV_RUN_OK;
}
