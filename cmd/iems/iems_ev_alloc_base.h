/**
 * @file iems_ev_alloc_base.h
 * @brief P5-03c: pure v3 base EV power-allocation refinement.
 *
 * Migrates the three base arms of live v3 src/ems/evhub_management.c
 * (base_useAvailablePower :95-156, base_powerValidate :158-217,
 * base_idleChargerPowerAssign :219-260) into one pure function that refines
 * the assigned kW an earlier arm (FCFS or weighted average) already wrote. It
 * runs the v3 order and never chooses a strategy, touches IO or writes a
 * device.
 *
 * The stages, all over the caller's pile array:
 *
 * 1. Minimum fill (v3:115-147). available = max(limit - offline_total -
 *    sum(assigned of valid piles that are not offline), 0). budget = available
 *    + sum(assigned of valid, non-offline piles whose assigned < min). In
 *    traversal order, a valid, non-offline pile with
 *    assigned < min gets assigned = min when budget >= min - assigned
 *    (budget -= that gap); otherwise assigned = 0. A pile that cannot reach
 *    min does not return its old assigned to the budget (v3 fact: the old
 *    value is already in the initial sum and stays there).
 * 2. Need fill (v3:145-155). Same order, same budget, for valid, non-offline
 *    piles with assigned < need: assigned = need when budget covers
 *    need - assigned; otherwise the pile is left alone.
 * 3. Over-limit validation (v3:158-217). total = offline_total + sum(assigned
 *    of valid, non-offline piles). When total > limit + 0.01, walk the order
 *    from the tail: first reduce each assigned > min to
 *    min until total <= limit; if still over, pause each assigned > 0 pile to
 *    0 until total <= limit.
 * 4. Idle fill (v3:219-260). total2 = offline_total + sum(assigned of every
 *    valid pile, offline included). idle = max(limit - total2, 0). In the same
 *    order, every valid, non-offline pile with real_power == 0 gets
 *    assigned = min when idle > min, else 0. idle is not decremented (v3
 *    fact), so several idle piles can each take min and the resulting sum may
 *    exceed limit. idle_count reports how many piles matched this step,
 *    whether or not they received min.
 *
 * v3's idle loop uses `i <= num`, which reads one past the pile array. EdgeC
 * deliberately uses `i < count`: the last pile is reachable, the read is not.
 *
 * Only assigned_kw is written, and only for valid, non-offline piles; invalid
 * and offline piles keep the assigned they came in with. The function is
 * pure: no IO, clock, globals or allocation. The order is a 30-entry stack
 * index array.
 *
 * Order. io->order_key selects the traversal key (v3:475 sorts AVG piles by
 * weight before the base arms): non-NULL -> descending order_key[i]; equal keys
 * fall back to ascending original index. NULL -> descending
 * max(charge_time_a_s, charge_time_b_s); equal times fall back to ascending
 * original index. The key only chooses traversal order; every stage's
 * comparison and budget rule is unchanged. v3's qsort leaves ties undefined;
 * the explicit tie-break is the ticket rule 2 reproducibility deviation, shared
 * with the FCFS slice.
 *
 * BAD_CONFIG (ticket rule 9): NULL io or piles, count above
 * IEMS_EV_BASE_MAX_PILES, a non-finite limit or offline_total, a non-finite
 * order_key entry, a non-finite
 * pile need, rated, min, assigned or real_power, or a negative limit,
 * offline_total, min, rated, assigned or real_power. need may be negative but
 * must be finite. On BAD_CONFIG the piles are left untouched and
 * remaining_kw / idle_count are set to 0 when non-NULL. count == 0 with a
 * non-NULL piles pointer is OK.
 *
 * The 30-pile cap comes from docs/design/strategy-classification.tsv
 * ev_allocation: 120 points/cycle at 2 reads + 2 writes per pile, at most 30
 * piles.
 */

#ifndef IEMS_EV_ALLOC_BASE_H
#define IEMS_EV_ALLOC_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_BASE_MAX_PILES 30

typedef struct {
    bool valid;
    bool offline;
    double need_kw;
    double rated_kw;
    double min_kw;
    double assigned_kw;   /* in: earlier arm's result; out: refined */
    double real_power_kw; /* idle-step input */
    int64_t charge_time_a_s;
    int64_t charge_time_b_s;
} iems_ev_base_pile_t;

typedef struct {
    iems_ev_base_pile_t *piles; /* count entries, mutated */
    size_t count;
    double limit_kw;
    double offline_total_kw;
    const double *order_key; /* optional, count entries; NULL = charge time */
    double *remaining_kw; /* out; NULL allowed */
    uint32_t *idle_count; /* out; NULL allowed */
} iems_ev_alloc_base_io_t;

typedef enum { IEMS_EV_BASE_OK = 0, IEMS_EV_BASE_BAD_CONFIG } iems_ev_base_status_t;

iems_ev_base_status_t iems_ev_alloc_base(iems_ev_alloc_base_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_ALLOC_BASE_H */
