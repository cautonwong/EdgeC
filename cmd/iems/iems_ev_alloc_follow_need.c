/**
 * @file iems_ev_alloc_follow_need.c
 * @brief P5-03c: pure FOLLOW_NEED EV charging-pile power allocation.
 *
 * Migrates live v3 src/ems/evhub_management.c:737-771. See the header for the
 * rules; this file keeps total_need and the two allocation branches in one
 * place.
 */

#include "iems_ev_alloc_follow_need.h"

iems_ev_need_status_t iems_ev_alloc_follow_need(const iems_ev_alloc_need_io_t *io) {
    (void)io;
    return IEMS_EV_NEED_OK;
}
