/**
 * @file iems_ev_alloc_follow_need.c
 * @brief P5-03c: pure FOLLOW_NEED EV charging-pile power allocation.
 *
 * Migrates live v3 src/ems/evhub_management.c:737-771. See the header for the
 * rules; this file keeps total_need and the two allocation branches in one
 * place.
 */

#include "iems_ev_alloc_follow_need.h"

#include <math.h>

static bool pile_online(const iems_ev_need_pile_t *pile) {
    return pile->valid && !pile->offline;
}

static bool pile_valid(const iems_ev_need_pile_t *pile) {
    return isfinite(pile->need_kw) && isfinite(pile->rated_kw) && isfinite(pile->min_kw) &&
           pile->rated_kw >= 0.0 && pile->min_kw >= 0.0;
}

iems_ev_need_status_t iems_ev_alloc_follow_need(const iems_ev_alloc_need_io_t *io) {
    if (io == NULL) return IEMS_EV_NEED_BAD_CONFIG;

    const size_t count = io->count;
    double *assigned = io->assigned_kw;
    bool bad = io->piles == NULL || assigned == NULL || count > IEMS_EV_NEED_MAX_PILES ||
               !isfinite(io->limit_kw) || io->limit_kw < 0.0;
    for (size_t i = 0; !bad && i < count; i++) {
        if (!pile_valid(&io->piles[i])) bad = true;
    }

    if (bad) {
        if (assigned != NULL) {
            /* Never write past the module's own 30-pile cap on rejection: a
             * caller that claims count > 30 may have sized by the cap. */
            const size_t zero_count =
                count < IEMS_EV_NEED_MAX_PILES ? count : IEMS_EV_NEED_MAX_PILES;
            for (size_t i = 0; i < zero_count; i++) assigned[i] = 0.0;
        }
        return IEMS_EV_NEED_BAD_CONFIG;
    }

    /* v3:744 reads the cached total_PCU_need_power, which v3:683 built by
     * adding every online need without a positivity test; the ticket requires
     * the same live raw sum, so a negative need lowers the denominator. */
    double total_need = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (pile_online(&io->piles[i])) total_need += io->piles[i].need_kw;
    }

    for (size_t i = 0; i < count; i++) {
        const iems_ev_need_pile_t *pile = &io->piles[i];
        if (!pile_online(pile)) {
            assigned[i] = 0.0;
            continue;
        }

        double power = pile->min_kw;
        if (pile->need_kw > 0.0 && io->limit_kw > 0.0 && total_need > 0.0) {
            /* Divide first: ratio <= 1, so the multiply cannot overflow. */
            const double ratio = pile->need_kw / total_need;
            power = io->limit_kw * ratio;
            if (power > pile->rated_kw) {
                power = pile->rated_kw;
            } else if (power < pile->min_kw) {
                power = 0.0;
            }
        }
        assigned[i] = power;
    }

    return IEMS_EV_NEED_OK;
}
