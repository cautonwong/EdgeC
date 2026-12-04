/**
 * @file iems_pf_command.c
 * @brief P5-03c: pure PF command math.
 */

#include "iems_pf_command.h"

#include <math.h>

static double clip(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

double iems_pf_gain_eff(double pf, double pf_target) {
    if (!isfinite(pf) || !isfinite(pf_target)) return IEMS_PF_COMMAND_GAIN_EFF_MIN;

    double theta_target = acos(clip(fabs(pf_target), 0.01, 1.0));
    double theta_cur = acos(clip(fabs(pf), 0.01, 1.0));
    double ratio = theta_target > 0.01 ? theta_cur / theta_target : 1.0;
    return clip(1.5 * sqrt(ratio), IEMS_PF_COMMAND_GAIN_EFF_MIN, IEMS_PF_COMMAND_GAIN_EFF_MAX);
}

static bool cfg_valid(const iems_pf_command_cfg_t *cfg) {
    if (!cfg) return false;
    if (!isfinite(cfg->ramp_ratio) || cfg->ramp_ratio <= 0.0 || cfg->ramp_ratio > 1.0) {
        return false;
    }
    if (!isfinite(cfg->feedback_derate) || cfg->feedback_derate < 0.0 ||
        cfg->feedback_derate > 1.0) {
        return false;
    }
    return true;
}

static bool input_finite(const iems_pf_command_input_t *in) {
    return isfinite(in->q_load_estimate) && isfinite(in->q_target) && isfinite(in->q_pcc) &&
           isfinite(in->pf_pcc) && isfinite(in->pf_target) && isfinite(in->q_cmd_model_prev) &&
           isfinite(in->q_avail_kvar);
}

iems_pf_command_t iems_pf_command_plan(const iems_pf_command_cfg_t *cfg,
                                       const iems_pf_gain_state_t *gain,
                                       const iems_pf_command_input_t *in) {
    const iems_pf_command_t invalid = {0};
    if (!cfg_valid(cfg) || !in || !input_finite(in)) return invalid;

    double g_use = iems_pf_gain_effective(gain);
    double gain_eff = iems_pf_gain_eff(in->pf_pcc, in->pf_target);
    double ff = in->q_load_estimate - in->q_target;
    double q_fb = gain_eff * (in->q_pcc - in->q_target) * cfg->feedback_derate;
    double q_cmd = (ff + q_fb) / g_use;

    iems_pf_command_t out = {0};
    out.valid = true;
    out.gain_eff = gain_eff;

    if (in->q_avail_kvar > IEMS_PF_COMMAND_Q_AVAIL_GATE) {
        double clipped_cmd = clip(q_cmd, -in->q_avail_kvar, in->q_avail_kvar);
        out.clipped = clipped_cmd != q_cmd;
        q_cmd = clipped_cmd;

        double ramp_max = in->q_avail_kvar * cfg->ramp_ratio;
        double delta = q_cmd - in->q_cmd_model_prev;
        if (fabs(delta) > ramp_max) {
            double ramp_cmd = in->q_cmd_model_prev + (delta > 0.0 ? ramp_max : -ramp_max);
            out.ramped = ramp_cmd != q_cmd;
            q_cmd = ramp_cmd;
        }
    }
    if (in->noresp_count > 0 && fabs(q_cmd) > fabs(in->q_cmd_model_prev)) {
        q_cmd = in->q_cmd_model_prev;
        out.frozen = true;
    }

    /* Keep the valid => finite invariant for extreme finite inputs. */
    if (!isfinite(q_cmd)) return invalid;

    out.q_cmd = q_cmd;
    return out;
}
