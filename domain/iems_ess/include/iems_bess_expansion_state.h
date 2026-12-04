/**
 * @file iems_bess_expansion_state.h
 * @brief P5-03c: pure BESS expansion activation state machine.
 *
 * Migrates v3 src/ems/strategy/strategy_chargingpile.c:354-388
 * (ChargingPilesControl_BessStatusHandler, PCS work-mode stability) and
 * :389-497 (ChargingPilesControl_BessHandler, activation only). The caller
 * owns the state, passes one grid/PCS sample with the configured thresholds
 * and clock, and gets this tick's active flag and stabilized mode back. The
 * power target (GetControlTargetValue, overload_check, EXPANSION_POWER), the
 * EXPANSION_STATUS write and every device read stay out of this slice.
 *
 * Rules, from v3:
 * - Mode (v3 strategy_chargingpile.h:12-14): pcs < -0.5 is CHARGING,
 *   pcs > 0.5 is DISCHARGING, otherwise IDLE. The comparisons are strict.
 * - Mode stability (v3:354-388): a changed sample resets pending_mode and
 *   mode_trigger_ms = now; the reported mode follows pending_mode only after
 *   it has held for 2000 ms. v3's comments at :352 and :381 say 3 s, the code
 *   at :382 compares 2000 ms; this module follows the code.
 * - Discharge activates immediately (v3:422-425): pcs > 0.5 while inactive
 *   sets active before the switch reads it, so the exit arm also runs in that
 *   call. An activation by the 2 s entry arm does not run the exit arm until
 *   the next call, because the v3 switch reads active once (v3:429).
 * - Entry (v3:431-454): while inactive, |grid| >= target and mode != CHARGING
 *   latches trigger, then activates once trigger has held for >= 2000 ms.
 *   A false condition clears trigger.
 * - Exit (v3:455-478): while active, grid < end and the raw sample is idle
 *   (|pcs| <= 0.5, v3:457 IS_IDLE_ on PCS_power_all) latches trigger, then
 *   deactivates once trigger has held for >= 30000 ms. The exit arm reads the
 *   raw sample, not the stabilized mode the entry arm uses (v3:433). A false
 *   condition, including grid == end, clears trigger.
 * - Entry and exit share trigger/trigger_ms, as v3 does. A backwards clock
 *   (now < the latch timestamp) never fires either timer; a new latch still
 *   writes its timestamp.
 * - enable == false zeroes the whole state (v3:415-420 memsets the manager)
 *   and reports inactive/IDLE. Recorded deviation: v3's mode, pending_mode and
 *   trigger_time live in the static locals of
 *   ChargingPilesControl_BessStatusHandler (v3:354-388), so the memset does
 *   not clear them and a re-enable resumes the stabilized mode. In EdgeC they
 *   are part of the caller-owned state and are cleared with it, so a re-enable
 *   restarts the mode filter from IDLE.
 *
 * Validation: a NULL state, input or output, or a non-finite grid, pcs,
 * target or end value is BAD_CONFIG. BAD_CONFIG zeroes the output and leaves
 * the state unchanged; it is checked before enable. Pure: no IO, clock read,
 * globals or allocation, so the same state and input always give the same
 * output and next state.
 *
 * The ticket's status type name iems_bess_status_t / IEMS_BESS_OK already
 * belong to iems_bess_aggregate.h:43-53 with different values, so this module
 * uses the expansion-prefixed names; the step function keeps the ticket name.
 */

#ifndef IEMS_BESS_EXPANSION_STATE_H
#define IEMS_BESS_EXPANSION_STATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEMS_BESS_MODE_IDLE = 0,
    IEMS_BESS_MODE_CHARGING,
    IEMS_BESS_MODE_DISCHARGING
} iems_bess_mode_t;

typedef struct {
    bool active;         /* v3 RUN_STEP_ACTIVE */
    bool trigger;        /* TriggerFlag */
    uint64_t trigger_ms; /* TriggerTime */
    iems_bess_mode_t mode;
    iems_bess_mode_t pending_mode;
    uint64_t mode_trigger_ms;
} iems_bess_expansion_state_t;

typedef struct {
    bool enable; /* pcu_en_threshold */
    double grid_power_kw;
    double pcs_power_kw; /* PCS_power_all = self + total */
    double target_kw;    /* pcu_target_power: |grid| >= target 进入 */
    double end_kw;       /* pcu_end_threshold: grid < end 退出 */
    uint64_t now_ms;
} iems_bess_expansion_in_t;

typedef struct {
    bool active;
    iems_bess_mode_t mode;
} iems_bess_expansion_out_t;

typedef enum {
    IEMS_BESS_EXPANSION_OK = 0,
    IEMS_BESS_EXPANSION_BAD_CONFIG
} iems_bess_expansion_status_t;

iems_bess_expansion_status_t iems_bess_expansion_step(iems_bess_expansion_state_t *st,
                                                      const iems_bess_expansion_in_t *in,
                                                      iems_bess_expansion_out_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_BESS_EXPANSION_STATE_H */
