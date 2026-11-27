/**
 * @file iems_ev_trigger.c
 * @brief P5-03c: pure EV charging-pile INACTIVE trigger (stub for the red commit).
 */

#include "iems_ev_trigger.h"

iems_ev_trigger_decision_t iems_ev_trigger_evaluate(const iems_ev_trigger_cfg_t *cfg,
                                                    const iems_ev_trigger_state_t *state,
                                                    const iems_ev_trigger_input_t *in) {
    (void)cfg;
    (void)state;
    (void)in;
    iems_ev_trigger_decision_t decision = {0};
    decision.status = IEMS_EV_TRIGGER_BAD_CONFIG;
    return decision;
}
