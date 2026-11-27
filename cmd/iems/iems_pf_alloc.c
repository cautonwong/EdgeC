/**
 * @file iems_pf_alloc.c
 * @brief P5-03c: pure per-PCS PF reactive allocation module.
 */

#include "iems_pf_alloc.h"

iems_pf_alloc_status_t iems_pf_alloc_plan(const iems_pf_alloc_unit_t *units, size_t count,
                                          double q_total, double q_avail,
                                          iems_pf_alloc_out_t *out,
                                          iems_pf_alloc_result_t *result) {
    (void)units;
    (void)count;
    (void)q_total;
    (void)q_avail;
    (void)out;
    if (result) {
        *result = (iems_pf_alloc_result_t){0};
        result->status = IEMS_PF_ALLOC_BAD_CONFIG;
    }
    return IEMS_PF_ALLOC_BAD_CONFIG;
}
