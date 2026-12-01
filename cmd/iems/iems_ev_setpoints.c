/**
 * @file iems_ev_setpoints.c
 * @brief P5-03c: pure v3 EV setpoint mapping. See the header for the rules.
 */

#include "iems_ev_setpoints.h"

#include <math.h>

static bool pile_fields_valid(const iems_ev_setpoint_pile_t *pile) {
    return isfinite(pile->assigned_kw) && isfinite(pile->rated_kw) &&
           isfinite(pile->offline_power_kw) && pile->assigned_kw >= 0.0 &&
           pile->rated_kw >= 0.0 && pile->offline_power_kw >= 0.0;
}

/* BAD_CONFIG clears only the entries the caller is guaranteed to have: the
 * shared capacity keeps a caller that sized its arrays to the cap in bounds. */
static void clear_bounded_outputs(bool *write, double *value_kw, size_t count) {
    const size_t bounded =
        count > IEMS_EV_SETPOINTS_MAX_PILES ? IEMS_EV_SETPOINTS_MAX_PILES : count;
    for (size_t i = 0; i < bounded; i++) {
        if (write != NULL) write[i] = false;
        if (value_kw != NULL) value_kw[i] = 0.0;
    }
}

iems_ev_setpoints_status_t iems_ev_setpoints_plan(const iems_ev_setpoints_io_t *io) {
    if (io == NULL) return IEMS_EV_SETPOINTS_BAD_CONFIG;

    bool bad = io->piles == NULL || io->write == NULL || io->value_kw == NULL ||
               io->count > IEMS_EV_SETPOINTS_MAX_PILES;
    for (size_t i = 0; !bad && i < io->count; i++) {
        if (!pile_fields_valid(&io->piles[i])) bad = true;
    }
    if (bad) {
        clear_bounded_outputs(io->write, io->value_kw, io->count);
        return IEMS_EV_SETPOINTS_BAD_CONFIG;
    }

    for (size_t i = 0; i < io->count; i++) {
        const iems_ev_setpoint_pile_t *pile = &io->piles[i];
        if (!pile->valid) {
            io->write[i] = false;
            io->value_kw[i] = 0.0;
        } else {
            io->write[i] = true;
            io->value_kw[i] =
                pile->offline ? pile->offline_power_kw
                              : (io->control_enabled ? pile->assigned_kw : pile->rated_kw);
        }
    }
    return IEMS_EV_SETPOINTS_OK;
}
