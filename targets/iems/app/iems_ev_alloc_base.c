/**
 * @file iems_ev_alloc_base.c
 * @brief P5-03c: pure v3 base EV power-allocation refinement.
 *
 * Migrates live v3 src/ems/evhub_management.c:95-260. See the header for the
 * stage rules; this file keeps the order, budget and four stages in one place.
 */

#include "iems_ev_alloc_base.h"

#include <math.h>

static int64_t pile_max_time(const iems_ev_base_pile_t *pile) {
    return pile->charge_time_a_s > pile->charge_time_b_s ? pile->charge_time_a_s
                                                         : pile->charge_time_b_s;
}

/* Descending order_key when supplied, else descending charge time (v3:43-55).
 * Equal values fall back to the original index so ordering is deterministic
 * where v3's qsort is not. */
static bool precedes(const iems_ev_alloc_base_io_t *io, size_t a_index, size_t b_index) {
    if (io->order_key != NULL) {
        const double key_a = io->order_key[a_index];
        const double key_b = io->order_key[b_index];
        if (key_a != key_b) return key_a > key_b;
        return a_index < b_index;
    }
    const int64_t time_a = pile_max_time(&io->piles[a_index]);
    const int64_t time_b = pile_max_time(&io->piles[b_index]);
    if (time_a != time_b) return time_a > time_b;
    return a_index < b_index;
}

static bool pile_fields_valid(const iems_ev_base_pile_t *pile) {
    return isfinite(pile->need_kw) && isfinite(pile->rated_kw) && isfinite(pile->min_kw) &&
           isfinite(pile->assigned_kw) && isfinite(pile->real_power_kw) && pile->rated_kw >= 0.0 &&
           pile->min_kw >= 0.0 && pile->assigned_kw >= 0.0 && pile->real_power_kw >= 0.0;
}

static double online_assigned_sum(const iems_ev_base_pile_t *piles, size_t count) {
    double sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline) sum += piles[i].assigned_kw;
    }
    return sum;
}

iems_ev_base_status_t iems_ev_alloc_base(iems_ev_alloc_base_io_t *io) {
    if (io == NULL) return IEMS_EV_BASE_BAD_CONFIG;

    double *remaining_out = io->remaining_kw;
    uint32_t *idle_out = io->idle_count;

    bool bad = io->piles == NULL || io->count > IEMS_EV_BASE_MAX_PILES || !isfinite(io->limit_kw) ||
               io->limit_kw < 0.0 || !isfinite(io->offline_total_kw) || io->offline_total_kw < 0.0;
    for (size_t i = 0; !bad && i < io->count; i++) {
        if (!pile_fields_valid(&io->piles[i])) bad = true;
    }
    for (size_t i = 0; !bad && io->order_key != NULL && i < io->count; i++) {
        if (!isfinite(io->order_key[i])) bad = true;
    }
    if (bad) {
        if (remaining_out != NULL) *remaining_out = 0.0;
        if (idle_out != NULL) *idle_out = 0;
        return IEMS_EV_BASE_BAD_CONFIG;
    }

    const size_t count = io->count;
    iems_ev_base_pile_t *piles = io->piles;
    const double limit = io->limit_kw;
    const double offline = io->offline_total_kw;

    size_t order[IEMS_EV_BASE_MAX_PILES];
    for (size_t i = 0; i < count; i++) order[i] = i;
    for (size_t i = 1; i < count; i++) {
        const size_t key = order[i];
        size_t j = i;
        while (j > 0 && precedes(io, key, order[j - 1])) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = key;
    }

    double available = limit - offline - online_assigned_sum(piles, count);
    if (available < 0.0) available = 0.0;

    double budget = available;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline && piles[i].assigned_kw < piles[i].min_kw) {
            budget += piles[i].assigned_kw;
        }
    }

    for (size_t k = 0; k < count; k++) {
        iems_ev_base_pile_t *pile = &piles[order[k]];
        if (!pile->valid || pile->offline || !(pile->assigned_kw < pile->min_kw)) continue;
        const double gap = pile->min_kw - pile->assigned_kw;
        if (budget >= gap) {
            budget -= gap;
            pile->assigned_kw = pile->min_kw;
        } else {
            pile->assigned_kw = 0.0;
        }
    }

    for (size_t k = 0; k < count && budget > 0.0; k++) {
        iems_ev_base_pile_t *pile = &piles[order[k]];
        if (!pile->valid || pile->offline || !(pile->assigned_kw < pile->need_kw)) continue;
        const double gap = pile->need_kw - pile->assigned_kw;
        if (budget >= gap) {
            budget -= gap;
            pile->assigned_kw = pile->need_kw;
        }
    }

    double total = offline + online_assigned_sum(piles, count);
    if (total > limit + 0.01) {
        size_t k = count;
        while (k > 0) {
            k--;
            iems_ev_base_pile_t *pile = &piles[order[k]];
            if (pile->valid && !pile->offline) {
                if (pile->assigned_kw > pile->min_kw) {
                    total -= pile->assigned_kw - pile->min_kw;
                    pile->assigned_kw = pile->min_kw;
                }
                if (total <= limit) break;
            }
        }
        k = count;
        while (k > 0 && total > limit) {
            k--;
            iems_ev_base_pile_t *pile = &piles[order[k]];
            if (pile->valid && !pile->offline) {
                if (pile->assigned_kw > 0.0) {
                    total -= pile->assigned_kw;
                    pile->assigned_kw = 0.0;
                }
                if (total <= limit) break;
            }
        }
    }

    double total2 = offline;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid) total2 += piles[i].assigned_kw;
    }
    double idle = limit - total2;
    if (idle < 0.0) idle = 0.0;
    uint32_t idle_count = 0;
    for (size_t k = 0; k < count; k++) {
        iems_ev_base_pile_t *pile = &piles[order[k]];
        if (!pile->valid || pile->offline || pile->real_power_kw != 0.0) continue;
        idle_count++;
        pile->assigned_kw = idle > pile->min_kw ? pile->min_kw : 0.0;
    }
    if (idle_out != NULL) *idle_out = idle_count;

    double remaining = limit - offline - online_assigned_sum(piles, count);
    if (remaining < 0.0) remaining = 0.0;
    if (remaining_out != NULL) *remaining_out = remaining;

    return IEMS_EV_BASE_OK;
}
