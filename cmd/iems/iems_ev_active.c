/**
 * @file iems_ev_active.c
 * @brief P5-03c: pure EV charging-pile ACTIVE/STABLE adjust state machine.
 */

#include "iems_ev_active.h"

/* Red-phase stub: the contract header is final, the state machine is not. */
iems_ev_active_decision_t iems_ev_active_evaluate(const iems_ev_active_cfg_t *cfg,
                                                  const iems_ev_active_state_t *state,
                                                  const iems_ev_active_input_t *in) {
    (void)cfg;
    (void)state;
    (void)in;
    iems_ev_active_decision_t decision = {0};
    return decision;
}
