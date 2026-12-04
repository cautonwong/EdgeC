/**
 * @file iems_pf_fault.h
 * @brief P5-03c: pure PF FAULT safety-ramp/recovery step.
 *
 * Data shape: the caller injects the last model command and the three FAULT
 * conditions of one control tick; the function returns the command to dispatch
 * and the state the caller should move to. There is no state inside the
 * module, no IO, no clock, no global and no allocation, so the same input
 * always produces the same decision.
 *
 * Source: v3 strategy_pf_ctrl.c:897-930 (PF_STATE_FAULT) and :448-462
 * (pf_safe_ramp_down).
 *
 * Ramp branch, |q_cmd_model| > 0.50 (v3 :899-902):
 *   q_cmd = iems_pf_apply_factor(q_cmd_model, 0.50), so q_new = q * 0.5 and
 *   |q_new| < 0.50 becomes 0; status STAY, dispatch true, no feedback zeroing.
 *   This branch runs before the enabled/recovery check, exactly as v3's
 *   `break` does, so a disabled controller still ramps down first.
 *
 * Zero branch, |q_cmd_model| <= 0.50 (v3 :904-928):
 *   q_cmd 0, dispatch false, zero_feedback true (the caller must zero
 *   q_cmd_model and q_last_cmd as v3 :904-906 does), then
 *   !enabled -> DISABLED (v3 :908-911);
 *   enabled && meter_ok && pcs_ok -> RECOVERED; the caller moves to STANDBY
 *   and clears the filter (v3 :923-926, filter_initialized = 0);
 *   otherwise STAY (still FAULT).
 *
 * Non-finite q_cmd_model or a NULL input is BAD_CONFIG: q_cmd 0, dispatch
 * false, zero_feedback false.
 */

#ifndef IEMS_PF_FAULT_H
#define IEMS_PF_FAULT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEMS_PF_FAULT_STAY = 0,
    IEMS_PF_FAULT_DISABLED,
    IEMS_PF_FAULT_RECOVERED,
    IEMS_PF_FAULT_BAD_CONFIG
} iems_pf_fault_status_t;

typedef struct {
    double q_cmd_model; /* last model command */
    bool enabled;       /* EnPFCtrl == 1 */
    bool meter_ok;
    bool pcs_ok;
} iems_pf_fault_input_t;

typedef struct {
    iems_pf_fault_status_t status;
    double q_cmd;       /* command to dispatch when dispatch=true */
    bool dispatch;      /* false: PCS holds the previous command */
    bool zero_feedback; /* true when q_cmd_model/q_last must be zeroed */
} iems_pf_fault_decision_t;

iems_pf_fault_decision_t iems_pf_fault_step(const iems_pf_fault_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_FAULT_H */
