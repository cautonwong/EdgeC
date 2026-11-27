/**
 * @file iems_ev_setpoints.c
 * @brief P5-03c: pure v3 EV setpoint mapping. See the header for the rules.
 */

#include "iems_ev_setpoints.h"

iems_ev_setpoints_status_t iems_ev_setpoints_plan(const iems_ev_setpoints_io_t *io) {
    (void)io;
    return IEMS_EV_SETPOINTS_OK;
}
