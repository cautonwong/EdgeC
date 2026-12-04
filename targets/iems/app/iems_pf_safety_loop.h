/**
 * @file iems_pf_safety_loop.h
 * @brief P5-03c: pure RUNNING safety order composer (v3
 * strategy_pf_ctrl.c:749-752,774-792,805-817).
 *
 * Data shape: one call composes the RUNNING safety order for one control
 * cycle. The caller owns iems_pf_safety_state_t across cycles and injects the
 * cycle's command/meter samples; the returned decision carries this cycle's
 * action, flags, command and no-response count. The module performs no IO,
 * reads no clock, allocates nothing, does not update gain or move
 * the decision state machine, and updates the safety state only through
 * iems_pf_noresp_step, so the same state/cfg/sample always produce the same
 * decision.
 *
 * Validation runs first: NULL, non-finite numerics, backoff_factor <= 0 and
 * hold_s > 30 return BAD_CONFIG before INACTIVE or HOLD, so a bad input is
 * observable even when running == false.
 *
 * Order (v3 strategy_pf_ctrl.c:749-752,774-792,805-817):
 *
 *   1. INACTIVE  running == false; no state change; q_cmd_next = 0
 *   2. HOLD      dispatch hold active (iems_pf_dispatch_hold_active); q_cmd_next
 *                = q_cmd_model and the no-response count is frozen (v3 breaks
 *                before the no-response check)
 *   3. FAULT     iems_pf_noresp_step reports a fault; q_cmd_next = 0 and the
 *                stored count is 0 (the helper resets it)
 *   4. BACKOFF   iems_pf_over_compensated(pf, pf_target, pf_deadband) and
 *                |q_cmd_model| > IEMS_PF_MIN_ABS_Q; q_cmd_next =
 *                iems_pf_apply_factor(q_cmd_model, backoff_factor)
 *   5. NORMAL    otherwise; q_cmd_next = q_cmd_model
 *
 * The action and the fault/backoff/hold flags are written by the same branch,
 * so exactly the matching flag is true for FAULT, BACKOFF and HOLD. INACTIVE
 * and BAD_CONFIG set none of them. q_cmd_next is 0 for FAULT, INACTIVE and
 * BAD_CONFIG, and equals iems_pf_apply_factor for BACKOFF (which is itself 0
 * below the apply-factor cutoff).
 *
 * BAD_CONFIG: a NULL pointer, any non-finite sample numeric, a non-finite
 * pf_target or pf_deadband, a non-finite or non-positive backoff_factor, or
 * hold_s > IEMS_PF_SAFETY_HOLD_MAX_S. It returns q_cmd_next 0, leaves the
 * safety state untouched and reports its current count (0 when safety is
 * NULL). v3's fallback to 3 s for a bad hold_s is the caller's job; rejecting
 * it here keeps an unsanitized config loud.
 */

#ifndef IEMS_PF_SAFETY_LOOP_H
#define IEMS_PF_SAFETY_LOOP_H

#include <stdbool.h>
#include <stdint.h>

#include "iems_pf_safety.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_PF_SAFETY_HOLD_MAX_S 30

typedef enum {
    IEMS_PF_SAFETY_INACTIVE = 0,
    IEMS_PF_SAFETY_NORMAL,
    IEMS_PF_SAFETY_HOLD,
    IEMS_PF_SAFETY_BACKOFF,
    IEMS_PF_SAFETY_FAULT,
    IEMS_PF_SAFETY_BAD_CONFIG
} iems_pf_safety_action_t;

typedef struct {
    double pf_target, pf_deadband;
    uint32_t hold_s;
    double backoff_factor; /* 0.75 */
} iems_pf_safety_cfg_t;

typedef struct {
    bool running;
    double pf, q_cmd_model, q_cmd_model_prev, q_pcc, q_pcc_prev;
    bool id_updated;
    uint64_t now_s, last_dispatch_s;
} iems_pf_safety_sample_t;

typedef struct {
    iems_pf_safety_action_t action;
    bool fault, backoff, hold;
    double q_cmd_next;
    uint32_t noresp_count;
} iems_pf_safety_decision_t;

iems_pf_safety_decision_t iems_pf_safety_step(iems_pf_safety_state_t *safety,
                                              const iems_pf_safety_cfg_t *cfg,
                                              const iems_pf_safety_sample_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_SAFETY_LOOP_H */
