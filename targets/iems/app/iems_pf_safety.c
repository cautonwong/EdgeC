/**
 * @file iems_pf_safety.c
 * @brief P5-03c: pure PF safety module.
 */

#include "iems_pf_safety.h"

#include <math.h>

bool iems_pf_over_compensated(double pf, double pf_target, double pf_deadband) {
    if (!isfinite(pf) || !isfinite(pf_target) || !isfinite(pf_deadband)) return false;
    return fabs(pf) > fabs(pf_target) + pf_deadband;
}

iems_pf_noresp_result_t iems_pf_noresp_step(iems_pf_safety_state_t *st, double q_cmd_model,
                                            double q_cmd_model_prev, double q_pcc,
                                            double q_pcc_prev, bool id_updated) {
    if (!st) return (iems_pf_noresp_result_t){false, 0};
    if (!isfinite(q_cmd_model) || !isfinite(q_cmd_model_prev) || !isfinite(q_pcc) ||
        !isfinite(q_pcc_prev)) {
        return (iems_pf_noresp_result_t){false, st->noresp_count};
    }

    double dm = fabs(q_cmd_model - q_cmd_model_prev);
    double dq = fabs(q_pcc - q_pcc_prev);
    uint32_t count = st->noresp_count;
    bool fault = false;

    if (dm > IEMS_PF_STEP_MIN_Q && dq < IEMS_PF_STEP_MIN_Q * dm * IEMS_PF_NORESP_DQ_RATIO) {
        count++;
        if (count >= IEMS_PF_NORESP_MAX) {
            count = 0;
            fault = true;
        }
    } else if (id_updated || dm <= IEMS_PF_STEP_MIN_Q) {
        count = 0;
    }
    st->noresp_count = count;
    return (iems_pf_noresp_result_t){fault, count};
}

bool iems_pf_pair_should_update(bool id_updated, double q_cmd_model, double q_cmd_model_prev) {
    if (!isfinite(q_cmd_model) || !isfinite(q_cmd_model_prev)) return false;
    return id_updated || fabs(q_cmd_model - q_cmd_model_prev) <= IEMS_PF_STEP_MIN_Q;
}

double iems_pf_apply_factor(double q_cmd, double factor) {
    if (!isfinite(q_cmd) || !isfinite(factor)) return 0.0;
    double r = q_cmd * factor;
    if (!isfinite(r) || fabs(r) < IEMS_PF_MIN_ABS_Q) return 0.0;
    return r;
}

bool iems_pf_dispatch_hold_active(uint64_t now_s, uint64_t timer_s, uint32_t hold_s) {
    if (hold_s == 0 || timer_s == 0 || now_s < timer_s) return false;
    return (now_s - timer_s) < (uint64_t)hold_s;
}
