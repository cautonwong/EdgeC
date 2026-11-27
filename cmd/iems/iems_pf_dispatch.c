/**
 * @file iems_pf_dispatch.c
 * @brief P5-03c: pure PF dispatch composition.
 */

#include "iems_pf_dispatch.h"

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
    if (r.q_cmd_model != 0.0) r.q_last_cmd = r.q_cmd_model * iems_pf_gain_effective(gain);
    return r;
}
