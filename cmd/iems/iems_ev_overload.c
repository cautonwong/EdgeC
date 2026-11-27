/**
 * @file iems_ev_overload.c
 * @brief P5-03c: pure EV charging-pile overload latch and recovery.
 */

#include "iems_ev_overload.h"

/* Red-first stub: the tests must fail until the state machine lands. */
iems_ev_overload_decision_t iems_ev_overload_evaluate(const iems_ev_overload_cfg_t *cfg,
                                                      const iems_ev_overload_state_t *state,
                                                      const iems_ev_overload_input_t *in) {
    (void)cfg;
    (void)in;
    iems_ev_overload_decision_t decision = {0};
    if (state) {
        decision.next_state = *state;
    }
    decision.latched = decision.next_state.latched;
    return decision;
}
