/**
 * @file iems_pf_cycle.c
 * @brief P5-03c: one pure PF RUNNING cycle composed from the migrated modules.
 */

#include "iems_pf_cycle.h"

/* Red-first stub: the contract is in the header; the composition follows. */
void iems_pf_cycle_on_enter(iems_pf_cycle_state_t *st, double q_pcc, double q_last_cmd) {
    (void)st;
    (void)q_pcc;
    (void)q_last_cmd;
}

iems_pf_cycle_decision_t iems_pf_cycle_step(iems_pf_cycle_state_t *st,
                                            const iems_pf_cycle_cfg_t *cfg,
                                            const iems_pf_cycle_input_t *in) {
    (void)st;
    (void)cfg;
    (void)in;
    iems_pf_cycle_decision_t d = {0};
    d.verdict = IEMS_PF_CYCLE_BAD_CONFIG;
    return d;
}
