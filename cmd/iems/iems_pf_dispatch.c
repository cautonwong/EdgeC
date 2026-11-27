/**
 * @file iems_pf_dispatch.c
 * @brief P5-03c: pure PF dispatch composition.
 */

#include "iems_pf_dispatch.h"

iems_pf_dispatch_result_t iems_pf_dispatch_plan(const iems_pf_alloc_unit_t *units, size_t count,
                                                const iems_pf_gain_state_t *gain,
                                                double q_target_kvar, double q_avail_kvar,
                                                iems_pf_alloc_out_t *out) {
    (void)units;
    (void)count;
    (void)gain;
    (void)q_target_kvar;
    (void)q_avail_kvar;
    (void)out;
    return (iems_pf_dispatch_result_t){0};
}
