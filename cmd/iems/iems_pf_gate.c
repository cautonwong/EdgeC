/**
 * @file iems_pf_gate.c
 * @brief P5-03c: pure PF RUNNING gate module (stub until the green commit).
 */

#include "iems_pf_gate.h"

iems_pf_gate_decision_t iems_pf_gate_step(const iems_pf_gate_cfg_t *cfg,
                                          const iems_pf_gate_state_t *state,
                                          const iems_pf_gate_input_t *in) {
    (void)cfg;
    (void)state;
    (void)in;
    iems_pf_gate_decision_t d = {0};
    d.action = IEMS_PF_GATE_PROCEED;
    return d;
}
