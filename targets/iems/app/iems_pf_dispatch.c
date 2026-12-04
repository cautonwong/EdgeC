/**
 * @file iems_pf_dispatch.c
 * @brief P5-03c: pure PF dispatch composition.
 */

#include "iems_pf_dispatch.h"

#include <math.h>

/* v3 :433-437: q_last_cmd scales by max(plant_gain_id, 0.5), and the plant
 * gain initializes at 1.0 (:948). Until the first identification the gain
 * state reads as that 1.0 even when zero-initialized, so gain_ever_id is the
 * default switch. This is not the pre-identification effective gain (2.0)
 * used by the command feedforward; NULL also reads as initialized. */
static double dispatch_scale(const iems_pf_gain_state_t *gain) {
    if (!gain || !gain->gain_ever_id) return IEMS_PF_GAIN_INIT;
    if (!isfinite(gain->plant_gain_id)) return IEMS_PF_GAIN_MIN;
    return gain->plant_gain_id > IEMS_PF_GAIN_MIN ? gain->plant_gain_id : IEMS_PF_GAIN_MIN;
}

iems_pf_dispatch_result_t iems_pf_dispatch_plan(const iems_pf_alloc_unit_t *units, size_t count,
                                                const iems_pf_gain_state_t *gain,
                                                double q_target_kvar, double q_avail_kvar,
                                                iems_pf_alloc_out_t *out) {
    iems_pf_dispatch_result_t r = {0};
    if (!units || !out || count == 0) {
        r.alloc_status = IEMS_PF_ALLOC_BAD_CONFIG;
        return r;
    }

    iems_pf_alloc_result_t alloc;
    r.alloc_status = iems_pf_alloc_plan(units, count, q_target_kvar, q_avail_kvar, out, &alloc);
    if (r.alloc_status != IEMS_PF_ALLOC_OK && r.alloc_status != IEMS_PF_ALLOC_NO_DISPATCH) {
        return r; /* NO_CAPACITY / BAD_CONFIG keep every numeric field 0. */
    }

    r.q_cmd_model = alloc.actual_q;
    r.max_abs_pct = alloc.max_abs_pct;
    r.dispatch_ok = alloc.dispatch_ok;
    r.dispatch_failed = alloc.dispatch_failed;
    r.clipped = alloc.clipped;
    if (r.q_cmd_model != 0.0) r.q_last_cmd = r.q_cmd_model * dispatch_scale(gain);
    return r;
}
