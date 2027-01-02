#include "can_j1939_codec.h"

#include <math.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Classic CAN frame                                                         */
/* ------------------------------------------------------------------------- */

int can_frame_validate(const can_frame_t *frame) {
    if (frame == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (frame->dlc > CAN_CLASSIC_MAX_DLC) {
        return CAN_J1939_ERR_INVALID;
    }
    if (frame->extended) {
        if (frame->id > CAN_CLASSIC_MAX_EXT_ID) {
            return CAN_J1939_ERR_RANGE;
        }
    } else {
        if (frame->id > CAN_CLASSIC_MAX_STD_ID) {
            return CAN_J1939_ERR_RANGE;
        }
    }
    return CAN_J1939_OK;
}

int can_frame_pack(const can_frame_t *frame, uint8_t *buf, size_t cap) {
    if (frame == NULL || buf == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    int rc = can_frame_validate(frame);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    size_t need = 5u + (size_t)frame->dlc;
    if (cap < need) {
        return CAN_J1939_ERR_NO_SPACE;
    }
    uint32_t hdr = frame->id & 0x1FFFFFFFu;
    if (frame->extended) {
        hdr |= 0x80000000u;
    }
    if (frame->rtr) {
        hdr |= 0x40000000u;
    }
    buf[0] = (uint8_t)(hdr >> 24);
    buf[1] = (uint8_t)(hdr >> 16);
    buf[2] = (uint8_t)(hdr >> 8);
    buf[3] = (uint8_t)hdr;
    buf[4] = frame->dlc;
    if (frame->rtr) {
        memset(buf + 5, 0, frame->dlc);
    } else if (frame->dlc > 0u) {
        memcpy(buf + 5, frame->data, frame->dlc);
    }
    return (int)need;
}

int can_frame_unpack(const uint8_t *buf, size_t len, can_frame_t *out) {
    if (buf == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (len < 5u) {
        return CAN_J1939_ERR_TRUNCATED;
    }
    uint32_t hdr = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
                   ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
    if ((hdr & 0x20000000u) != 0u) {
        /* Reserved bit 29 must be zero. */
        return CAN_J1939_ERR_INVALID;
    }
    uint8_t dlc = buf[4];
    if (dlc > CAN_CLASSIC_MAX_DLC) {
        return CAN_J1939_ERR_INVALID;
    }
    size_t need = 5u + (size_t)dlc;
    if (len < need) {
        return CAN_J1939_ERR_TRUNCATED;
    }
    if (len > need) {
        return CAN_J1939_ERR_TOO_LONG;
    }
    can_frame_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.extended = (hdr & 0x80000000u) != 0u;
    tmp.rtr = (hdr & 0x40000000u) != 0u;
    tmp.id = hdr & 0x1FFFFFFFu;
    tmp.dlc = dlc;
    if (!tmp.extended && tmp.id > CAN_CLASSIC_MAX_STD_ID) {
        return CAN_J1939_ERR_RANGE;
    }
    if (!tmp.rtr && dlc > 0u) {
        memcpy(tmp.data, buf + 5, dlc);
    }
    int rc = can_frame_validate(&tmp);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    *out = tmp;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* J1939 29-bit identifier                                                   */
/* ------------------------------------------------------------------------- */

int can_j1939_pgn_valid(uint32_t pgn) {
    if (pgn > 0x1FFFFu) {
        return CAN_J1939_ERR_PGN; /* bit 17 = EDP must be 0 */
    }
    uint8_t pf = (uint8_t)((pgn >> 8) & 0xFFu);
    if (pf < 240u && (pgn & 0xFFu) != 0u) {
        return CAN_J1939_ERR_PGN; /* PDU1 low byte must be zero */
    }
    return CAN_J1939_OK;
}

int can_j1939_id_decode(uint32_t id, can_j1939_id_t *out) {
    if (out == NULL || id > CAN_CLASSIC_MAX_EXT_ID) {
        return CAN_J1939_ERR_INVALID;
    }
    can_j1939_id_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.priority = (uint8_t)((id >> 26) & 0x7u);
    tmp.edp = (uint8_t)((id >> 25) & 0x1u);
    tmp.dp = (uint8_t)((id >> 24) & 0x1u);
    tmp.pf = (uint8_t)((id >> 16) & 0xFFu);
    tmp.ps = (uint8_t)((id >> 8) & 0xFFu);
    tmp.sa = (uint8_t)(id & 0xFFu);
    if (tmp.edp != 0u) {
        return CAN_J1939_ERR_PGN; /* EDP=1 is reserved: fail closed */
    }
    tmp.pdu1 = tmp.pf < 240u;
    tmp.pgn = ((uint32_t)tmp.dp << 16) | ((uint32_t)tmp.pf << 8) |
              (tmp.pdu1 ? 0u : (uint32_t)tmp.ps);
    *out = tmp;
    return CAN_J1939_OK;
}

int can_j1939_id_encode(const can_j1939_id_t *in, uint32_t *out_id) {
    if (in == NULL || out_id == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (in->priority > 7u || in->edp != 0u || in->dp > 1u) {
        return CAN_J1939_ERR_INVALID;
    }
    bool pdu1 = in->pf < 240u;
    if (in->pdu1 != pdu1) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_j1939_pgn_valid(in->pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint32_t expected = ((uint32_t)in->dp << 16) | ((uint32_t)in->pf << 8) |
                        (pdu1 ? 0u : (uint32_t)in->ps);
    if (in->pgn != expected) {
        return CAN_J1939_ERR_PGN;
    }
    uint32_t id = ((uint32_t)in->priority << 26) | ((uint32_t)in->edp << 25) |
                  ((uint32_t)in->dp << 24) | ((uint32_t)in->pf << 16) |
                  ((uint32_t)in->ps << 8) | (uint32_t)in->sa;
    *out_id = id;
    return CAN_J1939_OK;
}

int can_j1939_build_id(uint8_t priority, uint32_t pgn, uint8_t sa, uint8_t da,
                       uint32_t *out_id) {
    if (out_id == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (priority > 7u) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_j1939_pgn_valid(pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    uint8_t pf = (uint8_t)((pgn >> 8) & 0xFFu);
    uint8_t ps = 0u;
    if (pf < 240u) {
        ps = da; /* PDU1: PS carries destination address */
    } else {
        ps = (uint8_t)(pgn & 0xFFu); /* PDU2: PS carries group extension */
    }
    uint8_t dp = (uint8_t)((pgn >> 16) & 0x1u);
    uint32_t id = ((uint32_t)priority << 26) | ((uint32_t)dp << 24) |
                  ((uint32_t)pf << 16) | ((uint32_t)ps << 8) | (uint32_t)sa;
    *out_id = id;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Signal descriptors and bit-field helpers                                  */
/* ------------------------------------------------------------------------- */

int can_j1939_signal_desc_validate(const can_j1939_signal_desc_t *d) {
    if (d == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (d->name == NULL || d->name[0] == '\0') {
        return CAN_J1939_ERR_INVALID;
    }
    if (d->unit == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (d->endian != CAN_J1939_ENDIAN_LITTLE &&
        d->endian != CAN_J1939_ENDIAN_BIG) {
        return CAN_J1939_ERR_INVALID;
    }
    if (d->bit_length < 2u || d->bit_length > 32u) {
        return CAN_J1939_ERR_INVALID;
    }
    if (d->byte_offset >= 8u || d->bit_offset >= 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint32_t start = (uint32_t)d->byte_offset * 8u + (uint32_t)d->bit_offset;
    if (start + (uint32_t)d->bit_length > 64u) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!isfinite(d->scale) || d->scale <= 0.0) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!isfinite(d->offset) || !isfinite(d->min_value) ||
        !isfinite(d->max_value)) {
        return CAN_J1939_ERR_INVALID;
    }
    if (d->min_value > d->max_value) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_j1939_pgn_valid(d->pgn) != CAN_J1939_OK) {
        return CAN_J1939_ERR_PGN;
    }
    return CAN_J1939_OK;
}

static uint32_t raw_mask(uint8_t bits) {
    if (bits >= 32u) {
        return 0xFFFFFFFFu;
    }
    return (1u << bits) - 1u;
}

static uint64_t raw_mask64(uint8_t bits) {
    if (bits >= 64u) {
        return ~0ull;
    }
    return (1ull << bits) - 1ull;
}

static int field_get_le(const uint8_t data[8], const can_j1939_signal_desc_t *d,
                        uint32_t *raw) {
    uint32_t start = (uint32_t)d->byte_offset * 8u + (uint32_t)d->bit_offset;
    uint32_t need = (start + (uint32_t)d->bit_length + 7u) / 8u;
    if (need > 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint64_t acc = 0;
    for (uint32_t i = 0; i < need; i++) {
        acc |= (uint64_t)data[i] << (8u * i);
    }
    uint64_t value = (acc >> start) & raw_mask64(d->bit_length);
    *raw = (uint32_t)value;
    return CAN_J1939_OK;
}

static int field_put_le(uint8_t data[8], const can_j1939_signal_desc_t *d,
                        uint32_t raw) {
    uint32_t start = (uint32_t)d->byte_offset * 8u + (uint32_t)d->bit_offset;
    uint32_t need = (start + (uint32_t)d->bit_length + 7u) / 8u;
    if (need > 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint64_t acc = 0;
    for (uint32_t i = 0; i < need; i++) {
        acc |= (uint64_t)data[i] << (8u * i);
    }
    uint64_t mask = raw_mask64(d->bit_length) << start;
    acc = (acc & ~mask) | (((uint64_t)raw & raw_mask64(d->bit_length)) << start);
    for (uint32_t i = 0; i < need; i++) {
        data[i] = (uint8_t)(acc >> (8u * i));
    }
    return CAN_J1939_OK;
}

static int field_get_be(const uint8_t data[8], const can_j1939_signal_desc_t *d,
                        uint32_t *raw) {
    uint32_t start = (uint32_t)d->byte_offset * 8u + (uint32_t)d->bit_offset;
    uint32_t need = (start + (uint32_t)d->bit_length + 7u) / 8u;
    if (need > 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint64_t acc = 0;
    for (uint32_t i = 0; i < need; i++) {
        acc = (acc << 8) | (uint64_t)data[i];
    }
    uint32_t shift = need * 8u - start - (uint32_t)d->bit_length;
    uint64_t value = (acc >> shift) & raw_mask64(d->bit_length);
    *raw = (uint32_t)value;
    return CAN_J1939_OK;
}

static int field_put_be(uint8_t data[8], const can_j1939_signal_desc_t *d,
                        uint32_t raw) {
    uint32_t start = (uint32_t)d->byte_offset * 8u + (uint32_t)d->bit_offset;
    uint32_t need = (start + (uint32_t)d->bit_length + 7u) / 8u;
    if (need > 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint64_t acc = 0;
    for (uint32_t i = 0; i < need; i++) {
        acc = (acc << 8) | (uint64_t)data[i];
    }
    uint32_t shift = need * 8u - start - (uint32_t)d->bit_length;
    uint64_t mask = raw_mask64(d->bit_length) << shift;
    acc = (acc & ~mask) | (((uint64_t)raw & raw_mask64(d->bit_length)) << shift);
    for (uint32_t i = 0; i < need; i++) {
        uint32_t byte_index = need - 1u - i;
        data[byte_index] = (uint8_t)(acc & 0xFFu);
        acc >>= 8;
    }
    return CAN_J1939_OK;
}

static int frame_j1939_decode(const can_frame_t *frame, can_j1939_id_t *id) {
    if (frame == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_frame_validate(frame) != CAN_J1939_OK) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!frame->extended || frame->rtr || frame->dlc != 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    return can_j1939_id_decode(frame->id, id);
}

int can_j1939_signal_decode(const can_frame_t *frame,
                            const can_j1939_signal_desc_t *desc,
                            can_j1939_signal_value_t *out) {
    if (frame == NULL || desc == NULL || out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_j1939_signal_desc_validate(desc) != CAN_J1939_OK) {
        return CAN_J1939_ERR_INVALID;
    }
    can_j1939_id_t id;
    int rc = frame_j1939_decode(frame, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    if (id.pgn != desc->pgn) {
        return CAN_J1939_ERR_PGN;
    }
    uint32_t raw = 0;
    if (desc->endian == CAN_J1939_ENDIAN_LITTLE) {
        rc = field_get_le(frame->data, desc, &raw);
    } else {
        rc = field_get_be(frame->data, desc, &raw);
    }
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    uint32_t mask = raw_mask(desc->bit_length);
    can_j1939_signal_value_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.desc = desc;
    tmp.raw = raw;
    if (raw == mask) {
        tmp.status = CAN_J1939_SIG_NOT_AVAILABLE;
        tmp.value = 0.0;
    } else if (raw == mask - 1u) {
        tmp.status = CAN_J1939_SIG_ERROR;
        tmp.value = 0.0;
    } else {
        double value = (double)raw * desc->scale + desc->offset;
        if (!isfinite(value)) {
            return CAN_J1939_ERR_RANGE;
        }
        tmp.status = CAN_J1939_SIG_OK;
        tmp.value = value;
    }
    *out = tmp;
    return CAN_J1939_OK;
}

int can_j1939_signal_encode(uint8_t data[8], const can_j1939_signal_desc_t *desc,
                            double value) {
    if (data == NULL || desc == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (can_j1939_signal_desc_validate(desc) != CAN_J1939_OK) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!isfinite(value)) {
        return CAN_J1939_ERR_INVALID;
    }
    if (value < desc->min_value || value > desc->max_value) {
        return CAN_J1939_ERR_RANGE;
    }
    double raw_d = (value - desc->offset) / desc->scale;
    if (!isfinite(raw_d)) {
        return CAN_J1939_ERR_RANGE;
    }
    double rounded = floor(raw_d + 0.5);
    uint32_t mask = raw_mask(desc->bit_length);
    uint32_t max_valid = mask - 2u;
    if (!(rounded >= 0.0) || rounded > (double)max_valid) {
        return CAN_J1939_ERR_RANGE;
    }
    uint32_t raw = (uint32_t)rounded;
    if (desc->endian == CAN_J1939_ENDIAN_LITTLE) {
        return field_put_le(data, desc, raw);
    }
    return field_put_be(data, desc, raw);
}

int can_j1939_decode_table(const can_frame_t *frame,
                           const can_j1939_signal_desc_t *table, size_t count,
                           can_j1939_signal_value_t *out, size_t out_cap,
                           size_t *out_count) {
    if (frame == NULL || out_count == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (table == NULL && count > 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    for (size_t i = 0; i < count; i++) {
        if (can_j1939_signal_desc_validate(&table[i]) != CAN_J1939_OK) {
            return CAN_J1939_ERR_INVALID;
        }
    }
    can_j1939_id_t id;
    int rc = frame_j1939_decode(frame, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    size_t matches = 0;
    for (size_t i = 0; i < count; i++) {
        if (table[i].pgn == id.pgn) {
            matches++;
        }
    }
    if (matches > out_cap || (matches > 0u && out == NULL)) {
        return CAN_J1939_ERR_NO_SPACE;
    }
    /* Pass 1: verify every matching decode succeeds so a later failure cannot
     * leave a partially written output table. */
    for (size_t i = 0; i < count; i++) {
        if (table[i].pgn != id.pgn) {
            continue;
        }
        can_j1939_signal_value_t tmp;
        rc = can_j1939_signal_decode(frame, &table[i], &tmp);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
    }
    size_t written = 0;
    for (size_t i = 0; i < count; i++) {
        if (table[i].pgn != id.pgn) {
            continue;
        }
        rc = can_j1939_signal_decode(frame, &table[i], &out[written]);
        if (rc != CAN_J1939_OK) {
            return rc; /* unreachable after pass 1; kept fail-closed */
        }
        written++;
    }
    *out_count = written;
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Built-in J1939-71 signal subset (6 PGNs)                                  */
/*                                                                           */
/* Byte numbers in the comments below are 1-based (SAE J1939-71); descriptor */
/* offsets are 0-based into data[8]. Raw values all-ones and all-ones-minus- */
/* one are reserved as Not Available / Error, so encode range caps at       */
/* mask - 2.                                                                 */
/* ------------------------------------------------------------------------- */

/* EEC1 61444 (0xF004)                                                        */
/* ET1 65262 (0xFEEE), LFE 65266 (0xFEF2), EFL/P1 65263 (0xFEEF),            */
/* IC1 65270 (0xFEF6), CCVS 65265 (0xFEF1).                                   */
/*                                                                           */
/* Each descriptor's bit_offset is 0 and all fields are little-endian.       */
static const can_j1939_signal_desc_t kBuiltinSignals[] = {
    /* EEC1 Engine Speed: bytes 4-5 LE u16, 0.125 rpm/bit.
     * 1500 rpm -> raw 1500/0.125 = 12000 = 0x2EE0 (LE E0 2E). */
    {0xF004u, "engine_speed", 3u, 0u, 16u, CAN_J1939_ENDIAN_LITTLE, 0.125, 0.0,
     0.0, 8191.625, "rpm"},
    /* EEC1 Actual Engine Torque: byte 3, 1 %/bit offset -125.
     * 50 % -> raw 50+125 = 175 = 0xAF. */
    {0xF004u, "actual_torque", 2u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 1.0, -125.0,
     -125.0, 128.0, "%"},
    /* EEC1 Drivers Demand Engine Percent Torque: byte 2, 1 %/bit offset -125.
     * 40 % -> raw 40+125 = 165 = 0xA5. */
    {0xF004u, "demanded_torque", 1u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 1.0,
     -125.0, -125.0, 128.0, "%"},
    /* ET1 Engine Coolant Temp: byte 1, 1 degC/bit offset -40.
     * 90 degC -> raw 90+40 = 130 = 0x82. */
    {0xFEEEu, "coolant_temp", 0u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 1.0, -40.0,
     -40.0, 213.0, "degC"},
    /* ET1 Engine Oil Temp: bytes 3-4 LE u16, 0.03125 degC/bit offset -273.
     * 100 degC -> raw (100+273)/0.03125 = 373*32 = 11936 = 0x2EA0 (LE A0 2E). */
    {0xFEEEu, "oil_temp", 2u, 0u, 16u, CAN_J1939_ENDIAN_LITTLE, 0.03125, -273.0,
     -273.0, 1774.90625, "degC"},
    /* LFE Engine Fuel Rate: bytes 1-2 LE u16, 0.05 L/h/bit.
     * 25.0 L/h -> raw 25/0.05 = 500 = 0x01F4 (LE F4 01). */
    {0xFEF2u, "fuel_rate", 0u, 0u, 16u, CAN_J1939_ENDIAN_LITTLE, 0.05, 0.0, 0.0,
     3276.65, "L/h"},
    /* LFE Accelerator Pedal Position 1: byte 7, 0.4 %/bit.
     * 50 % -> raw 50/0.4 = 125 = 0x7D. */
    {0xFEF2u, "throttle_position", 6u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 0.4, 0.0,
     0.0, 101.2, "%"},
    /* EFL/P1 Engine Oil Pressure: byte 4, 4 kPa/bit.
     * 400 kPa -> raw 400/4 = 100 = 0x64. */
    {0xFEEFu, "oil_pressure", 3u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 4.0, 0.0, 0.0,
     1012.0, "kPa"},
    /* EFL/P1 Engine Coolant Level: byte 8, 0.4 %/bit. */
    {0xFEEFu, "coolant_level", 7u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 0.4, 0.0,
     0.0, 101.2, "%"},
    /* IC1 Boost Pressure: byte 2, 2 kPa/bit. */
    {0xFEF6u, "boost_pressure", 1u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 2.0, 0.0,
     0.0, 506.0, "kPa"},
    /* IC1 Intake Manifold 1 Temperature: byte 3, 1 degC/bit offset -40. */
    {0xFEF6u, "intake_temp", 2u, 0u, 8u, CAN_J1939_ENDIAN_LITTLE, 1.0, -40.0,
     -40.0, 213.0, "degC"},
    /* CCVS Wheel-Based Vehicle Speed: bytes 2-3 LE u16, (1/256) km/h/bit.
     * 80 km/h -> raw 80*256 = 20480 = 0x5000 (LE 00 50). */
    {0xFEF1u, "vehicle_speed", 1u, 0u, 16u, CAN_J1939_ENDIAN_LITTLE,
     0.00390625, 0.0, 0.0, 255.98828125, "km/h"},
};

const can_j1939_signal_desc_t *can_j1939_builtin_signals(size_t *count) {
    if (count != NULL) {
        *count = sizeof(kBuiltinSignals) / sizeof(kBuiltinSignals[0]);
    }
    return kBuiltinSignals;
}

const can_j1939_signal_desc_t *can_j1939_builtin_find(const char *name) {
    if (name == NULL) {
        return NULL;
    }
    size_t count = 0;
    const can_j1939_signal_desc_t *table = can_j1939_builtin_signals(&count);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(table[i].name, name) == 0) {
            return &table[i];
        }
    }
    return NULL;
}
