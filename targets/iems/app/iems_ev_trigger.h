/**
 * @file iems_ev_trigger.h
 * @brief P5-03c: pure EV charging-pile INACTIVE trigger (live v3 slice).
 *
 * Migrates only the INACTIVE arm of v3 strategy_chargingpile.c:648-690
 * (switch arm 661-688). ACTIVE/STABLE adjustment, BESS coupling and pile
 * allocation stay out; a state with active=true returns NOT_INACTIVE.
 *
 * Rules (ticket P5-03c five-column spec):
 *
 *   state.active   -> NOT_INACTIVE, state unchanged, target 0
 *   cp >= 1.0 kW   -> latch trigger + trigger_since_ms on the false->true
 *                     edge; once now_ms - since >= trigger_delay_ms emit
 *                     max(min(floor((grid_threshold - grid) * ratio),
 *                     max_limit_kw), 0), set active and clear trigger
 *                     (TRIGGERED); until then target 0 (WAITING)
 *   cp < 1.0 kW    -> clear trigger, target min_limit_kw (IDLE)
 *
 * v3 anchors: 1 kW presence gate v3:663; 2 s latch (TriggerFlag/TriggerTime)
 * v3:665-670; initial limit floor((threshold-grid)*ratio) capped to
 * max_pile_limit v3:674-675; idle minimum v3:679-686. A finite ratio outside
 * (0,1] clamps to 1.0 (v3:643-648) without an error; a non-finite ratio is
 * BAD_CONFIG (ticket rule 1, where v3 would clamp +Inf). min_limit_kw < 0 is
 * also BAD_CONFIG: a negative power limit has no physical meaning and would
 * break the target lower bound (v3's loader never produces one). A backwards
 * clock (now_ms < trigger_since_ms) never fires and never refreshes the latch.
 *
 * Deliberate deviation: v3:675 can emit a negative target when the grid is
 * above its threshold; EdgeC floors the triggered target at 0 (safety).
 *
 * Pure: no IO, no clock read, no globals, no allocation. cfg/in NULL returns
 * BAD_CONFIG; a NULL state is the zero state (INACTIVE, no trigger).
 * Validation precedes state dispatch, matching v3's data check (v3:643-648)
 * before the switch (v3:659). BAD_CONFIG keeps next_state equal to the input
 * state (zero when state is NULL) and target 0. reason is meaningful only
 * when status is OK; other statuses leave it at IDLE (0).
 */

#ifndef IEMS_EV_TRIGGER_H
#define IEMS_EV_TRIGGER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* v3 hard-codes 2000 ms in the elapsed-time check (v3:670). */
#define IEMS_EV_TRIGGER_DEFAULT_DELAY_MS 2000u

typedef enum {
    IEMS_EV_TRIGGER_OK = 0,
    IEMS_EV_TRIGGER_NOT_INACTIVE,
    IEMS_EV_TRIGGER_BAD_CONFIG
} iems_ev_trigger_status_t;

typedef enum {
    IEMS_EV_TRIGGER_IDLE = 0,
    IEMS_EV_TRIGGER_WAITING,
    IEMS_EV_TRIGGER_TRIGGERED
} iems_ev_trigger_reason_t;

typedef struct {
    double min_limit_kw;
    double max_limit_kw;
    double ratio;             /* (0,1] used as-is; anything else clamps to 1.0 */
    uint64_t trigger_delay_ms; /* caller default IEMS_EV_TRIGGER_DEFAULT_DELAY_MS */
} iems_ev_trigger_cfg_t;

typedef struct {
    bool active;
    bool trigger;
    uint64_t trigger_since_ms; /* written only on the trigger false->true edge */
} iems_ev_trigger_state_t;

typedef struct {
    double cp_current_kw;
    double grid_kw;
    double grid_threshold_kw;
    uint64_t now_ms;
} iems_ev_trigger_input_t;

typedef struct {
    iems_ev_trigger_status_t status;
    double target_kw;
    bool active;
    bool trigger;
    iems_ev_trigger_reason_t reason;
    iems_ev_trigger_state_t next_state;
} iems_ev_trigger_decision_t;

iems_ev_trigger_decision_t iems_ev_trigger_evaluate(const iems_ev_trigger_cfg_t *cfg,
                                                    const iems_ev_trigger_state_t *state,
                                                    const iems_ev_trigger_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_TRIGGER_H */
