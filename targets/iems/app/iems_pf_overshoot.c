/**
 * @file iems_pf_overshoot.c
 * @brief P5-03c: pure PF overshoot counter and standby verdict.
 */

#include "iems_pf_overshoot.h"

#include <math.h>

/* v3 strategy_pf_ctrl.c:861-876. The magnitude gate is strict: a previous
 * |q_need| of exactly PF_STEP_MIN_Q (0.5, v3 :863) does not count. */
iems_pf_overshoot_result_t iems_pf_overshoot_step(iems_pf_overshoot_state_t *state,
                                                  double q_target, double q_pcc, bool skip) {
    iems_pf_overshoot_result_t r = {
        .standby = false,
        .cross_count = state ? state->cross_count : 0,
        .q_need = 0.0,
        .counted = false,
    };
    if (!state || !isfinite(q_target) || !isfinite(q_pcc)) return r;

    double q_need = q_pcc - q_target;
    r.q_need = q_need;
    if (!skip && q_need * state->q_need_prev < 0.0 && fabs(state->q_need_prev) > 0.5) {
        state->cross_count++;
        r.counted = true;
        if (state->cross_count >= 2) {
            state->cross_count = 0;
            r.standby = true;
        }
    }
    state->q_need_prev = q_need;
    r.cross_count = state->cross_count;
    return r;
}
