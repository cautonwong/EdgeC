/**
 * @file iems_pf_core.c
 * @brief P5-03c: pure per-tick PF composition (RED stub).
 */

#include "iems_pf_core.h"

iems_pf_core_decision_t iems_pf_core_step(iems_pf_core_state_t *st,
                                          const iems_pf_core_cfg_t *cfg,
                                          const iems_pf_core_input_t *in) {
    (void)cfg;
    (void)in;
    iems_pf_core_decision_t d = {0};
    d.verdict = IEMS_PF_CYCLE_BAD_CONFIG;
    if (st) d.next_state = *st;
    return d;
}
