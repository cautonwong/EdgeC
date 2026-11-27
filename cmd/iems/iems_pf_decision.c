/**
 * @file iems_pf_decision.c
 * @brief P2-03b: pure PCC power-factor decision module.
 */

#include "iems_pf_decision.h"

#include <math.h>

#include "iems_pf_safety.h"

#define PF_TARGET_MIN_ABS 0.8
#define PF_TARGET_MAX_ABS 1.0
#define PF_START_DELAY_MIN_S 0
#define PF_START_DELAY_MAX_S 60
#define PF_Q_TOL_KVAR 0.30
#define PF_STANDBY_SETTLE_MS 5000u

static double resolve_pf_target(double target) {
    if (!isfinite(target)) return IEMS_PF_DEFAULT_PF_TARGET;
    double magnitude = fabs(target);
    if (magnitude < PF_TARGET_MIN_ABS || magnitude > PF_TARGET_MAX_ABS) {
        return target < 0.0 ? -IEMS_PF_DEFAULT_PF_TARGET : IEMS_PF_DEFAULT_PF_TARGET;
    }
    return target;
}

static double resolve_p_min(double p_min_kw) {
    return (isfinite(p_min_kw) && p_min_kw > 0.0) ? p_min_kw : IEMS_PF_DEFAULT_P_MIN_KW;
}

static uint64_t resolve_start_delay_ms(int start_delay_s) {
    int seconds = start_delay_s;
    if (seconds < PF_START_DELAY_MIN_S || seconds > PF_START_DELAY_MAX_S) {
        seconds = IEMS_PF_DEFAULT_START_DELAY_S;
    }
    return (uint64_t)seconds * 1000u;
}

static uint64_t stamp_after(uint64_t now_ms) {
    return now_ms == UINT64_MAX ? UINT64_MAX : now_ms + 1u;
}

static double pf_clip(double value, double lo, double hi) {
    return value > hi ? hi : (value < lo ? lo : value);
}

iems_pf_target_t iems_pf_target_calculate(const iems_pf_cfg_t *cfg, const iems_pf_input_t *in) {
    iems_pf_target_t target = {0};
    if (!cfg || !in || !isfinite(in->p_kw) || !isfinite(in->q_kvar)) {
        return target;
    }

    double pf_target = resolve_pf_target(cfg->pf_target);
    double pf_abs = pf_clip(fabs(pf_target), 0.01, 1.0);
    target.valid = true;
    target.sigma = pf_target >= 0.0 ? 1.0 : -1.0;
    target.qt = fabs(in->p_kw) * tan(acos(pf_abs));
    target.q_tol = fmin(0.5 * target.qt, PF_Q_TOL_KVAR);
    target.q_band_lo = -target.qt;
    target.q_band_hi = target.qt;

    double q_edge = target.qt - target.q_tol;
    double q_al = in->q_kvar * target.sigma;
    target.q_ref = pf_clip(q_al, -q_edge, q_edge);
    target.q_target = target.q_ref * target.sigma;
    target.q_need = in->q_kvar - target.q_target;
    return target;
}

static iems_pf_state_t state_reset(iems_pf_status_t status, uint64_t now_ms) {
    iems_pf_state_t state = iems_pf_state_init();
    state.state = status;
    state.last_ts = now_ms;
    return state;
}

static iems_pf_decision_t decision_make(iems_pf_state_t state, double q_target,
                                        iems_pf_reason_t reason) {
    state.q_last = q_target;
    iems_pf_decision_t decision = {0};
    decision.q_target_kvar = q_target;
    decision.state = state.state;
    decision.reason = reason;
    decision.next_state = state;
    return decision;
}

iems_pf_state_t iems_pf_state_init(void) {
    iems_pf_state_t state = {0};
    state.state = IEMS_PF_STATE_DISABLED;
    return state;
}

iems_pf_decision_t iems_pf_evaluate(const iems_pf_cfg_t *cfg, const iems_pf_state_t *state,
                                    const iems_pf_input_t *in) {
    if (!cfg || !in) {
        iems_pf_state_t st = state ? *state : iems_pf_state_init();
        st.state = IEMS_PF_STATE_DISABLED;
        st.timer = 0u;
        st.last_ts = in ? in->now_ms : (state ? state->last_ts : 0u);
        return decision_make(st, 0.0, IEMS_PF_REASON_BAD_CONFIG);
    }

    iems_pf_state_t st = state ? *state : iems_pf_state_init();
    st.last_ts = in->now_ms;

    if ((int)st.state < (int)IEMS_PF_STATE_DISABLED || (int)st.state > (int)IEMS_PF_STATE_FAULT) {
        return decision_make(state_reset(IEMS_PF_STATE_DISABLED, in->now_ms), 0.0,
                             IEMS_PF_REASON_BAD_CONFIG);
    }

    if (cfg->en_pf_ctrl != 1) {
        return decision_make(state_reset(IEMS_PF_STATE_DISABLED, in->now_ms), 0.0,
                             IEMS_PF_REASON_DISABLED);
    }
    if (cfg->reactive_mode == 0) {
        return decision_make(state_reset(IEMS_PF_STATE_DISABLED, in->now_ms), 0.0,
                             IEMS_PF_REASON_NO_OUTPUT);
    }
    if (!in->meter_online) {
        return decision_make(state_reset(IEMS_PF_STATE_FAULT, in->now_ms), 0.0,
                             IEMS_PF_REASON_METER_OFFLINE);
    }
    if (!isfinite(in->pf) || !isfinite(in->p_kw) || !isfinite(in->q_kvar)) {
        return decision_make(state_reset(IEMS_PF_STATE_FAULT, in->now_ms), 0.0,
                             IEMS_PF_REASON_BAD_MEASUREMENT);
    }
    if (fabs(in->pf) > 1.0) {
        return decision_make(state_reset(IEMS_PF_STATE_FAULT, in->now_ms), 0.0,
                             IEMS_PF_REASON_PF_OUT_OF_RANGE);
    }

    if (st.state == IEMS_PF_STATE_DISABLED) {
        st.state = IEMS_PF_STATE_STANDBY;
        st.timer = 0u;
        st.standby_settle_ms = 0u;
        return decision_make(st, st.q_last, IEMS_PF_REASON_ENABLED);
    }
    if (st.state == IEMS_PF_STATE_FAULT) {
        return decision_make(state_reset(IEMS_PF_STATE_STANDBY, in->now_ms), 0.0,
                             IEMS_PF_REASON_FAULT_RECOVERED);
    }

    double p_min_kw = resolve_p_min(cfg->p_min_kw);
    if (fabs(in->p_kw) < p_min_kw) {
        return decision_make(state_reset(IEMS_PF_STATE_STANDBY, in->now_ms), 0.0,
                             IEMS_PF_REASON_LOW_POWER);
    }

    iems_pf_target_t target = iems_pf_target_calculate(cfg, in);
    double q_al = in->q_kvar * target.sigma;

    if (q_al >= target.q_band_lo && q_al <= target.q_band_hi) {
        /* v3 :662-668: in-band but over-compensated means a residual output
         * pushed the PCC past the working point; enter RUNNING (soft backoff)
         * instead of freezing the over-compensation in standby. */
        if (iems_pf_over_compensated(in->pf, resolve_pf_target(cfg->pf_target),
                                     cfg->pf_deadband)) {
            st.state = IEMS_PF_STATE_RUNNING;
            st.timer = 0u;
            st.standby_settle_ms = 0u;
            return decision_make(st, target.q_target, IEMS_PF_REASON_OVER_COMPENSATED);
        }
        st.state = IEMS_PF_STATE_STANDBY;
        st.timer = 0u;
        st.standby_settle_ms = 0u;
        return decision_make(st, st.q_last, IEMS_PF_REASON_IN_BAND);
    }

    if (st.state == IEMS_PF_STATE_STANDBY) {
        /* v3 :677-683: the overshoot backoff waits 5 s (strict <) before the
         * start delay restarts from scratch; a backwards clock reads 0. */
        if (st.standby_settle_ms != 0u) {
            uint64_t armed_at = st.standby_settle_ms - 1u;
            uint64_t armed_elapsed = in->now_ms > armed_at ? in->now_ms - armed_at : 0u;
            if (armed_elapsed < PF_STANDBY_SETTLE_MS) {
                return decision_make(st, st.q_last, IEMS_PF_REASON_WAITING_SETTLE);
            }
            st.standby_settle_ms = 0u;
            st.timer = 0u;
        }
        if (st.timer == 0u) {
            st.timer = stamp_after(in->now_ms);
        }
        uint64_t start = st.timer - 1u;
        uint64_t elapsed = in->now_ms > start ? in->now_ms - start : 0u;
        uint64_t delay_ms = resolve_start_delay_ms(cfg->start_delay_s);
        if (elapsed < delay_ms) {
            return decision_make(st, st.q_last, IEMS_PF_REASON_WAITING_START);
        }
        st.state = IEMS_PF_STATE_RUNNING;
    }

    st.timer = 0u;
    st.standby_settle_ms = 0u;
    return decision_make(st, target.q_target, IEMS_PF_REASON_RUNNING);
}
