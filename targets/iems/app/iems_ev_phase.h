/**
 * @file iems_ev_phase.h
 * @brief P5-03c: pure EV charging-pile INACTIVE<->ACTIVE phase composer.
 *
 * Composes the three migrated pure EV modules for one tick of live v3
 * ChargingPilesControl_PilesHandler (src/ems/strategy/strategy_chargingpile.c
 * :610-813, switch :659-812). No adjustment rule lives here: thresholds,
 * clamps, delays, latching and exit detection stay in the submodules, which
 * are their single source of truth. This module owns phase dispatch, the
 * one-tick migration and the state hand-off.
 *
 * Tick order, matching the v3 switch:
 *
 *   INACTIVE -> iems_ev_trigger_evaluate only (v3:661-688).
 *     - BAD_CONFIG: the whole decision is BAD_CONFIG, target 0, next_state
 *       equal to the input state.
 *     - TRIGGERED: next phase is ACTIVE; next_state.active is zeroed except
 *       prev_target_kw = this tick's trigger target (v3:813 writes
 *       prev_target_power at the end of the entry tick); next_state.trigger
 *       receives the trigger state with its embedded active flag cleared,
 *       since the phase is now authoritative. The overload sub-state is not
 *       evaluated and stays as supplied.
 *     - Otherwise: phase stays INACTIVE, target is the trigger target
 *       (min_limit_kw when IDLE, 0 when WAITING), trigger state is written
 *       back.
 *
 *   ACTIVE -> iems_ev_overload_evaluate first, then
 *     iems_ev_active_evaluate with grid_overload = overload.active
 *     (v3:697-807). The overload cfg is built from the input
 *     grid_threshold_kw and the phase cfg's overload enter/recover delays, so
 *     the trigger, overload and active stages share one threshold. The
 *     overload stage samples input.grid_apparent_kw (v3:570 appr_power) while
 *     the trigger and active stages sample input.grid_kw (v3:651 act_power),
 *     matching v3's two different meter fields.
 *     - Either submodule's BAD_CONFIG: the whole decision is BAD_CONFIG,
 *       target 0, next_state equal to the input state. An overload result
 *       from the same tick is discarded, so the tick is all-or-nothing.
 *     - Exit (active.to_inactive): next phase is INACTIVE, target is the
 *       active module's min_limit_kw, and trigger/overload/active are all
 *       zeroed (v3:783-797).
 *     - Otherwise: phase stays ACTIVE and both sub-states are written back.
 *       The trigger sub-state is never evaluated on an ACTIVE tick.
 *
 * Deliberate deviation from v3: the exit tick clears the overload latch with
 * the rest of the sub-state. v3's overload_flag is a function-static that
 * survives the vehicle session (:583-606), so a later vehicle would inherit
 * the previous session's latch. EdgeC drops it on exit to keep sessions
 * independent. v3 also clears the trigger flag on its exit arm (:793) and on
 * entry (:672); EdgeC zeroes those sub-states explicitly instead of relying
 * on static persistence.
 *
 * BAD_CONFIG is only possible at a phase entry, and it never changes state
 * or reports a non-zero target. An INACTIVE phase whose trigger sub-state has
 * the active flag set is inconsistent; iems_ev_trigger reports NOT_INACTIVE
 * and the composer folds that into BAD_CONFIG with the input state preserved
 * (ticket rule 6). Decision reason fields are meaningful only when status is
 * OK; a stage that did not run leaves its reason at zero (trigger IDLE,
 * active DEADBAND, overload OK).
 *
 * Two fields extend the ticket's literal data shape because the composed
 * modules require them:
 * - input.cp_max_kw is the pile output limit v3 reads at :621
 *   (pcu_power_limit) and iems_ev_active takes as cp_max_kw.
 * - decision.status is the observable BAD_CONFIG propagation that ticket
 *   rule 6 requires; the submodules expose status/reason and the ticket's
 *   decision shape otherwise has no way to report the failure.
 * input.grid_apparent_kw is part of the corrected ticket, not an extension.
 *
 * Pure: no IO, no clock read, no globals, no allocation; the same
 * cfg/state/input always produce the same decision. A NULL cfg or in is
 * BAD_CONFIG (zero next_state when state is NULL); a NULL state is the zero
 * state (INACTIVE, no sub-state). An out-of-range phase is BAD_CONFIG with
 * the input state preserved. One input grid_threshold_kw feeds the trigger,
 * overload and active stages, and each ACTIVE tick builds the overload cfg
 * from that shared threshold plus the phase cfg's enter/recover delays
 * (ticket rule 5 as corrected), so the stages cannot drift apart.
 */

#ifndef IEMS_EV_PHASE_H
#define IEMS_EV_PHASE_H

#include <stdbool.h>
#include <stdint.h>

#include "iems_ev_active.h"
#include "iems_ev_overload.h"
#include "iems_ev_trigger.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { IEMS_EV_PHASE_INACTIVE = 0, IEMS_EV_PHASE_ACTIVE } iems_ev_phase_t;

typedef enum { IEMS_EV_PHASE_OK = 0, IEMS_EV_PHASE_BAD_CONFIG } iems_ev_phase_status_t;

typedef struct {
    iems_ev_trigger_cfg_t trigger_cfg;
    iems_ev_active_cfg_t active_cfg;
    uint64_t overload_enter_delay_ms;   /* 3000 in v3 */
    uint64_t overload_recover_delay_ms; /* 5000 in v3 */
} iems_ev_phase_cfg_t;

typedef struct {
    iems_ev_phase_t phase;
    iems_ev_trigger_state_t trigger;
    iems_ev_overload_state_t overload;
    iems_ev_active_state_t active;
} iems_ev_phase_state_t;

typedef struct {
    double cp_current_kw;
    double cp_max_kw;        /* v3:621 pcu_power_limit; active's cp_max_kw */
    double grid_kw;          /* v3:651 act_power; trigger and active stages */
    double grid_apparent_kw; /* v3:570 appr_power; overload stage only */
    double grid_threshold_kw;
    double max_grid_kw;
    bool bess_active;
    bool grid_power_stable;
    uint64_t now_ms;
} iems_ev_phase_input_t;

typedef struct {
    iems_ev_phase_status_t status; /* ticket rule 6: all-or-nothing failure */
    iems_ev_phase_t phase;         /* next phase; equals next_state.phase */
    double target_kw;
    bool to_inactive;
    iems_ev_trigger_reason_t trigger_reason;
    iems_ev_active_reason_t active_reason;
    iems_ev_overload_reason_t overload_reason;
    iems_ev_phase_state_t next_state;
} iems_ev_phase_decision_t;

iems_ev_phase_decision_t iems_ev_phase_evaluate(const iems_ev_phase_cfg_t *cfg,
                                                const iems_ev_phase_state_t *state,
                                                const iems_ev_phase_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_PHASE_H */
