/**
 * @file iems_pf_overshoot.c
 * @brief P5-03c: pure PF overshoot counter and standby verdict.
 */

#include "iems_pf_overshoot.h"

/* Stub for the red-first commit: no counting, no prev refresh. */
iems_pf_overshoot_result_t iems_pf_overshoot_step(iems_pf_overshoot_state_t *state,
                                                  double q_target, double q_pcc, bool skip) {
    (void)q_target;
    (void)q_pcc;
    (void)skip;
    return (iems_pf_overshoot_result_t){
        .standby = false,
        .cross_count = state ? state->cross_count : 0,
        .q_need = 0.0,
        .counted = false,
    };
}
