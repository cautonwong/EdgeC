#include "can_j1939_tp.h"

#include <string.h>

static uint8_t tp_packet_count(uint16_t size) {
    return (uint8_t)((size + 6u) / 7u);
}

static void put_pgn_le(uint8_t data[8], uint32_t pgn) {
    data[5] = (uint8_t)(pgn & 0xFFu);
    data[6] = (uint8_t)((pgn >> 8) & 0xFFu);
    data[7] = (uint8_t)((pgn >> 16) & 0xFFu);
}

static uint32_t get_pgn_le(const uint8_t data[8]) {
    return (uint32_t)data[5] | ((uint32_t)data[6] << 8) |
           ((uint32_t)data[7] << 16);
}

static int build_tp_frame(uint32_t pgn, uint8_t sa, uint8_t da,
                          const uint8_t data[8], can_frame_t *out) {
    uint32_t id = 0;
    int rc = can_j1939_build_id(7u, pgn, sa, da, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    can_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.id = id;
    frame.extended = true;
    frame.rtr = false;
    frame.dlc = 8u;
    memcpy(frame.data, data, 8u);
    *out = frame;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Builders                                                                  */
/* ------------------------------------------------------------------------- */

int can_j1939_tp_build_bam(uint8_t sa, uint32_t pgn, uint16_t total_size,
                           can_frame_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (total_size < CAN_J1939_TP_MIN_MESSAGE ||
        total_size > CAN_J1939_TP_MAX_MESSAGE) {
        return CAN_J1939_ERR_RANGE;
    }
    if (can_j1939_pgn_valid(pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint8_t data[8];
    data[0] = CAN_J1939_TP_CTRL_BAM;
    data[1] = (uint8_t)(total_size & 0xFFu);
    data[2] = (uint8_t)((total_size >> 8) & 0xFFu);
    data[3] = tp_packet_count(total_size);
    data[4] = CAN_J1939_ADDR_GLOBAL;
    put_pgn_le(data, pgn);
    return build_tp_frame(CAN_J1939_PGN_TP_CM, sa, CAN_J1939_ADDR_GLOBAL, data,
                          out);
}

int can_j1939_tp_build_rts(uint8_t sa, uint8_t da, uint32_t pgn,
                           uint16_t total_size, uint8_t max_per_window,
                           can_frame_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (total_size < CAN_J1939_TP_MIN_MESSAGE ||
        total_size > CAN_J1939_TP_MAX_MESSAGE) {
        return CAN_J1939_ERR_RANGE;
    }
    if (max_per_window == 0u) {
        return CAN_J1939_ERR_RANGE;
    }
    if (da == CAN_J1939_ADDR_GLOBAL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_j1939_pgn_valid(pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint8_t data[8];
    data[0] = CAN_J1939_TP_CTRL_RTS;
    data[1] = (uint8_t)(total_size & 0xFFu);
    data[2] = (uint8_t)((total_size >> 8) & 0xFFu);
    data[3] = tp_packet_count(total_size);
    data[4] = max_per_window;
    put_pgn_le(data, pgn);
    return build_tp_frame(CAN_J1939_PGN_TP_CM, sa, da, data, out);
}

int can_j1939_tp_build_cts(uint8_t sa, uint8_t da, uint32_t pgn,
                           uint8_t packets, uint8_t next_seq,
                           can_frame_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (packets == 0u || next_seq == 0u) {
        return CAN_J1939_ERR_RANGE;
    }
    if (can_j1939_pgn_valid(pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint8_t data[8];
    data[0] = CAN_J1939_TP_CTRL_CTS;
    data[1] = packets;
    data[2] = next_seq;
    data[3] = 0xFFu;
    data[4] = 0xFFu;
    put_pgn_le(data, pgn);
    return build_tp_frame(CAN_J1939_PGN_TP_CM, sa, da, data, out);
}

int can_j1939_tp_build_eom_ack(uint8_t sa, uint8_t da, uint32_t pgn,
                               uint16_t total_size, can_frame_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (total_size < CAN_J1939_TP_MIN_MESSAGE ||
        total_size > CAN_J1939_TP_MAX_MESSAGE) {
        return CAN_J1939_ERR_RANGE;
    }
    if (can_j1939_pgn_valid(pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint8_t data[8];
    data[0] = CAN_J1939_TP_CTRL_EOM_ACK;
    data[1] = (uint8_t)(total_size & 0xFFu);
    data[2] = (uint8_t)((total_size >> 8) & 0xFFu);
    data[3] = tp_packet_count(total_size);
    data[4] = 0xFFu;
    put_pgn_le(data, pgn);
    return build_tp_frame(CAN_J1939_PGN_TP_CM, sa, da, data, out);
}

int can_j1939_tp_build_abort(uint8_t sa, uint8_t da, uint32_t pgn,
                             uint8_t reason, can_frame_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (reason == 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_j1939_pgn_valid(pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint8_t data[8];
    data[0] = CAN_J1939_TP_CTRL_ABORT;
    data[1] = reason;
    data[2] = 0xFFu;
    data[3] = 0xFFu;
    data[4] = 0xFFu;
    put_pgn_le(data, pgn);
    return build_tp_frame(CAN_J1939_PGN_TP_CM, sa, da, data, out);
}

int can_j1939_tp_build_dt(uint8_t sa, uint8_t da, uint8_t seq,
                          const uint8_t data[7], can_frame_t *out) {
    if (out == NULL || data == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (seq == 0u) {
        return CAN_J1939_ERR_RANGE;
    }
    uint8_t payload[8];
    payload[0] = seq;
    memcpy(payload + 1, data, 7u);
    return build_tp_frame(CAN_J1939_PGN_TP_DT, sa, da, payload, out);
}

/* ------------------------------------------------------------------------- */
/* Parsers                                                                   */
/* ------------------------------------------------------------------------- */

int can_j1939_tp_parse_cm(const can_frame_t *frame, can_j1939_tp_cm_t *out) {
    if (frame == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_frame_validate(frame) != CAN_J1939_OK || !frame->extended ||
        frame->rtr || frame->dlc != 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    can_j1939_id_t id;
    int rc = can_j1939_id_decode(frame->id, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    if (id.pgn != CAN_J1939_PGN_TP_CM) {
        return CAN_J1939_ERR_PGN;
    }
    can_j1939_tp_cm_t cm;
    memset(&cm, 0, sizeof(cm));
    cm.control = frame->data[0];
    cm.source_addr = id.sa;
    cm.dest_addr = id.ps;
    cm.pgn = get_pgn_le(frame->data);
    if (can_j1939_pgn_valid(cm.pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint16_t total = (uint16_t)((uint16_t)frame->data[1] |
                                ((uint16_t)frame->data[2] << 8));
    uint8_t packets = frame->data[3];
    switch (cm.control) {
    case CAN_J1939_TP_CTRL_BAM:
        if (cm.dest_addr != CAN_J1939_ADDR_GLOBAL || frame->data[4] != 0xFFu) {
            return CAN_J1939_ERR_INVALID;
        }
        if (total < CAN_J1939_TP_MIN_MESSAGE ||
            total > CAN_J1939_TP_MAX_MESSAGE ||
            packets != tp_packet_count(total)) {
            return CAN_J1939_ERR_RANGE;
        }
        cm.total_size = total;
        cm.total_packets = packets;
        cm.window = 0xFFu;
        break;
    case CAN_J1939_TP_CTRL_RTS:
        if (cm.dest_addr == CAN_J1939_ADDR_GLOBAL) {
            return CAN_J1939_ERR_INVALID;
        }
        if (frame->data[4] == 0u) {
            return CAN_J1939_ERR_INVALID;
        }
        if (total < CAN_J1939_TP_MIN_MESSAGE ||
            total > CAN_J1939_TP_MAX_MESSAGE ||
            packets != tp_packet_count(total)) {
            return CAN_J1939_ERR_RANGE;
        }
        cm.total_size = total;
        cm.total_packets = packets;
        cm.window = frame->data[4];
        break;
    case CAN_J1939_TP_CTRL_CTS:
        if (frame->data[1] == 0u || frame->data[2] == 0u ||
            frame->data[3] != 0xFFu || frame->data[4] != 0xFFu) {
            return CAN_J1939_ERR_INVALID;
        }
        cm.cts_packets = frame->data[1];
        cm.cts_next_seq = frame->data[2];
        break;
    case CAN_J1939_TP_CTRL_EOM_ACK:
        if (frame->data[4] != 0xFFu) {
            return CAN_J1939_ERR_INVALID;
        }
        if (total < CAN_J1939_TP_MIN_MESSAGE ||
            total > CAN_J1939_TP_MAX_MESSAGE ||
            packets != tp_packet_count(total)) {
            return CAN_J1939_ERR_RANGE;
        }
        cm.total_size = total;
        cm.total_packets = packets;
        break;
    case CAN_J1939_TP_CTRL_ABORT:
        if (frame->data[1] == 0u || frame->data[2] != 0xFFu ||
            frame->data[3] != 0xFFu || frame->data[4] != 0xFFu) {
            return CAN_J1939_ERR_INVALID;
        }
        cm.abort_reason = frame->data[1];
        break;
    default:
        return CAN_J1939_ERR_INVALID;
    }
    *out = cm;
    return CAN_J1939_OK;
}

int can_j1939_tp_parse_dt(const can_frame_t *frame, uint8_t *out_seq,
                          uint8_t out_data[7]) {
    if (frame == NULL || out_seq == NULL || out_data == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_frame_validate(frame) != CAN_J1939_OK || !frame->extended ||
        frame->rtr || frame->dlc != 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    can_j1939_id_t id;
    int rc = can_j1939_id_decode(frame->id, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    if (id.pgn != CAN_J1939_PGN_TP_DT) {
        return CAN_J1939_ERR_PGN;
    }
    if (frame->data[0] == 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    *out_seq = frame->data[0];
    memcpy(out_data, frame->data + 1, 7u);
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Receiver state machine                                                    */
/* ------------------------------------------------------------------------- */

struct can_j1939_tp_rx_s {
    can_j1939_tp_rx_cfg_t cfg;
    bool active;
    bool rts_mode;
    uint32_t pgn;
    uint16_t total_size;
    uint8_t total_packets;
    uint8_t source_addr;
    uint8_t local_dest;
    uint8_t next_seq;
    uint8_t received;
    uint8_t window;
    uint8_t grant_end;
    uint64_t last_ms;
    uint8_t buffer[CAN_J1939_TP_MAX_MESSAGE];
};

size_t can_j1939_tp_rx_storage_size(void) {
    return sizeof(struct can_j1939_tp_rx_s);
}

static int rx_session_start(can_j1939_tp_rx_t *rx, bool rts, uint32_t pgn,
                            uint8_t source_addr, uint16_t total_size,
                            uint8_t total_packets, uint8_t window,
                            uint8_t local_dest, uint64_t now_ms) {
    rx->active = true;
    rx->rts_mode = rts;
    rx->pgn = pgn;
    rx->total_size = total_size;
    rx->total_packets = total_packets;
    rx->source_addr = source_addr;
    rx->local_dest = local_dest;
    rx->next_seq = 1u;
    rx->received = 0u;
    rx->window = window;
    rx->last_ms = now_ms;
    if (rts) {
        rx->grant_end =
            window < total_packets ? window : total_packets;
    } else {
        rx->grant_end = total_packets;
    }
    return CAN_J1939_OK;
}

can_j1939_tp_rx_t *can_j1939_tp_rx_init_in(void *storage, size_t storage_size,
                                           const can_j1939_tp_rx_cfg_t *cfg) {
    if (storage == NULL || cfg == NULL || storage_size < sizeof(can_j1939_tp_rx_t)) {
        return NULL;
    }
    if (((uintptr_t)storage % _Alignof(can_j1939_tp_rx_t)) != 0u) {
        return NULL;
    }
    if (cfg->max_message_size < CAN_J1939_TP_MIN_MESSAGE ||
        cfg->max_message_size > CAN_J1939_TP_MAX_MESSAGE ||
        cfg->timeout_ms == 0u) {
        return NULL;
    }
    can_j1939_tp_rx_t *rx = (can_j1939_tp_rx_t *)storage;
    memset(rx, 0, sizeof(*rx));
    rx->cfg = *cfg;
    return rx;
}

void can_j1939_tp_rx_reset(can_j1939_tp_rx_t *rx) {
    if (rx == NULL) {
        return;
    }
    rx->active = false;
    rx->rts_mode = false;
    rx->pgn = 0;
    rx->total_size = 0;
    rx->total_packets = 0;
    rx->source_addr = 0;
    rx->local_dest = 0;
    rx->next_seq = 0;
    rx->received = 0;
    rx->window = 0;
    rx->grant_end = 0;
    rx->last_ms = 0;
}

static void rx_result_common(can_j1939_tp_rx_result_t *res,
                             can_j1939_tp_rx_event_t event, uint32_t pgn,
                             uint8_t source_addr, uint16_t message_size) {
    memset(res, 0, sizeof(*res));
    res->event = event;
    res->pgn = pgn;
    res->source_addr = source_addr;
    res->message_size = message_size;
}

int can_j1939_tp_rx_feed(can_j1939_tp_rx_t *rx, const can_frame_t *frame,
                         uint64_t now_ms, can_j1939_tp_rx_result_t *out) {
    if (rx == NULL || frame == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (rx->active && now_ms < rx->last_ms) {
        return CAN_J1939_ERR_INVALID;
    }
    if (rx->active &&
        (now_ms - rx->last_ms) >= (uint64_t)rx->cfg.timeout_ms) {
        rx->active = false;
    }
    if (can_frame_validate(frame) != CAN_J1939_OK || !frame->extended ||
        frame->rtr || frame->dlc != 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    can_j1939_id_t id;
    int rc = can_j1939_id_decode(frame->id, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }

    if (id.pgn == CAN_J1939_PGN_TP_CM) {
        can_j1939_tp_cm_t cm;
        rc = can_j1939_tp_parse_cm(frame, &cm);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
        if (cm.control == CAN_J1939_TP_CTRL_ABORT) {
            if (rx->active && (cm.pgn != rx->pgn ||
                               cm.source_addr != rx->source_addr)) {
                return CAN_J1939_ERR_PGN;
            }
            rx->active = false;
            can_j1939_tp_rx_result_t res;
            rx_result_common(&res, CAN_J1939_TP_EVT_ABORTED, cm.pgn,
                             cm.source_addr, 0u);
            *out = res;
            return CAN_J1939_OK;
        }
        bool rts = cm.control == CAN_J1939_TP_CTRL_RTS;
        bool bam = cm.control == CAN_J1939_TP_CTRL_BAM;
        if (!rts && !bam) {
            return CAN_J1939_ERR_STATE;
        }
        if (rx->active) {
            return CAN_J1939_ERR_BUSY;
        }
        if (bam && cm.dest_addr != CAN_J1939_ADDR_GLOBAL) {
            return CAN_J1939_ERR_INVALID;
        }
        if (rts && cm.dest_addr != rx->cfg.local_sa) {
            return CAN_J1939_ERR_INVALID;
        }
        if (cm.total_size > rx->cfg.max_message_size) {
            return CAN_J1939_ERR_TOO_LONG;
        }
        rx_session_start(rx, rts, cm.pgn, cm.source_addr, cm.total_size,
                         cm.total_packets, cm.window,
                         rts ? rx->cfg.local_sa : CAN_J1939_ADDR_GLOBAL, now_ms);
        can_j1939_tp_rx_result_t res;
        if (rts) {
            can_frame_t cts;
            rc = can_j1939_tp_build_cts(rx->cfg.local_sa, cm.source_addr,
                                        cm.pgn, rx->grant_end, 1u, &cts);
            if (rc != CAN_J1939_OK) {
                rx->active = false;
                return rc;
            }
            rx_result_common(&res, CAN_J1939_TP_EVT_SEND_CTS, cm.pgn,
                             cm.source_addr, cm.total_size);
            res.tx_frame = cts;
            res.has_tx_frame = true;
        } else {
            rx_result_common(&res, CAN_J1939_TP_EVT_IN_PROGRESS, cm.pgn,
                             cm.source_addr, cm.total_size);
        }
        *out = res;
        return CAN_J1939_OK;
    }

    if (id.pgn == CAN_J1939_PGN_TP_DT) {
        if (!rx->active) {
            return CAN_J1939_ERR_STATE;
        }
        if (id.sa != rx->source_addr || id.ps != rx->local_dest) {
            /* Another node's transfer on a shared bus: ignore untouched. */
            can_j1939_tp_rx_result_t res;
            rx_result_common(&res, CAN_J1939_TP_EVT_NONE, rx->pgn,
                             rx->source_addr, rx->total_size);
            *out = res;
            return CAN_J1939_OK;
        }
        uint8_t seq = 0;
        uint8_t dt_data[7];
        rc = can_j1939_tp_parse_dt(frame, &seq, dt_data);
        if (rc != CAN_J1939_OK) {
            rx->active = false;
            return rc;
        }
        if (seq == 0u || seq > rx->total_packets || seq != rx->next_seq) {
            rx->active = false;
            return CAN_J1939_ERR_STATE;
        }
        if (rx->rts_mode && seq > rx->grant_end) {
            rx->active = false;
            return CAN_J1939_ERR_STATE;
        }
        uint16_t offset = (uint16_t)(seq - 1u) * 7u;
        uint16_t remain = (uint16_t)(rx->total_size - offset);
        uint8_t chunk = remain > 7u ? 7u : (uint8_t)remain;
        memcpy(rx->buffer + offset, dt_data, chunk);
        rx->received++;
        rx->next_seq++;
        rx->last_ms = now_ms;
        can_j1939_tp_rx_result_t res;
        if (rx->received >= rx->total_packets) {
            bool was_rts = rx->rts_mode;
            uint32_t pgn = rx->pgn;
            uint8_t source = rx->source_addr;
            uint16_t total = rx->total_size;
            if (was_rts) {
                can_frame_t ack;
                rc = can_j1939_tp_build_eom_ack(rx->cfg.local_sa, source, pgn,
                                                total, &ack);
                if (rc != CAN_J1939_OK) {
                    rx->active = false;
                    return rc;
                }
                rx->active = false;
                rx_result_common(&res, CAN_J1939_TP_EVT_COMPLETE, pgn, source,
                                 total);
                res.message = rx->buffer;
                res.tx_frame = ack;
                res.has_tx_frame = true;
            } else {
                rx->active = false;
                rx_result_common(&res, CAN_J1939_TP_EVT_COMPLETE, pgn, source,
                                 total);
                res.message = rx->buffer;
            }
            *out = res;
            return CAN_J1939_OK;
        }
        if (rx->rts_mode && seq == rx->grant_end) {
            uint8_t remaining = (uint8_t)(rx->total_packets - rx->received);
            uint8_t grant = rx->window < remaining ? rx->window : remaining;
            uint8_t next_seq = rx->next_seq;
            rx->grant_end = (uint8_t)(rx->received + grant);
            can_frame_t cts;
            rc = can_j1939_tp_build_cts(rx->cfg.local_sa, rx->source_addr,
                                        rx->pgn, grant, next_seq, &cts);
            if (rc != CAN_J1939_OK) {
                rx->active = false;
                return rc;
            }
            rx_result_common(&res, CAN_J1939_TP_EVT_SEND_CTS, rx->pgn,
                             rx->source_addr, rx->total_size);
            res.tx_frame = cts;
            res.has_tx_frame = true;
            *out = res;
            return CAN_J1939_OK;
        }
        rx_result_common(&res, CAN_J1939_TP_EVT_IN_PROGRESS, rx->pgn,
                         rx->source_addr, rx->total_size);
        res.message = rx->buffer;
        res.message_size = rx->total_size;
        *out = res;
        return CAN_J1939_OK;
    }
    return CAN_J1939_ERR_PGN;
}

int can_j1939_tp_rx_tick(can_j1939_tp_rx_t *rx, uint64_t now_ms,
                         can_j1939_tp_rx_result_t *out) {
    if (rx == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!rx->active) {
        can_j1939_tp_rx_result_t res;
        memset(&res, 0, sizeof(res));
        res.event = CAN_J1939_TP_EVT_NONE;
        *out = res;
        return CAN_J1939_OK;
    }
    if (now_ms < rx->last_ms) {
        return CAN_J1939_ERR_INVALID;
    }
    if ((now_ms - rx->last_ms) >= (uint64_t)rx->cfg.timeout_ms) {
        can_j1939_tp_rx_result_t res;
        rx_result_common(&res, CAN_J1939_TP_EVT_TIMEOUT, rx->pgn,
                         rx->source_addr, rx->total_size);
        rx->active = false;
        *out = res;
        return CAN_J1939_OK;
    }
    can_j1939_tp_rx_result_t res;
    memset(&res, 0, sizeof(res));
    res.event = CAN_J1939_TP_EVT_NONE;
    *out = res;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* BAM sender iterator                                                       */
/* ------------------------------------------------------------------------- */

int can_j1939_tp_bam_tx_init(can_j1939_tp_bam_tx_t *tx, uint32_t pgn,
                             uint8_t sa, const uint8_t *payload,
                             uint16_t size) {
    if (tx == NULL || payload == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (size < CAN_J1939_TP_MIN_MESSAGE || size > CAN_J1939_TP_MAX_MESSAGE) {
        return CAN_J1939_ERR_RANGE;
    }
    if (can_j1939_pgn_valid(pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    memset(tx, 0, sizeof(*tx));
    tx->pgn = pgn;
    tx->sa = sa;
    tx->payload = payload;
    tx->size = size;
    tx->total_packets = tp_packet_count(size);
    tx->next_seq = 1u;
    tx->cm_emitted = false;
    return CAN_J1939_OK;
}

int can_j1939_tp_bam_tx_next(can_j1939_tp_bam_tx_t *tx, can_frame_t *out) {
    if (tx == NULL || out == NULL || tx->payload == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!tx->cm_emitted) {
        int rc = can_j1939_tp_build_bam(tx->sa, tx->pgn, tx->size, out);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
        tx->cm_emitted = true;
        return 1;
    }
    if (tx->next_seq > tx->total_packets) {
        return 0;
    }
    uint16_t offset = (uint16_t)(tx->next_seq - 1u) * 7u;
    uint16_t remain = (uint16_t)(tx->size - offset);
    uint8_t chunk = remain > 7u ? 7u : (uint8_t)remain;
    uint8_t dt[7];
    memset(dt, 0xFF, sizeof(dt));
    memcpy(dt, tx->payload + offset, chunk);
    int rc = can_j1939_tp_build_dt(tx->sa, CAN_J1939_ADDR_GLOBAL, tx->next_seq,
                                   dt, out);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    tx->next_seq++;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* RTS sender state machine                                                  */
/* ------------------------------------------------------------------------- */

enum {
    RTS_ST_NEED_RTS = 0,
    RTS_ST_WAIT_CTS,
    RTS_ST_SEND_DT,
    RTS_ST_WAIT_EOM,
    RTS_ST_DONE,
    RTS_ST_FAILED,
};

struct can_j1939_tp_rts_tx_s {
    can_j1939_tp_rts_tx_cfg_t cfg;
    uint8_t state;
    uint8_t total_packets;
    uint8_t next_seq;
    uint8_t grant_end;
    bool has_last;
    uint64_t last_ms;
};

size_t can_j1939_tp_rts_tx_storage_size(void) {
    return sizeof(struct can_j1939_tp_rts_tx_s);
}

can_j1939_tp_rts_tx_t *
can_j1939_tp_rts_tx_init_in(void *storage, size_t storage_size,
                            const can_j1939_tp_rts_tx_cfg_t *cfg) {
    if (storage == NULL || cfg == NULL ||
        storage_size < sizeof(can_j1939_tp_rts_tx_t)) {
        return NULL;
    }
    if (((uintptr_t)storage % _Alignof(can_j1939_tp_rts_tx_t)) != 0u) {
        return NULL;
    }
    if (cfg->payload == NULL ||
        cfg->size < CAN_J1939_TP_MIN_MESSAGE ||
        cfg->size > CAN_J1939_TP_MAX_MESSAGE || cfg->window == 0u ||
        cfg->timeout_ms == 0u || cfg->da == CAN_J1939_ADDR_GLOBAL) {
        return NULL;
    }
    if (can_j1939_pgn_valid(cfg->pgn) != CAN_J1939_OK) {
        return NULL;
    }
    can_j1939_tp_rts_tx_t *tx = (can_j1939_tp_rts_tx_t *)storage;
    memset(tx, 0, sizeof(*tx));
    tx->cfg = *cfg;
    tx->state = RTS_ST_NEED_RTS;
    tx->total_packets = tp_packet_count(cfg->size);
    tx->next_seq = 1u;
    return tx;
}

int can_j1939_tp_rts_tx_next(can_j1939_tp_rts_tx_t *tx, uint64_t now_ms,
                             can_frame_t *out) {
    if (tx == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (tx->has_last && now_ms < tx->last_ms) {
        return CAN_J1939_ERR_INVALID;
    }
    if (tx->state == RTS_ST_NEED_RTS) {
        int rc = can_j1939_tp_build_rts(tx->cfg.sa, tx->cfg.da, tx->cfg.pgn,
                                        tx->cfg.size, tx->cfg.window, out);
        if (rc != CAN_J1939_OK) {
            tx->state = RTS_ST_FAILED;
            return rc;
        }
        tx->state = RTS_ST_WAIT_CTS;
        tx->next_seq = 1u;
        tx->has_last = true;
        tx->last_ms = now_ms;
        return 1;
    }
    if (tx->state == RTS_ST_SEND_DT) {
        uint8_t seq = tx->next_seq;
        uint16_t offset = (uint16_t)(seq - 1u) * 7u;
        uint16_t remain = (uint16_t)(tx->cfg.size - offset);
        uint8_t chunk = remain > 7u ? 7u : (uint8_t)remain;
        uint8_t dt[7];
        memset(dt, 0xFF, sizeof(dt));
        memcpy(dt, tx->cfg.payload + offset, chunk);
        int rc = can_j1939_tp_build_dt(tx->cfg.sa, tx->cfg.da, seq, dt, out);
        if (rc != CAN_J1939_OK) {
            tx->state = RTS_ST_FAILED;
            return rc;
        }
        tx->last_ms = now_ms;
        tx->next_seq++;
        if (seq == tx->total_packets) {
            tx->state = RTS_ST_WAIT_EOM;
        } else if (seq == tx->grant_end) {
            tx->state = RTS_ST_WAIT_CTS;
        }
        return 1;
    }
    return 0;
}

int can_j1939_tp_rts_tx_feed(can_j1939_tp_rts_tx_t *tx,
                             const can_frame_t *frame, uint64_t now_ms,
                             can_j1939_tp_tx_event_t *ev) {
    if (tx == NULL || frame == NULL || ev == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (tx->state == RTS_ST_DONE || tx->state == RTS_ST_FAILED) {
        return CAN_J1939_ERR_STATE;
    }
    if (tx->state == RTS_ST_NEED_RTS) {
        return CAN_J1939_ERR_STATE;
    }
    if (tx->has_last && now_ms < tx->last_ms) {
        return CAN_J1939_ERR_INVALID;
    }
    can_j1939_tp_cm_t cm;
    int rc = can_j1939_tp_parse_cm(frame, &cm);
    if (rc != CAN_J1939_OK) {
        tx->state = RTS_ST_FAILED;
        return rc;
    }
    if (cm.pgn != tx->cfg.pgn || cm.source_addr != tx->cfg.da ||
        cm.dest_addr != tx->cfg.sa) {
        tx->state = RTS_ST_FAILED;
        return CAN_J1939_ERR_PGN;
    }
    if (cm.control == CAN_J1939_TP_CTRL_ABORT) {
        tx->state = RTS_ST_FAILED;
        tx->last_ms = now_ms;
        *ev = CAN_J1939_TP_TX_EVT_ABORTED;
        return CAN_J1939_OK;
    }
    if (cm.control == CAN_J1939_TP_CTRL_CTS) {
        if (tx->state != RTS_ST_WAIT_CTS) {
            tx->state = RTS_ST_FAILED;
            return CAN_J1939_ERR_STATE;
        }
        uint8_t packets = cm.cts_packets;
        uint8_t next_seq = cm.cts_next_seq;
        if (packets == 0u || next_seq != tx->next_seq ||
            packets > tx->cfg.window ||
            (uint32_t)next_seq + (uint32_t)packets - 1u > tx->total_packets) {
            tx->state = RTS_ST_FAILED;
            return CAN_J1939_ERR_RANGE;
        }
        tx->grant_end = (uint8_t)(next_seq + packets - 1u);
        tx->state = RTS_ST_SEND_DT;
        tx->last_ms = now_ms;
        *ev = CAN_J1939_TP_TX_EVT_CTS_ACCEPTED;
        return CAN_J1939_OK;
    }
    if (cm.control == CAN_J1939_TP_CTRL_EOM_ACK) {
        if (tx->state != RTS_ST_WAIT_EOM || cm.total_size != tx->cfg.size ||
            cm.total_packets != tx->total_packets) {
            tx->state = RTS_ST_FAILED;
            return CAN_J1939_ERR_STATE;
        }
        tx->state = RTS_ST_DONE;
        tx->last_ms = now_ms;
        *ev = CAN_J1939_TP_TX_EVT_DONE;
        return CAN_J1939_OK;
    }
    tx->state = RTS_ST_FAILED;
    return CAN_J1939_ERR_INVALID;
}

int can_j1939_tp_rts_tx_tick(can_j1939_tp_rts_tx_t *tx, uint64_t now_ms) {
    if (tx == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (tx->has_last && now_ms < tx->last_ms) {
        return CAN_J1939_ERR_INVALID;
    }
    if (tx->state == RTS_ST_WAIT_CTS || tx->state == RTS_ST_SEND_DT ||
        tx->state == RTS_ST_WAIT_EOM) {
        if (tx->has_last &&
            (now_ms - tx->last_ms) >= (uint64_t)tx->cfg.timeout_ms) {
            tx->state = RTS_ST_FAILED;
            return 1;
        }
    }
    return 0;
}

can_j1939_tp_tx_status_t
can_j1939_tp_rts_tx_status(const can_j1939_tp_rts_tx_t *tx) {
    if (tx == NULL || tx->state == RTS_ST_FAILED) {
        return CAN_J1939_TP_TX_STATUS_FAILED;
    }
    if (tx->state == RTS_ST_DONE) {
        return CAN_J1939_TP_TX_STATUS_DONE;
    }
    return CAN_J1939_TP_TX_STATUS_RUNNING;
}
