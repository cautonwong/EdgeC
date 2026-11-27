/**
 * @file iems_pf_dispatch.h
 * @brief P5-03c: pure PF allocation -> model-command composition (v3
 * strategy_pf_ctrl.c:414-445).
 *
 * Data shape: the caller owns the unit array, an equally long out array, the
 * gain state and the returned result. iems_pf_dispatch_plan runs
 * iems_pf_alloc_plan once and folds its outcome into the dispatch values v3
 * derives at the end of pf_reactive_allocate:
 *
 *   q_cmd_model = alloc.actual_q
 *   q_last_cmd  = q_cmd_model * iems_pf_gain_effective(gain)
 *   max_abs_pct = alloc.max_abs_pct
 *
 * OK and NO_DISPATCH carry the alloc result through (NO_DISPATCH's actual_q
 * and max_abs_pct are 0, so both commands are 0) and scale by the effective
 * plant gain. NO_CAPACITY and BAD_CONFIG return every numeric field 0 with
 * the propagated alloc_status. alloc_status is the only failure source; the
 * caller never combines booleans to decide what happened.
 *
 * q_last_cmd == q_cmd_model * iems_pf_gain_effective(gain) holds for every
 * input; a zero q_cmd_model always gives q_last_cmd 0.
 *
 * Pure: no gain or safety state update, no clock, no IO, no allocation. A
 * NULL gain means the effective gain is MAX, exactly as iems_pf_gain.h
 * defines it. units/out NULL or count 0 returns BAD_CONFIG with every numeric
 * field 0 and does not touch out. q_target_kvar and q_avail_kvar are
 * validated by iems_pf_alloc_plan, not repeated here.
 */

#ifndef IEMS_PF_DISPATCH_H
#define IEMS_PF_DISPATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_pf_alloc.h"
#include "iems_pf_gain.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_pf_alloc_status_t alloc_status; /* propagated; only OK/NO_DISPATCH carry values */
    double q_cmd_model;                  /* alloc.actual_q; 0 on failure */
    double q_last_cmd;                   /* q_cmd_model * effective gain; 0 when q_cmd_model 0 */
    double max_abs_pct;                  /* alloc.max_abs_pct; 0 on failure */
    uint8_t dispatch_ok;
    uint8_t dispatch_failed;
    bool clipped;
} iems_pf_dispatch_result_t;

/* Plan one dispatch. `out` has `count` entries and is caller-owned. Returns
 * the folded result; see the rules above. */
iems_pf_dispatch_result_t iems_pf_dispatch_plan(const iems_pf_alloc_unit_t *units, size_t count,
                                                const iems_pf_gain_state_t *gain,
                                                double q_target_kvar, double q_avail_kvar,
                                                iems_pf_alloc_out_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_DISPATCH_H */
