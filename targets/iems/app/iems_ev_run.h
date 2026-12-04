/**
 * @file iems_ev_run.h
 * @brief P5-03c: one pure EV entry from strategy allocation to per-pile SET_POWER.
 *
 * Composes the two migrated pure steps in the v3 `do_power_assign` order
 * (src/ems/evhub_management.c:789-833, then the setpoint chains at 700-735):
 *
 *   1. iems_ev_alloc_plan    -> assigned_kw per pile, plus
 *                               remaining_kw / idle_count / no_weight
 *   2. iems_ev_setpoints_plan -> write/value per pile from assigned_kw,
 *                               rated_kw and offline_power_kw
 *
 * The caller maps its pile table once. offline_power_kw belongs only to step 2:
 * it never enters the allocation pipeline, so it cannot change assigned_kw.
 * offline_total_kw is derived here, not supplied: it is the sum of
 * offline_power_kw over valid && offline piles (v3:556-559).
 *
 * Validation follows the read path (2026-11-28 scope slice, EV audit 11). A
 * pile class decides which fields run reads and therefore validates:
 *
 * - valid && !offline: rated_kw finite and >= 0; with control_enabled also
 *   need_kw finite (negative allowed, see below), min_kw finite and >= 0,
 *   real_power_kw finite and >= 0, and both charge times >= 0. Control
 *   disabled reads only rated_kw.
 * - valid && offline: offline_power_kw finite and >= 0 only. rated_kw,
 *   need_kw, min_kw, real_power_kw and the charge times are never read.
 * - !valid: nothing is read or validated.
 *
 * Before the plan and setpoint sub-calls, unread fields are cleared in the
 * local mapping arrays (ticket rule 2). An invalid pile maps to all zero with
 * valid = false; a valid offline pile keeps valid/offline and
 * offline_power_kw (setpoint shape only) with every plan field zero; a valid
 * online pile keeps its plan fields, while its offline_power_kw is cleared
 * from the setpoint shape. The plan and setpoint modules keep their strict
 * all-pile contracts; run never hands them an unread value. AVG sums charge
 * time over every valid pile (v3:380-384), so a cleared offline time now
 * contributes 0 to all_time; the hub-piles builder already emits zeroed
 * offline plan fields, so this only changes a caller that feeds raw ones.
 *
 * control_enabled false means v3 NO_STRATEGY (v3:804-807): the allocation
 * pipeline does not run at all and no plan field is read. A valid online pile
 * goes to rated_kw, a valid offline pile to offline_power_kw, and an invalid
 * pile is not written (value 0). assigned_kw is the value for a valid online
 * pile and 0 otherwise; remaining_kw = max(limit - offline_total - assigned sum
 * over valid online piles, 0); idle_count 0 and no_weight false. Because the
 * plan stage is skipped, invalid need/min/real/charge-time fields are not
 * BAD_CONFIG in this mode; limit is still validated, along with the fields
 * this mode reads (rated_kw for a valid online pile, offline_power_kw for a
 * valid offline pile).
 *
 * control_enabled true runs both steps with control_enabled = true. A valid
 * offline pile writes offline_power_kw for FCFS and AVG. FOLLOW_NEED is the v3
 * exception: its ratio arm writes only valid online piles and the
 * strategy != NULL set_dc_charger_power block does not run (v3:818-825), so
 * after the setpoint stage a valid offline pile is cleared to write = false,
 * value = 0 for FOLLOW_NEED.
 *
 * Negative limit (ticket rule 4). v3 can put a negative target into
 * PCU_POWER_LIMIT and its hub consumes it as max(limit - offline, 0), which is
 * to allocate and write 0. Control enabled mirrors that here: run clamps the
 * plan limit to max(limit_kw, 0) before calling plan, so the allocation is the
 * limit=0 result and remaining is 0. Control disabled (NO_STRATEGY) does not
 * use limit for the write surface: assigned/value stay rated for online piles
 * and offline_power for offline piles, and remaining =
 * max(limit - offline_total - assigned sum, 0), which is 0 for a negative
 * limit.
 *
 * Negative need (ticket rule 3). The plan entry accepts any finite need and
 * clamps it to 0 when mapping, so with control enabled a negative need behaves
 * as 0 and can still receive its minimum through base; it never fails the
 * whole tick. Control disabled never reads need.
 *
 * BAD_CONFIG is all-or-nothing: NULL io/piles/assigned_kw/write/value_kw,
 * count above IEMS_EV_RUN_MAX_PILES, a strategy outside the enum, a
 * non-finite limit_kw, or a participating field of a valid pile as listed
 * above returns IEMS_EV_RUN_BAD_CONFIG: assigned/write/value are zeroed over
 * min(count, IEMS_EV_MAX_PILES) entries, remaining_kw/idle_count/no_weight
 * are zeroed when non-NULL, and the pile array is never written. A plan or
 * setpoint sub-call that rejects its cleared input still fails the
 * control-enabled run the same way.
 *
 * Deviation from v3, recorded: a participating pile with a negative
 * real_power_kw or a negative charge time stays BAD_CONFIG (v3 tolerates the
 * -1 sentinel). EdgeC fails closed here; the same values on a non-participating
 * pile do not take part in the verdict.
 *
 * Pure: no IO, clock, globals or allocation. The two mapping arrays are fixed
 * IEMS_EV_RUN_MAX_PILES-entry stack arrays. count == 0 with non-NULL piles and
 * outputs is OK and writes nothing.
 */

#ifndef IEMS_EV_RUN_H
#define IEMS_EV_RUN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_ev_alloc_plan.h"
#include "iems_ev_limits.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_RUN_MAX_PILES IEMS_EV_MAX_PILES

typedef struct {
    bool valid;
    bool offline;
    double need_kw;
    double rated_kw;
    double min_kw;
    double real_power_kw;
    double offline_power_kw; /* setpoints only; never reaches the plan stage */
    int64_t charge_time_a_s;
    int64_t charge_time_b_s;
} iems_ev_run_pile_t;

typedef struct {
    iems_ev_plan_strategy_t strategy; /* FCFS / AVG / FOLLOW_NEED */
    const iems_ev_run_pile_t *piles;  /* count entries, read-only */
    size_t count;
    double limit_kw;      /* offline_total is derived, not an input */
    bool control_enabled; /* false = NO_STRATEGY: rated for online piles */
    double *assigned_kw;  /* out, count entries */
    bool *write;          /* out, count entries */
    double *value_kw;     /* out, count entries */
    double *remaining_kw; /* out; NULL allowed */
    uint32_t *idle_count; /* out; NULL allowed */
    bool *no_weight;      /* out; NULL allowed */
} iems_ev_run_io_t;

typedef enum { IEMS_EV_RUN_OK = 0, IEMS_EV_RUN_BAD_CONFIG } iems_ev_run_status_t;

iems_ev_run_status_t iems_ev_alloc_run(const iems_ev_run_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_RUN_H */
