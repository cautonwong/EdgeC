/**
 * @file iems_ev_active.c
 * @brief P5-03c: pure EV charging-pile ACTIVE/STABLE adjust state machine.
 */

#include "iems_ev_active.h"

#include <math.h>
#include <stddef.h>

#define EV_ACTIVE_CP_PRESENT_KW 1.0
#define EV_ACTIVE_ADD_MIN_KW 3.0
#define EV_ACTIVE_REDUCE_FALLBACK_KW 7.0
#define EV_ACTIVE_RATIO_MAX 1.0

/* Ticket rule 1: negative/non-finite limits, max < min, or a non-finite
 * threshold/ratio/expansion_start is BAD_CONFIG. Equality of max and min is
 * allowed, matching the ticket's strict `max < min`. */
static bool cfg_valid(const iems_ev_active_cfg_t *cfg) {
    return isfinite(cfg->min_limit_kw) && isfinite(cfg->max_limit_kw) && cfg->min_limit_kw >= 0.0 &&
           !(cfg->max_limit_kw < cfg->min_limit_kw) && isfinite(cfg->add_threshold_kw) &&
           isfinite(cfg->reduce_threshold_kw) && isfinite(cfg->ratio) &&
           isfinite(cfg->expansion_start_kw);
}

/* The target-finite invariant requires finite samples, as the EV trigger and
 * overload evaluators already require; v3 reads live values without a check. */
static bool input_finite(const iems_ev_active_input_t *in) {
    return isfinite(in->cp_current_kw) && isfinite(in->cp_max_kw) && isfinite(in->grid_kw) &&
           isfinite(in->grid_threshold_kw) && isfinite(in->max_grid_kw);
}

/* v3:643-648 clamps every out-of-range ratio to 1.0. */
static double clamp_ratio(double ratio) {
    return (ratio > 0.0 && ratio <= EV_ACTIVE_RATIO_MAX) ? ratio : EV_ACTIVE_RATIO_MAX;
}

/* v3:625-629: add has a 3.0 floor; a reduce below the clamped add falls back
 * to 7.0. */
static double clamp_add(double add_threshold_kw) {
    return add_threshold_kw > EV_ACTIVE_ADD_MIN_KW ? add_threshold_kw : EV_ACTIVE_ADD_MIN_KW;
}

static double clamp_reduce(double reduce_threshold_kw, double add) {
    return reduce_threshold_kw < add ? EV_ACTIVE_REDUCE_FALLBACK_KW : reduce_threshold_kw;
}

iems_ev_active_decision_t iems_ev_active_evaluate(const iems_ev_active_cfg_t *cfg,
                                                  const iems_ev_active_state_t *state,
                                                  const iems_ev_active_input_t *in) {
    const iems_ev_active_state_t zero_state = {0};
    const iems_ev_active_state_t *prev = state != NULL ? state : &zero_state;
    iems_ev_active_decision_t decision = {0};
    decision.reason = IEMS_EV_ACTIVE_DEADBAND;
    decision.next_state = *prev;

    if (cfg == NULL || in == NULL || !cfg_valid(cfg) || !input_finite(in)) {
        decision.status = IEMS_EV_ACTIVE_BAD_CONFIG;
        return decision;
    }
    decision.status = IEMS_EV_ACTIVE_OK;

    const double add = clamp_add(cfg->add_threshold_kw);
    const double reduce = clamp_reduce(cfg->reduce_threshold_kw, add);
    const double ratio = clamp_ratio(cfg->ratio);
    const bool adjust_enable = !in->bess_active || in->grid_power_stable;

    double target = prev->prev_target_kw;
    double p_diff = in->cp_max_kw - in->cp_current_kw;
    if (p_diff < 0.0) p_diff = 0.0;

    if (in->grid_overload) {
        decision.next_state.up_trigger = false;
        decision.next_state.down_trigger = false;
        decision.next_state.stable = false;
        decision.next_state.stable_since_ms = in->now_ms;

        double overload_adjust = floor(in->max_grid_kw - cfg->expansion_start_kw);
        if (overload_adjust < 0.0) overload_adjust = 0.0;
        target = in->cp_current_kw - overload_adjust;
        if (target < cfg->min_limit_kw) target = cfg->min_limit_kw;
        decision.reason = IEMS_EV_ACTIVE_OVERLOAD;
    } else if (p_diff < add && adjust_enable) {
        decision.next_state.stable_since_ms = in->now_ms;
        decision.next_state.stable = false;
        decision.next_state.down_trigger = false;

        if (!decision.next_state.up_trigger) {
            decision.next_state.up_trigger = true;
            decision.next_state.up_since_ms = in->now_ms;
        }
        if (in->now_ms >= decision.next_state.up_since_ms &&
            in->now_ms - decision.next_state.up_since_ms >= cfg->up_delay_ms) {
            double adjust = floor((in->grid_threshold_kw - in->grid_kw) * ratio);
            if (adjust > cfg->max_limit_kw) adjust = cfg->max_limit_kw;
            target = in->cp_current_kw + adjust;
            decision.next_state.up_trigger = false;
            decision.reason = IEMS_EV_ACTIVE_UP;
        } else {
            decision.reason = IEMS_EV_ACTIVE_WAITING_UP;
        }
    } else if (p_diff > reduce && adjust_enable) {
        decision.next_state.stable_since_ms = in->now_ms;
        decision.next_state.stable = false;
        decision.next_state.up_trigger = false;

        if (!decision.next_state.down_trigger) {
            decision.next_state.down_trigger = true;
            decision.next_state.down_since_ms = in->now_ms;
        }
        if (in->now_ms >= decision.next_state.down_since_ms &&
            in->now_ms - decision.next_state.down_since_ms >= cfg->down_delay_ms) {
            const double mid = (add + reduce) / 2.0;
            target = in->cp_current_kw + mid;
            if (target < cfg->min_limit_kw) target = cfg->min_limit_kw;
            decision.next_state.down_trigger = false;
            decision.reason = IEMS_EV_ACTIVE_DOWN;
        } else {
            decision.reason = IEMS_EV_ACTIVE_WAITING_DOWN;
        }
    } else {
        decision.next_state.up_trigger = false;
        decision.next_state.down_trigger = false;
        if (in->now_ms >= decision.next_state.stable_since_ms &&
            in->now_ms - decision.next_state.stable_since_ms >= cfg->stable_delay_ms &&
            !decision.next_state.stable) {
            decision.next_state.stable = true;
            decision.reason = IEMS_EV_ACTIVE_STABLE;
        }
    }

    /* v3's overload arm breaks out of the switch, skipping the exit block. */
    if (!in->grid_overload) {
        if (in->cp_current_kw <= EV_ACTIVE_CP_PRESENT_KW) {
            if (!decision.next_state.exit_trigger) {
                decision.next_state.exit_trigger = true;
                decision.next_state.exit_since_ms = in->now_ms;
            }
            if (in->now_ms >= decision.next_state.exit_since_ms &&
                in->now_ms - decision.next_state.exit_since_ms >= cfg->exit_delay_ms) {
                decision.next_state.exit_trigger = false;
                target = cfg->min_limit_kw;
                decision.to_inactive = true;
                decision.reason = IEMS_EV_ACTIVE_VEHICLE_GONE;
            }
        } else {
            decision.next_state.exit_trigger = false;
        }
    }

    /* Extreme finite inputs can overflow to +/-inf; the ticket's target-finite
     * invariant makes that BAD_CONFIG with the input state preserved. */
    if (!isfinite(target)) {
        decision.status = IEMS_EV_ACTIVE_BAD_CONFIG;
        decision.target_kw = 0.0;
        decision.to_inactive = false;
        decision.reason = IEMS_EV_ACTIVE_DEADBAND;
        decision.next_state = *prev;
        return decision;
    }

    decision.next_state.prev_target_kw = target;
    decision.target_kw = target;
    return decision;
}
