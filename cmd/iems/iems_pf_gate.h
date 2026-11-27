/**
 * @file iems_pf_gate.h
 * @brief P5-03c: pure PF RUNNING gates before the command math (v3
 * strategy_pf_ctrl.c:38,726-768).
 *
 * Data shape: the caller owns one iems_pf_gate_state_t across RUNNING cycles
 * and derives the four booleans with the existing pure helpers (in_band =
 * !pf_check_deadband, over_compensated = iems_pf_over_compensated, settled =
 * iems_pf_settled, landing_in_band = predicted landing inside the band).
 * Each tick it passes q_cmd_model and now_s; the decision says which v3 gate
 * fires. No command math, state transition, clock read, IO, global or
 * allocation lives here, so the same cfg/state/input always decides the same.
 *
 * Decision order (v3 :726-768):
 *
 * 1. in_band && !over_compensated && settled && landing_in_band
 *        -> TO_STANDBY, both timers 0 (v3 :734-741).
 * 2. hold_since_s != 0 && hold_s > 0 &&
 *    (now_s < hold_since_s || now_s - hold_since_s < hold_s)
 *        -> HOLD, state unchanged (v3 :749-752).
 *    Otherwise hold_since_s = 0.
 * 3. !settled && |q_cmd_model| > 0.1: seed settle_since_s = now_s when it is
 *    0; the same window test gives WAIT_SETTLE, otherwise PROCEED. The
 *    PROCEED path keeps settle_since_s; v3 :755-765 clears it only after the
 *    output settles or q is small.
 * 4. Otherwise (settled or |q_cmd_model| <= 0.1): settle_since_s = 0,
 *    PROCEED.
 *
 * 0 is the v3 "not timing" sentinel for both timers (:591,:738-739). Both
 * windows are strict: elapsed == hold_s closes the hold gate (v3 :750 `<`),
 * elapsed == settle_max_s times out the settle gate (v3 :760 `<`). The
 * |q_cmd_model| <= 0.1 first-dispatch exemption is v3 :756-757; exactly 0.1
 * skips the settle gate. hold_s == 0 is legal and disables only the hold gate
 * (v3 clamps hold_time_s into [1, 30], so 0 exists only in this API); the
 * settle gate still applies. The caller must pass now_s >= 1, as v3's
 * time(NULL) never returns 0; at now_s == 0 the 0 sentinel defers arming the
 * settle timer to the next tick.
 *
 * Clock rollback: v3 keeps signed time_t timers, so now_s < since makes the
 * difference negative and smaller than hold_s/settle_max_s; the gate stays
 * closed (HOLD / WAIT_SETTLE) and neither timer is cleared or refreshed.
 *
 * BAD_CONFIG: cfg or in NULL, settle_max_s == 0, or a non-finite
 * q_cmd_model. next_state is the input state unchanged; a NULL state reads
 * as zero state {0, 0}.
 */

#ifndef IEMS_PF_GATE_H
#define IEMS_PF_GATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default settle cap (v3 strategy_pf_ctrl.c:38 PF_SETTLE_WAIT_MAX). */
#define IEMS_PF_GATE_SETTLE_MAX_S 15u

typedef enum {
    IEMS_PF_GATE_PROCEED = 0,
    IEMS_PF_GATE_HOLD,
    IEMS_PF_GATE_WAIT_SETTLE,
    IEMS_PF_GATE_TO_STANDBY,
    IEMS_PF_GATE_BAD_CONFIG
} iems_pf_gate_action_t;

typedef struct {
    uint64_t hold_s;
    uint64_t settle_max_s; /* default IEMS_PF_GATE_SETTLE_MAX_S */
} iems_pf_gate_cfg_t;

typedef struct {
    uint64_t hold_since_s;   /* 0 = no hold */
    uint64_t settle_since_s; /* 0 = not waiting */
} iems_pf_gate_state_t;

typedef struct {
    bool in_band, over_compensated, settled, landing_in_band;
    double q_cmd_model;
    uint64_t now_s;
} iems_pf_gate_input_t;

typedef struct {
    iems_pf_gate_action_t action;
    iems_pf_gate_state_t next_state;
} iems_pf_gate_decision_t;

/* One RUNNING-cycle gate decision; see the order above. */
iems_pf_gate_decision_t iems_pf_gate_step(const iems_pf_gate_cfg_t *cfg,
                                          const iems_pf_gate_state_t *state,
                                          const iems_pf_gate_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_GATE_H */
