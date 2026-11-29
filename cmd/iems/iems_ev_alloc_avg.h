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
 *   total_need = sum(need over valid && !offline), computed here, not trusted
 *                from the caller
 *   avg_demand = total_need / charging_count          (0 when count == 0)
 *   avg_rated  = sum(rated over valid && !offline) / charging_count (0 when 0)
 *   all_time   = sum(time_a + time_b) over every valid pile, offline included
 *                (v3:380-384 tests only valid, so an offline pile stays in the
 *                denominator; kept exactly as v3 behaves)
 *   start      = all_time > 0 ? (time_a + time_b) / all_time : 1.0 (v3:386-391)
 *   util       = rated > 0 ? min(1, need/rated) : 0        (v3:395-399)
 *   weight     = 1.0
 *              + (avg_demand > 0 ? 2.0 * (need / avg_demand) : 0)
 *              + (avg_rated  > 0 ? 0.8 * rated / avg_rated : 0)
 *              + 1.5 * start
 *              + 2.5 * util
 * The demand term divides before multiplying: multiply-first overflows
 * 2.0 * 1e308 to +inf for a legal extreme input and turns weight, then the
 * share, non-finite (A1c). Priority, history and SOC urgency are 0.0 in v3
 * (v3:418-433), so no term is written for them. An idle pile
 * (real_power_kw == 0) and every invalid or offline pile get weight 0
 * (v3:361-365).
 *
 * total_weight = sum(weight over valid && !offline). total_weight <= 0 is an
 * explicit no_weight result, never a division: all assigned 0 and remaining =
 * max(limit - offline_total, 0). v3 has no such guard (v3:481).
 *
 * First pass (v3:457-490): power_remain = max(limit - offline_total, 0). Each
 * valid && !offline pile with need > 0 gets
 *   assigned = min(power_remain * (weight / total_weight), need)
 * and power_remain does NOT decrement. v3 keeps it fixed so the second pass can
 * reuse the remainder, so an assignment can stay below the unspent power. The
 * share divides before multiplying for the same overflow reason as the demand
 * term. Piles are visited in input order; the assignment is order-independent
 * because power_remain stays fixed, and every output is keyed by the original
 * index, so no sort or tie-break exists (v3:447-455's qsort order and its
 * instability have no observable effect here).
 *
 * remaining_kw = max(limit - offline_total - sum assigned(valid && !offline), 0).
 *
 * BAD_CONFIG (ticket rule 7, corrected 2026-11-28): NULL io, piles, weight or
 * assigned_kw; count above IEMS_EV_AVG_MAX_PILES; a non-finite limit,
 * offline_total, need, rated, min or real_power; a negative limit,
 * offline_total, need, rated, min, real_power, charge_time_a_s or
 * charge_time_b_s. Every output is zeroed over min(count, IEMS_EV_MAX_PILES)
 * entries, remaining_kw is 0 and no_weight is false; piles is never written. count == 0
 * is OK and leaves remaining = max(limit - offline_total, 0).
 *
 * A negative charge time is BAD_CONFIG because it can drive all_time negative
 * and push a weight below 0, breaking the non-negative-weight invariant.
 *
 * If any weight, total_weight, assigned or remaining comes out non-finite,
 * BAD_CONFIG with the same zeroing: a legal extreme double can still overflow
 * an intermediate sum, and failing closed beats returning inf/NaN outputs
 * (A1c).
 *
 * Double representation limits, not defects (A1d): total_need is a double sum,
 * so it can overflow to +inf for needs near DBL_MAX (the demand term then
 * becomes 0) and total_need / charging_count can underflow to 0 for subnormal
 * needs (the avg_demand > 0 guard then skips the demand term). No exact real
 * arithmetic is attempted.
 */

#ifndef IEMS_EV_ALLOC_AVG_H
#define IEMS_EV_ALLOC_AVG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_ev_limits.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_AVG_MAX_PILES IEMS_EV_MAX_PILES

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
