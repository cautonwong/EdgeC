/**
 * @file iems_ev_capacity.h
 * @brief P5-03c: pure EV charging-pile capacity cap and overload latch.
 *
 * Data shape: the caller injects the v3 EV expansion settings plus one
 * grid/BESS/request snapshot per control cycle; the evaluator returns the
 * allowed pile power and the latch state to feed back next cycle. It performs
 * no IO, reads no clock, allocates nothing and keeps no mutable globals, so
 * the same cfg/state/input always produce the same decision.
 *
 * Rules (ticket five-column spec; v3 strategy_chargingpile.c:499-557):
 *
 * - Overload is a strict comparison: grid_kw > max_grid_limit_kw starts the
 *   latch. grid_kw == max_grid_limit_kw is not overload.
 * - The latch is edge-triggered: a non-overload -> overload edge writes
 *   overload_since_ms = now_ms once; continued overload never refreshes it.
 *   Any non-overload tick clears overload and overload_since_ms.
 * - The cap is delayed: it applies only when now_ms >= overload_since_ms and
 *   now_ms - overload_since_ms >= overload_delay_ms. overload_delay_ms == 0
 *   caps on the first overload tick. A backwards clock (now_ms <
 *   overload_since_ms) neither caps nor clears the latch.
 * - Cap and request clamp:
 *     cap     = min(max_discharge_kw, bess_expected_kw)
 *               + (bess_active ? expansion_target_kw : max_grid_limit_kw)
 *     cap     = max(cap, 0)
 *     request = max(pile_request_kw, 0)
 *     allowed = min(request, cap)
 *     capped  = request > cap          (strict: request == cap is not capped)
 *   reason is OVERLOAD_LATCHED while the delay runs and CAPPED once it has
 *   elapsed, even when the request already fits under the cap.
 *
 * Invalid input (NULL cfg or in, or any non-finite double) returns
 * allowed_kw = 0, capped = true, reason = BAD_CONFIG and next_state equal to
 * the input state (a NULL state is {false, 0}); the latch is neither guessed
 * nor changed. decision.overload always mirrors next_state.overload.
 *
 * The 5000 ms default delay is a caller setting; this module never hardcodes
 * it in a comparison.
 */

#ifndef IEMS_EV_CAPACITY_H
#define IEMS_EV_CAPACITY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEMS_EV_CAP_OK = 0,
    IEMS_EV_CAP_OVERLOAD_LATCHED,
    IEMS_EV_CAP_CAPPED,
    IEMS_EV_CAP_BAD_CONFIG
} iems_ev_cap_reason_t;

typedef struct {
    double max_grid_limit_kw;
    double max_discharge_kw;
    double expansion_target_kw;
    uint64_t overload_delay_ms; /* caller sets 5000 ms for the v3 default */
} iems_ev_capacity_cfg_t;

typedef struct {
    bool overload;
    uint64_t overload_since_ms;
} iems_ev_capacity_state_t;

typedef struct {
    double grid_kw;
    double bess_expected_kw;
    bool bess_active;
    double pile_request_kw;
    uint64_t now_ms;
} iems_ev_capacity_input_t;

typedef struct {
    double allowed_kw;
    bool capped;
    bool overload; /* mirrors next_state.overload */
    iems_ev_cap_reason_t reason;
    iems_ev_capacity_state_t next_state;
} iems_ev_capacity_decision_t;

iems_ev_capacity_decision_t iems_ev_capacity_evaluate(const iems_ev_capacity_cfg_t *cfg,
                                                      const iems_ev_capacity_state_t *state,
                                                      const iems_ev_capacity_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_CAPACITY_H */
