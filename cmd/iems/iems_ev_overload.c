/**
 * @file iems_ev_overload.c
 * @brief P5-03c: pure EV charging-pile overload latch and recovery.
 */

#include "iems_ev_overload.h"

#include <math.h>

iems_ev_overload_decision_t iems_ev_overload_evaluate(const iems_ev_overload_cfg_t *cfg,
                                                      const iems_ev_overload_state_t *state,
                                                      const iems_ev_overload_input_t *in) {
    iems_ev_overload_state_t st = state ? *state : (iems_ev_overload_state_t){0};
    iems_ev_overload_decision_t decision = {0};

    if (!cfg || !in || !isfinite(cfg->grid_threshold_kw) || !isfinite(in->grid_kw)) {
        decision.latched = st.latched;
        decision.reason = IEMS_EV_OVERLOAD_BAD_CONFIG;
        decision.next_state = st;
        return decision;
    }

    if (in->grid_kw >= cfg->grid_threshold_kw) {
        st.last_over_ms = in->now_ms;
        if (!st.latched) {
            st.latched = true;
            st.since_ms = in->now_ms;
        }
        if (in->now_ms >= st.since_ms && in->now_ms - st.since_ms >= cfg->enter_delay_ms) {
            st.latched = false;
            st.active = true;
        }
        decision.reason = st.active ? IEMS_EV_OVERLOAD_ACTIVE : IEMS_EV_OVERLOAD_PENDING;
    } else {
        st.latched = false;
        if (st.active && in->now_ms >= st.last_over_ms &&
            in->now_ms - st.last_over_ms >= cfg->recover_delay_ms) {
            st.active = false;
        }
        decision.reason = st.active ? IEMS_EV_OVERLOAD_RECOVERING : IEMS_EV_OVERLOAD_OK;
    }

    decision.active = st.active;
    decision.latched = st.latched;
    decision.next_state = st;
    return decision;
}
