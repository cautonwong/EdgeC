#include "canopen_codec.h"

#include <math.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static int validate_frame_base(const can_frame_t *frame, bool require_std) {
    if (frame == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_frame_validate(frame) != CAN_J1939_OK) {
        return CAN_J1939_ERR_INVALID;
    }
    if (frame->rtr || frame->dlc != 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    if (require_std && frame->extended) {
        return CAN_J1939_ERR_INVALID;
    }
    return CAN_J1939_OK;
}

static bool nmt_cmd_valid(uint8_t cmd) {
    return cmd == CANOPEN_NMT_CMD_START || cmd == CANOPEN_NMT_CMD_STOP ||
           cmd == CANOPEN_NMT_CMD_ENTER_PREOP ||
           cmd == CANOPEN_NMT_CMD_RESET_NODE ||
           cmd == CANOPEN_NMT_CMD_RESET_COMM;
}

static bool heartbeat_state_valid(uint8_t state) {
    return state == CANOPEN_HEARTBEAT_BOOTUP ||
           state == CANOPEN_HEARTBEAT_STOPPED ||
           state == CANOPEN_HEARTBEAT_OPERATIONAL ||
           state == CANOPEN_HEARTBEAT_PREOP;
}

/* ------------------------------------------------------------------------- */
/* NMT                                                                       */
/* ------------------------------------------------------------------------- */

int canopen_nmt_build(uint8_t cmd, uint8_t node, can_frame_t *out) {
    if (out == NULL || !nmt_cmd_valid(cmd) || node > CANOPEN_NMT_MAX_NODE) {
        return CAN_J1939_ERR_INVALID;
    }
    can_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.id = CANOPEN_NMT_COB_ID;
    frame.extended = false;
    frame.rtr = false;
    frame.dlc = 8u;
    frame.data[0] = cmd;
    frame.data[1] = node;
    *out = frame;
    return CAN_J1939_OK;
}

int canopen_nmt_parse(const can_frame_t *frame, uint8_t *out_cmd,
                      uint8_t *out_node) {
    if (out_cmd == NULL || out_node == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (validate_frame_base(frame, true) != CAN_J1939_OK ||
        frame->id != CANOPEN_NMT_COB_ID) {
        return CAN_J1939_ERR_INVALID;
    }
    uint8_t cmd = frame->data[0];
    uint8_t node = frame->data[1];
    if (!nmt_cmd_valid(cmd) || node > CANOPEN_NMT_MAX_NODE) {
        return CAN_J1939_ERR_INVALID;
    }
    *out_cmd = cmd;
    *out_node = node;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Heartbeat                                                                 */
/* ------------------------------------------------------------------------- */

int canopen_heartbeat_build(uint8_t node, uint8_t state, can_frame_t *out) {
    if (out == NULL || node == 0u || node > CANOPEN_NMT_MAX_NODE ||
        !heartbeat_state_valid(state)) {
        return CAN_J1939_ERR_INVALID;
    }
    can_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.id = CANOPEN_HEARTBEAT_BASE + (uint32_t)node;
    frame.extended = false;
    frame.rtr = false;
    frame.dlc = 8u;
    frame.data[0] = state;
    *out = frame;
    return CAN_J1939_OK;
}

int canopen_heartbeat_parse(const can_frame_t *frame, uint8_t *out_node,
                            uint8_t *out_state) {
    if (out_node == NULL || out_state == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (validate_frame_base(frame, true) != CAN_J1939_OK) {
        return CAN_J1939_ERR_INVALID;
    }
    if (frame->id <= CANOPEN_HEARTBEAT_BASE ||
        frame->id > CANOPEN_HEARTBEAT_BASE + CANOPEN_NMT_MAX_NODE) {
        return CAN_J1939_ERR_INVALID;
    }
    uint8_t node = (uint8_t)(frame->id - CANOPEN_HEARTBEAT_BASE);
    uint8_t state = frame->data[0];
    if (!heartbeat_state_valid(state)) {
        return CAN_J1939_ERR_INVALID;
    }
    *out_node = node;
    *out_state = state;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Expedited SDO                                                             */
/* ------------------------------------------------------------------------- */

static int sdo_download_cs(uint8_t len, uint8_t *cs) {
    switch (len) {
    case 1u:
        *cs = 0x2Fu;
        return CAN_J1939_OK;
    case 2u:
        *cs = 0x2Bu;
        return CAN_J1939_OK;
    case 3u:
        *cs = 0x27u;
        return CAN_J1939_OK;
    case 4u:
        *cs = 0x23u;
        return CAN_J1939_OK;
    default:
        return CAN_J1939_ERR_INVALID;
    }
}

static int sdo_upload_resp_cs(uint8_t len, uint8_t *cs) {
    switch (len) {
    case 1u:
        *cs = 0x4Fu;
        return CAN_J1939_OK;
    case 2u:
        *cs = 0x4Bu;
        return CAN_J1939_OK;
    case 3u:
        *cs = 0x47u;
        return CAN_J1939_OK;
    case 4u:
        *cs = 0x43u;
        return CAN_J1939_OK;
    default:
        return CAN_J1939_ERR_INVALID;
    }
}

static int sdo_upload_resp_len(uint8_t cs, uint8_t *len) {
    switch (cs) {
    case 0x4Fu:
        *len = 1u;
        return CAN_J1939_OK;
    case 0x4Bu:
        *len = 2u;
        return CAN_J1939_OK;
    case 0x47u:
        *len = 3u;
        return CAN_J1939_OK;
    case 0x43u:
        *len = 4u;
        return CAN_J1939_OK;
    default:
        return CAN_J1939_ERR_INVALID;
    }
}

static int sdo_download_req_len(uint8_t cs, uint8_t *len) {
    switch (cs) {
    case 0x2Fu:
        *len = 1u;
        return CAN_J1939_OK;
    case 0x2Bu:
        *len = 2u;
        return CAN_J1939_OK;
    case 0x27u:
        *len = 3u;
        return CAN_J1939_OK;
    case 0x23u:
        *len = 4u;
        return CAN_J1939_OK;
    default:
        return CAN_J1939_ERR_INVALID;
    }
}

int canopen_sdo_build(const canopen_sdo_msg_t *msg, can_frame_t *out) {
    if (msg == NULL || out == NULL || msg->node == 0u ||
        msg->node > CANOPEN_NMT_MAX_NODE) {
        return CAN_J1939_ERR_INVALID;
    }
    can_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.extended = false;
    frame.rtr = false;
    frame.dlc = 8u;
    frame.data[1] = (uint8_t)(msg->index & 0xFFu);
    frame.data[2] = (uint8_t)((msg->index >> 8) & 0xFFu);
    frame.data[3] = msg->subindex;
    switch (msg->kind) {
    case CANOPEN_SDO_UPLOAD_REQ:
        if (msg->data_len != 0u) {
            return CAN_J1939_ERR_INVALID;
        }
        frame.id = CANOPEN_SDO_REQUEST_BASE + msg->node;
        frame.data[0] = 0x40u;
        break;
    case CANOPEN_SDO_DOWNLOAD_REQ: {
        uint8_t cs = 0;
        int rc = sdo_download_cs(msg->data_len, &cs);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
        frame.id = CANOPEN_SDO_REQUEST_BASE + msg->node;
        frame.data[0] = cs;
        memcpy(frame.data + 4, msg->data, msg->data_len);
        break;
    }
    case CANOPEN_SDO_UPLOAD_RESP: {
        uint8_t cs = 0;
        int rc = sdo_upload_resp_cs(msg->data_len, &cs);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
        frame.id = CANOPEN_SDO_RESPONSE_BASE + msg->node;
        frame.data[0] = cs;
        memcpy(frame.data + 4, msg->data, msg->data_len);
        break;
    }
    case CANOPEN_SDO_DOWNLOAD_RESP:
        if (msg->data_len != 0u) {
            return CAN_J1939_ERR_INVALID;
        }
        frame.id = CANOPEN_SDO_RESPONSE_BASE + msg->node;
        frame.data[0] = 0x60u;
        break;
    case CANOPEN_SDO_ABORT_REQ:
    case CANOPEN_SDO_ABORT_RESP:
        if (msg->data_len != 0u) {
            return CAN_J1939_ERR_INVALID;
        }
        frame.id = (msg->kind == CANOPEN_SDO_ABORT_REQ
                        ? CANOPEN_SDO_REQUEST_BASE
                        : CANOPEN_SDO_RESPONSE_BASE) +
                   msg->node;
        frame.data[0] = 0x80u;
        frame.data[4] = (uint8_t)(msg->abort_code & 0xFFu);
        frame.data[5] = (uint8_t)((msg->abort_code >> 8) & 0xFFu);
        frame.data[6] = (uint8_t)((msg->abort_code >> 16) & 0xFFu);
        frame.data[7] = (uint8_t)((msg->abort_code >> 24) & 0xFFu);
        break;
    default:
        return CAN_J1939_ERR_INVALID;
    }
    *out = frame;
    return CAN_J1939_OK;
}

/* want_request: true = only request direction accepted, false = only response
 * direction accepted. */
static int sdo_parse_direction(const can_frame_t *frame, canopen_sdo_msg_t *out,
                               bool want_request) {
    if (frame == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (validate_frame_base(frame, true) != CAN_J1939_OK) {
        return CAN_J1939_ERR_INVALID;
    }
    bool is_request = false;
    uint8_t node = 0;
    if (frame->id > CANOPEN_SDO_REQUEST_BASE &&
        frame->id <= CANOPEN_SDO_REQUEST_BASE + CANOPEN_NMT_MAX_NODE) {
        is_request = true;
        node = (uint8_t)(frame->id - CANOPEN_SDO_REQUEST_BASE);
    } else if (frame->id > CANOPEN_SDO_RESPONSE_BASE &&
               frame->id <= CANOPEN_SDO_RESPONSE_BASE + CANOPEN_NMT_MAX_NODE) {
        is_request = false;
        node = (uint8_t)(frame->id - CANOPEN_SDO_RESPONSE_BASE);
    } else {
        return CAN_J1939_ERR_INVALID;
    }
    if (is_request != want_request) {
        return CAN_J1939_ERR_INVALID;
    }
    canopen_sdo_msg_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.node = node;
    tmp.index = (uint16_t)((uint16_t)frame->data[1] |
                           ((uint16_t)frame->data[2] << 8));
    tmp.subindex = frame->data[3];
    uint8_t cs = frame->data[0];
    if (is_request) {
        if (cs == 0x40u) {
            tmp.kind = CANOPEN_SDO_UPLOAD_REQ;
        } else if (cs == 0x80u) {
            tmp.kind = CANOPEN_SDO_ABORT_REQ;
            tmp.abort_code = (uint32_t)frame->data[4] |
                             ((uint32_t)frame->data[5] << 8) |
                             ((uint32_t)frame->data[6] << 16) |
                             ((uint32_t)frame->data[7] << 24);
        } else {
            uint8_t len = 0;
            int rc = sdo_download_req_len(cs, &len);
            if (rc != CAN_J1939_OK) {
                return CAN_J1939_ERR_INVALID;
            }
            tmp.kind = CANOPEN_SDO_DOWNLOAD_REQ;
            tmp.data_len = len;
            memcpy(tmp.data, frame->data + 4, len);
        }
    } else {
        if (cs == 0x60u) {
            tmp.kind = CANOPEN_SDO_DOWNLOAD_RESP;
        } else if (cs == 0x80u) {
            tmp.kind = CANOPEN_SDO_ABORT_RESP;
            tmp.abort_code = (uint32_t)frame->data[4] |
                             ((uint32_t)frame->data[5] << 8) |
                             ((uint32_t)frame->data[6] << 16) |
                             ((uint32_t)frame->data[7] << 24);
        } else {
            uint8_t len = 0;
            int rc = sdo_upload_resp_len(cs, &len);
            if (rc != CAN_J1939_OK) {
                return CAN_J1939_ERR_INVALID;
            }
            tmp.kind = CANOPEN_SDO_UPLOAD_RESP;
            tmp.data_len = len;
            memcpy(tmp.data, frame->data + 4, len);
        }
    }
    *out = tmp;
    return CAN_J1939_OK;
}

int canopen_sdo_parse_request(const can_frame_t *frame,
                              canopen_sdo_msg_t *out) {
    return sdo_parse_direction(frame, out, true);
}

int canopen_sdo_parse_response(const can_frame_t *frame,
                               canopen_sdo_msg_t *out) {
    return sdo_parse_direction(frame, out, false);
}

int canopen_sdo_parse(const can_frame_t *frame, canopen_sdo_msg_t *out) {
    if (frame == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (validate_frame_base(frame, true) != CAN_J1939_OK) {
        return CAN_J1939_ERR_INVALID;
    }
    if (frame->id > CANOPEN_SDO_REQUEST_BASE &&
        frame->id <= CANOPEN_SDO_REQUEST_BASE + CANOPEN_NMT_MAX_NODE) {
        return sdo_parse_direction(frame, out, true);
    }
    if (frame->id > CANOPEN_SDO_RESPONSE_BASE &&
        frame->id <= CANOPEN_SDO_RESPONSE_BASE + CANOPEN_NMT_MAX_NODE) {
        return sdo_parse_direction(frame, out, false);
    }
    return CAN_J1939_ERR_INVALID;
}

/* ------------------------------------------------------------------------- */
/* PDO                                                                       */
/* ------------------------------------------------------------------------- */

static uint64_t pdo_mask64(uint8_t bits) {
    if (bits >= 64u) {
        return ~0ull;
    }
    return (1ull << bits) - 1ull;
}

static int pdo_entry_span(const canopen_pdo_map_entry_t *entry,
                          uint32_t *out_start) {
    if (entry == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (entry->name == NULL || entry->name[0] == '\0' || entry->unit == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (entry->bit_length < 1u ||
        entry->bit_length > CANOPEN_PDO_MAX_BITS) {
        return CAN_J1939_ERR_INVALID;
    }
    if (entry->byte_offset >= 8u || entry->bit_offset >= 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint32_t start = (uint32_t)entry->byte_offset * 8u + entry->bit_offset;
    if (start + entry->bit_length > 64u) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!isfinite(entry->scale) || entry->scale <= 0.0) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!isfinite(entry->offset) || !isfinite(entry->min_value) ||
        !isfinite(entry->max_value)) {
        return CAN_J1939_ERR_INVALID;
    }
    if (entry->min_value > entry->max_value) {
        return CAN_J1939_ERR_INVALID;
    }
    if (out_start != NULL) {
        *out_start = start;
    }
    return CAN_J1939_OK;
}

int canopen_pdo_map_entry_validate(const canopen_pdo_map_entry_t *entry) {
    return pdo_entry_span(entry, NULL);
}

static int pdo_map_validate(const canopen_pdo_map_entry_t *map, size_t count) {
    if (map == NULL || count == 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    for (size_t i = 0; i < count; i++) {
        uint32_t start_i = 0;
        int rc = pdo_entry_span(&map[i], &start_i);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
        uint32_t end_i = start_i + map[i].bit_length;
        for (size_t j = 0; j < i; j++) {
            uint32_t start_j = 0;
            (void)pdo_entry_span(&map[j], &start_j);
            uint32_t end_j = start_j + map[j].bit_length;
            if (start_i < end_j && start_j < end_i) {
                return CAN_J1939_ERR_INVALID; /* overlapping mappings */
            }
        }
    }
    return CAN_J1939_OK;
}

static int pdo_base(canopen_pdo_kind_t kind, uint32_t *base) {
    switch (kind) {
    case CANOPEN_PDO_TPDO1:
        *base = 0x180u;
        return CAN_J1939_OK;
    case CANOPEN_PDO_TPDO2:
        *base = 0x280u;
        return CAN_J1939_OK;
    case CANOPEN_PDO_TPDO3:
        *base = 0x380u;
        return CAN_J1939_OK;
    case CANOPEN_PDO_TPDO4:
        *base = 0x400u;
        return CAN_J1939_OK;
    case CANOPEN_PDO_RPDO1:
        *base = 0x200u;
        return CAN_J1939_OK;
    case CANOPEN_PDO_RPDO2:
        *base = 0x300u;
        return CAN_J1939_OK;
    case CANOPEN_PDO_RPDO3:
        *base = 0x480u;
        return CAN_J1939_OK;
    case CANOPEN_PDO_RPDO4:
        *base = 0x500u;
        return CAN_J1939_OK;
    default:
        return CAN_J1939_ERR_INVALID;
    }
}

int canopen_pdo_cob_id(canopen_pdo_kind_t kind, uint8_t node,
                       uint32_t *out_id) {
    if (out_id == NULL || node == 0u || node > CANOPEN_NMT_MAX_NODE) {
        return CAN_J1939_ERR_INVALID;
    }
    uint32_t base = 0;
    int rc = pdo_base(kind, &base);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    *out_id = base + (uint32_t)node;
    return CAN_J1939_OK;
}

static bool pdo_id_recognized(uint32_t id) {
    for (int k = (int)CANOPEN_PDO_TPDO1; k <= (int)CANOPEN_PDO_RPDO4; k++) {
        uint32_t base = 0;
        if (pdo_base((canopen_pdo_kind_t)k, &base) != CAN_J1939_OK) {
            continue;
        }
        if (id > base && id <= base + CANOPEN_NMT_MAX_NODE) {
            return true;
        }
    }
    return false;
}

int canopen_pdo_build(canopen_pdo_kind_t kind, uint8_t node,
                      const uint8_t data[8], can_frame_t *out) {
    if (data == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    uint32_t id = 0;
    int rc = canopen_pdo_cob_id(kind, node, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    can_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.id = id;
    frame.extended = false;
    frame.rtr = false;
    frame.dlc = 8u;
    memcpy(frame.data, data, 8u);
    *out = frame;
    return CAN_J1939_OK;
}

int canopen_pdo_encode(const canopen_pdo_map_entry_t *map, size_t count,
                       const double *values, size_t value_count,
                       uint8_t data[8]) {
    if (data == NULL || values == NULL || value_count != count) {
        return CAN_J1939_ERR_INVALID;
    }
    int rc = pdo_map_validate(map, count);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    /* Pass 1: validate every physical value and rounded raw slot. */
    for (size_t i = 0; i < count; i++) {
        double value = values[i];
        if (!isfinite(value)) {
            return CAN_J1939_ERR_INVALID;
        }
        if (value < map[i].min_value || value > map[i].max_value) {
            return CAN_J1939_ERR_RANGE;
        }
        double raw_d = (value - map[i].offset) / map[i].scale;
        if (!isfinite(raw_d)) {
            return CAN_J1939_ERR_RANGE;
        }
        double rounded = floor(raw_d + 0.5);
        uint64_t mask = pdo_mask64(map[i].bit_length);
        if (!(rounded >= 0.0) || rounded > (double)mask) {
            return CAN_J1939_ERR_RANGE;
        }
    }
    /* Pass 2: assemble into a local 64-bit little-endian image. */
    uint64_t acc = 0;
    for (size_t i = 0; i < count; i++) {
        double raw_d = (values[i] - map[i].offset) / map[i].scale;
        uint32_t start = 0;
        (void)pdo_entry_span(&map[i], &start);
        uint64_t raw = (uint64_t)floor(raw_d + 0.5);
        uint64_t mask = pdo_mask64(map[i].bit_length);
        acc |= (raw & mask) << start;
    }
    for (uint32_t i = 0; i < 8u; i++) {
        data[i] = (uint8_t)((acc >> (8u * i)) & 0xFFu);
    }
    return CAN_J1939_OK;
}

int canopen_pdo_encode_frame(canopen_pdo_kind_t kind, uint8_t node,
                             const canopen_pdo_map_entry_t *map, size_t count,
                             const double *values, size_t value_count,
                             can_frame_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    uint32_t id = 0;
    int rc = canopen_pdo_cob_id(kind, node, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    uint8_t data[8];
    rc = canopen_pdo_encode(map, count, values, value_count, data);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    can_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.id = id;
    frame.extended = false;
    frame.rtr = false;
    frame.dlc = 8u;
    memcpy(frame.data, data, 8u);
    *out = frame;
    return CAN_J1939_OK;
}

int canopen_pdo_decode(const can_frame_t *frame,
                       const canopen_pdo_map_entry_t *map, size_t count,
                       double *out_values, size_t out_cap, size_t *out_count) {
    if (frame == NULL || out_count == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (validate_frame_base(frame, true) != CAN_J1939_OK ||
        !pdo_id_recognized(frame->id)) {
        return CAN_J1939_ERR_INVALID;
    }
    int rc = pdo_map_validate(map, count);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    if (count > out_cap || out_values == NULL) {
        return CAN_J1939_ERR_NO_SPACE;
    }
    uint64_t acc = 0;
    for (uint32_t i = 0; i < 8u; i++) {
        acc |= (uint64_t)frame->data[i] << (8u * i);
    }
    /* Pass 1: verify all decoded values are finite. */
    for (size_t i = 0; i < count; i++) {
        uint32_t start = 0;
        (void)pdo_entry_span(&map[i], &start);
        uint64_t raw = (acc >> start) & pdo_mask64(map[i].bit_length);
        double value = (double)raw * map[i].scale + map[i].offset;
        if (!isfinite(value)) {
            return CAN_J1939_ERR_RANGE;
        }
    }
    for (size_t i = 0; i < count; i++) {
        uint32_t start = 0;
        (void)pdo_entry_span(&map[i], &start);
        uint64_t raw = (acc >> start) & pdo_mask64(map[i].bit_length);
        out_values[i] = (double)raw * map[i].scale + map[i].offset;
    }
    *out_count = count;
    return CAN_J1939_OK;
}
