/**
 * @file iems_ev_capacity.c
 * @brief P5-03c: pure EV capacity cap and overload latch.
 */

#include "iems_ev_capacity.h"

#include <math.h>

static bool cfg_is_finite(const iems_ev_capacity_cfg_t *cfg) {
    return isfinite(cfg->max_grid_limit_kw) && isfinite(cfg->max_discharge_kw) &&
           isfinite(cfg->expansion_target_kw);
}

static bool input_is_finite(const iems_ev_capacity_input_t *in) {
    return isfinite(in->grid_kw) && isfinite(in->bess_expected_kw) &&
           isfinite(in->pile_request_kw);
}

static double nonnegative(double value) {
    return value > 0.0 ? value : 0.0;
}

static iems_ev_capacity_decision_t decision_make(iems_ev_capacity_state_t next,
                                                 double allowed_kw, bool capped,
                                                 iems_ev_cap_reason_t reason) {
    iems_ev_capacity_decision_t decision = {0};
    decision.allowed_kw = allowed_kw;
    decision.capped = capped;
    decision.overload = next.overload;
    decision.reason = reason;
    decision.next_state = next;
    return decision;
}

iems_ev_capacity_decision_t iems_ev_capacity_evaluate(const iems_ev_capacity_cfg_t *cfg,
                                                      const iems_ev_capacity_state_t *state,
                                                      const iems_ev_capacity_input_t *in) {
    iems_ev_capacity_state_t st = state ? *state : (iems_ev_capacity_state_t){false, 0u};

    if (!cfg || !in || !cfg_is_finite(cfg) || !input_is_finite(in)) {
        /* Invalid input never guesses or changes the latch. */
        return decision_make(st, 0.0, true, IEMS_EV_CAP_BAD_CONFIG);
    }

    double request = nonnegative(in->pile_request_kw);

    if (in->grid_kw > cfg->max_grid_limit_kw) {
        if (!st.overload) {
            st.overload = true;
            st.overload_since_ms = in->now_ms;
        }
        if (in->now_ms >= st.overload_since_ms &&
            in->now_ms - st.overload_since_ms >= cfg->overload_delay_ms) {
            double cap = fmin(cfg->max_discharge_kw, in->bess_expected_kw) +
                         (in->bess_active ? cfg->expansion_target_kw : cfg->max_grid_limit_kw);
            cap = nonnegative(cap);
            bool capped = request > cap;
            return decision_make(st, capped ? cap : request, capped, IEMS_EV_CAP_CAPPED);
        }
        return decision_make(st, request, false, IEMS_EV_CAP_OVERLOAD_LATCHED);
    }

    st.overload = false;
    st.overload_since_ms = 0u;
    return decision_make(st, request, false, IEMS_EV_CAP_OK);
}
