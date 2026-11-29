/**
 * @file iems_ev_alloc_avg.c
 * @brief P5-03c: pure weighted-average EV pile power allocation.
 *
 * Migrates live v3 src/ems/evhub_management.c:346-490. See the header for the
 * rules; this file computes the factors, the weights and the first pass in one
 * place.
 */

#include "iems_ev_alloc_avg.h"

#include <math.h>

static bool pile_online(const iems_ev_avg_pile_t *pile) {
    return pile->valid && !pile->offline;
}

static bool pile_valid(const iems_ev_avg_pile_t *pile) {
    return isfinite(pile->need_kw) && isfinite(pile->rated_kw) && isfinite(pile->min_kw) &&
           isfinite(pile->real_power_kw) && pile->need_kw >= 0.0 && pile->rated_kw >= 0.0 &&
           pile->min_kw >= 0.0 && pile->real_power_kw >= 0.0 && pile->charge_time_a_s >= 0 &&
           pile->charge_time_b_s >= 0;
}

static double pile_time(const iems_ev_avg_pile_t *pile) {
    return (double)pile->charge_time_a_s + (double)pile->charge_time_b_s;
}

/* Zero every output this module can write, at most the IEMS_EV_MAX_PILES
 * entries it can index: a caller that claims a larger count may have sized by
 * the cap. */
static void zero_outputs(const iems_ev_alloc_avg_io_t *io, size_t count) {
    const size_t zero_count = count < IEMS_EV_AVG_MAX_PILES ? count : IEMS_EV_AVG_MAX_PILES;
    if (io->weight != NULL) {
        for (size_t i = 0; i < zero_count; i++) io->weight[i] = 0.0;
    }
    if (io->assigned_kw != NULL) {
        for (size_t i = 0; i < zero_count; i++) io->assigned_kw[i] = 0.0;
    }
    if (io->remaining_kw != NULL) *io->remaining_kw = 0.0;
    if (io->no_weight != NULL) *io->no_weight = false;
}

iems_ev_avg_status_t iems_ev_alloc_avg(const iems_ev_alloc_avg_io_t *io) {
    if (io == NULL) return IEMS_EV_AVG_BAD_CONFIG;

    const size_t count = io->count;
    double *weight = io->weight;
    double *assigned = io->assigned_kw;
    bool bad = io->piles == NULL || weight == NULL || assigned == NULL ||
               count > IEMS_EV_AVG_MAX_PILES || !isfinite(io->limit_kw) || io->limit_kw < 0.0 ||
               !isfinite(io->offline_total_kw) || io->offline_total_kw < 0.0;
    for (size_t i = 0; !bad && i < count; i++) {
        if (!pile_valid(&io->piles[i])) bad = true;
    }

    if (bad) {
        zero_outputs(io, count);
        return IEMS_EV_AVG_BAD_CONFIG;
    }

    size_t charging_count = 0;
    double rated_sum = 0.0;
    double all_time = 0.0;
    double total_need = 0.0;
    for (size_t i = 0; i < count; i++) {
        const iems_ev_avg_pile_t *pile = &io->piles[i];
        if (pile->valid) all_time += pile_time(pile);
        if (pile_online(pile)) {
            charging_count++;
            rated_sum += pile->rated_kw;
            total_need += pile->need_kw;
        }
    }
    const double avg_demand = charging_count > 0 ? total_need / (double)charging_count : 0.0;
    const double avg_rated = charging_count > 0 ? rated_sum / (double)charging_count : 0.0;

    double total_weight = 0.0;
    for (size_t i = 0; i < count; i++) {
        const iems_ev_avg_pile_t *pile = &io->piles[i];
        double pile_weight = 0.0;
        if (pile_online(pile) && pile->real_power_kw != 0.0) {
            const double start = all_time > 0.0 ? pile_time(pile) / all_time : 1.0;
            const double util =
                pile->rated_kw > 0.0 ? fmin(1.0, pile->need_kw / pile->rated_kw) : 0.0;
            pile_weight = 1.0;
            if (avg_demand > 0.0) pile_weight += 2.0 * (pile->need_kw / avg_demand);
            if (avg_rated > 0.0) pile_weight += 0.8 * pile->rated_kw / avg_rated;
            pile_weight += 1.5 * start + 2.5 * util;
        }
        weight[i] = pile_weight;
        if (pile_online(pile)) total_weight += pile_weight;
    }

    for (size_t i = 0; i < count; i++) assigned[i] = 0.0;

    double power_remain = io->limit_kw - io->offline_total_kw;
    if (power_remain < 0.0) power_remain = 0.0;

    if (total_weight > 0.0) {
        for (size_t i = 0; i < count; i++) {
            const iems_ev_avg_pile_t *pile = &io->piles[i];
            if (!pile_online(pile) || !(pile->need_kw > 0.0)) continue;
            double share = power_remain * (weight[i] / total_weight);
            if (share > pile->need_kw) share = pile->need_kw;
            assigned[i] = share;
        }
    }

    double assigned_sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (pile_online(&io->piles[i])) assigned_sum += assigned[i];
    }
    double remaining = power_remain - assigned_sum;
    if (remaining < 0.0) remaining = 0.0;

    /* Fail closed if an intermediate overflowed: legal extreme doubles can
     * still push a sum to inf, and inf/NaN outputs are not a valid result. */
    bool non_finite = !isfinite(total_weight) || !isfinite(remaining);
    for (size_t i = 0; !non_finite && i < count; i++) {
        if (!isfinite(weight[i]) || !isfinite(assigned[i])) non_finite = true;
    }
    if (non_finite) {
        zero_outputs(io, count);
        return IEMS_EV_AVG_BAD_CONFIG;
    }

    if (io->remaining_kw != NULL) *io->remaining_kw = remaining;
    if (io->no_weight != NULL) *io->no_weight = !(total_weight > 0.0);
    return IEMS_EV_AVG_OK;
}
