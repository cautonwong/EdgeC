/**
 * @file iems_ev_alloc_fcfs.c
 * @brief P5-03c: pure FCFS EV charging-pile power allocation.
 *
 * Migrates live v3 src/ems/evhub_management.c:43-95. See the header for the
 * rules; this file keeps the comparison, sort and allocation in one place.
 */

#include "iems_ev_alloc_fcfs.h"

#include <math.h>

static int64_t pile_max_time(const iems_ev_pile_t *pile) {
    return pile->charge_time_a_s > pile->charge_time_b_s ? pile->charge_time_a_s
                                                         : pile->charge_time_b_s;
}

/* Descending charge time (v3:43-55); equal times fall back to the original
 * index so ordering is deterministic where v3's qsort is not.
 * Negative rated/min are rejected: rule 4 would emit a negative assignment,
 * which breaks the non-negative-assigned invariant. */
static bool pile_valid(const iems_ev_pile_t *pile) {
    return isfinite(pile->need_kw) && isfinite(pile->rated_kw) && isfinite(pile->min_kw) &&
           pile->rated_kw >= 0.0 && pile->min_kw >= 0.0;
}

static bool precedes(const iems_ev_pile_t *a, size_t a_index, const iems_ev_pile_t *b,
                     size_t b_index) {
    const int64_t time_a = pile_max_time(a);
    const int64_t time_b = pile_max_time(b);
    if (time_a != time_b) return time_a > time_b;
    return a_index < b_index;
}

iems_ev_alloc_status_t iems_ev_alloc_fcfs(const iems_ev_alloc_input_t *in) {
    if (in == NULL) return IEMS_EV_ALLOC_BAD_CONFIG;

    const size_t count = in->count;
    double *assigned = in->assigned_kw;
    bool bad = in->piles == NULL || assigned == NULL || count > IEMS_EV_ALLOC_MAX_PILES ||
               !isfinite(in->limit_kw) || in->limit_kw < 0.0 || !isfinite(in->offline_total_kw) ||
               in->offline_total_kw < 0.0;
    for (size_t i = 0; !bad && i < count; i++) {
        if (!pile_valid(&in->piles[i])) bad = true;
    }

    if (bad) {
        if (assigned != NULL) {
            /* Never write past the module's own 30-pile cap on rejection: a
             * caller that claims count > 30 may have sized by the cap. */
            const size_t zero_count = count < IEMS_EV_ALLOC_MAX_PILES ? count
                                                                      : IEMS_EV_ALLOC_MAX_PILES;
            for (size_t i = 0; i < zero_count; i++) assigned[i] = 0.0;
        }
        if (in->remaining_kw != NULL) *in->remaining_kw = 0.0;
        return IEMS_EV_ALLOC_BAD_CONFIG;
    }

    for (size_t i = 0; i < count; i++) assigned[i] = 0.0;

    double remain = in->limit_kw - in->offline_total_kw;
    if (remain < 0.0) remain = 0.0;

    size_t order[IEMS_EV_ALLOC_MAX_PILES];
    for (size_t i = 0; i < count; i++) order[i] = i;
    for (size_t i = 1; i < count; i++) {
        const size_t key = order[i];
        size_t j = i;
        while (j > 0 && precedes(&in->piles[key], key, &in->piles[order[j - 1]], order[j - 1])) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = key;
    }

    for (size_t k = 0; k < count && remain > 0.0; k++) {
        const size_t i = order[k];
        const iems_ev_pile_t *pile = &in->piles[i];
        if (!pile->valid || pile->offline || !(pile->need_kw > 0.0)) continue;

        double power = pile->need_kw;
        if (power > pile->rated_kw) {
            power = pile->rated_kw;
        } else if (power < pile->min_kw) {
            power = pile->min_kw;
        }
        const double give = power < remain ? power : remain;
        assigned[i] = give;
        remain -= give;
    }

    if (in->remaining_kw != NULL) *in->remaining_kw = remain;
    return IEMS_EV_ALLOC_OK;
}
