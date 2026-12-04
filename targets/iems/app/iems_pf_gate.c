/**
 * @file iems_pf_gate.c
 * @brief P5-03c: pure PF RUNNING gate module.
 */

#include "iems_pf_gate.h"

#include <math.h>

iems_pf_gate_decision_t iems_pf_gate_step(const iems_pf_gate_cfg_t *cfg,
                                          const iems_pf_gate_state_t *state,
                                          const iems_pf_gate_input_t *in) {
    iems_pf_gate_state_t st = {0, 0};
    if (state) st = *state;

    iems_pf_gate_decision_t d = {
        .action = IEMS_PF_GATE_BAD_CONFIG,
        .next_state = st,
    };
    if (!cfg || !in || cfg->settle_max_s == 0 || !isfinite(in->q_cmd_model)) return d;

    if (in->in_band && !in->over_compensated && in->settled && in->landing_in_band) {
        d.action = IEMS_PF_GATE_TO_STANDBY;
        d.next_state.hold_since_s = 0;
        d.next_state.settle_since_s = 0;
        return d;
    }

    /* v3 signed time_t: now < since makes the difference negative, so an open
     * hold window stays closed and neither timer is cleared. */
    bool hold_open = st.hold_since_s != 0 && cfg->hold_s > 0 &&
                     (in->now_s < st.hold_since_s || in->now_s - st.hold_since_s < cfg->hold_s);
    if (hold_open) {
        d.action = IEMS_PF_GATE_HOLD;
        return d;
    }
    st.hold_since_s = 0;

    if (!in->settled && fabs(in->q_cmd_model) > 0.1) {
        if (st.settle_since_s == 0) st.settle_since_s = in->now_s;
        bool settle_open = in->now_s < st.settle_since_s ||
                           in->now_s - st.settle_since_s < cfg->settle_max_s;
        d.action = settle_open ? IEMS_PF_GATE_WAIT_SETTLE : IEMS_PF_GATE_PROCEED;
        d.next_state = st;
        return d;
    }

    st.settle_since_s = 0;
    d.action = IEMS_PF_GATE_PROCEED;
    d.next_state = st;
    return d;
}
