/**
 * @file iems_pf_safety.c
 * @brief P5-03c: pure PF safety module (stub for the red test commit).
 */

#include "iems_pf_safety.h"

bool iems_pf_over_compensated(double pf, double pf_target, double pf_deadband) {
    (void)pf;
    (void)pf_target;
    (void)pf_deadband;
    return false;
}

iems_pf_noresp_result_t iems_pf_noresp_step(iems_pf_safety_state_t *st, double q_cmd_model,
                                            double q_cmd_model_prev, double q_pcc,
                                            double q_pcc_prev, bool id_updated) {
    (void)st;
    (void)q_cmd_model;
    (void)q_cmd_model_prev;
    (void)q_pcc;
    (void)q_pcc_prev;
    (void)id_updated;
    return (iems_pf_noresp_result_t){false, 0};
}

bool iems_pf_pair_should_update(bool id_updated, double q_cmd_model, double q_cmd_model_prev) {
    (void)id_updated;
    (void)q_cmd_model;
    (void)q_cmd_model_prev;
    return false;
}

double iems_pf_apply_factor(double q_cmd, double factor) {
    (void)q_cmd;
    (void)factor;
    return 0.0;
}

bool iems_pf_dispatch_hold_active(uint64_t now_s, uint64_t timer_s, uint32_t hold_s) {
    (void)now_s;
    (void)timer_s;
    (void)hold_s;
    return false;
}
