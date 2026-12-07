/**
 * @file iems_ev_overload.h
 * @brief P5-03c: pure EV charging-pile overload latch and recovery.
 *
 * Data shape: the grid overload state machine as one evaluator. The caller
 * passes the configured threshold, enter/recover delays and one grid/clock
 * sample; the evaluator returns the decision and the state to feed back next
 * cycle. It does no IO, reads no clock, allocates nothing and keeps no
 * mutable globals, so the same cfg/state/input always give the same decision.
 *
 * Rules, from live v3 ChargingPilesControl_OverloadCheck
 * (src/ems/strategy/strategy_chargingpile.c:560-608). The cap code at
 * :499-558 sits inside `#if 0` (`:498-559`) and is not migrated:
 *
 * - Overload is grid_kw >= grid_threshold_kw, so equality counts.
 * - The first overload tick latches and records since_ms. active is set when
 *   now_ms - since_ms >= enter_delay_ms, measured from that latch edge. A
 *   sustained overload re-latches on the tick after entering (v3 clears
 *   OverloadFlag when the enter delay elapses, then sets it again), while
 *   active stays set.
 * - Every overload tick refreshes last_over_ms = now_ms (v3
 *   overload_recover_time). Once the grid drops below the threshold, active
 *   clears only when now_ms - last_over_ms >= recover_delay_ms, measured from
 *   the last overload tick.
 * - A backwards clock only blocks its own delay: enter needs
 *   now_ms >= since_ms, recovery needs now_ms >= last_over_ms. The latch and
 *   last_over still follow the current grid (overload refreshes last_over;
 *   below-grid unlatches), matching v3's grid-driven flags.
 *
 * v3 defaults are enter_delay_ms = 3000 and recover_delay_ms = 5000; they are
 * caller settings and this module never hardcodes them.
 *
 * Invalid input (NULL cfg or in, or a non-finite grid threshold or grid
 * sample) returns reason BAD_CONFIG, active false and next_state equal to the
 * input state (a NULL state is all-zero); it neither guesses nor changes the
 * latch. Both delays are uint64_t and only used in a guarded subtraction, so
 * no representable delay overflows.
 */

#ifndef IEMS_EV_OVERLOAD_H
#define IEMS_EV_OVERLOAD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* v3 hard-codes these delays (strategy_chargingpile.c:583-606). */
#define IEMS_EV_OVERLOAD_ENTER_MS 3000u
#define IEMS_EV_OVERLOAD_RECOVER_MS 5000u

typedef enum {
    IEMS_EV_OVERLOAD_OK = 0,
    IEMS_EV_OVERLOAD_PENDING,
    IEMS_EV_OVERLOAD_ACTIVE,
    IEMS_EV_OVERLOAD_RECOVERING,
    IEMS_EV_OVERLOAD_BAD_CONFIG
} iems_ev_overload_reason_t;

typedef struct {
    double grid_threshold_kw;
    uint64_t enter_delay_ms;   /* 3000 in v3 */
    uint64_t recover_delay_ms; /* 5000 in v3 */
} iems_ev_overload_cfg_t;

typedef struct {
    bool latched;
    uint64_t since_ms;
    bool active;
    uint64_t last_over_ms;
} iems_ev_overload_state_t;

typedef struct {
    double grid_kw;
    uint64_t now_ms;
} iems_ev_overload_input_t;

typedef struct {
    bool active;
    bool latched;
    iems_ev_overload_reason_t reason;
    iems_ev_overload_state_t next_state;
} iems_ev_overload_decision_t;

iems_ev_overload_decision_t iems_ev_overload_evaluate(const iems_ev_overload_cfg_t *cfg,
                                                      const iems_ev_overload_state_t *state,
                                                      const iems_ev_overload_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_OVERLOAD_H */
