/**
 * @file iems_pf_safety_loop.c
 * @brief P5-03c: pure PF RUNNING safety order composer (red stub).
 */

#include "iems_pf_safety_loop.h"

iems_pf_safety_decision_t iems_pf_safety_step(iems_pf_safety_state_t *safety,
                                              const iems_pf_safety_cfg_t *cfg,
                                              const iems_pf_safety_sample_t *in) {
    (void)safety;
    (void)cfg;
    (void)in;
    return (iems_pf_safety_decision_t){.action = IEMS_PF_SAFETY_BAD_CONFIG};
}
