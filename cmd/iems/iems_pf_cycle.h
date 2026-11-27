/**
 * @file iems_pf_cycle.h
 * @brief P5-03c: one pure PF RUNNING cycle composed from the migrated pure
 * modules (v3 src/ems/strategy/strategy_pf_ctrl.c:726-890).
 *
 * Data shape: the caller owns one iems_pf_cycle_state_t across RUNNING cycles,
 * one iems_pf_cycle_cfg_t, the unit array, an equally long caller-owned out
 * array and one input sample per control cycle. iems_pf_cycle_step calls the
 * pure sub-modules in the v3 order and returns this cycle's verdict plus the
 * state to carry. It performs no IO, reads no clock, keeps no mutable globals
 * and allocates nothing, so the same state/cfg/input always produce the same
 * decision. The decision state machine, reactive_mode/low-P, meter health,
 * FAULT recovery and the two-pass failed-unit redistribution stay with the
 * caller (audit pitfalls 2-6, 12, 15).
 *
 * Per-tick order (v3 line anchors; see
 * /home/edge/migration/pf-composition-audit-2026-11-28.md section 2):
 *
 *   a. NULL st/cfg/in                                   -> BAD_CONFIG
 *   b. running == false                                 -> INACTIVE, no
 *      sub-module call, units/out may be NULL, state unchanged
 *   c. unit_count outside 1..64, units/out NULL, now_s == 0 or a non-finite
 *      input numeric                                   -> BAD_CONFIG
 *   d. target  = iems_pf_target_calculate() on cfg.safety.pf_target and the
 *      input P/Q; in_band = |q_kvar * sigma| <= qt
 *   e. settle_track(q_pcc)
 *   f. gate    = iems_pf_gate_step() with in_band, over_compensated, settled,
 *      predicted landing inside the band. The gate owns hold: TO_STANDBY
 *      refreshes q_load_estimate = q_pcc + q_last_cmd (v3 :734) and returns;
 *      HOLD, WAIT_SETTLE and BAD_CONFIG also return here.
 *   g. q_load_estimate = q_pcc + q_last_cmd (old feedback, v3 :766-768)
 *   h. gain update only when gain_id_ready (v3 :551,771); id_updated
 *   i. safety  = iems_pf_safety_step() with last_dispatch_s = 0 and
 *      hold_s = cfg->gate.hold_s, so the gate's window is the single hold
 *      source (v3 :749-752,774-802). FAULT returns before the pair refresh,
 *      exactly like v3's break at :788.
 *   j. pair refresh when id_updated or |q_cmd_model - q_cmd_model_prev| <=
 *      STEP_MIN_Q; then gain_id_ready = true unconditionally (v3 :798-802)
 *   k. BACKOFF (safety action): q_cmd = safety.q_cmd_next; refresh the
 *      overshoot prev with skip = true (v3 :809); dispatch. A dispatch
 *      failure is NO_DISPATCH, never FAULT, and commits nothing.
 *   l. NORMAL: command_plan with q_cmd_model as the prev anchor and the
 *      safety no-response count; invalid -> BAD_CONFIG. Then overshoot_step
 *      with the caller-owned skip flag; standby -> STANDBY with
 *      standby_overshoot = true, both gate timers cleared and no dispatch.
 *   m. dispatch_plan. alloc_status BAD_CONFIG -> BAD_CONFIG. dispatch_ok == 0
 *      (NO_CAPACITY / NO_DISPATCH) -> FAULT with the old feedback kept. On
 *      success commit q_cmd_model = alloc actual (not the command plan
 *      output), q_last_cmd = dispatch q_last, gate.hold_since_s = now_s and
 *      skip_overshoot = false.
 *
 * Failure and commit rules (audit pitfalls 9-11, 13, 18):
 *
 *   - Only DISPATCH and a successful BACKOFF set committed and write
 *     q_cmd_model/q_last_cmd; every other path keeps the old feedback even
 *     when gain/pair/safety sub-state advanced (FAULT ramp-down depends on
 *     the last delivered command).
 *   - BAD_CONFIG leaves every state field byte-for-byte as the caller passed
 *     it, and returns a zero target/alloc.
 *   - skip_overshoot is set only by on_enter, cleared only by a normal
 *     successful dispatch (v3 :588,:880), so a backoff keeps suppressing the
 *     overshoot count.
 *
 * Not here: decision state transitions, the exit q_last hold, IO, per-unit
 * dispatch, the second allocation pass, and the signed max_dispatch_pct
 * telemetry residual (audit pitfalls 15, 19, 20).
 */

#ifndef IEMS_PF_CYCLE_H
#define IEMS_PF_CYCLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_pf_alloc.h"
#include "iems_pf_command.h"
#include "iems_pf_decision.h"
#include "iems_pf_dispatch.h"
#include "iems_pf_gain.h"
#include "iems_pf_gate.h"
#include "iems_pf_overshoot.h"
#include "iems_pf_safety.h"
#include "iems_pf_safety_loop.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_pf_gain_state_t gain;
    iems_pf_safety_state_t safety;
    iems_pf_overshoot_state_t overshoot;
    iems_pf_gate_state_t gate;
    double q_cmd_model;      /* delivered alloc actual (dispatch q_cmd_model) */
    double q_last_cmd;       /* delivered equivalent compensation (dispatch q_last_cmd) */
    double q_cmd_model_prev; /* pair sample for the gain identification */
    double q_pcc_prev_eval;  /* pair sample for the gain identification */
    double q_load_estimate;
    bool gain_id_ready;  /* false until the first pair refresh (v3 :802) */
    bool skip_overshoot; /* true after on_enter, false after a normal dispatch */
} iems_pf_cycle_state_t;

typedef struct {
    iems_pf_safety_cfg_t safety;   /* pf target/deadband, backoff factor; hold_s is
                                    * overridden from gate.hold_s at step i */
    iems_pf_command_cfg_t command; /* ramp ratio, feedback derate */
    iems_pf_gate_cfg_t gate;       /* hold window (single hold source), settle cap */
} iems_pf_cycle_cfg_t;

typedef struct {
    bool running;
    uint64_t now_s; /* caller clock, >= 1; all intervals are seconds */
    double p_kw;
    double q_kvar;
    double pf;
    double q_pcc;
    double q_avail_kvar;
    const iems_pf_alloc_unit_t *units; /* unit_count entries, caller-owned */
    size_t unit_count;                 /* 1..IEMS_PF_ALLOC_MAX_UNITS when running */
    iems_pf_alloc_out_t *out_units;    /* unit_count entries, caller-owned */
} iems_pf_cycle_input_t;

typedef enum {
    IEMS_PF_CYCLE_INACTIVE = 0,
    IEMS_PF_CYCLE_HOLD,
    IEMS_PF_CYCLE_WAIT,
    IEMS_PF_CYCLE_STANDBY,
    IEMS_PF_CYCLE_FAULT,
    IEMS_PF_CYCLE_BACKOFF,
    IEMS_PF_CYCLE_DISPATCH,
    IEMS_PF_CYCLE_NO_DISPATCH,
    IEMS_PF_CYCLE_BAD_CONFIG
} iems_pf_cycle_verdict_t;

typedef struct {
    iems_pf_cycle_verdict_t verdict;
    iems_pf_target_t target; /* helper output; zero on INACTIVE/BAD_CONFIG */
    iems_pf_alloc_status_t alloc_status;
    double q_cmd_model; /* committed this tick, else the input state value */
    double q_last_cmd;  /* committed this tick, else the input state value */
    iems_pf_safety_action_t safety_action;
    bool committed; /* q_cmd_model/q_last_cmd were updated this tick */
    /* True only on the overshoot exit (second sign flip); the gate's normal
     * convergence exit leaves it false. The core turns it into the 5 s
     * standby backoff; the verdict itself stays STANDBY. */
    bool standby_overshoot;
    iems_pf_cycle_state_t next_state;
} iems_pf_cycle_decision_t;

/* STANDBY -> RUNNING reset (v3 pf_enter_running, :582-600): skip_overshoot =
 * true, overshoot count/prev = 0, both gate timers = 0, q_load_estimate =
 * q_pcc + q_last_cmd. Gain and safety state are kept. NULL st is a no-op. */
void iems_pf_cycle_on_enter(iems_pf_cycle_state_t *st, double q_pcc, double q_last_cmd);

/* One RUNNING tick; see the order and failure rules above. NULL st/cfg/in
 * returns BAD_CONFIG with a zero decision. */
iems_pf_cycle_decision_t iems_pf_cycle_step(iems_pf_cycle_state_t *st,
                                            const iems_pf_cycle_cfg_t *cfg,
                                            const iems_pf_cycle_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_CYCLE_H */
