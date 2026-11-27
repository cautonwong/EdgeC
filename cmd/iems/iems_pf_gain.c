/**
 * @file iems_pf_gain.c
 * @brief P5-03c: pure PF plant-gain module.
 */

#include "iems_pf_gain.h"

#include <math.h>

iems_pf_gain_state_t iems_pf_gain_state_init(void) {
    iems_pf_gain_state_t st = {0};
    st.plant_gain_id = IEMS_PF_GAIN_INIT;
    return st;
}

bool iems_pf_gain_update(iems_pf_gain_state_t *st, double q_cmd_model, double q_cmd_model_prev,
                         double q_pcc, double q_pcc_prev) {
    if (!st) return false;

    double dm = q_cmd_model - q_cmd_model_prev;
    if (!isfinite(dm) || fabs(dm) < IEMS_PF_GAIN_DM_MIN) return false;

    double dq = q_pcc - q_pcc_prev;
    if (!isfinite(dq)) return false;

    double g_raw = -dq / dm;
    if (!isfinite(g_raw) || g_raw < IEMS_PF_GAIN_MIN || g_raw > IEMS_PF_GAIN_MAX) return false;

    /* An uninitialized state reads as v3's 1.0 start; the caller should not
     * have to remember iems_pf_gain_state_init(). */
    double prev = st->gain_ever_id ? st->plant_gain_id : IEMS_PF_GAIN_INIT;
    double new_gain = IEMS_PF_GAIN_ALPHA * g_raw + (1.0 - IEMS_PF_GAIN_ALPHA) * prev;
    if (!isfinite(new_gain)) return false;

    st->plant_gain_id = new_gain;
    st->gain_ever_id = true;
    return true;
}

double iems_pf_gain_effective(const iems_pf_gain_state_t *st) {
    if (!st || !st->gain_ever_id) return IEMS_PF_GAIN_MAX;
    if (!isfinite(st->plant_gain_id)) return IEMS_PF_GAIN_MIN;
    return st->plant_gain_id > IEMS_PF_GAIN_MIN ? st->plant_gain_id : IEMS_PF_GAIN_MIN;
}

double iems_pf_predict_landing(const iems_pf_gain_state_t *st, double q_pcc, double q_last_cmd,
                               double q_cmd_model, double sigma) {
    if (!st || !isfinite(q_pcc) || !isfinite(q_last_cmd) || !isfinite(q_cmd_model) ||
        !isfinite(sigma)) {
        return 0.0;
    }
    return (q_pcc + q_last_cmd - iems_pf_gain_effective(st) * q_cmd_model) * sigma;
}

void iems_pf_settle_track(iems_pf_gain_state_t *st, double q_pcc) {
    if (!st || !isfinite(q_pcc)) return;
    if (!st->have_prev) {
        st->prev_q = q_pcc;
        st->have_prev = true;
        st->still_count = 0;
        return;
    }
    if (fabs(q_pcc - st->prev_q) < IEMS_PF_GAIN_SETTLE_EPS) {
        if (st->still_count < UINT32_MAX) st->still_count++;
    } else {
        st->still_count = 0;
    }
    st->prev_q = q_pcc;
}

bool iems_pf_settled(const iems_pf_gain_state_t *st) {
    return st && st->still_count >= IEMS_PF_GAIN_SETTLE_N;
}
