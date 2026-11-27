/**
 * @file iems_ev_capacity.c
 * @brief P5-03c: pure EV capacity cap and overload latch (stub for red tests).
 */

#include "iems_ev_capacity.h"

iems_ev_capacity_decision_t iems_ev_capacity_evaluate(const iems_ev_capacity_cfg_t *cfg,
                                                      const iems_ev_capacity_state_t *state,
                                                      const iems_ev_capacity_input_t *in) {
    (void)cfg;
    (void)in;
    iems_ev_capacity_decision_t decision = {0};
    decision.next_state = state ? *state : (iems_ev_capacity_state_t){false, 0u};
    decision.overload = decision.next_state.overload;
    decision.reason = IEMS_EV_CAP_OK;
    return decision;
}
