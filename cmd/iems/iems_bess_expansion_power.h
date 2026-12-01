/**
 * @file iems_bess_expansion_power.h
 * @brief P5-03c: pure BESS expansion power steps.
 *
 * Migrates the power half of v3 src/ems/strategy/strategy_chargingpile.c:
 * ChargingPilesControl_GetControlTargetValue (:85-145, the target ramp) and
 * overload_check (:146-290, the 10-slot window target), plus the power
 * composition of ChargingPilesControl_BessHandler (:484-490). The caller owns
 * both state structs and passes one sample per tick. No IO, tags, activation
 * state machine, globals or allocation.
 *
 * Ramp rules (v3 constants at :7-10):
 * - cfg and lim are floored at 0; eff uses the pre-floor cfg and is never
 *   below MIN_TARGET_POWER.
 * - lim > cfg enables change with ratio = (lim - cfg) / lim, otherwise ratio
 *   is 1 and config_error is true. change_en is ratio < 0.5, strictly.
 * - With change disabled, the output is min(cfg, lim) and base is untouched.
 * - On the change path a target move beyond 0.1 kW rewrites base. Unstable
 *   ticks pin the output to base / 2. Stable ticks add max(base * 0.05, 0.5)
 *   only while the output is below base - 0.1, clamped to base.
 *
 * Window rules (v3 constants WINDOW_SIZE 10 at :12, timeout 10 s at :174,
 * anti-reflux 6 at :231):
 * - reset clears the window, cnt, max, pcs_power, anti_exceed and anti_reflux.
 *   delay_cnt, pcs_output_last and time_new are kept, as v3:158-169 does.
 * - now_s is the caller's absolute epoch second (v3's time(NULL)). A
 *   startup-relative second makes the first tick miss the > 10 s whole-window
 *   overwrite: A12 enters at now_s 1000 against a zeroed window (1000 - 0 >
 *   10); at now_s 1 the same tick takes the diff branch and records one slot
 *   instead of overwriting all ten.
 * - pcs_power is clamped to [pcs_min, pcs_max] before anything else.
 * - The ring enters when grid differs from the last written slot, when more
 *   than 10 s have passed, or when an anti-exceed run is back inside the
 *   target band. A timeout overwrites the whole window with this sample.
 * - The 10-slot scan counts slots above max or inside (target, target_max) and
 *   slots below max. The window target is arr_max - target + pcs_output and
 *   max records arr_max. An anti-exceed run clears here and forces anti-reflux
 *   refresh on the next entries.
 * - Anti-reflux arms the counter at 1 when an anti-exceed run clears, then
 *   increments it on each forced entry. Counters 2 to 5 return early and the
 *   entry that reaches 6 clears the counter and recomputes, so the refresh
 *   lands on the 5th forced entry including the armed one. v3's comment at
 *   :228 says 6 points; the code and this module refresh on the 5th entry.
 *   Early returns skip the pcs_output_last update.
 * - The result is clamped to pcs_max when positive and pcs_min when negative.
 *
 * Deviations from v3, also recorded in the ticket:
 * - now_s replaces the several time(NULL) reads inside one call, so a tick
 *   cannot straddle a second boundary.
 * - delay_cnt stays in the state for field-level compatibility. Its v3
 *   increment / >= 10 reset (:266-276) is unreachable, but the diff branch
 *   still clears it (A10(a): 7 -> 0): every entry that clears the diff branch
 *   also resets delay_cnt with time_new, the timeout path always reaches the
 *   adjustment branch and sets time_new, and an armed anti-exceed entry
 *   returns before the delay counter.
 * - The flag == 1 reset arm has no v3 call site (the only one passes 0) and is
 *   incomplete in v3. It is implemented per v3:158-169 and tested directly;
 *   the composition passes false.
 * - The timeout whole-window overwrite stays ahead of the diff check, as
 *   v3:176-189 does, and the timeout path therefore never updates time_new
 *   through the diff branch.
 * - Dropped without behavior change: cnt_range, the redundant
 *   cnt_min == WINDOW_SIZE && arr_max < TargetValue clause, and the duplicated
 *   unstable assignment inside the base-change block.
 * - pcu_target_power is a double here; v3 truncates it to uint16 (:405-407).
 *
 * Product questions are kept as v3 behavior and not fixed here: the
 * ratio/change_en margin, MIN_TARGET_POWER applying only on the change path,
 * base exceeding the configured target, and the ramp never lowering its
 * output.
 *
 * Validation: a NULL state or output pointer, or a non-finite power input, is
 * BAD_CONFIG. BAD_CONFIG zeroes the outputs and leaves the state unchanged,
 * reset included. Pure: the same state and input always give the same output
 * and next state.
 */

#ifndef IEMS_BESS_EXPANSION_POWER_H
#define IEMS_BESS_EXPANSION_POWER_H

#include <stdbool.h>
#include <stdint.h>

#include "iems_bess_expansion_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double current_output_kw;
    double base_target_kw;
} iems_bess_expansion_ramp_state_t;

typedef struct {
    int32_t cnt;
    int32_t delay_cnt; /* v3 legacy; only the diff branch clears it, see notes */
    bool anti_exceed_en;
    int32_t anti_reflux_cnt;
    double pcs_power_kw;
    double pcs_output_last_kw;
    double arr[10];
    double max_kw;
    int64_t time_new_s;
} iems_bess_expansion_overload_state_t;

iems_bess_expansion_status_t iems_bess_expansion_target_step(
    iems_bess_expansion_ramp_state_t *st, double cfg_target_kw, double max_load_limit_kw,
    bool pile_power_stable, double *out_target_kw, bool *out_config_error);

iems_bess_expansion_status_t iems_bess_expansion_overload_step(
    iems_bess_expansion_overload_state_t *st, double grid_kw, double target_max_kw,
    double filter_kw, double pcs_max_kw, double pcs_min_kw, double pcs_output_kw,
    double target_kw, bool reset, int64_t now_s, double *out_pcs_power_kw);

/**
 * Example composition for one active tick, v3 strategy_chargingpile.c:484-490.
 * When active is false neither step runs, both states stay untouched and the
 * expansion power is 0. When active is true the ramp runs first, the window
 * target is target + 3 kW with a 1 kW filter and a 0 kW floor, and the result
 * is max(pcs, 0). M and the filter are not configurable, as in v3.
 */
iems_bess_expansion_status_t iems_bess_expansion_power_step(
    iems_bess_expansion_ramp_state_t *ramp, iems_bess_expansion_overload_state_t *overload,
    bool active, double cfg_target_kw, double max_load_limit_kw, bool pile_power_stable,
    double grid_kw, double pcs_max_kw, double pcs_output_kw, int64_t now_s,
    double *out_expansion_power_kw, bool *out_config_error);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_BESS_EXPANSION_POWER_H */
