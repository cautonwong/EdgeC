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
 * AVG no_weight means total_weight <= 0, which in practice is every online
 * pile idle (real_power_kw == 0). That is v3's NaN path: v3 divides by
 * total_weight 0 (v3:481) and every downstream comparison fails, leaving
 * assigned 0. EdgeC keeps that valid result instead of running base: avg
 * already wrote all assigned 0 and remaining = max(limit - offline_total, 0),
 * the pipeline keeps both, writes idle_count 0, and reports no_weight true.
 * Base would fill min and turn the zero result into a non-zero one.
 *
 * v3:825 reaches the base stages (useAvailablePower, powerValidate,
 * idleChargerPowerAssign) only through the FCFS and weighted-average strategy
 * pointers; FOLLOW_NEED returns after assign_dc_charger_power_by_ratio
 * (v3:813-820), so this pipeline never runs base for it.
 *
 * A BAD_CONFIG from any selected sub-module propagates: the pipeline returns
 * IEMS_EV_PLAN_BAD_CONFIG, zeroes assigned for min(count, IEMS_EV_MAX_PILES)
 * entries, zeroes remaining_kw/idle_count/no_weight when non-NULL, and never
 * writes the pile array.
 *
 * FOLLOW_NEED writes assigned from the ratio arm; remaining_kw is
 * max(limit - offline_total - sum assigned over valid && !offline, 0),
 * idle_count is 0, no_weight is false. FCFS takes remaining_kw and idle_count
 * from the base stage. AVG takes them from base too, except on no_weight:
 * base is skipped, assigned stays all 0, remaining is
 * max(limit - offline_total, 0), idle_count is 0 and no_weight is true.
 * no_weight is false for FCFS and FOLLOW_NEED.
 *
 * Input validation (ticket rule 2): NULL io/piles/assigned_kw, count above
 * IEMS_EV_PLAN_MAX_PILES, a strategy outside the enum, a non-finite field, a
 * negative limit/offline_total/rated/min/real_power, or a negative
 * charge time is BAD_CONFIG with the same zeroing and no pile write.
 *
 * Negative need (ticket rule 3): need must be finite but may be negative. A
 * finite negative need no longer fails the tick. FCFS and AVG clamp
 * need_kw = max(need_kw, 0) when mapping into iems_ev_alloc_fcfs,
 * iems_ev_alloc_avg and iems_ev_alloc_base, so those modules keep their
 * need >= 0 contract. FOLLOW_NEED gets the raw finite value: its total_need
 * is the sum of raw needs (v3:683 adds every online need_power without a
 * positivity test), a negative-need pile does not take the ratio branch
 * (need > 0 gate) and lowers the denominator, and a total <= 0 sends every
 * ratio branch to the idle min.
 *
 * The AVG clamp is a recorded deviation, not just a demand-term change. v3
 * feeds the raw need into every AVG term, so a multi-pile group with negative
 * needs can differ in all of these:
 * - total_need and avg_demand use the clamped (higher) values;
 * - every online pile's demand term 2 * need / avg_demand changes;
 * - a clamped pile's utilization min(1, need / rated) becomes 0 instead of
 *   negative, so its weight loses that negative term;
 * - total_weight, the weight array (base's AVG order key) and base's need
 *   fill (clamped need) can therefore change sign, order and magnitude.
 * EdgeC clamps because a non-positive demand reads as 0 in the observable v3
 * FCFS/base paths; for AVG with several piles the numbers can differ from
 * v3, and the A11 test in tests/test_iems_ev_alloc_plan.c records one vector.
 * See iems_ev_alloc_follow_need.h for the raw-need contract.
 *
 * Pure: no IO, clock, globals or allocation. The strategy mapping arrays are
 * fixed IEMS_EV_MAX_PILES-entry stack arrays. count == 0 with non-NULL
 * piles/assigned_kw is legal. FCFS still runs base (remaining = max(limit -
 * offline_total, 0));
 * AVG reports no_weight true and skips base, so assigned stays untouched and
 * remaining = max(limit - offline_total, 0); FOLLOW_NEED has no base and
 * remaining = max(limit - offline_total, 0).
 */

#ifndef IEMS_EV_ALLOC_PLAN_H
#define IEMS_EV_ALLOC_PLAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_ev_limits.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_PLAN_MAX_PILES IEMS_EV_MAX_PILES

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
