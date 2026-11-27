/**
 * @file iems_ev_trigger.c
 * @brief P5-03c: pure EV charging-pile INACTIVE trigger (live v3 slice).
 */

#include "iems_ev_trigger.h"

#include <math.h>
#include <stddef.h>

#define EV_TRIGGER_CP_PRESENT_KW 1.0
#define EV_TRIGGER_RATIO_MAX 1.0

/* v3:644-648 clamps every out-of-range ratio to 1.0; the ticket adds the
 * non-finite ratio rejection in cfg_valid (v3 would clamp +Inf silently). */
static double clamp_ratio(double ratio) {
    return (ratio > 0.0 && ratio <= EV_TRIGGER_RATIO_MAX) ? ratio : EV_TRIGGER_RATIO_MAX;
}

/* Ticket rule 1: non-finite min/max, a negative min, max_limit_kw <
 * min_limit_kw or a non-finite ratio is BAD_CONFIG. Spanning the comparison
 * keeps the literal v3 semantics for valid finite limits. */
static bool cfg_valid(const iems_ev_trigger_cfg_t *cfg) {
    return isfinite(cfg->min_limit_kw) && isfinite(cfg->max_limit_kw) &&
           cfg->min_limit_kw >= 0.0 && !(cfg->max_limit_kw < cfg->min_limit_kw) &&
           isfinite(cfg->ratio);
}

iems_ev_trigger_decision_t iems_ev_trigger_evaluate(const iems_ev_trigger_cfg_t *cfg,
                                                    const iems_ev_trigger_state_t *state,
                                                    const iems_ev_trigger_input_t *in) {
    const iems_ev_trigger_state_t zero_state = {0};
    const iems_ev_trigger_state_t *prev = state != NULL ? state : &zero_state;
    iems_ev_trigger_decision_t decision = {0};
    decision.next_state = *prev;
    decision.active = prev->active;
    decision.trigger = prev->trigger;

    if (cfg == NULL || in == NULL || !cfg_valid(cfg) || !isfinite(in->cp_current_kw) ||
        !isfinite(in->grid_kw) || !isfinite(in->grid_threshold_kw)) {
        decision.status = IEMS_EV_TRIGGER_BAD_CONFIG;
        return decision;
    }
    if (prev->active) {
        decision.status = IEMS_EV_TRIGGER_NOT_INACTIVE;
        return decision;
    }

    decision.status = IEMS_EV_TRIGGER_OK;
    if (in->cp_current_kw >= EV_TRIGGER_CP_PRESENT_KW) {
        if (!prev->trigger) {
            decision.next_state.trigger = true;
            decision.next_state.trigger_since_ms = in->now_ms;
        }
        uint64_t since = decision.next_state.trigger_since_ms;
        if (in->now_ms >= since && in->now_ms - since >= cfg->trigger_delay_ms) {
            double target = floor((in->grid_threshold_kw - in->grid_kw) * clamp_ratio(cfg->ratio));
            if (target > cfg->max_limit_kw) target = cfg->max_limit_kw;
            if (target < 0.0) target = 0.0;
            decision.target_kw = target;
            decision.next_state.active = true;
            decision.next_state.trigger = false;
            decision.reason = IEMS_EV_TRIGGER_TRIGGERED;
        } else {
            decision.reason = IEMS_EV_TRIGGER_WAITING;
        }
    } else {
        decision.next_state.trigger = false;
        decision.target_kw = cfg->min_limit_kw;
        decision.reason = IEMS_EV_TRIGGER_IDLE;
    }
    decision.active = decision.next_state.active;
    decision.trigger = decision.next_state.trigger;
    return decision;
}
