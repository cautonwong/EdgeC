/**
 * @file iems_ev_phase.c
 * @brief P5-03c: pure EV charging-pile INACTIVE<->ACTIVE phase composer.
 */

#include "iems_ev_phase.h"

#include <stddef.h>

/* All-or-nothing failure: target 0, phase and every sub-state as supplied. */
static iems_ev_phase_decision_t bad_config(const iems_ev_phase_state_t *state) {
    iems_ev_phase_decision_t decision = {0};
    decision.status = IEMS_EV_PHASE_BAD_CONFIG;
    decision.phase = state->phase;
    decision.next_state = *state;
    return decision;
}

iems_ev_phase_decision_t iems_ev_phase_evaluate(const iems_ev_phase_cfg_t *cfg,
                                                const iems_ev_phase_state_t *state,
                                                const iems_ev_phase_input_t *in) {
    const iems_ev_phase_state_t zero_state = {0};
    const iems_ev_phase_state_t *prev = state != NULL ? state : &zero_state;
    iems_ev_phase_decision_t decision = {0};
    decision.status = IEMS_EV_PHASE_OK;
    decision.phase = prev->phase;
    decision.next_state = *prev;

    if (cfg == NULL || in == NULL) {
        return bad_config(prev);
    }

    switch (prev->phase) {
        case IEMS_EV_PHASE_INACTIVE: {
            const iems_ev_trigger_input_t trigger_in = {
                .cp_current_kw = in->cp_current_kw,
                .grid_kw = in->grid_kw,
                .grid_threshold_kw = in->grid_threshold_kw,
                .now_ms = in->now_ms,
            };
            const iems_ev_trigger_decision_t td =
                iems_ev_trigger_evaluate(&cfg->trigger_cfg, &prev->trigger, &trigger_in);
            if (td.status != IEMS_EV_TRIGGER_OK) {
                /* BAD_CONFIG, or NOT_INACTIVE from a corrupt INACTIVE state
                 * whose trigger.active is set: keep the state, report bad. */
                return bad_config(prev);
            }
            decision.target_kw = td.target_kw;
            decision.trigger_reason = td.reason;
            decision.next_state.trigger = td.next_state;
            if (td.active) {
                decision.phase = IEMS_EV_PHASE_ACTIVE;
                decision.next_state.phase = IEMS_EV_PHASE_ACTIVE;
                decision.next_state.trigger.active = false;
                decision.next_state.active = (iems_ev_active_state_t){0};
                decision.next_state.active.prev_target_kw = td.target_kw;
            }
            break;
        }
        case IEMS_EV_PHASE_ACTIVE: {
            /* One threshold feeds every stage (ticket rule 5 as corrected). */
            const iems_ev_overload_cfg_t overload_cfg = {
                .grid_threshold_kw = in->grid_threshold_kw,
                .enter_delay_ms = cfg->overload_enter_delay_ms,
                .recover_delay_ms = cfg->overload_recover_delay_ms,
            };
            const iems_ev_overload_input_t overload_in = {
                .grid_kw = in->grid_apparent_kw, /* v3:570 appr_power */
                .now_ms = in->now_ms,
            };
            const iems_ev_overload_decision_t od =
                iems_ev_overload_evaluate(&overload_cfg, &prev->overload, &overload_in);
            if (od.reason == IEMS_EV_OVERLOAD_BAD_CONFIG) {
                return bad_config(prev);
            }
            decision.overload_reason = od.reason;

            const iems_ev_active_input_t active_in = {
                .cp_current_kw = in->cp_current_kw,
                .cp_max_kw = in->cp_max_kw,
                .grid_kw = in->grid_kw,
                .grid_threshold_kw = in->grid_threshold_kw,
                .max_grid_kw = in->max_grid_kw,
                .grid_overload = od.active,
                .bess_active = in->bess_active,
                .grid_power_stable = in->grid_power_stable,
                .now_ms = in->now_ms,
            };
            const iems_ev_active_decision_t ad =
                iems_ev_active_evaluate(&cfg->active_cfg, &prev->active, &active_in);
            if (ad.status == IEMS_EV_ACTIVE_BAD_CONFIG) {
                return bad_config(prev);
            }

            decision.target_kw = ad.target_kw;
            decision.active_reason = ad.reason;
            decision.next_state.overload = od.next_state;
            decision.next_state.active = ad.next_state;
            if (ad.to_inactive) {
                decision.phase = IEMS_EV_PHASE_INACTIVE;
                decision.next_state.phase = IEMS_EV_PHASE_INACTIVE;
                decision.next_state.trigger = (iems_ev_trigger_state_t){0};
                decision.next_state.overload = (iems_ev_overload_state_t){0};
                decision.next_state.active = (iems_ev_active_state_t){0};
                decision.to_inactive = true;
            }
            break;
        }
        default:
            return bad_config(prev);
    }

    return decision;
}
