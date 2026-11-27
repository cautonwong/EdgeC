/**
 * @file iems_ev_alloc_plan.h
 * @brief P5-03c: pure EV allocation pipeline over the four migrated modules.
 *
 * One entry point composes the already-migrated pure modules in the v3
 * `do_power_assign` order (src/ems/evhub_management.c:789-833):
 *
 *   FCFS        -> iems_ev_alloc_fcfs        -> iems_ev_alloc_base (charge time)
 *   AVG         -> iems_ev_alloc_avg         -> iems_ev_alloc_base (weight)
 *   FOLLOW_NEED -> iems_ev_alloc_follow_need -> (no base)
 *
 * The base traversal order is strategy-specific (v3:475): FCFS passes no order
 * key, so base uses descending charge time; AVG passes the weight array
 * iems_ev_alloc_avg wrote, so base uses descending weight with ties by
 * original index. Strategy differences stay in this mapping; base is not
 * duplicated.
 *
 * v3:825 reaches the base stages (useAvailablePower, powerValidate,
 * idleChargerPowerAssign) only through the FCFS and weighted-average strategy
 * pointers; FOLLOW_NEED returns after assign_dc_charger_power_by_ratio
 * (v3:813-820), so this pipeline never runs base for it.
 *
 * A BAD_CONFIG from any selected sub-module propagates: the pipeline returns
 * IEMS_EV_PLAN_BAD_CONFIG, zeroes assigned for min(count, 30) entries, zeroes
 * remaining_kw/idle_count/no_weight when non-NULL, and never writes the pile
 * array.
 *
 * FOLLOW_NEED writes assigned from the ratio arm; remaining_kw is
 * max(limit - offline_total - sum assigned over valid && !offline, 0),
 * idle_count is 0, no_weight is false. FCFS and AVG take remaining_kw and
 * idle_count from the base stage; no_weight comes from the AVG module and is
 * false for FCFS.
 *
 * Input validation (ticket rule 2): NULL io/piles/assigned_kw, count above
 * IEMS_EV_PLAN_MAX_PILES, a strategy outside the enum, a non-finite field, a
 * negative limit/offline_total/rated/min/real_power, or a negative
 * charge time is BAD_CONFIG with the same zeroing and no pile write.
 *
 * Negative need (ticket rule 3): need must be finite but may be negative; the
 * pipeline accepts it and clamps need_kw = max(need_kw, 0) when mapping into
 * fcfs/avg/base/follow_need, so every sub-module keeps its need >= 0 contract
 * unchanged and a finite bad reading no longer fails the whole tick. Deviation
 * from v3, which sums the raw negative value into AVG's total_need and weight
 * terms; EdgeC treats a non-positive demand as 0, which matches the observable
 * v3 FCFS/base paths, and AVG counts the weight demand term as 0.
 *
 * Pure: no IO, clock, globals or allocation. The strategy mapping arrays are
 * fixed 30-entry stack arrays. count == 0 with non-NULL piles/assigned_kw is
 * legal; FCFS/AVG still run base (remaining = max(limit - offline_total, 0)),
 * and AVG reports no_weight true.
 */

#ifndef IEMS_EV_ALLOC_PLAN_H
#define IEMS_EV_ALLOC_PLAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_PLAN_MAX_PILES 30

typedef enum {
    IEMS_EV_PLAN_FCFS = 0,
    IEMS_EV_PLAN_AVG,
    IEMS_EV_PLAN_FOLLOW_NEED
} iems_ev_plan_strategy_t;

typedef struct {
    bool valid;
    bool offline;
    double need_kw;
    double rated_kw;
    double min_kw;
    double real_power_kw;
    int64_t charge_time_a_s;
    int64_t charge_time_b_s;
} iems_ev_plan_pile_t;

typedef struct {
    iems_ev_plan_strategy_t strategy;
    const iems_ev_plan_pile_t *piles; /* count entries, read-only */
    size_t count;
    double limit_kw;
    double offline_total_kw;
    double *assigned_kw;  /* out, count entries, caller-owned */
    double *remaining_kw; /* out; NULL allowed */
    uint32_t *idle_count; /* out; NULL allowed */
    bool *no_weight;      /* out; NULL allowed; false for non-AVG */
} iems_ev_plan_io_t;

typedef enum { IEMS_EV_PLAN_OK = 0, IEMS_EV_PLAN_BAD_CONFIG } iems_ev_plan_status_t;

iems_ev_plan_status_t iems_ev_alloc_plan(const iems_ev_plan_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_ALLOC_PLAN_H */
