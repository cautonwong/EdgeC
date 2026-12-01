/**
 * @file iems_ev_hub_step.h
 * @brief P5-03c: one pure EV hub tick from site limit to per-pile write plan.
 *
 * Composes the two migrated pure steps in the v3 `do_power_assign` order
 * (src/ems/evhub_management.c:791-837, then 884-889):
 *
 *   1. iems_ev_hub_piles_build -> the iems_ev_run_pile_t table from the raw
 *                                 per-pile samples (v3:598-699)
 *   2. iems_ev_alloc_run       -> assigned_kw, write/value_kw, remaining_kw,
 *                                 idle_count, no_weight (v3:789-833)
 *
 * The caller reads the raw tags, owns the first-read cache and owns
 * piles_out; this entry maps the samples once and returns the assembled table
 * next to the write plan.
 *
 * Phase ownership (ticket rule 3). The EV phase is evaluated exactly once per
 * tick, in the group's EV slot. limit_kw is that result, read by the caller
 * from the group EV slot or the coordinator's target_ev_limit_kw. This entry
 * takes no phase config or state, never calls iems_ev_phase_*, and must not be
 * combined with another EV adapter evaluate in the same tick.
 *
 * v3 call contract (ticket rule 4, v3:791-837,884-889):
 * - control_enabled == false is v3 NO_STRATEGY (v3:804-807). The allocation
 *   pipeline does not run: a valid online pile writes rated_kw, a valid
 *   offline pile writes offline_power_kw, an invalid pile is not written.
 *   This pure entry returns the write plan every tick; it does not fold the
 *   repetition. The caller folds the repeated NO_STRATEGY writes the way v3's
 *   first_time does: write once on the first tick after start, and once on
 *   the first control-off tick that follows any control-on tick.
 * - The charging-pile power-control master switch off (v3 PCU_EN_CTRL == 0)
 *   means the caller must not call this entry at all: v3 never reaches
 *   do_power_assign in that state. It is not expressed as
 *   control_enabled == false.
 *
 * limit_kw is handed to iems_ev_alloc_run unchanged. With control enabled run
 * clamps a negative limit to 0 for the allocation; with control disabled it
 * only enters remaining_kw. A finite negative limit is not BAD_CONFIG.
 *
 * BAD_CONFIG is all-or-nothing (ticket rule 2): a NULL io/piles/assigned_kw/
 * write/value_kw, count above IEMS_EV_RUN_MAX_PILES (31), a NULL piles_out
 * while count > 0, a piles_build rejection, or a run rejection zeroes every
 * output over min(count, IEMS_EV_MAX_PILES) entries, piles_out included, and
 * never writes the input pile array. A run rejection after a successful
 * assembly still clears the assembled piles_out, matching the run's
 * all-or-nothing verdict.
 *
 * count == 0 with non-NULL piles is OK and writes nothing; a NULL piles_out is
 * accepted at count 0 and the entry feeds run a scratch empty pile (run
 * requires a non-NULL array, and count 0 never reads it). The remaining/idle/
 * no_weight outputs are optional (NULL allowed).
 *
 * Pure: no IO, clock, globals or allocation, no phase work; at most one piles
 * build and one run per call; the same input always gives the same output.
 */

#ifndef IEMS_EV_HUB_STEP_H
#define IEMS_EV_HUB_STEP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_ev_hub_piles.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double limit_kw;                    /* group/coordinator EV target; may be negative */
    iems_ev_plan_strategy_t strategy;   /* FCFS / AVG / FOLLOW_NEED */
    bool control_enabled;               /* false = v3 NO_STRATEGY */
    const iems_ev_hub_pile_in_t *piles; /* count entries, read-only */
    size_t count;
    iems_ev_run_pile_t *piles_out; /* out, count entries, caller-owned */
    double *assigned_kw;           /* out, count entries */
    bool *write;                   /* out, count entries */
    double *value_kw;              /* out, count entries */
    double *remaining_kw;          /* out; NULL allowed */
    uint32_t *idle_count;          /* out; NULL allowed */
    bool *no_weight;               /* out; NULL allowed */
} iems_ev_hub_io_t;

typedef enum { IEMS_EV_HUB_OK = 0, IEMS_EV_HUB_BAD_CONFIG } iems_ev_hub_status_t;

iems_ev_hub_status_t iems_ev_hub_step(const iems_ev_hub_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_HUB_STEP_H */
