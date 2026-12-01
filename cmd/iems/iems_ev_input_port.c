/**
 * @file iems_ev_input_port.c
 * @brief P5-03e-C1: consumer-side boundary over the EV/PCS producer callbacks.
 *
 * See the header for the snapshot, freshness and missing-data contract.
 */

#include "iems_ev_input_port.h"

static bool args_ok(uint64_t now_ms, uint64_t max_age_ms) {
    return now_ms != 0u && max_age_ms != 0u;
}

iems_ev_input_status_t iems_ev_input_read_ev_power(const iems_ev_input_port_t *port,
                                                   uint64_t now_ms, uint64_t max_age_ms,
                                                   iems_ev_power_snapshot_t *out) {
    if (port == NULL || port->read_ev_power == NULL || out == NULL ||
        !args_ok(now_ms, max_age_ms)) {
        return IEMS_EV_INPUT_BAD_INPUT;
    }
    iems_ev_power_snapshot_t snap = {0};
    if (port->read_ev_power(port->ctx, &snap) != 0 || !snap.valid || snap.ts_ms == 0u) {
        return IEMS_EV_INPUT_MISSING;
    }
    if (snap.ts_ms > now_ms || now_ms - snap.ts_ms > max_age_ms) {
        return IEMS_EV_INPUT_STALE;
    }
    *out = snap;
    return IEMS_EV_INPUT_OK;
}

iems_ev_input_status_t iems_ev_input_read_pcs(const iems_ev_input_port_t *port, uint64_t now_ms,
                                              uint64_t max_age_ms, iems_pcs_reading_t *out) {
    if (port == NULL || port->read_pcs == NULL || out == NULL || !args_ok(now_ms, max_age_ms)) {
        return IEMS_EV_INPUT_BAD_INPUT;
    }
    iems_pcs_snapshot_t staging[IEMS_EV_INPUT_MAX_PCS] = {0};
    size_t count = 0u;
    if (port->read_pcs(port->ctx, staging, IEMS_EV_INPUT_MAX_PCS, &count) != 0) {
        return IEMS_EV_INPUT_MISSING;
    }
    /* A producer that reports more rows than the buffer it was given is a
     * contract violation, not data; check the count before any copy. */
    if (count > IEMS_EV_INPUT_MAX_PCS) return IEMS_EV_INPUT_BAD_INPUT;
    if (count == 0u) return IEMS_EV_INPUT_MISSING;

    bool all_online = true;
    bool any_online = false;
    for (size_t i = 0; i < count; ++i) {
        const iems_pcs_snapshot_t *row = &staging[i];
        if (!row->valid || row->ts_ms == 0u) return IEMS_EV_INPUT_MISSING;
        if (row->ts_ms > now_ms || now_ms - row->ts_ms > max_age_ms) {
            return IEMS_EV_INPUT_STALE;
        }
        all_online = all_online && row->online;
        any_online = any_online || row->online;
    }

    out->count = count;
    out->all_online = all_online;
    out->any_pcs_online = any_online;
    for (size_t i = 0; i < count; ++i) out->pcs[i] = staging[i];
    return IEMS_EV_INPUT_OK;
}
