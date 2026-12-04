/**
 * @file iems_pf_safety.h
 * @brief P5-03c: pure PF safety helpers for over-compensation, plant
 * no-response, pair refresh, command backoff and dispatch hold timing
 * (v3 strategy_pf_ctrl.c:218-222,448-462,749-752,774-817).
 *
 * Data shape: the caller owns one iems_pf_safety_state_t and injects the
 * command/meter samples of each control cycle. The module performs no IO,
 * reads no clock, keeps no mutable globals and allocates nothing, so the same
 * state and inputs always produce the same result. The caller owns the
 * monotonic clock; hold timing is in seconds.
 *
 * Over-compensation (v3 strategy_pf_ctrl.c:218-222): a non-finite input is
 * false; otherwise |pf| > |pf_target| + pf_deadband, strictly. The exact
 * boundary |pf| == |pf_target| + pf_deadband is not over-compensated.
 *
 * No-response counter (v3 :774-792), with dm = |q_cmd_model -
 * q_cmd_model_prev| and dq = |q_pcc - q_pcc_prev|:
 *
 *   dm > 0.50 and dq < 0.50 * dm * 0.30  -> count++
 *       count >= 5                       -> count = 0, fault = true
 *   else id_updated or dm <= 0.50        -> count = 0
 *   else                                 -> count unchanged
 *
 * The first branch wins: a no-response tick counts even when id_updated is
 * true. A fault is reported exactly on the fifth consecutive no-response
 * tick and leaves the stored count 0, so the stored count stays in [0, 4].
 * A NULL state or any non-finite numeric input leaves the state unchanged and
 * reports {false, current count} (0 for a NULL state).
 *
 * Pair refresh (v3 :798-802): id_updated or |dm| <= 0.50 keeps a small
 * deviation paired so identification cannot deadlock. A non-finite input is
 * false.
 *
 * Apply factor (v3 :805-817 soft backoff, :448-462 safe ramp-down):
 * r = q_cmd * factor; a non-finite input or product, or |r| < 0.50, yields
 * 0.0; otherwise r. The 0.50 cutoff lives only here.
 *
 * Dispatch hold (v3 :749-752): hold_s == 0, timer_s == 0 or a clock rollback
 * (now_s < timer_s) is false; otherwise (now_s - timer_s) < hold_s. A timer
 * equal to now is active; a difference equal to hold_s is not.
 */

#ifndef IEMS_PF_SAFETY_H
#define IEMS_PF_SAFETY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Single source of the PF safety constants (v3 strategy_pf_ctrl.c:218,
 * 448-462, 774-817). */
#define IEMS_PF_STEP_MIN_Q 0.50
#define IEMS_PF_NORESP_MAX 5
#define IEMS_PF_NORESP_DQ_RATIO 0.3
#define IEMS_PF_BACKOFF 0.75
#define IEMS_PF_RAMP_DOWN 0.5
#define IEMS_PF_MIN_ABS_Q 0.5

typedef struct {
    uint32_t noresp_count; /* caller-owned; 0..4 between faults */
} iems_pf_safety_state_t;

typedef struct {
    bool fault;
    uint32_t count;
} iems_pf_noresp_result_t;

bool iems_pf_over_compensated(double pf, double pf_target, double pf_deadband);

iems_pf_noresp_result_t iems_pf_noresp_step(iems_pf_safety_state_t *st, double q_cmd_model,
                                            double q_cmd_model_prev, double q_pcc,
                                            double q_pcc_prev, bool id_updated);

bool iems_pf_pair_should_update(bool id_updated, double q_cmd_model, double q_cmd_model_prev);

double iems_pf_apply_factor(double q_cmd, double factor);

bool iems_pf_dispatch_hold_active(uint64_t now_s, uint64_t timer_s, uint32_t hold_s);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_SAFETY_H */
