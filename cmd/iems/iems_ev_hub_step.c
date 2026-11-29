/**
 * @file iems_ev_hub_step.c
 * @brief P5-03c: one pure EV hub tick. See the header for the contract.
 */

#include "iems_ev_hub_step.h"

/* Zero at most the IEMS_EV_MAX_PILES entries the two stages can index, so a
 * rejected caller that claims a larger count is never written past its own
 * cap. piles_out is cleared too: BAD_CONFIG is all-or-nothing over every
 * output. */
static void zero_outputs(const iems_ev_hub_io_t *io) {
    if (io == NULL) return;
    const size_t bounded = io->count < IEMS_EV_RUN_MAX_PILES ? io->count : IEMS_EV_RUN_MAX_PILES;
    if (io->piles_out != NULL) {
        for (size_t i = 0; i < bounded; i++) io->piles_out[i] = (iems_ev_run_pile_t){0};
    }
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

static iems_ev_hub_status_t reject(const iems_ev_hub_io_t *io) {
    zero_outputs(io);
    return IEMS_EV_HUB_BAD_CONFIG;
}

/* Ticket rule 2a: the shared inputs are required, count is capped at the run
 * limit, and only piles_out may be NULL, and only for an empty table. */
static bool io_valid(const iems_ev_hub_io_t *io) {
    if (io == NULL || io->piles == NULL || io->assigned_kw == NULL || io->write == NULL ||
        io->value_kw == NULL) {
        return false;
    }
    if (io->count > IEMS_EV_RUN_MAX_PILES) return false;
    return io->count == 0 || io->piles_out != NULL;
}

iems_ev_hub_status_t iems_ev_hub_step(const iems_ev_hub_io_t *io) {
    if (!io_valid(io)) return reject(io);

    iems_ev_hub_piles_io_t build = {0};
    build.piles = io->piles;
    build.count = io->count;
    build.out = io->piles_out;
    if (iems_ev_hub_piles_build(&build) != IEMS_EV_HUB_PILES_OK) return reject(io);

    /* run requires a non-NULL pile array; count 0 never reads this scratch. */
    iems_ev_run_pile_t empty = {0};
    iems_ev_run_io_t run = {0};
    run.strategy = io->strategy;
    run.piles = io->piles_out != NULL ? io->piles_out : &empty;
    run.count = io->count;
    run.limit_kw = io->limit_kw;
    run.control_enabled = io->control_enabled;
    run.assigned_kw = io->assigned_kw;
    run.write = io->write;
    run.value_kw = io->value_kw;
    run.remaining_kw = io->remaining_kw;
    run.idle_count = io->idle_count;
    run.no_weight = io->no_weight;
    if (iems_ev_alloc_run(&run) != IEMS_EV_RUN_OK) return reject(io);
    return IEMS_EV_HUB_OK;
}
