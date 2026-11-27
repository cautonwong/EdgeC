/**
 * @file iems_ev_phase.c
 * @brief P5-03c: pure EV charging-pile INACTIVE<->ACTIVE phase composer.
 */

#include "iems_ev_phase.h"

#include <stddef.h>

iems_ev_phase_decision_t iems_ev_phase_evaluate(const iems_ev_phase_cfg_t *cfg,
                                                const iems_ev_phase_state_t *state,
                                                const iems_ev_phase_input_t *in) {
    (void)cfg;
    (void)in;
    iems_ev_phase_decision_t decision = {0};
    if (state != NULL) {
        decision.phase = state->phase;
        decision.next_state = *state;
    }
    return decision;
}
