/**
 * @file iems_ev_alloc_avg.c
 * @brief P5-03c: pure weighted-average EV pile power allocation (red stub).
 *
 * Stub for the red-first commit: it rejects every input so the spec tests go
 * red before the implementation lands.
 */

#include "iems_ev_alloc_avg.h"

iems_ev_avg_status_t iems_ev_alloc_avg(const iems_ev_alloc_avg_io_t *io) {
    (void)io;
    return IEMS_EV_AVG_BAD_CONFIG;
}
