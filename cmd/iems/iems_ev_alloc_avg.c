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

/* Descending weight, ascending original index on a tie: v3's qsort tie order
 * is unstable (v3:447-455). The assignment itself does not depend on this
 * order because power_remain stays fixed; the order keeps traversal
 * deterministic. */
static bool precedes(double a_weight, size_t a_index, double b_weight, size_t b_index) {
    if (a_weight != b_weight) return a_weight > b_weight;
    return a_index < b_index;
}

iems_ev_avg_status_t iems_ev_alloc_avg(const iems_ev_alloc_avg_io_t *io) {
    if (io == NULL) return IEMS_EV_AVG_BAD_CONFIG;

    const size_t count = io->count;
    double *weight = io->weight;
    double *assigned = io->assigned_kw;
    bool bad = io->piles == NULL || weight == NULL || assigned == NULL ||
               count > IEMS_EV_AVG_MAX_PILES || !isfinite(io->limit_kw) || io->limit_kw < 0.0 ||
               !isfinite(io->offline_total_kw) || io->offline_total_kw < 0.0 ||
               !isfinite(io->total_need_kw) || io->total_need_kw < 0.0;
    for (size_t i = 0; !bad && i < count; i++) {
        if (!pile_valid(&io->piles[i])) bad = true;
    }

    if (bad) {
        /* Never write past the module's own 30-pile cap on rejection: a caller
         * that claims count > 30 may have sized by the cap. */
        const size_t zero_count = count < IEMS_EV_AVG_MAX_PILES ? count : IEMS_EV_AVG_MAX_PILES;
        if (weight != NULL) {
            for (size_t i = 0; i < zero_count; i++) weight[i] = 0.0;
        }
        if (assigned != NULL) {
            for (size_t i = 0; i < zero_count; i++) assigned[i] = 0.0;
        }
        if (io->remaining_kw != NULL) *io->remaining_kw = 0.0;
        if (io->no_weight != NULL) *io->no_weight = false;
        return IEMS_EV_AVG_BAD_CONFIG;
    }

    size_t charging_count = 0;
    double rated_sum = 0.0;
    double all_time = 0.0;
    for (size_t i = 0; i < count; i++) {
        const iems_ev_avg_pile_t *pile = &io->piles[i];
        if (pile->valid) all_time += pile_time(pile);
        if (pile_online(pile)) {
            charging_count++;
            rated_sum += pile->rated_kw;
        }
    }
    const double avg_demand = charging_count > 0 ? io->total_need_kw / (double)charging_count : 0.0;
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
            if (avg_demand > 0.0) pile_weight += 2.0 * pile->need_kw / avg_demand;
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
        size_t order[IEMS_EV_AVG_MAX_PILES];
        for (size_t i = 0; i < count; i++) order[i] = i;
        for (size_t i = 1; i < count; i++) {
            const size_t key = order[i];
            size_t j = i;
            while (j > 0 && precedes(weight[key], key, weight[order[j - 1]], order[j - 1])) {
                order[j] = order[j - 1];
                j--;
            }
            order[j] = key;
        }
        for (size_t k = 0; k < count; k++) {
            const size_t i = order[k];
            const iems_ev_avg_pile_t *pile = &io->piles[i];
            if (!pile_online(pile) || !(pile->need_kw > 0.0)) continue;
            double share = power_remain * weight[i] / total_weight;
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

    if (io->remaining_kw != NULL) *io->remaining_kw = remaining;
    if (io->no_weight != NULL) *io->no_weight = !(total_weight > 0.0);
    return IEMS_EV_AVG_OK;
}
