/**
 * @file iems_ev_input_port.c
 * @brief P5-03e-C1: consumer-side boundary over the EV/PCS producer callbacks.
 *
 * See the header for the snapshot, freshness and missing-data contract.
 */

#include "iems_ev_input_port.h"

iems_ev_input_status_t iems_ev_input_read_ev_power(const iems_ev_input_port_t *port,
                                                   uint64_t now_ms, uint64_t max_age_ms,
                                                   iems_ev_power_snapshot_t *out) {
    (void)port;
    (void)now_ms;
    (void)max_age_ms;
    (void)out;
    return IEMS_EV_INPUT_BAD_INPUT;
}

iems_ev_input_status_t iems_ev_input_read_pcs(const iems_ev_input_port_t *port, uint64_t now_ms,
                                              uint64_t max_age_ms, iems_pcs_reading_t *out) {
    (void)port;
    (void)now_ms;
    (void)max_age_ms;
    (void)out;
    return IEMS_EV_INPUT_BAD_INPUT;
}
