/**
 * @file iems_pf_core.h
 * @brief P5-03c: pure per-tick PF composition of the decision state machine,
 * the RUNNING cycle and the FAULT ramp (v3 strategy_pf_ctrl.c:582-930).
 *
 * Data shape: the caller owns one iems_pf_core_state_t (the decision state
 * plus the RUNNING cycle state), one iems_pf_core_cfg_t (both configs), the
 * unit array, an equally long caller-owned out array and one input sample per
 * control tick. iems_pf_core_step evaluates the state machine, then dispatches
 * on the resulting state:
 *
 *   DISABLED  pass through: 0 target, INACTIVE, nothing committed or
 *             dispatched; the carried model command is cleared
 *   STANDBY   hold the delivered model command cycle.q_cmd_model (q_last_cmd
 *             is only the delivery estimate); every non-low-P tick also feeds
 *             in->q_kvar to iems_pf_settle_track() and, once gain_id_ready,
 *             to iems_pf_gain_update() with the carried model/pair samples
 *             (v3 :660-661). That update neither refreshes the pair nor
 *             q_load_estimate; the first RUNNING tick still owns the pair
 *             refresh. A LOW_POWER tick skips both and ramps down by half
 *             instead; INACTIVE
 *   FAULT     iems_pf_fault_step() then dispatch: ramps toward zero, then
 *             recovers to STANDBY or falls to DISABLED
 *   RUNNING   iems_pf_cycle_step(); the cycle verdict decides dispatch, hold,
 *             wait, exit to STANDBY or FAULT. A cycle STANDBY exit with
 *             standby_overshoot arms the 5 s backoff: status STANDBY, reason
 *             OVERSHOOT_STANDBY, timer 0 and standby_settle_ms = now_ms + 1
 *             (saturated). The gate convergence exit clears both timers.
 *
 * It performs no IO, reads no clock, keeps no mutable globals and allocates
 * nothing, so the same state/cfg/input always produce the same decision. The
 * caller only carries the returned state and dispatches in->out_units.
 *
 * Composition rules the caller can rely on (v3 line anchors):
 *
 * - The cycle gate owns the RUNNING exit. decision reports RUNNING -> STANDBY
 *   whenever |q*sigma| <= qt and the tick is not over-compensated, while v3
 *   :729-746 also requires a settled output, a landing inside the band and not
 *   over-compensated. A RUNNING tick whose decision says
 *   STANDBY/IEMS_PF_REASON_IN_BAND therefore keeps the effective state RUNNING
 *   and is handed to the cycle, with the decision state written back as RUNNING
 *   so the next tick does not re-enter. An in-band over-compensated tick now
 *   reports RUNNING/OVER_COMPENSATED from the decision, so it skips that
 *   override and goes to the cycle as RUNNING. Every other decision exit from a
 *   non-FAULT carried state (DISABLED, NO_OUTPUT, LOW_POWER, METER_OFFLINE,
 *   FAULT) is used as-is; a carried FAULT state is sticky (next bullet).
 * - Entering RUNNING (input decision state != RUNNING, effective state
 *   RUNNING) calls iems_pf_cycle_on_enter() exactly once with q_pcc =
 *   in->q_kvar and q_last_cmd = cycle.q_last_cmd (v3 pf_enter_running :582).
 * - FAULT is sticky. A tick whose input decision state is FAULT runs
 *   iems_pf_fault_step() regardless of what the decision returned that tick,
 *   including FAULT_RECOVERED; the decision state is written back as FAULT.
 *   Only the fault step's zero branch may leave FAULT (RECOVERED -> STANDBY,
 *   DISABLED, or STAY -> FAULT), so the delivered command always ramps to zero
 *   before a recovery (v3 :897-930). The ramp branch (|q_cmd_model| > 0.5)
 *   dispatches the halved command through iems_pf_dispatch_plan(); a dispatch
 *   failure keeps the old feedback and stays FAULT. The zero branch commits
 *   q_cmd_model = q_last_cmd = 0 before it reports RECOVERED, DISABLED or
 *   STAY. enabled = decision cfg en_pf_ctrl == 1, meter_ok = in->meter_online,
 *   pcs_ok = in->pcs_online.
 * - Entering FAULT from another state does not ramp on that tick: status is
 *   FAULT, q_target is the held model command (not 0), committed false and
 *   out_count 0, and fault_step is not called. v3 detects the fault and
 *   breaks out of the state switch; the next tick (input state FAULT) runs
 *   the ramp.
 * - STANDBY publishes cycle.q_cmd_model, the model command the PCS was told
 *   to deliver; cycle.q_last_cmd is the equivalent-compensation estimate and
 *   is telemetry only, never the station command. Each advancing tick samples
 *   the settle tracker exactly once: the effective-STANDBY branch or the
 *   RUNNING cycle, never both; a LOW_POWER tick samples zero times. On
 *   IEMS_PF_REASON_LOW_POWER it runs the safe ramp instead (v3 :611-627):
 *   when |q_cmd_model| > 0.5 it dispatches iems_pf_apply_factor(q_cmd_model,
 *   0.5) through iems_pf_dispatch_plan(), commits on success with out_count =
 *   count and target = the dispatched model command, and keeps the old
 *   feedback (publishing its model command) on a delivery failure; at
 *   |q_cmd_model| <= 0.5 it commits zero without a dispatch. DISABLED never
 *   dispatches; it clears cycle.q_cmd_model and cycle.q_last_cmd.
 * - BAD_CONFIG restores the entire input state byte for byte (decision and
 *   cycle, including decision.standby_settle_ms), returns zero q values,
 *   committed false, out_count 0 and verdict IEMS_PF_CYCLE_BAD_CONFIG.
 *
 * Validation (ticket rule 2): NULL st/cfg/in, in->now_s == 0 and any
 * non-finite p_kw/q_kvar/pf/q_avail_kvar are BAD_CONFIG up front. The unit
 * array (units/out non-NULL, 1 <= count <= IEMS_PF_ALLOC_MAX_UNITS) is
 * required when the tick may dispatch: RUNNING, FAULT with an input state
 * already FAULT (the ramp), or a LOW_POWER STANDBY tick with
 * |q_cmd_model| > 0.5 (the safe ramp). The FAULT entry tick and the low-P
 * zero commit need no unit array. That check runs after the decision state is
 * known.
 *
 * Output: status is the next decision state (the input state on BAD_CONFIG);
 * reason is the decision reason, except OVERSHOOT_STANDBY on the cycle's
 * overshoot exit; verdict is the cycle verdict on a RUNNING tick (including
 * the cycle STANDBY exit), INACTIVE otherwise. committed means this tick wrote
 * cycle.q_cmd_model/q_last_cmd. q_target_kvar is the app-facing Q and is
 * always the model command cycle.q_cmd_model: the dispatched alloc actual on
 * a RUNNING, FAULT or low-P ramp dispatch, the held model command on a
 * STANDBY hold, a RUNNING HOLD/WAIT/NO_DISPATCH, a failed ramp or the FAULT
 * entry tick, 0 on a zero commit or DISABLED. q_last_cmd is the delivery
 * estimate / telemetry and must not be published as the station command.
 * out_count is in->unit_count exactly on a dispatch tick and 0 everywhere
 * else.
 */

#ifndef IEMS_PF_CORE_H
#define IEMS_PF_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_pf_cycle.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_pf_state_t decision;
    iems_pf_cycle_state_t cycle;
} iems_pf_core_state_t;

typedef struct {
    iems_pf_cfg_t decision;
    iems_pf_cycle_cfg_t cycle;
} iems_pf_core_cfg_t;

typedef struct {
    uint64_t now_ms;
    uint64_t now_s;
    double p_kw;
    double q_kvar;
    double pf;
    bool meter_online;
    bool pcs_online;
    double q_avail_kvar;
    const iems_pf_alloc_unit_t *units; /* unit_count entries, caller-owned */
    size_t unit_count;
    iems_pf_alloc_out_t *out_units; /* unit_count entries, caller-owned */
} iems_pf_core_input_t;

typedef struct {
    iems_pf_status_t status; /* next decision state */
    iems_pf_reason_t reason;
    iems_pf_cycle_verdict_t verdict; /* INACTIVE for non-RUNNING */
    double q_target_kvar;
    double q_cmd_model;
    double q_last_cmd;
    bool committed;
    size_t out_count; /* 0 when no dispatch */
    iems_pf_core_state_t next_state;
} iems_pf_core_decision_t;

/* One control tick; see the rules above. NULL st/cfg/in returns BAD_CONFIG
 * with a zero decision. */
iems_pf_core_decision_t iems_pf_core_step(iems_pf_core_state_t *st, const iems_pf_core_cfg_t *cfg,
                                          const iems_pf_core_input_t *in);

/* Target-change reset (v3 strategy_pf_ctrl.c:967-990): clears the carried
 * command trio q_cmd_model/q_last_cmd/q_cmd_model_prev, the gain pair sample
 * q_pcc_prev_eval, the overshoot state, both gate timers, gain_id_ready,
 * skip_overshoot and the decision timers (timer and standby_settle_ms, so a
 * re-decided target never inherits the 5 s backoff). Keeps the identified
 * gain (plant_gain_id/gain_ever_id), the settle tracker, q_load_estimate, the
 * decision state/q_last and the safety state. The caller publishes 0 on that
 * tick. NULL st is a no-op. */
void iems_pf_core_reset_command(iems_pf_core_state_t *st);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_CORE_H */
