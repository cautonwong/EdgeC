/**
 * @file iems_pf_safety_loop.c
 * @brief P5-03c: pure PF RUNNING safety order composer.
 */

#include "iems_pf_safety_loop.h"

#include <math.h>

static bool cfg_valid(const iems_pf_safety_cfg_t *cfg) {
    return cfg && isfinite(cfg->pf_target) && isfinite(cfg->pf_deadband) &&
           isfinite(cfg->backoff_factor) && cfg->backoff_factor > 0.0 &&
           cfg->hold_s <= IEMS_PF_SAFETY_HOLD_MAX_S;
}

static bool sample_valid(const iems_pf_safety_sample_t *in) {
    return in && isfinite(in->pf) && isfinite(in->q_cmd_model) &&
           isfinite(in->q_cmd_model_prev) && isfinite(in->q_pcc) &&
           isfinite(in->q_pcc_prev);
}

iems_pf_safety_decision_t iems_pf_safety_step(iems_pf_safety_state_t *safety,
                                              const iems_pf_safety_cfg_t *cfg,
                                              const iems_pf_safety_sample_t *in) {
    iems_pf_safety_decision_t d = {
        .action = IEMS_PF_SAFETY_BAD_CONFIG,
        .noresp_count = safety ? safety->noresp_count : 0,
    };
    if (!safety || !cfg_valid(cfg) || !sample_valid(in)) return d;

    d.action = IEMS_PF_SAFETY_INACTIVE;
    if (!in->running) return d;

    if (iems_pf_dispatch_hold_active(in->now_s, in->last_dispatch_s, cfg->hold_s)) {
        d.action = IEMS_PF_SAFETY_HOLD;
        d.hold = true;
        d.q_cmd_next = in->q_cmd_model;
        return d;
    }

    iems_pf_noresp_result_t noresp = iems_pf_noresp_step(
        safety, in->q_cmd_model, in->q_cmd_model_prev, in->q_pcc, in->q_pcc_prev,
        in->id_updated);
    d.noresp_count = noresp.count;
    if (noresp.fault) {
        d.action = IEMS_PF_SAFETY_FAULT;
        d.fault = true;
        return d;
    }

    if (iems_pf_over_compensated(in->pf, cfg->pf_target, cfg->pf_deadband) &&
        fabs(in->q_cmd_model) > IEMS_PF_MIN_ABS_Q) {
        d.action = IEMS_PF_SAFETY_BACKOFF;
        d.backoff = true;
        d.q_cmd_next = iems_pf_apply_factor(in->q_cmd_model, cfg->backoff_factor);
        return d;
    }

    d.action = IEMS_PF_SAFETY_NORMAL;
    d.q_cmd_next = in->q_cmd_model;
    return d;
}
