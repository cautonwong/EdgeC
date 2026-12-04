/**
 * @file iems_pf_overshoot.h
 * @brief P5-03c: pure PF overshoot counter and standby verdict (v3
 * strategy_pf_ctrl.c:588-590,809,861-876,880).
 *
 * Data shape: the caller owns one iems_pf_overshoot_state_t across RUNNING
 * cycles. Each cycle it passes the reference target and the PCC reactive
 * reading; the result carries this cycle's verdict and the count after the
 * step. q_need = q_pcc - q_target. The module performs no IO, reads no clock,
 * allocates nothing, and writes only cross_count and q_need_prev, so the same
 * state and input always produce the same result.
 *
 * One step (v3 :861-876):
 *
 *   q_need  = q_pcc - q_target
 *   counted = !skip && q_need * prev < 0 && |prev| > 0.5
 *   counted -> count++ ; count >= 2 -> count = 0 and standby = true
 *   prev = q_need   always, including skip and non-counted ticks (v3 :809/:876)
 *
 * Strict boundaries: q_need == 0 is not a sign flip (the product is 0, not
 * < 0), and |prev| == 0.5 does not count (strict > PF_STEP_MIN_Q, v3 :863).
 * skip only suppresses counting and never blocks the prev refresh, so the
 * first counted tick compares against the last tick of any kind.
 *
 * Zero state {0, 0.0} means no count and prev 0 (v3 :589-590). standby is
 * true only on the step that takes the count from 1 to 2; the count is
 * reset in that same step. The caller owns the skip lifecycle (set on entry
 * to RUNNING, cleared after the first successful dispatch, v3 :588/:880) and
 * performs the RUNNING -> STANDBY transition this module only reports.
 *
 * A NULL state or a non-finite q_target/q_pcc leaves the state untouched and
 * returns {false, state ? state->cross_count : 0, 0, false}.
 */

#ifndef IEMS_PF_OVERSHOOT_H
#define IEMS_PF_OVERSHOOT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t cross_count;
    double q_need_prev;
} iems_pf_overshoot_state_t;

typedef struct {
    bool standby;
    uint32_t cross_count;
    double q_need;
    bool counted;
} iems_pf_overshoot_result_t;

/* Advance the overshoot counter by one RUNNING cycle. `state` is NULL or
 * non-finite input: unchanged, no count. See the rules above. */
iems_pf_overshoot_result_t iems_pf_overshoot_step(iems_pf_overshoot_state_t *state,
                                                  double q_target, double q_pcc, bool skip);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_OVERSHOOT_H */
