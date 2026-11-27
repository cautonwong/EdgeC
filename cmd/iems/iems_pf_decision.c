/**
 * @file iems_pf_decision.c
 * @brief P2-03b: pure PCC power-factor decision module (stub for the red tests).
 */

#include "iems_pf_decision.h"

iems_pf_state_t iems_pf_state_init(void) {
    iems_pf_state_t state = {0};
    state.state = IEMS_PF_STATE_DISABLED;
    return state;
}

iems_pf_decision_t iems_pf_evaluate(const iems_pf_cfg_t *cfg, const iems_pf_state_t *state,
                                    const iems_pf_input_t *in) {
    (void)cfg;
    (void)in;
    iems_pf_decision_t decision = {0};
    decision.next_state = state ? *state : iems_pf_state_init();
    decision.state = decision.next_state.state;
    decision.reason = IEMS_PF_REASON_NONE;
    return decision;
}
