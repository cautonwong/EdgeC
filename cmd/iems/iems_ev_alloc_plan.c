/**
 * @file iems_ev_alloc_plan.c
 * @brief P5-03c: pure EV allocation pipeline over the four migrated modules.
 *
 * See the header for the strategy mapping and the BAD_CONFIG contract; this
 * file only maps the plan piles into the selected sub-module's shape and
 * applies base for FCFS/AVG.
 */

#include "iems_ev_alloc_plan.h"

#include <math.h>

#include "iems_ev_alloc_avg.h"
#include "iems_ev_alloc_base.h"
#include "iems_ev_alloc_fcfs.h"
#include "iems_ev_alloc_follow_need.h"

static bool finite_non_negative(double value) {
    return isfinite(value) && value >= 0.0;
}

static bool pile_valid(const iems_ev_plan_pile_t *pile) {
    return isfinite(pile->need_kw) && isfinite(pile->rated_kw) && isfinite(pile->min_kw) &&
           isfinite(pile->real_power_kw) && pile->rated_kw >= 0.0 && pile->min_kw >= 0.0 &&
           pile->real_power_kw >= 0.0 && pile->charge_time_a_s >= 0 && pile->charge_time_b_s >= 0;
}

/* A non-positive need is 0 for FCFS, AVG and base: FCFS's need > 0 filter,
 * AVG's demand/weight terms and base's min fill all read it as 0. FOLLOW_NEED
 * keeps the raw finite value (v3:683 sums it into total_PCU_need_power). */
static double clamp_need(double need) {
    return need > 0.0 ? need : 0.0;
}

static bool plan_valid(const iems_ev_plan_io_t *io) {
    if (io == NULL || io->piles == NULL || io->assigned_kw == NULL ||
        io->count > IEMS_EV_PLAN_MAX_PILES) {
        return false;
    }
    if (io->strategy != IEMS_EV_PLAN_FCFS && io->strategy != IEMS_EV_PLAN_AVG &&
        io->strategy != IEMS_EV_PLAN_FOLLOW_NEED) {
        return false;
    }
    if (!finite_non_negative(io->limit_kw) || !finite_non_negative(io->offline_total_kw)) {
        return false;
    }
    for (size_t i = 0; i < io->count; i++) {
        if (!pile_valid(&io->piles[i])) return false;
    }
    return true;
}

/* Zero at most the IEMS_EV_MAX_PILES entries the pipeline can index, so a
 * rejected caller that claims a larger count is never written past its own
 * cap. */
static void zero_outputs(const iems_ev_plan_io_t *io) {
    if (io == NULL) return;
    if (io->assigned_kw != NULL) {
        const size_t count =
            io->count < IEMS_EV_PLAN_MAX_PILES ? io->count : IEMS_EV_PLAN_MAX_PILES;
        for (size_t i = 0; i < count; i++) io->assigned_kw[i] = 0.0;
    }
    if (io->remaining_kw != NULL) *io->remaining_kw = 0.0;
    if (io->idle_count != NULL) *io->idle_count = 0;
    if (io->no_weight != NULL) *io->no_weight = false;
}

static iems_ev_plan_status_t reject(const iems_ev_plan_io_t *io) {
    zero_outputs(io);
    return IEMS_EV_PLAN_BAD_CONFIG;
}

static bool run_base(const iems_ev_plan_io_t *io, const double *order_key) {
    iems_ev_base_pile_t piles[IEMS_EV_PLAN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        const iems_ev_plan_pile_t *src = &io->piles[i];
        piles[i].valid = src->valid;
        piles[i].offline = src->offline;
        piles[i].need_kw = clamp_need(src->need_kw);
        piles[i].rated_kw = src->rated_kw;
        piles[i].min_kw = src->min_kw;
        piles[i].assigned_kw = io->assigned_kw[i];
        piles[i].real_power_kw = src->real_power_kw;
        piles[i].charge_time_a_s = src->charge_time_a_s;
        piles[i].charge_time_b_s = src->charge_time_b_s;
    }
    iems_ev_alloc_base_io_t base_io = {0};
    base_io.piles = piles;
    base_io.count = io->count;
    base_io.limit_kw = io->limit_kw;
    base_io.offline_total_kw = io->offline_total_kw;
    base_io.order_key = order_key;
    base_io.remaining_kw = io->remaining_kw;
    base_io.idle_count = io->idle_count;
    if (iems_ev_alloc_base(&base_io) != IEMS_EV_BASE_OK) return false;
    for (size_t i = 0; i < io->count; i++) io->assigned_kw[i] = piles[i].assigned_kw;
    return true;
}

static iems_ev_plan_status_t run_fcfs(const iems_ev_plan_io_t *io) {
    iems_ev_pile_t piles[IEMS_EV_PLAN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        const iems_ev_plan_pile_t *src = &io->piles[i];
        piles[i].valid = src->valid;
        piles[i].offline = src->offline;
        piles[i].need_kw = clamp_need(src->need_kw);
        piles[i].rated_kw = src->rated_kw;
        piles[i].min_kw = src->min_kw;
        piles[i].charge_time_a_s = src->charge_time_a_s;
        piles[i].charge_time_b_s = src->charge_time_b_s;
    }
    iems_ev_alloc_input_t in = {0};
    in.piles = piles;
    in.count = io->count;
    in.limit_kw = io->limit_kw;
    in.offline_total_kw = io->offline_total_kw;
    in.assigned_kw = io->assigned_kw;
    if (iems_ev_alloc_fcfs(&in) != IEMS_EV_ALLOC_OK) return reject(io);
    /* FCFS keeps the charge-time order: no order key. */
    if (!run_base(io, NULL)) return reject(io);
    return IEMS_EV_PLAN_OK;
}

static iems_ev_plan_status_t run_avg(const iems_ev_plan_io_t *io) {
    iems_ev_avg_pile_t piles[IEMS_EV_PLAN_MAX_PILES];
    double weight[IEMS_EV_PLAN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        const iems_ev_plan_pile_t *src = &io->piles[i];
        piles[i].valid = src->valid;
        piles[i].offline = src->offline;
        piles[i].need_kw = clamp_need(src->need_kw);
        piles[i].rated_kw = src->rated_kw;
        piles[i].min_kw = src->min_kw;
        piles[i].real_power_kw = src->real_power_kw;
        piles[i].charge_time_a_s = src->charge_time_a_s;
        piles[i].charge_time_b_s = src->charge_time_b_s;
    }
    iems_ev_alloc_avg_io_t avg_io = {0};
    avg_io.piles = piles;
    avg_io.count = io->count;
    avg_io.limit_kw = io->limit_kw;
    avg_io.offline_total_kw = io->offline_total_kw;
    avg_io.weight = weight;
    avg_io.assigned_kw = io->assigned_kw;
    avg_io.remaining_kw = io->remaining_kw;
    bool no_weight = false;
    avg_io.no_weight = &no_weight;
    if (iems_ev_alloc_avg(&avg_io) != IEMS_EV_AVG_OK) return reject(io);
    /* total_weight <= 0 is v3's NaN path; avg already left every assigned 0
     * and remaining = max(limit - offline_total, 0). Base would fill min and
     * turn that valid zero result into a non-zero one, so skip it. */
    if (no_weight) {
        if (io->idle_count != NULL) *io->idle_count = 0;
        if (io->no_weight != NULL) *io->no_weight = true;
        return IEMS_EV_PLAN_OK;
    }
    /* v3:475: the base arms traverse the AVG weight order. */
    if (!run_base(io, weight)) return reject(io);
    if (io->no_weight != NULL) *io->no_weight = false;
    return IEMS_EV_PLAN_OK;
}

static iems_ev_plan_status_t run_follow_need(const iems_ev_plan_io_t *io) {
    iems_ev_need_pile_t piles[IEMS_EV_PLAN_MAX_PILES];
    for (size_t i = 0; i < io->count; i++) {
        const iems_ev_plan_pile_t *src = &io->piles[i];
        piles[i].valid = src->valid;
        piles[i].offline = src->offline;
        piles[i].need_kw = src->need_kw;
        piles[i].rated_kw = src->rated_kw;
        piles[i].min_kw = src->min_kw;
    }
    iems_ev_alloc_need_io_t need_io = {0};
    need_io.piles = piles;
    need_io.count = io->count;
    need_io.limit_kw = io->limit_kw;
    need_io.assigned_kw = io->assigned_kw;
    if (iems_ev_alloc_follow_need(&need_io) != IEMS_EV_NEED_OK) return reject(io);

    double assigned_sum = 0.0;
    for (size_t i = 0; i < io->count; i++) {
        if (io->piles[i].valid && !io->piles[i].offline) {
            assigned_sum += io->assigned_kw[i];
        }
    }
    double remaining = io->limit_kw - io->offline_total_kw - assigned_sum;
    if (remaining < 0.0) remaining = 0.0;
    if (io->remaining_kw != NULL) *io->remaining_kw = remaining;
    if (io->idle_count != NULL) *io->idle_count = 0;
    return IEMS_EV_PLAN_OK;
}

iems_ev_plan_status_t iems_ev_alloc_plan(const iems_ev_plan_io_t *io) {
    if (!plan_valid(io)) return reject(io);

    iems_ev_plan_status_t status;
    switch (io->strategy) {
        case IEMS_EV_PLAN_FCFS:
            status = run_fcfs(io);
            break;
        case IEMS_EV_PLAN_AVG:
            status = run_avg(io);
            break;
        case IEMS_EV_PLAN_FOLLOW_NEED:
            status = run_follow_need(io);
            break;
        default:
            return reject(io);
    }
    if (status != IEMS_EV_PLAN_OK) return status;

    if (io->strategy != IEMS_EV_PLAN_AVG && io->no_weight != NULL) *io->no_weight = false;
    return IEMS_EV_PLAN_OK;
}
