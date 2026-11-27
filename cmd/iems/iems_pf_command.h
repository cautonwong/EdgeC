/**
 * @file iems_pf_command.h
 * @brief P5-03c: pure PF command math for one control cycle
 * (v3 strategy_pf_ctrl.c:167-204 gain_eff, :819-880 ff/PID/derate/clip/ramp/freeze).
 *
 * Data shape: the caller owns the gain state (read-only here) and injects one
 * complete iems_pf_command_input_t per control cycle. The module performs no
 * IO, reads no clock, keeps no mutable globals and allocates nothing, so the
 * same cfg/gain/input always produce the same result.
 *
 * gain_eff (v3 pf_calculate_target :198-204):
 *
 *   theta_target = acos(clip(|pf_target|, 0.01, 1.0))
 *   theta_cur    = acos(clip(|pf|, 0.01, 1.0))
 *   ratio        = theta_target > 0.01 ? theta_cur / theta_target : 1.0
 *   gain_eff     = clip(1.5 * sqrt(ratio), 0.3, 1.0); non-finite input -> 0.3
 *
 * Command (v3 :819-880), in this order:
 *
 *   g_use    = iems_pf_gain_effective(gain); gain NULL reads as 2.0
 *   ff       = q_load_estimate - q_target
 *   q_fb     = gain_eff * (q_pcc - q_target) * feedback_derate
 *              (v3 PID setpoint=q_pcc, measurement=q_target, so
 *              error = setpoint - measurement = q_pcc - q_target; Kp=gain_eff,
 *              Ki=Kd=0, then PF_FB_DERATE)
 *   m        = (ff + q_fb) / g_use
 *   q_avail_kvar > 0.1:
 *              q_cmd = clip(m, -q_avail, q_avail), clipped = q_cmd != m
 *              ramp_max = q_avail * ramp_ratio
 *              if |q_cmd - prev| > ramp_max: q_cmd = prev + sign(delta)*ramp_max,
 *              ramped = q_cmd != clip result
 *   noresp_count > 0 and |q_cmd| > |prev|: q_cmd = prev, frozen = true
 *
 * Defaults are supplied by the caller: ramp_ratio 0.03, feedback_derate 0.30
 * (v3 PF_RAMP_RATIO, PF_FB_DERATE). A NULL cfg or input, any non-finite
 * number, ramp_ratio outside (0, 1] or feedback_derate outside [0, 1] yields
 * {valid=false, q_cmd=0, flags false}.
 *
 * Not in this slice: PID integral/derivative (v3 Ki=Kd=0), per-PCS allocation,
 * the overshoot state machine and every IO.
 */

#ifndef IEMS_PF_COMMAND_H
#define IEMS_PF_COMMAND_H

#include <stdbool.h>
#include <stdint.h>

#include "iems_pf_gain.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Single source of the PF command constants (v3 strategy_pf_ctrl.c:39-40). */
#define IEMS_PF_COMMAND_RAMP_RATIO_DEFAULT 0.03
#define IEMS_PF_COMMAND_FB_DERATE_DEFAULT 0.30
#define IEMS_PF_COMMAND_GAIN_EFF_MIN 0.30
#define IEMS_PF_COMMAND_GAIN_EFF_MAX 1.00
#define IEMS_PF_COMMAND_Q_AVAIL_GATE 0.10

typedef struct {
    double ramp_ratio;      /* default 0.03; valid in (0, 1] */
    double feedback_derate; /* default 0.30; valid in [0, 1] */
} iems_pf_command_cfg_t;

typedef struct {
    double q_load_estimate;
    double q_target;
    double q_pcc;
    double pf_pcc;
    double pf_target;
    double q_cmd_model_prev;
    double q_avail_kvar;
    uint32_t noresp_count;
} iems_pf_command_input_t;

typedef struct {
    bool valid;
    double q_cmd;
    double gain_eff;
    bool clipped;
    bool ramped;
    bool frozen;
} iems_pf_command_t;

/* v3 adaptive gain; see the formula above. */
double iems_pf_gain_eff(double pf, double pf_target);

/* One control-cycle command plan; see the formula and order above. */
iems_pf_command_t iems_pf_command_plan(const iems_pf_command_cfg_t *cfg,
                                       const iems_pf_gain_state_t *gain,
                                       const iems_pf_command_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_COMMAND_H */
