/**
 * @file iems_ev_active.h
 * @brief P5-03c: pure EV charging-pile ACTIVE/STABLE adjust state machine.
 *
 * Migrates the RUN_STEP_ACTIVE arm of live v3
 * src/ems/strategy/strategy_chargingpile.c:690-807. The caller passes the
 * configured limits, thresholds and delays, the previous decision's state and
 * one power/grid sample; the evaluator returns this tick's decision and the
 * state to feed back next cycle. No IO, no clock read, no globals, no
 * allocation: the same cfg/state/input always give the same decision. The
 * INACTIVE trigger (iems_ev_trigger) and overload latch (iems_ev_overload)
 * are earlier slices; BESS state, pile allocation and the coordinator thread
 * stay out.
 *
 * Rules, from v3:
 * - Entry clamps (v3:625-629): add = max(add_threshold_kw, 3.0);
 *   reduce = reduce_threshold_kw < add ? 7.0 : reduce_threshold_kw. A finite
 *   ratio outside (0,1] becomes 1.0 (v3:643-648).
 * - adjust_enable = !bess_active || grid_power_stable (v3:697): while the BESS
 *   is active, an unstable grid blocks both up and down adjustment.
 * - Every tick starts target = prev_target_kw and
 *   p_diff = max(cp_max_kw - cp_current_kw, 0). Deadband is [add, reduce].
 * - Branch order (v3:701-781): grid_overload first, then p_diff < add with
 *   adjust enabled (UP), then p_diff > reduce with adjust enabled (DOWN),
 *   otherwise deadband/stable. Overload clears up/down/stable and refreshes
 *   stable_since_ms to now.
 * - UP latches on its rising edge and fires once now - up_since >= up_delay
 *   (8000 ms in v3:736): adjust = min(floor((grid_threshold - grid) * ratio),
 *   max_limit_kw), then target = cp_current_kw + adjust. The clamp is on
 *   adjust, NOT on target (v3:738-740), so target may exceed max_limit_kw.
 * - DOWN latches and fires once now - down_since >= down_delay (60000 ms in
 *   v3:760): mid = (add + reduce) / 2, target = max(cp_current_kw + mid,
 *   min_limit_kw) (v3:760-765).
 * - Otherwise the else arm clears up/down and sets stable once
 *   now - stable_since >= stable_delay (10000 ms in v3:774).
 * - Exit (v3:783-806, after up/down/deadband only): cp_current_kw <= 1.0
 *   latches exit; once now - exit_since >= exit_delay (10000 ms in v3:791)
 *   the tick reports to_inactive, target = min_limit_kw and reason
 *   VEHICLE_GONE, overriding the branch reason. cp_current_kw > 1.0 clears
 *   the exit latch. v3's overload arm breaks at :719 and skips this block, so
 *   an overload tick neither starts nor fires the exit latch.
 * - next_state.prev_target_kw always receives target_kw on OK ticks (v3:807/813).
 * A backwards clock (now_ms < since) never fires a delay and never refreshes
 * the up/down/exit since, but a latch edge still writes since = now. The
 * up/down/overload arms still write stable_since_ms = now unconditionally
 * (v3:703/724/748), even on a backwards tick; that only delays STABLE. v3's
 * uint32 wrap is not migrated. A finite-input arithmetic overflow (target
 * becomes +/-inf) returns BAD_CONFIG with the input state unchanged, keeping
 * the target-finite invariant.
 *
 * Validation (ticket rule 1 and the target-finite invariant): a NULL cfg or
 * in, a negative or non-finite min/max, max < min, any non-finite
 * threshold/ratio/expansion_start, or any non-finite cp/grid/max_grid sample
 * is BAD_CONFIG. BAD_CONFIG returns target 0, to_inactive false, reason
 * DEADBAND and next_state equal to the input state (zero when state is
 * NULL), so callers keep their own state. A NULL state is the zero state.
 */

#ifndef IEMS_EV_ACTIVE_H
#define IEMS_EV_ACTIVE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* v3 hard-codes these elapsed times (:736, :760, :774, :791). */
#define IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS 8000u
#define IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS 60000u
#define IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS 10000u
#define IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS 10000u

typedef enum { IEMS_EV_ACTIVE_OK = 0, IEMS_EV_ACTIVE_BAD_CONFIG } iems_ev_active_status_t;

typedef enum {
    IEMS_EV_ACTIVE_DEADBAND = 0,
    IEMS_EV_ACTIVE_OVERLOAD,
    IEMS_EV_ACTIVE_UP,
    IEMS_EV_ACTIVE_WAITING_UP,
    IEMS_EV_ACTIVE_DOWN,
    IEMS_EV_ACTIVE_WAITING_DOWN,
    IEMS_EV_ACTIVE_STABLE,
    IEMS_EV_ACTIVE_VEHICLE_GONE
} iems_ev_active_reason_t;

typedef struct {
    double min_limit_kw;
    double max_limit_kw;
    double add_threshold_kw;    /* clamped up to 3.0 (v3:626) */
    double reduce_threshold_kw; /* below the clamped add falls back to 7.0 (v3:628) */
    double ratio;               /* (0,1] used as-is; anything else clamps to 1.0 */
    double expansion_start_kw;
    uint64_t up_delay_ms;
    uint64_t down_delay_ms;
    uint64_t stable_delay_ms;
    uint64_t exit_delay_ms;
} iems_ev_active_cfg_t;

typedef struct {
    double prev_target_kw;
    bool up_trigger;
    uint64_t up_since_ms;
    bool down_trigger;
    uint64_t down_since_ms;
    bool stable;
    uint64_t stable_since_ms;
    bool exit_trigger;
    uint64_t exit_since_ms;
} iems_ev_active_state_t;

typedef struct {
    double cp_current_kw;
    double cp_max_kw;
    double grid_kw;
    double grid_threshold_kw;
    double max_grid_kw; /* caller's p1 window maximum (v3:652-653) */
    bool grid_overload; /* iems_ev_overload active (v3:699) */
    bool bess_active;
    bool grid_power_stable;
    uint64_t now_ms;
} iems_ev_active_input_t;

typedef struct {
    iems_ev_active_status_t status;
    double target_kw;
    bool to_inactive;
    iems_ev_active_reason_t reason;
    iems_ev_active_state_t next_state;
} iems_ev_active_decision_t;

iems_ev_active_decision_t iems_ev_active_evaluate(const iems_ev_active_cfg_t *cfg,
                                                  const iems_ev_active_state_t *state,
                                                  const iems_ev_active_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_ACTIVE_H */
