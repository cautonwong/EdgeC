/**
 * @file iems_ev_alloc_avg.h
 * @brief P5-03c: pure weighted-average EV charging-pile power allocation.
 *
 * Migrates the weighted-average arm of live v3 src/ems/evhub_management.c:
 * calculate_weight (346-444) and avg_assignPower (457-490). This slice writes
 * the per-pile weight and the first-pass assignment only; base reuse, the
 * second pass, strategy selection, IO and device writes are other slices.
 *
 * Weight (v3:346-440), for a valid && !offline pile with real_power_kw > 0:
 *   charging_count = #(valid && !offline)
 *   avg_demand = total_need_kw / charging_count        (0 when count == 0)
 *   avg_rated  = sum(rated over valid && !offline) / charging_count (0 when 0)
 *   all_time   = sum(time_a + time_b) over every valid pile, offline included
 *                (v3:380-384 tests only valid, so an offline pile stays in the
 *                denominator; kept exactly as v3 behaves)
 *   start      = all_time > 0 ? (time_a + time_b) / all_time : 1.0 (v3:386-391)
 *   util       = rated > 0 ? min(1, need/rated) : 0        (v3:395-399)
 *   weight     = 1.0
 *              + (avg_demand > 0 ? 2.0 * need / avg_demand : 0)
 *              + (avg_rated  > 0 ? 0.8 * rated / avg_rated : 0)
 *              + 1.5 * start
 *              + 2.5 * util
 * Priority, history and SOC urgency are 0.0 in v3 (v3:418-433), so no term is
 * written for them. An idle pile (real_power_kw == 0) and every invalid or
 * offline pile get weight 0 (v3:361-365).
 *
 * total_weight = sum(weight over valid && !offline). total_weight <= 0 is an
 * explicit no_weight result, never a division: all assigned 0 and remaining =
 * max(limit - offline_total, 0). v3 has no such guard (v3:481).
 *
 * First pass (v3:457-490): power_remain = max(limit - offline_total, 0). Each
 * valid && !offline pile with need > 0 gets
 *   assigned = min(power_remain * weight / total_weight, need)
 * and power_remain does NOT decrement. v3 keeps it fixed so the second pass can
 * reuse the remainder, so an assignment can stay below the unspent power.
 * Traversal is descending weight with an ascending original index tie-break
 * (v3's qsort tie order is unstable, v3:447-455); the allocation itself is
 * order-independent, the order exists only for deterministic traversal.
 *
 * remaining_kw = max(limit - offline_total - sum assigned(valid && !offline), 0).
 *
 * BAD_CONFIG (ticket rule 7): NULL io, piles, weight or assigned_kw; count
 * above IEMS_EV_AVG_MAX_PILES; a non-finite limit, offline_total, total_need,
 * need, rated, min or real_power; a negative limit, offline_total, total_need,
 * need, rated, min or real_power. Every output is zeroed over min(count, 30)
 * entries, remaining_kw is 0 and no_weight is false; piles is never written.
 * count == 0 is OK and leaves remaining = max(limit - offline_total, 0).
 *
 * Charge times are durations and the ticket does not list a negative time as
 * BAD_CONFIG, so one is accepted; a negative duration can push start below -1
 * and weight below 0, which breaks the non-negative-weight invariant.
 * shortcut: callers must supply durations >= 0, upgrade if times ever come
 * from untrusted input.
 */

#ifndef IEMS_EV_ALLOC_AVG_H
#define IEMS_EV_ALLOC_AVG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_AVG_MAX_PILES 30

typedef struct {
    bool valid;
    bool offline;
    double need_kw;
    double rated_kw;
    double min_kw;
    double real_power_kw;
    int64_t charge_time_a_s;
    int64_t charge_time_b_s;
} iems_ev_avg_pile_t;

typedef struct {
    const iems_ev_avg_pile_t *piles; /* count entries, read-only */
    size_t count;
    double limit_kw;
    double offline_total_kw;
    double total_need_kw; /* sum of need over valid && !offline, caller-supplied */
    double *weight;       /* out, count entries, caller-owned */
    double *assigned_kw;  /* out, count entries, caller-owned */
    double *remaining_kw; /* out, NULL allowed */
    bool *no_weight;      /* out, NULL allowed: total_weight <= 0 */
} iems_ev_alloc_avg_io_t;

typedef enum { IEMS_EV_AVG_OK = 0, IEMS_EV_AVG_BAD_CONFIG } iems_ev_avg_status_t;

iems_ev_avg_status_t iems_ev_alloc_avg(const iems_ev_alloc_avg_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_ALLOC_AVG_H */
