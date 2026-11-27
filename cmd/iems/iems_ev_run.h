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
 *
 * control_enabled false means v3 NO_STRATEGY: every valid online pile goes to
 * rated_kw, not assigned_kw. A valid offline pile always goes to
 * offline_power_kw in both modes. An invalid pile is never written and its
 * value is 0.
 *
 * BAD_CONFIG is all-or-nothing. NULL io/piles/assigned_kw/write/value_kw, count
 * above IEMS_EV_RUN_MAX_PILES, a strategy outside the enum, a non-finite or
 * negative limit_kw/offline_total_kw/need_kw/rated_kw/min_kw/real_power_kw, a
 * negative charge time, or a non-finite or negative offline_power_kw returns
 * IEMS_EV_RUN_BAD_CONFIG: assigned/write/value are zeroed over min(count, 30)
 * entries, remaining_kw/idle_count/no_weight are zeroed when non-NULL, and the
 * pile array is never written. A plan or setpoint sub-call that rejects its own
 * config fails the whole run the same way.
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

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_RUN_MAX_PILES 30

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
    double limit_kw;
    double offline_total_kw;
    bool control_enabled;  /* false = NO_STRATEGY: rated for online piles */
    double *assigned_kw;   /* out, count entries from the plan stage */
    bool *write;           /* out, count entries from the setpoint stage */
    double *value_kw;      /* out, count entries from the setpoint stage */
    double *remaining_kw;  /* out; NULL allowed */
    uint32_t *idle_count;  /* out; NULL allowed */
    bool *no_weight;       /* out; NULL allowed */
} iems_ev_run_io_t;

typedef enum { IEMS_EV_RUN_OK = 0, IEMS_EV_RUN_BAD_CONFIG } iems_ev_run_status_t;

iems_ev_run_status_t iems_ev_alloc_run(const iems_ev_run_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_RUN_H */
