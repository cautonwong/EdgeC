/**
 * @file iems_pf_fault.c
 * @brief P5-03c: pure PF FAULT safety-ramp/recovery step.
 */

#include "iems_pf_fault.h"

iems_pf_fault_decision_t iems_pf_fault_step(const iems_pf_fault_input_t *in) {
    (void)in;
    return (iems_pf_fault_decision_t){IEMS_PF_FAULT_STAY, 0.0, false, false};
}
