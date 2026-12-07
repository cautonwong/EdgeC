/**
 * @file iems_pf_alloc.h
 * @brief P5-03c: pure per-PCS PF reactive allocation (v3
 * strategy_pf_ctrl.c:294-448).
 *
 * Data shape: the caller owns the unit array, an equally long out array and
 * the result. iems_pf_alloc_plan calls no device, reads no clock, keeps no
 * mutable globals and allocates nothing, so the same input always produces
 * the same output. The caller dispatches the percentages and backfills
 * `failed` for the units whose dispatch failed; redistribution is an input
 * here, never an IO loop.
 *
 * Per-unit capacity and weight (v3 :324-348):
 *
 *   weight <= 0                          -> 1
 *   c = p_max > |p_cur| ? sqrt(p_max^2 - p_cur^2) : 0
 *   w_c = weight * c
 *
 * A unit participates when it is eligible, w_c >= 0.01 and w_c is finite.
 * Every other unit is out of this round: pct 0, actual_q 0 and not counted as
 * failed (v3 :370-373).
 *
 * q_avail clipping (v3 :300-303): when q_avail > 0.1, q_total is clamped to
 * [-q_avail, q_avail] before allocation. clipped reports that the clamp
 * changed q_total; available_q is the q_total actually allocated. Both are 0
 * on NO_CAPACITY and BAD_CONFIG.
 *
 * First round (v3 :352-387): weight_sum = sum of the participating w_c.
 * weight_sum < 0.01 returns NO_CAPACITY with every output zero. Otherwise
 *
 *   q_i = q_total * w_c / weight_sum
 *   pct = c > 0.1 ? q_i / c * 100 : 0
 *
 * Quantization, applied in this order:
 *
 *   1. clamp pct to [-100, 100]
 *   2. 0 < |pct| < 0.1 becomes +/-0.1
 *   3. round(pct * 10) / 10 with C round (half away from zero)
 *
 * Every pct is therefore 0 or at least 0.1 in magnitude, with at most one
 * decimal.
 *
 * Failed-unit redistribution (v3 :405-430): when at least one participating
 * unit failed, at least one succeeded and weight_ok = sum of the successful
 * w_c is > 0.01, the successful units are recomputed against weight_ok:
 *
 *   q_i = q_total * w_c / weight_ok
 *
 * with the same quantization. Failed units stay 0. Without that condition the
 * first round is kept. A plan with capacity but no successful unit returns
 * NO_DISPATCH with dispatch_ok 0; NO_CAPACITY stays reserved for
 * weight_sum < 0.01, so the caller can tell "no capacity" from "capacity
 * existed but every participating unit failed".
 *
 * Bad input returns BAD_CONFIG: a NULL units/out/result, count outside
 * 1..IEMS_PF_ALLOC_MAX_UNITS, or a non-finite q_total/q_avail. Outputs are
 * zeroed when out is non-NULL; result == NULL returns BAD_CONFIG without
 * touching out. A non-finite per-unit weight/p_max/p_cur makes only that unit
 * unusable (c = 0), not the whole plan. On BAD_CONFIG the module zeroes at
 * most IEMS_PF_ALLOC_MAX_UNITS out entries when out is non-NULL.
 *
 * Outputs: out[i].pct and out[i].actual_q = pct / 100 * c for every successful
 * unit (0 otherwise); result.actual_q is their sum; max_abs_pct is the largest
 * |pct| among successful units (0 when none); dispatch_ok and dispatch_failed
 * count participating units.
 */

#ifndef IEMS_PF_ALLOC_H
#define IEMS_PF_ALLOC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed internal capacity; count above this is BAD_CONFIG. */
#define IEMS_PF_ALLOC_MAX_UNITS 64

typedef enum {
    IEMS_PF_ALLOC_OK = 0,
    IEMS_PF_ALLOC_NO_CAPACITY,
    IEMS_PF_ALLOC_NO_DISPATCH,
    IEMS_PF_ALLOC_BAD_CONFIG
} iems_pf_alloc_status_t;

typedef struct {
    double weight;   /* cabinet scale; <= 0 -> 1 */
    double p_max_kw; /* per-PCS max active power */
    double p_cur_kw; /* per-PCS current active power magnitude */
    bool eligible;   /* online/enabled/PCS online */
    bool failed;     /* dispatch failed in the previous round */
} iems_pf_alloc_unit_t;

typedef struct {
    double pct;      /* -100..100, one decimal, 0 or |pct| >= 0.1 */
    double actual_q; /* pct / 100 * c; failed/excluded -> 0 */
} iems_pf_alloc_out_t;

typedef struct {
    iems_pf_alloc_status_t status;
    double available_q;  /* q_total after q_avail clipping */
    double actual_q;     /* sum of the successful units' actual_q */
    double max_abs_pct;  /* max |pct| among successful units */
    uint8_t dispatch_ok;
    uint8_t dispatch_failed;
    bool clipped;        /* q_avail clipping changed q_total */
} iems_pf_alloc_result_t;

/* Plan one allocation. `out` has `count` entries. Returns the status and
 * fills `out` and `result`; see the rules above. `result` must be non-NULL. */
iems_pf_alloc_status_t iems_pf_alloc_plan(const iems_pf_alloc_unit_t *units, size_t count,
                                          double q_total, double q_avail,
                                          iems_pf_alloc_out_t *out,
                                          iems_pf_alloc_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_ALLOC_H */
