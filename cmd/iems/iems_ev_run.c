/**
 * @file iems_ev_run.c
 * @brief P5-03c: two-step pure EV run entry. See the header for the contract.
 */

#include "iems_ev_run.h"

#include <math.h>

#include "iems_ev_alloc_plan.h"
#include "iems_ev_setpoints.h"

/* Zero at most the IEMS_EV_MAX_PILES entries the two stages can index, so a
 * rejected caller that claims a larger count is never written past its own
 * cap. */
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

static bool strategy_valid(iems_ev_plan_strategy_t strategy) {
    return strategy == IEMS_EV_PLAN_FCFS || strategy == IEMS_EV_PLAN_AVG ||
           strategy == IEMS_EV_PLAN_FOLLOW_NEED;
}

/* rated is read for every valid online pile in both control modes. Only the
 * control-enabled path runs the plan stage, so only it reads the plan fields.
 * A finite negative need is accepted; plan clamps it at the mapping. */
static bool pile_plan_fields_valid(const iems_ev_run_pile_t *pile) {
    return isfinite(pile->need_kw) && isfinite(pile->min_kw) && isfinite(pile->real_power_kw) &&
           pile->min_kw >= 0.0 && pile->real_power_kw >= 0.0 && pile->charge_time_a_s >= 0 &&
           pile->charge_time_b_s >= 0;
}

static bool pile_online_valid(const iems_ev_run_pile_t *pile, bool control_enabled) {
    return isfinite(pile->rated_kw) && pile->rated_kw >= 0.0 &&
           (!control_enabled || pile_plan_fields_valid(pile));
}

/* A valid offline pile is read only for its offline_power (offline_total, then
 * the setpoint value). */
static bool pile_offline_valid(const iems_ev_run_pile_t *pile) {
    return isfinite(pile->offline_power_kw) && pile->offline_power_kw >= 0.0;
}

/* Validation follows the read path (ticket rule 1): an invalid pile has no
 * fields read, an offline pile only offline_power, an online pile rated and
 * (control enabled) the plan fields. */
static bool run_valid(const iems_ev_run_io_t *io) {
    if (io == NULL || io->piles == NULL || io->assigned_kw == NULL || io->write == NULL ||
        io->value_kw == NULL || io->count > IEMS_EV_RUN_MAX_PILES) {
        return false;
    }
    if (!strategy_valid(io->strategy) || !isfinite(io->limit_kw)) return false;
    for (size_t i = 0; i < io->count; i++) {
        const iems_ev_run_pile_t *pile = &io->piles[i];
        if (!pile->valid) continue;
        if (pile->offline) {
            if (!pile_offline_valid(pile)) return false;
        } else if (!pile_online_valid(pile, io->control_enabled)) {
            return false;
        }
    }
    return true;
}

/* v3:556-559 derives the offline total from the offline piles. */
static double derive_offline_total(const iems_ev_run_io_t *io) {
    double total = 0.0;
    for (size_t i = 0; i < io->count; i++) {
        if (io->piles[i].valid && io->piles[i].offline) total += io->piles[i].offline_power_kw;
    }
    return total;
}

/* v3:804-807 NO_STRATEGY: no allocation, and no plan field is read. */
static void run_without_control(const iems_ev_run_io_t *io, double offline_total) {
    double assigned_sum = 0.0;
    for (size_t i = 0; i < io->count; i++) {
        const iems_ev_run_pile_t *pile = &io->piles[i];
        if (!pile->valid) {
            io->assigned_kw[i] = 0.0;
            io->write[i] = false;
            io->value_kw[i] = 0.0;
        } else if (pile->offline) {
            io->assigned_kw[i] = 0.0;
            io->write[i] = true;
            io->value_kw[i] = pile->offline_power_kw;
        } else {
            io->assigned_kw[i] = pile->rated_kw;
            io->write[i] = true;
            io->value_kw[i] = pile->rated_kw;
            assigned_sum += pile->rated_kw;
        }
    }
    double remaining = io->limit_kw - offline_total - assigned_sum;
    if (remaining < 0.0) remaining = 0.0;
    if (io->remaining_kw != NULL) *io->remaining_kw = remaining;
    if (io->idle_count != NULL) *io->idle_count = 0;
    if (io->no_weight != NULL) *io->no_weight = false;
}

/* Plan shape (ticket rule 2): an invalid pile is all zero, an offline pile
 * keeps only its flags (offline_power is not a plan field), and an online pile
 * keeps its plan fields. */
static void map_plan_pile(const iems_ev_run_pile_t *src, iems_ev_plan_pile_t *dst) {
    *dst = (iems_ev_plan_pile_t){0};
    if (!src->valid) return;
    dst->valid = true;
    dst->offline = src->offline;
    if (src->offline) return;
    dst->need_kw = src->need_kw;
    dst->rated_kw = src->rated_kw;
    dst->min_kw = src->min_kw;
    dst->real_power_kw = src->real_power_kw;
    dst->charge_time_a_s = src->charge_time_a_s;
    dst->charge_time_b_s = src->charge_time_b_s;
}

/* Setpoint shape: assigned and rated are read only for an online pile,
 * offline_power only for an offline pile. Everything else is cleared so the
 * strict setpoint contract never sees an unread field. */
static void map_setpoint_pile(const iems_ev_run_pile_t *src, double assigned,
                              iems_ev_setpoint_pile_t *dst) {
    *dst = (iems_ev_setpoint_pile_t){0};
    if (!src->valid) return;
    dst->valid = true;
    dst->offline = src->offline;
    if (src->offline) {
        dst->offline_power_kw = src->offline_power_kw;
        return;
    }
    dst->assigned_kw = assigned;
    dst->rated_kw = src->rated_kw;
}

static iems_ev_run_status_t run_with_control(const iems_ev_run_io_t *io, double offline_total) {
    iems_ev_plan_pile_t plan_piles[IEMS_EV_RUN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        map_plan_pile(&io->piles[i], &plan_piles[i]);
    }
    iems_ev_plan_io_t plan_io = {0};
    plan_io.strategy = io->strategy;
    plan_io.piles = plan_piles;
    plan_io.count = io->count;
    /* v3 hub consumption is max(limit - offline, 0); the plan contract stays
     * limit_kw >= 0, so a negative site limit is clamped here. */
    plan_io.limit_kw = io->limit_kw > 0.0 ? io->limit_kw : 0.0;
    plan_io.offline_total_kw = offline_total;
    plan_io.assigned_kw = io->assigned_kw;
    plan_io.remaining_kw = io->remaining_kw;
    plan_io.idle_count = io->idle_count;
    plan_io.no_weight = io->no_weight;
    if (iems_ev_alloc_plan(&plan_io) != IEMS_EV_PLAN_OK) return reject(io);

    iems_ev_setpoint_pile_t setpoint_piles[IEMS_EV_RUN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        map_setpoint_pile(&io->piles[i], io->assigned_kw[i], &setpoint_piles[i]);
    }
    iems_ev_setpoints_io_t setpoint_io = {0};
    setpoint_io.control_enabled = true;
    setpoint_io.piles = setpoint_piles;
    setpoint_io.count = io->count;
    setpoint_io.write = io->write;
    setpoint_io.value_kw = io->value_kw;
    if (iems_ev_setpoints_plan(&setpoint_io) != IEMS_EV_SETPOINTS_OK) return reject(io);

    /* v3 FOLLOW_NEED writes only valid online piles; its ratio arm is the
     * whole strategy and the set_dc_charger_power block never runs. */
    if (io->strategy == IEMS_EV_PLAN_FOLLOW_NEED) {
        for (size_t i = 0; i < io->count; i++) {
            if (io->piles[i].valid && io->piles[i].offline) {
                io->write[i] = false;
                io->value_kw[i] = 0.0;
            }
        }
    }
    return IEMS_EV_RUN_OK;
}

iems_ev_run_status_t iems_ev_alloc_run(const iems_ev_run_io_t *io) {
    if (!run_valid(io)) return reject(io);
    const double offline_total = derive_offline_total(io);
    if (!io->control_enabled) {
        run_without_control(io, offline_total);
        return IEMS_EV_RUN_OK;
    }
    return run_with_control(io, offline_total);
}
