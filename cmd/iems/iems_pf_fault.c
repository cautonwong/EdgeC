/**
 * @file iems_pf_fault.c
 * @brief P5-03c: pure PF FAULT safety-ramp/recovery step.
 */

#include "iems_pf_fault.h"

#include <math.h>

#include "iems_pf_safety.h"

iems_pf_fault_decision_t iems_pf_fault_step(const iems_pf_fault_input_t *in) {
    if (!in || !isfinite(in->q_cmd_model)) {
        return (iems_pf_fault_decision_t){IEMS_PF_FAULT_BAD_CONFIG, 0.0, false, false};
    }

    if (fabs(in->q_cmd_model) > IEMS_PF_MIN_ABS_Q) {
        return (iems_pf_fault_decision_t){
            IEMS_PF_FAULT_STAY,
            iems_pf_apply_factor(in->q_cmd_model, IEMS_PF_RAMP_DOWN),
            true,
            false,
        };
    }

    iems_pf_fault_status_t status = IEMS_PF_FAULT_STAY;
    if (!in->enabled) {
        status = IEMS_PF_FAULT_DISABLED;
    } else if (in->meter_ok && in->pcs_ok) {
        status = IEMS_PF_FAULT_RECOVERED;
    }
    return (iems_pf_fault_decision_t){status, 0.0, false, true};
}
