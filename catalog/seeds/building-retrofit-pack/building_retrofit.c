/* building-retrofit-pack core implementation (pure C11, no heap, no IO).
 *
 * BACnet/IP subset (BVLC 0x81 + NPDU v1 + APDU subset) and a loopback
 * device that exchanges real encoded bytes in-process.  See the header for
 * the honest boundary: not a complete BACnet stack, not certified, no
 * segmentation/COV/routing/BACnet-SC/authentication.
 */
#include "building_retrofit.h"

#include <string.h>

_Static_assert(sizeof(float) == 4, "IEEE 754 32-bit float required");

const char *br_err_name(br_err_t err) {
    /* Table-driven lookup (OCP): br_err_t is contiguous 0..BR_ERR_FULL, so the
     * enum value indexes the table directly.  A new error code is one table
     * row, not another switch arm.  A NULL row (enumerator added without its
     * row) or an out-of-range value falls back to "UNKNOWN", which is exactly
     * what the old switch's default arm guaranteed: never NULL. */
    static const char *const k_names[BR_ERR_FULL + 1] = {
        [BR_OK] = "OK",
        [BR_ERR_INVALID_ARG] = "INVALID_ARG",
        [BR_ERR_BUFFER_SMALL] = "BUFFER_SMALL",
        [BR_ERR_TRUNCATED] = "TRUNCATED",
        [BR_ERR_BVLC] = "BVLC",
        [BR_ERR_NPDU] = "NPDU",
        [BR_ERR_APDU] = "APDU",
        [BR_ERR_DECODE] = "DECODE",
        [BR_ERR_UNSUPPORTED] = "UNSUPPORTED",
        [BR_ERR_TIMEOUT] = "TIMEOUT",
        [BR_ERR_BACNET_ERROR] = "BACNET_ERROR",
        [BR_ERR_REJECT] = "REJECT",
        [BR_ERR_ABORT] = "ABORT",
        [BR_ERR_READBACK_MISMATCH] = "READBACK_MISMATCH",
        [BR_ERR_ROLLBACK_FAILED] = "ROLLBACK_FAILED",
        [BR_ERR_MODBUS_SCALE] = "MODBUS_SCALE",
        [BR_ERR_MODBUS_RANGE] = "MODBUS_RANGE",
        [BR_ERR_CONFIG] = "CONFIG",
        [BR_ERR_INSTANCE_MISMATCH] = "INSTANCE_MISMATCH",
        [BR_ERR_NOT_FOUND] = "NOT_FOUND",
        [BR_ERR_FULL] = "FULL",
    };
    unsigned idx = (unsigned)err;
    if (idx <= BR_ERR_FULL && k_names[idx] != NULL) return k_names[idx];
    return "UNKNOWN";
}

/* ------------------------------------------------------------------ */
/* Value helpers                                                       */
/* ------------------------------------------------------------------ */

br_value_t br_value_real(float value) {
    br_value_t out;
    memset(&out, 0, sizeof(out));
    out.type = BR_VAL_REAL;
    out.v.real = value;
    return out;
}

br_value_t br_value_unsigned(uint32_t value) {
    br_value_t out;
    memset(&out, 0, sizeof(out));
    out.type = BR_VAL_UNSIGNED;
    out.v.u32 = value;
    return out;
}

br_value_t br_value_enumerated(uint32_t value) {
    br_value_t out;
    memset(&out, 0, sizeof(out));
    out.type = BR_VAL_ENUMERATED;
    out.v.u32 = value;
    return out;
}

br_value_t br_value_boolean(bool value) {
    br_value_t out;
    memset(&out, 0, sizeof(out));
    out.type = BR_VAL_BOOLEAN;
    out.v.boolean = value;
    return out;
}

bool br_value_equal(const br_value_t *a, const br_value_t *b) {
    if (!a || !b || a->type != b->type) return false;
    switch (a->type) {
    case BR_VAL_REAL: return a->v.real == b->v.real;
    case BR_VAL_UNSIGNED:
    case BR_VAL_ENUMERATED: return a->v.u32 == b->v.u32;
    case BR_VAL_BOOLEAN: return a->v.boolean == b->v.boolean;
    default: return false;
    }
}

/* ------------------------------------------------------------------ */
/* Byte helpers                                                        */
/* ------------------------------------------------------------------ */

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t br_float_to_bits(float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    return bits;
}

static float br_bits_to_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static bool br_finite(double x) {
    return x == x && x <= 1e308 && x >= -1e308;
}

/* ------------------------------------------------------------------ */
/* Bounded writer                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    bool ok;
} br_writer_t;

static void writer_init(br_writer_t *w, uint8_t *buf, size_t cap,
                        uint8_t bvlc_type) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->ok = (buf != NULL && cap >= 4);
    if (!w->ok) return;
    w->buf[w->len++] = 0x81;
    w->buf[w->len++] = bvlc_type;
    w->buf[w->len++] = 0;
    w->buf[w->len++] = 0;
}

static void w_u8(br_writer_t *w, uint8_t v) {
    if (!w->ok) return;
    if (w->len >= w->cap) {
        w->ok = false;
        return;
    }
    w->buf[w->len++] = v;
}

static void w_u16be(br_writer_t *w, uint16_t v) {
    w_u8(w, (uint8_t)(v >> 8));
    w_u8(w, (uint8_t)(v & 0xFFu));
}

static void w_u32be(br_writer_t *w, uint32_t v) {
    w_u8(w, (uint8_t)(v >> 24));
    w_u8(w, (uint8_t)((v >> 16) & 0xFFu));
    w_u8(w, (uint8_t)((v >> 8) & 0xFFu));
    w_u8(w, (uint8_t)(v & 0xFFu));
}

static br_err_t writer_finish(br_writer_t *w, size_t *out_len) {
    if (!out_len) return BR_ERR_INVALID_ARG;
    if (!w->ok) return BR_ERR_BUFFER_SMALL;
    if (w->len > BR_FRAME_MAX || w->len > 0xFFFFu) return BR_ERR_BUFFER_SMALL;
    w->buf[2] = (uint8_t)(w->len >> 8);
    w->buf[3] = (uint8_t)(w->len & 0xFFu);
    *out_len = w->len;
    return BR_OK;
}

/* Encode one application-tagged value (Real/Unsigned/Enumerated/Boolean).
 * Boolean uses the L/V/T field itself as the value (0x10 false, 0x11 true). */
static br_err_t w_app_value(br_writer_t *w, const br_value_t *v) {
    if (!v) return BR_ERR_INVALID_ARG;
    switch (v->type) {
    case BR_VAL_REAL:
        w_u8(w, 0x44u);
        w_u32be(w, br_float_to_bits(v->v.real));
        return BR_OK;
    case BR_VAL_UNSIGNED:
        if (v->v.u32 <= 0xFFu) {
            w_u8(w, 0x21u);
            w_u8(w, (uint8_t)v->v.u32);
        } else if (v->v.u32 <= 0xFFFFu) {
            w_u8(w, 0x22u);
            w_u16be(w, (uint16_t)v->v.u32);
        } else {
            w_u8(w, 0x24u);
            w_u32be(w, v->v.u32);
        }
        return BR_OK;
    case BR_VAL_ENUMERATED:
        if (v->v.u32 <= 0xFFu) {
            w_u8(w, 0x91u);
            w_u8(w, (uint8_t)v->v.u32);
        } else if (v->v.u32 <= 0xFFFFu) {
            w_u8(w, 0x92u);
            w_u16be(w, (uint16_t)v->v.u32);
        } else {
            w_u8(w, 0x94u);
            w_u32be(w, v->v.u32);
        }
        return BR_OK;
    case BR_VAL_BOOLEAN:
        w_u8(w, v->v.boolean ? 0x11u : 0x10u);
        return BR_OK;
    default:
        return BR_ERR_INVALID_ARG;
    }
}

/* Decode one application-tagged value at *pos; *pos advances on success and
 * is left unchanged on error. */
static br_err_t decode_app_value(const uint8_t *buf, size_t len, size_t *pos,
                                 br_value_t *out) {
    if (!buf || !pos || !out) return BR_ERR_INVALID_ARG;
    if (*pos >= len) return BR_ERR_TRUNCATED;
    uint8_t tag = buf[*pos];
    if ((tag & 0x08u) != 0) return BR_ERR_DECODE; /* must be application tag */
    uint8_t num = (uint8_t)((tag >> 4) & 0x0Fu);
    uint8_t lvt = (uint8_t)(tag & 0x07u);
    size_t p = *pos + 1;
    switch (num) {
    case 4: { /* Real: exactly 4 bytes, IEEE754 big-endian */
        if (lvt != 4u) return BR_ERR_DECODE;
        if (len - p < 4) return BR_ERR_TRUNCATED;
        out->type = BR_VAL_REAL;
        out->v.real = br_bits_to_float(rd_u32(buf + p));
        *pos = p + 4;
        return BR_OK;
    }
    case 2: { /* Unsigned: 1, 2 or 4 bytes */
        if (lvt != 1u && lvt != 2u && lvt != 4u) return BR_ERR_DECODE;
        if (len - p < lvt) return BR_ERR_TRUNCATED;
        uint32_t v = 0;
        for (size_t i = 0; i < lvt; i++) v = (v << 8) | buf[p + i];
        out->type = BR_VAL_UNSIGNED;
        out->v.u32 = v;
        *pos = p + lvt;
        return BR_OK;
    }
    case 9: { /* Enumerated: 1, 2 or 4 bytes */
        if (lvt != 1u && lvt != 2u && lvt != 4u) return BR_ERR_DECODE;
        if (len - p < lvt) return BR_ERR_TRUNCATED;
        uint32_t v = 0;
        for (size_t i = 0; i < lvt; i++) v = (v << 8) | buf[p + i];
        out->type = BR_VAL_ENUMERATED;
        out->v.u32 = v;
        *pos = p + lvt;
        return BR_OK;
    }
    case 1: { /* Boolean: L/V/T nibble is the value, no payload */
        if (lvt > 1u) return BR_ERR_DECODE;
        out->type = BR_VAL_BOOLEAN;
        out->v.boolean = (lvt == 1u);
        *pos = p;
        return BR_OK;
    }
    default:
        return BR_ERR_UNSUPPORTED;
    }
}

/* Validate BVLC + NPDU header of a response frame (no DNET/SNET). */
static br_err_t frame_open(const uint8_t *buf, size_t len, size_t *apdu_off) {
    if (!buf || !apdu_off) return BR_ERR_INVALID_ARG;
    if (len < 6) return BR_ERR_TRUNCATED;
    if (len > BR_FRAME_MAX) return BR_ERR_BVLC;
    if (buf[0] != 0x81u) return BR_ERR_BVLC;
    if (buf[1] != 0x0Au && buf[1] != 0x0Bu) return BR_ERR_BVLC;
    uint16_t declared = rd_u16(buf + 2);
    if ((size_t)declared != len) return BR_ERR_BVLC;
    if (buf[4] != 0x01u) return BR_ERR_NPDU;
    uint8_t ctrl = buf[5];
    if ((ctrl & 0x80u) != 0 || (ctrl & 0x20u) != 0 || (ctrl & 0x10u) != 0)
        return BR_ERR_NPDU;
    *apdu_off = 6;
    return BR_OK;
}

/* ------------------------------------------------------------------ */
/* Request encoders                                                    */
/* ------------------------------------------------------------------ */

br_err_t br_bacnet_encode_who_is(uint8_t *buf, size_t cap, size_t *out_len) {
    if (!buf || !out_len) return BR_ERR_INVALID_ARG;
    br_writer_t w;
    writer_init(&w, buf, cap, 0x0Bu); /* Original-Broadcast-NPDU */
    /* NPDU: version 1, control 0x20 (DNET present), DNET broadcast 0xFFFF,
     * DLEN 0, hop count 0xFF. */
    w_u8(&w, 0x01u);
    w_u8(&w, 0x20u);
    w_u16be(&w, 0xFFFFu);
    w_u8(&w, 0x00u);
    w_u8(&w, 0xFFu);
    /* APDU: unconfirmed-request (0x10), Who-Is (0x08). */
    w_u8(&w, 0x10u);
    w_u8(&w, 0x08u);
    return writer_finish(&w, out_len);
}

br_err_t br_bacnet_encode_i_am(uint8_t *buf, size_t cap, size_t *out_len,
                               const br_i_am_t *iam) {
    if (!buf || !out_len || !iam) return BR_ERR_INVALID_ARG;
    if (iam->instance > BR_INSTANCE_MAX) return BR_ERR_INVALID_ARG;
    br_writer_t w;
    writer_init(&w, buf, cap, 0x0Au); /* Original-Unicast-NPDU */
    w_u8(&w, 0x01u);                  /* NPDU version */
    w_u8(&w, 0x00u);                  /* NPDU control */
    w_u8(&w, 0x10u);                  /* unconfirmed-request */
    w_u8(&w, 0x00u);                  /* I-Am */
    /* object identifier: application tag 12 (0xC4), device type 8. */
    w_u8(&w, 0xC4u);
    w_u32be(&w, ((uint32_t)BR_OBJ_DEVICE << 22) | iam->instance);
    br_value_t v = br_value_unsigned(iam->max_apdu);
    br_err_t err = w_app_value(&w, &v);
    if (err != BR_OK) return err;
    v = br_value_enumerated(iam->segmentation);
    err = w_app_value(&w, &v);
    if (err != BR_OK) return err;
    v = br_value_unsigned(iam->vendor_id);
    err = w_app_value(&w, &v);
    if (err != BR_OK) return err;
    return writer_finish(&w, out_len);
}

br_err_t br_bacnet_decode_i_am(const uint8_t *buf, size_t len,
                               br_i_am_t *out) {
    if (!buf || !out) return BR_ERR_INVALID_ARG;
    size_t pos = 0;
    br_err_t err = frame_open(buf, len, &pos);
    if (err != BR_OK) return err;
    if (len - pos < 2) return BR_ERR_TRUNCATED;
    if (buf[pos] != 0x10u || buf[pos + 1] != 0x00u) return BR_ERR_APDU;
    pos += 2;
    if (pos >= len) return BR_ERR_TRUNCATED;
    if (buf[pos] != 0xC4u) return BR_ERR_DECODE; /* application tag 12, len 4 */
    pos++;
    if (len - pos < 4) return BR_ERR_TRUNCATED;
    uint32_t objid = rd_u32(buf + pos);
    pos += 4;
    if ((objid >> 22) != BR_OBJ_DEVICE) return BR_ERR_DECODE;
    br_i_am_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.instance = objid & BR_INSTANCE_MAX;
    br_value_t v;
    err = decode_app_value(buf, len, &pos, &v);
    if (err != BR_OK) return err;
    if (v.type != BR_VAL_UNSIGNED || v.v.u32 > 0xFFFFu) return BR_ERR_DECODE;
    tmp.max_apdu = (uint16_t)v.v.u32;
    err = decode_app_value(buf, len, &pos, &v);
    if (err != BR_OK) return err;
    if (v.type != BR_VAL_ENUMERATED || v.v.u32 > 0xFFu) return BR_ERR_DECODE;
    tmp.segmentation = (uint8_t)v.v.u32;
    err = decode_app_value(buf, len, &pos, &v);
    if (err != BR_OK) return err;
    if (v.type != BR_VAL_UNSIGNED || v.v.u32 > 0xFFFFu) return BR_ERR_DECODE;
    tmp.vendor_id = (uint16_t)v.v.u32;
    if (pos != len) return BR_ERR_DECODE;
    *out = tmp;
    return BR_OK;
}

br_err_t br_bacnet_encode_read_property(uint8_t *buf, size_t cap,
                                        size_t *out_len, uint8_t invoke_id,
                                        uint32_t obj_type, uint32_t instance,
                                        uint32_t property_id) {
    if (!buf || !out_len) return BR_ERR_INVALID_ARG;
    if (obj_type > 1023u || instance > BR_INSTANCE_MAX || property_id > 0xFFu)
        return BR_ERR_INVALID_ARG;
    br_writer_t w;
    writer_init(&w, buf, cap, 0x0Au);
    w_u8(&w, 0x01u); /* NPDU version */
    w_u8(&w, 0x04u); /* NPDU control: expecting reply */
    w_u8(&w, 0x00u); /* confirmed-request */
    w_u8(&w, 0x05u); /* max-segments/max-APDU accepted (subset opaque) */
    w_u8(&w, invoke_id);
    w_u8(&w, (uint8_t)BR_SERVICE_READ_PROPERTY);
    /* [0] object identifier: context tag 0, length 4. */
    w_u8(&w, 0x0Cu);
    w_u32be(&w, (obj_type << 22) | instance);
    /* [1] property identifier: context tag 1, length 1. */
    w_u8(&w, 0x19u);
    w_u8(&w, (uint8_t)property_id);
    return writer_finish(&w, out_len);
}

br_err_t br_bacnet_encode_write_property(uint8_t *buf, size_t cap,
                                         size_t *out_len, uint8_t invoke_id,
                                         uint32_t obj_type, uint32_t instance,
                                         uint32_t property_id,
                                         const br_value_t *value,
                                         uint8_t priority) {
    if (!buf || !out_len || !value) return BR_ERR_INVALID_ARG;
    if (obj_type > 1023u || instance > BR_INSTANCE_MAX || property_id > 0xFFu)
        return BR_ERR_INVALID_ARG;
    if (priority > 16u) return BR_ERR_INVALID_ARG;
    br_writer_t w;
    writer_init(&w, buf, cap, 0x0Au);
    w_u8(&w, 0x01u);
    w_u8(&w, 0x04u);
    w_u8(&w, 0x00u);
    w_u8(&w, 0x05u);
    w_u8(&w, invoke_id);
    w_u8(&w, (uint8_t)BR_SERVICE_WRITE_PROPERTY);
    w_u8(&w, 0x0Cu);
    w_u32be(&w, (obj_type << 22) | instance);
    w_u8(&w, 0x19u);
    w_u8(&w, (uint8_t)property_id);
    /* [3] property value: constructed opening tag 0x3E, value, closing 0x3F. */
    w_u8(&w, 0x3Eu);
    br_err_t err = w_app_value(&w, value);
    if (err != BR_OK) return err;
    w_u8(&w, 0x3Fu);
    /* Optional [4] priority: context tag 4, length 1. */
    if (priority != 0u) {
        w_u8(&w, 0x49u);
        w_u8(&w, priority);
    }
    return writer_finish(&w, out_len);
}

/* ------------------------------------------------------------------ */
/* Response encoders (device side)                                     */
/* ------------------------------------------------------------------ */

static br_err_t encode_complex_ack(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint8_t invoke_id, uint32_t obj_type,
                                   uint32_t instance, uint32_t property_id,
                                   const br_value_t *value) {
    if (!buf || !out_len || !value) return BR_ERR_INVALID_ARG;
    if (obj_type > 1023u || instance > BR_INSTANCE_MAX || property_id > 0xFFu)
        return BR_ERR_INVALID_ARG;
    br_writer_t w;
    writer_init(&w, buf, cap, 0x0Au);
    w_u8(&w, 0x01u);
    w_u8(&w, 0x00u);
    w_u8(&w, 0x30u); /* ComplexACK */
    w_u8(&w, invoke_id);
    w_u8(&w, (uint8_t)BR_SERVICE_READ_PROPERTY);
    w_u8(&w, 0x0Cu);
    w_u32be(&w, (obj_type << 22) | instance);
    w_u8(&w, 0x19u);
    w_u8(&w, (uint8_t)property_id);
    w_u8(&w, 0x3Eu);
    br_err_t err = w_app_value(&w, value);
    if (err != BR_OK) return err;
    w_u8(&w, 0x3Fu);
    return writer_finish(&w, out_len);
}

static br_err_t encode_simple_ack(uint8_t *buf, size_t cap, size_t *out_len,
                                  uint8_t invoke_id, uint8_t service) {
    if (!buf || !out_len) return BR_ERR_INVALID_ARG;
    br_writer_t w;
    writer_init(&w, buf, cap, 0x0Au);
    w_u8(&w, 0x01u);
    w_u8(&w, 0x00u);
    w_u8(&w, 0x20u); /* SimpleACK */
    w_u8(&w, invoke_id);
    w_u8(&w, service);
    return writer_finish(&w, out_len);
}

static br_err_t encode_error(uint8_t *buf, size_t cap, size_t *out_len,
                             uint8_t invoke_id, uint8_t service,
                             uint8_t error_class, uint8_t error_code) {
    if (!buf || !out_len) return BR_ERR_INVALID_ARG;
    br_writer_t w;
    writer_init(&w, buf, cap, 0x0Au);
    w_u8(&w, 0x01u);
    w_u8(&w, 0x00u);
    w_u8(&w, 0x50u); /* Error */
    w_u8(&w, invoke_id);
    w_u8(&w, service);
    w_u8(&w, 0x91u); /* error-class: enumerated application tag 9, len 1 */
    w_u8(&w, error_class);
    w_u8(&w, 0x91u); /* error-code: enumerated application tag 9, len 1 */
    w_u8(&w, error_code);
    return writer_finish(&w, out_len);
}

/* ------------------------------------------------------------------ */
/* Response decoders                                                   */
/* ------------------------------------------------------------------ */

br_err_t br_bacnet_decode_apdu(const uint8_t *buf, size_t len,
                               br_bacnet_apdu_t *out) {
    if (!buf || !out) return BR_ERR_INVALID_ARG;
    size_t off = 0;
    br_err_t err = frame_open(buf, len, &off);
    if (err != BR_OK) return err;
    if (off >= len) return BR_ERR_TRUNCATED;
    uint8_t pdu = buf[off];
    uint8_t ptype = (uint8_t)((pdu >> 4) & 0x0Fu);
    br_bacnet_apdu_t tmp;
    memset(&tmp, 0, sizeof(tmp));

    if (ptype == 2u) { /* SimpleACK */
        if (len < off + 3) return BR_ERR_TRUNCATED;
        if (len != off + 3) return BR_ERR_DECODE;
        tmp.kind = BR_APDU_SIMPLE_ACK;
        tmp.invoke_id = buf[off + 1];
        tmp.service_choice = buf[off + 2];
        *out = tmp;
        return BR_OK;
    }
    if (ptype == 3u) { /* ComplexACK (ReadProperty-ACK layout) */
        if (len < off + 3) return BR_ERR_TRUNCATED;
        tmp.invoke_id = buf[off + 1];
        tmp.service_choice = buf[off + 2];
        if (tmp.service_choice != (uint8_t)BR_SERVICE_READ_PROPERTY)
            return BR_ERR_UNSUPPORTED;
        size_t q = off + 3;
        if (q >= len) return BR_ERR_TRUNCATED;
        if (buf[q] != 0x0Cu) return BR_ERR_DECODE;
        q++;
        if (len - q < 4) return BR_ERR_TRUNCATED;
        uint32_t objid = rd_u32(buf + q);
        q += 4;
        tmp.obj_type = objid >> 22;
        tmp.obj_instance = objid & BR_INSTANCE_MAX;
        if (q >= len) return BR_ERR_TRUNCATED;
        if (buf[q] != 0x19u) return BR_ERR_DECODE;
        q++;
        if (q >= len) return BR_ERR_TRUNCATED;
        tmp.property_id = buf[q];
        q++;
        if (q >= len) return BR_ERR_TRUNCATED;
        if (buf[q] != 0x3Eu) return BR_ERR_DECODE;
        q++;
        err = decode_app_value(buf, len, &q, &tmp.value);
        if (err != BR_OK) return err;
        if (q >= len) return BR_ERR_TRUNCATED;
        if (buf[q] != 0x3Fu) return BR_ERR_DECODE;
        q++;
        if (q != len) return BR_ERR_DECODE;
        tmp.kind = BR_APDU_COMPLEX_ACK;
        *out = tmp;
        return BR_OK;
    }
    if (ptype == 5u) { /* Error */
        if (len < off + 7) return BR_ERR_TRUNCATED;
        if (len != off + 7) return BR_ERR_DECODE;
        /* error-class / error-code are enumerated application tags (0x91). */
        if (buf[off + 3] != 0x91u || buf[off + 5] != 0x91u) return BR_ERR_DECODE;
        tmp.kind = BR_APDU_ERROR;
        tmp.invoke_id = buf[off + 1];
        tmp.service_choice = buf[off + 2];
        tmp.error_class = buf[off + 4];
        tmp.error_code = buf[off + 6];
        *out = tmp;
        return BR_OK;
    }
    if (ptype == 6u) { /* Reject: recognized, fail-closed */
        if (len < off + 4) return BR_ERR_TRUNCATED;
        if (len != off + 4) return BR_ERR_DECODE;
        /* reject-reason: enumerated application tag (0x91). */
        if (buf[off + 2] != 0x91u) return BR_ERR_DECODE;
        return BR_ERR_REJECT;
    }
    if (ptype == 7u) { /* Abort: recognized, fail-closed */
        if (len < off + 4) return BR_ERR_TRUNCATED;
        if (len != off + 4) return BR_ERR_DECODE;
        /* abort-reason: enumerated application tag (0x91). */
        if (buf[off + 2] != 0x91u) return BR_ERR_DECODE;
        return BR_ERR_ABORT;
    }
    return BR_ERR_APDU;
}

br_err_t br_bacnet_decode_complex_ack(const uint8_t *buf, size_t len,
                                      br_bacnet_apdu_t *out) {
    if (!out) return BR_ERR_INVALID_ARG;
    br_err_t err = br_bacnet_decode_apdu(buf, len, out);
    if (err != BR_OK) return err;
    if (out->kind != BR_APDU_COMPLEX_ACK) return BR_ERR_APDU;
    return BR_OK;
}

br_err_t br_bacnet_decode_simple_ack(const uint8_t *buf, size_t len,
                                     br_bacnet_apdu_t *out) {
    if (!out) return BR_ERR_INVALID_ARG;
    br_err_t err = br_bacnet_decode_apdu(buf, len, out);
    if (err != BR_OK) return err;
    if (out->kind != BR_APDU_SIMPLE_ACK) return BR_ERR_APDU;
    return BR_OK;
}

br_err_t br_bacnet_decode_error(const uint8_t *buf, size_t len,
                                br_bacnet_apdu_t *out) {
    if (!out) return BR_ERR_INVALID_ARG;
    br_err_t err = br_bacnet_decode_apdu(buf, len, out);
    if (err != BR_OK) return err;
    if (out->kind != BR_APDU_ERROR) return BR_ERR_APDU;
    return BR_OK;
}

/* ------------------------------------------------------------------ */
/* Loopback simulated BACnet device                                    */
/* ------------------------------------------------------------------ */

static br_dev_object_t *find_object(br_bacnet_device_t *dev,
                                    uint32_t obj_type, uint32_t instance) {
    for (size_t i = 0; i < dev->object_count; i++) {
        br_dev_object_t *o = &dev->objects[i];
        if (o->in_use && o->obj_type == obj_type && o->instance == instance)
            return o;
    }
    return NULL;
}

br_err_t br_bacnet_device_add_object(br_bacnet_device_t *dev,
                                     uint32_t obj_type, uint32_t instance,
                                     br_value_t initial, bool writable) {
    if (!dev) return BR_ERR_INVALID_ARG;
    if (dev->object_count >= BR_MAX_OBJECTS) return BR_ERR_FULL;
    if (obj_type > 1023u || instance > BR_INSTANCE_MAX) return BR_ERR_INVALID_ARG;
    br_dev_object_t *o = &dev->objects[dev->object_count];
    memset(o, 0, sizeof(*o));
    o->obj_type = obj_type;
    o->instance = instance;
    o->value = initial;
    o->writable = writable;
    o->in_use = true;
    dev->object_count++;
    return BR_OK;
}

void br_bacnet_device_init(br_bacnet_device_t *dev) {
    if (!dev) return;
    memset(dev, 0, sizeof(*dev));
    dev->device_instance = 1234u;
    dev->max_apdu = 1476u;
    dev->segmentation = 3u; /* no segmentation */
    dev->vendor_id = 999u;
    (void)br_bacnet_device_add_object(dev, BR_OBJ_ANALOG_INPUT, 1u,
                                      br_value_real(23.5f), false);
    (void)br_bacnet_device_add_object(dev, BR_OBJ_ANALOG_OUTPUT, 2u,
                                      br_value_real(22.0f), true);
    (void)br_bacnet_device_add_object(dev, BR_OBJ_BINARY_INPUT, 1u,
                                      br_value_enumerated(1u), false);
}

static size_t emit_response(br_bacnet_device_t *dev, uint8_t *resp,
                            size_t resp_cap, const uint8_t *tmp,
                            size_t tmp_len) {
    if (tmp_len == 0 || tmp_len > BR_FRAME_MAX || tmp_len > resp_cap) return 0;
    memcpy(resp, tmp, tmp_len);
    if (dev->corrupt_response) {
        /* Break the BVLC length so the client decoder must reject the frame. */
        resp[2] = (uint8_t)(resp[2] ^ 0x01u);
    }
    dev->responses_sent++;
    return tmp_len;
}

size_t br_bacnet_device_handle(br_bacnet_device_t *dev, const uint8_t *req,
                               size_t req_len, uint8_t *resp,
                               size_t resp_cap) {
    if (!dev || !req || !resp) return 0;
    if (req_len < 6 || req_len > BR_FRAME_MAX) return 0;
    if (req[0] != 0x81u) return 0;
    if (req[1] != 0x0Au && req[1] != 0x0Bu) return 0;
    if ((size_t)rd_u16(req + 2) != req_len) return 0;
    if (req[4] != 0x01u) return 0;
    dev->requests_seen++;
    if (dev->drop_response) return 0;

    uint8_t ctrl = req[5];
    size_t off = 6;
    if ((ctrl & 0x20u) != 0) {
        /* Only the Who-Is broadcast NPDU form is accepted: control 0x20,
         * DNET 0xFFFF, DLEN 0, hop 0xFF. */
        if (ctrl != 0x20u || req_len < 12) return 0;
        if (req[6] != 0xFFu || req[7] != 0xFFu || req[8] != 0x00u ||
            req[9] != 0xFFu)
            return 0;
        off = 10;
    } else if ((ctrl & 0x80u) != 0 || (ctrl & 0x10u) != 0 ||
               (ctrl & 0x40u) != 0) {
        return 0;
    }
    if (off >= req_len) return 0;

    uint8_t tmp[BR_FRAME_MAX];
    size_t tmp_len = 0;
    br_err_t enc;

    if (req[off] == 0x10u) { /* unconfirmed request: Who-Is */
        if (req_len != off + 2 || req[off + 1] != 0x08u) return 0;
        br_i_am_t iam;
        iam.instance = dev->device_instance;
        iam.max_apdu = dev->max_apdu;
        iam.segmentation = dev->segmentation;
        iam.vendor_id = dev->vendor_id;
        if (br_bacnet_encode_i_am(tmp, sizeof(tmp), &tmp_len, &iam) != BR_OK)
            return 0;
        return emit_response(dev, resp, resp_cap, tmp, tmp_len);
    }
    if (off != 6 || req[off] != 0x00u) return 0;
    if (req_len < off + 4) return 0;
    uint8_t invoke = req[off + 2];
    uint8_t service = req[off + 3];
    size_t pos = off + 4;

    if (service == (uint8_t)BR_SERVICE_READ_PROPERTY) {
        if (pos >= req_len || req[pos] != 0x0Cu) return 0;
        if (req_len - pos < 5) return 0;
        uint32_t objid = rd_u32(req + pos + 1);
        pos += 5;
        if (req_len - pos < 2 || req[pos] != 0x19u) return 0;
        uint32_t prop = req[pos + 1];
        pos += 2;
        if (pos != req_len) return 0;
        uint32_t obj_type = objid >> 22;
        uint32_t instance = objid & BR_INSTANCE_MAX;
        br_dev_object_t *obj = find_object(dev, obj_type, instance);
        bool dev_obj = (obj_type == BR_OBJ_DEVICE &&
                        instance == dev->device_instance);
        if (!obj && !dev_obj) {
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_OBJECT,
                               (uint8_t)BR_ERRCODE_UNKNOWN_OBJECT);
        } else if (!obj || prop != BR_PROP_PRESENT_VALUE) {
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_PROPERTY,
                               (uint8_t)BR_ERRCODE_UNKNOWN_PROPERTY);
        } else {
            enc = encode_complex_ack(tmp, sizeof(tmp), &tmp_len, invoke,
                                     obj_type, instance, prop, &obj->value);
        }
        if (enc != BR_OK) return 0;
        return emit_response(dev, resp, resp_cap, tmp, tmp_len);
    }

    if (service == (uint8_t)BR_SERVICE_WRITE_PROPERTY) {
        if (pos >= req_len || req[pos] != 0x0Cu) return 0;
        if (req_len - pos < 5) return 0;
        uint32_t objid = rd_u32(req + pos + 1);
        pos += 5;
        if (req_len - pos < 2 || req[pos] != 0x19u) return 0;
        uint32_t prop = req[pos + 1];
        pos += 2;
        if (pos >= req_len || req[pos] != 0x3Eu) return 0;
        pos++;
        br_value_t val;
        memset(&val, 0, sizeof(val));
        if (decode_app_value(req, req_len, &pos, &val) != BR_OK) return 0;
        if (pos >= req_len || req[pos] != 0x3Fu) return 0;
        pos++;
        if (pos < req_len) {
            if (req_len - pos != 2 || req[pos] != 0x49u) return 0;
            uint8_t prio = req[pos + 1];
            if (prio < 1u || prio > 16u) return 0;
            pos += 2;
        }
        if (pos != req_len) return 0;

        uint32_t obj_type = objid >> 22;
        uint32_t instance = objid & BR_INSTANCE_MAX;
        br_dev_object_t *obj = find_object(dev, obj_type, instance);
        bool dev_obj = (obj_type == BR_OBJ_DEVICE &&
                        instance == dev->device_instance);
        if (!obj && !dev_obj) {
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_OBJECT,
                               (uint8_t)BR_ERRCODE_UNKNOWN_OBJECT);
        } else if (!obj) {
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_PROPERTY,
                               (uint8_t)BR_ERRCODE_WRITE_ACCESS_DENIED);
        } else if (prop != BR_PROP_PRESENT_VALUE) {
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_PROPERTY,
                               (uint8_t)BR_ERRCODE_UNKNOWN_PROPERTY);
        } else if (!obj->writable) {
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_PROPERTY,
                               (uint8_t)BR_ERRCODE_WRITE_ACCESS_DENIED);
        } else if (val.type != obj->value.type) {
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_PROPERTY,
                               (uint8_t)BR_ERRCODE_INVALID_DATA_TYPE);
        } else if (dev->write_apply_then_error) {
            /* Injected fault: apply the write, then report an error so the
             * client must roll back to the old value. */
            dev->write_apply_then_error = false;
            obj->value = val;
            enc = encode_error(tmp, sizeof(tmp), &tmp_len, invoke, service,
                               (uint8_t)BR_ERRCLASS_SERVICES,
                               (uint8_t)BR_ERRCODE_OTHER);
        } else if (dev->readback_mismatch) {
            /* Injected fault: acknowledge but store a wrong value so the
             * client's readback verification must catch it and roll back. */
            dev->readback_mismatch = false;
            br_value_t bogus = val;
            switch (bogus.type) {
            case BR_VAL_REAL: bogus.v.real = bogus.v.real + 1.0f; break;
            case BR_VAL_UNSIGNED:
            case BR_VAL_ENUMERATED: bogus.v.u32 += 1u; break;
            case BR_VAL_BOOLEAN: bogus.v.boolean = !bogus.v.boolean; break;
            default: break;
            }
            obj->value = bogus;
            enc = encode_simple_ack(tmp, sizeof(tmp), &tmp_len, invoke,
                                    service);
        } else {
            obj->value = val;
            enc = encode_simple_ack(tmp, sizeof(tmp), &tmp_len, invoke,
                                    service);
        }
        if (enc != BR_OK) return 0;
        return emit_response(dev, resp, resp_cap, tmp, tmp_len);
    }
    return 0;
}

size_t br_loopback_exchange(br_bacnet_device_t *dev, const uint8_t *req,
                            size_t req_len, uint8_t *resp, size_t resp_cap) {
    return br_bacnet_device_handle(dev, req, req_len, resp, resp_cap);
}

/* ------------------------------------------------------------------ */
/* Bounded-retry client                                                */
/* ------------------------------------------------------------------ */

void br_client_config_default(br_client_config_t *cfg) {
    if (!cfg) return;
    cfg->retry_limit = BR_DEFAULT_RETRIES;
    cfg->write_priority = BR_DEFAULT_PRIORITY;
}

br_err_t br_client_init(br_bacnet_client_t *client, br_bacnet_device_t *device,
                        const br_client_config_t *cfg) {
    if (!client || !device || !cfg) return BR_ERR_INVALID_ARG;
    if (cfg->retry_limit < 1u || cfg->retry_limit > BR_MAX_RETRIES)
        return BR_ERR_CONFIG;
    if (cfg->write_priority > 16u) return BR_ERR_CONFIG;
    memset(client, 0, sizeof(*client));
    client->device = device;
    client->config = *cfg;
    client->next_invoke_id = 1u;
    client->online = false;
    client->device_instance = 0;
    return BR_OK;
}

static uint8_t next_invoke_id(br_bacnet_client_t *client) {
    uint8_t id = client->next_invoke_id++;
    if (client->next_invoke_id == 0u) client->next_invoke_id = 1u;
    return id;
}

/* One request with bounded retries: a zero-length response counts as one
 * timed-out round.  After retry_limit attempts the client is marked offline. */
static br_err_t client_exchange(br_bacnet_client_t *client,
                                const uint8_t *req, size_t req_len,
                                uint8_t *resp, size_t resp_cap,
                                size_t *resp_len) {
    for (uint8_t attempt = 0; attempt < client->config.retry_limit;
         attempt++) {
        size_t n = br_loopback_exchange(client->device, req, req_len, resp,
                                        resp_cap);
        if (n > 0) {
            *resp_len = n;
            return BR_OK;
        }
    }
    client->online = false;
    return BR_ERR_TIMEOUT;
}

br_err_t br_client_discover(br_bacnet_client_t *client,
                            uint32_t expect_instance, br_i_am_t *out_iam) {
    if (!client || !client->device) return BR_ERR_INVALID_ARG;
    uint8_t req[BR_FRAME_MAX];
    size_t req_len = 0;
    br_err_t err = br_bacnet_encode_who_is(req, sizeof(req), &req_len);
    if (err != BR_OK) return err;
    uint8_t resp[BR_FRAME_MAX];
    size_t resp_len = 0;
    err = client_exchange(client, req, req_len, resp, sizeof(resp),
                          &resp_len);
    if (err != BR_OK) {
        client->online = false;
        return err;
    }
    br_i_am_t iam;
    memset(&iam, 0, sizeof(iam));
    err = br_bacnet_decode_i_am(resp, resp_len, &iam);
    if (err != BR_OK) {
        client->online = false;
        return err;
    }
    if (iam.instance != expect_instance) {
        client->online = false;
        return BR_ERR_INSTANCE_MISMATCH;
    }
    client->online = true;
    client->device_instance = iam.instance;
    if (out_iam) *out_iam = iam;
    return BR_OK;
}

static br_err_t client_read_present(br_bacnet_client_t *client,
                                    uint32_t obj_type, uint32_t instance,
                                    br_value_t *out_value,
                                    uint8_t *out_error_class,
                                    uint8_t *out_error_code) {
    uint8_t req[BR_FRAME_MAX];
    size_t req_len = 0;
    uint8_t invoke = next_invoke_id(client);
    br_err_t err = br_bacnet_encode_read_property(
        req, sizeof(req), &req_len, invoke, obj_type, instance,
        BR_PROP_PRESENT_VALUE);
    if (err != BR_OK) return err;
    uint8_t resp[BR_FRAME_MAX];
    size_t resp_len = 0;
    err = client_exchange(client, req, req_len, resp, sizeof(resp),
                          &resp_len);
    if (err != BR_OK) return err;
    br_bacnet_apdu_t ack;
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_apdu(resp, resp_len, &ack);
    if (err != BR_OK) return err;
    if (ack.kind == BR_APDU_ERROR) {
        if (out_error_class) *out_error_class = ack.error_class;
        if (out_error_code) *out_error_code = ack.error_code;
        return BR_ERR_BACNET_ERROR;
    }
    if (ack.kind != BR_APDU_COMPLEX_ACK) return BR_ERR_APDU;
    if (ack.invoke_id != invoke ||
        ack.service_choice != (uint8_t)BR_SERVICE_READ_PROPERTY)
        return BR_ERR_DECODE;
    if (ack.obj_type != obj_type || ack.obj_instance != instance ||
        ack.property_id != BR_PROP_PRESENT_VALUE)
        return BR_ERR_DECODE;
    client->online = true;
    *out_value = ack.value;
    return BR_OK;
}

br_err_t br_client_read_point(br_bacnet_client_t *client, uint32_t obj_type,
                              uint32_t instance, br_value_t *out_value,
                              br_point_state_t *state) {
    if (!client || !state) return BR_ERR_INVALID_ARG;
    memset(state, 0, sizeof(*state));
    br_value_t value;
    memset(&value, 0, sizeof(value));
    br_err_t err = client_read_present(client, obj_type, instance, &value,
                                       NULL, NULL);
    if (err != BR_OK) {
        state->online = client->online;
        state->quality = BR_QUALITY_BAD;
        state->has_value = false;
        state->last_error = err;
        return err;
    }
    state->online = client->online;
    state->quality = BR_QUALITY_GOOD;
    state->has_value = true;
    state->value = value;
    state->last_error = BR_OK;
    if (out_value) *out_value = value;
    return BR_OK;
}

br_err_t br_client_write_point_with_rollback(
    br_bacnet_client_t *client, uint32_t obj_type, uint32_t instance,
    const br_value_t *new_value, br_point_state_t *state,
    br_rollback_result_t *rollback) {
    if (!client || !new_value || !state) return BR_ERR_INVALID_ARG;
    if (rollback) memset(rollback, 0, sizeof(*rollback));
    memset(state, 0, sizeof(*state));

    /* 1. Pre-read the old value. */
    br_value_t old_value;
    memset(&old_value, 0, sizeof(old_value));
    br_err_t err = client_read_present(client, obj_type, instance, &old_value,
                                       NULL, NULL);
    if (err != BR_OK) {
        state->online = client->online;
        state->quality = BR_QUALITY_BAD;
        state->has_value = false;
        state->last_error = err;
        return err;
    }

    /* 2. Write the new value. */
    uint8_t req[BR_FRAME_MAX];
    uint8_t resp[BR_FRAME_MAX];
    size_t req_len = 0;
    size_t resp_len = 0;
    br_err_t primary = BR_OK;
    uint8_t invoke = next_invoke_id(client);
    err = br_bacnet_encode_write_property(
        req, sizeof(req), &req_len, invoke, obj_type, instance,
        BR_PROP_PRESENT_VALUE, new_value, client->config.write_priority);
    if (err != BR_OK) {
        state->online = client->online;
        state->quality = BR_QUALITY_BAD;
        state->has_value = false;
        state->last_error = err;
        return err;
    }
    err = client_exchange(client, req, req_len, resp, sizeof(resp),
                          &resp_len);
    if (err != BR_OK) {
        primary = err;
    } else {
        br_bacnet_apdu_t ack;
        memset(&ack, 0, sizeof(ack));
        err = br_bacnet_decode_apdu(resp, resp_len, &ack);
        if (err != BR_OK) {
            primary = err;
        } else if (ack.kind == BR_APDU_ERROR) {
            primary = BR_ERR_BACNET_ERROR;
        } else if (ack.kind != BR_APDU_SIMPLE_ACK || ack.invoke_id != invoke ||
                   ack.service_choice != (uint8_t)BR_SERVICE_WRITE_PROPERTY) {
            primary = BR_ERR_APDU;
        }
    }

    /* 3. Readback verification. */
    if (primary == BR_OK) {
        br_value_t readback;
        memset(&readback, 0, sizeof(readback));
        err = client_read_present(client, obj_type, instance, &readback, NULL,
                                  NULL);
        if (err != BR_OK) {
            primary = err;
        } else if (!br_value_equal(&readback, new_value)) {
            primary = BR_ERR_READBACK_MISMATCH;
        } else {
            state->online = client->online;
            state->quality = BR_QUALITY_GOOD;
            state->has_value = true;
            state->value = readback;
            state->last_error = BR_OK;
            return BR_OK;
        }
    }

    /* 4. Rollback: write the old value back and verify by readback. */
    if (rollback) rollback->rollback_attempted = true;
    br_err_t rb_err = BR_OK;
    bool rb_write_ok = false;
    {
        uint8_t rinvoke = next_invoke_id(client);
        size_t rreq_len = 0;
        err = br_bacnet_encode_write_property(
            req, sizeof(req), &rreq_len, rinvoke, obj_type, instance,
            BR_PROP_PRESENT_VALUE, &old_value, client->config.write_priority);
        if (err == BR_OK) {
            size_t rresp_len = 0;
            err = client_exchange(client, req, rreq_len, resp, sizeof(resp),
                                  &rresp_len);
            if (err == BR_OK) {
                br_bacnet_apdu_t rack;
                memset(&rack, 0, sizeof(rack));
                err = br_bacnet_decode_apdu(resp, rresp_len, &rack);
                if (err == BR_OK && rack.kind == BR_APDU_SIMPLE_ACK &&
                    rack.invoke_id == rinvoke &&
                    rack.service_choice ==
                        (uint8_t)BR_SERVICE_WRITE_PROPERTY) {
                    rb_write_ok = true;
                } else if (err == BR_OK) {
                    err = (rack.kind == BR_APDU_ERROR)
                              ? BR_ERR_BACNET_ERROR
                              : BR_ERR_APDU;
                }
            }
        }
        rb_err = err;
    }
    if (rb_write_ok) {
        br_value_t restored;
        memset(&restored, 0, sizeof(restored));
        err = client_read_present(client, obj_type, instance, &restored, NULL,
                                  NULL);
        if (err != BR_OK) {
            rb_err = err;
            if (rollback) {
                rollback->rollback_ok = false;
                rollback->rollback_error = rb_err;
            }
        } else {
            if (rollback) {
                rollback->has_restored_value = true;
                rollback->restored_value = restored;
                if (br_value_equal(&restored, &old_value)) {
                    rollback->rollback_ok = true;
                    rollback->rollback_error = BR_OK;
                } else {
                    rollback->rollback_ok = false;
                    rollback->rollback_error = BR_ERR_READBACK_MISMATCH;
                    rb_err = BR_ERR_READBACK_MISMATCH;
                }
            }
        }
    } else {
        if (rb_err == BR_OK) rb_err = BR_ERR_BACNET_ERROR;
        if (rollback) {
            rollback->rollback_ok = false;
            rollback->rollback_error = rb_err;
        }
    }

    /* Never publish the old value as the new one and never produce a fake
     * value: the point is bad until a later verified read/write succeeds. */
    state->online = client->online;
    state->quality = BR_QUALITY_BAD;
    state->has_value = false;
    state->last_error = primary;
    return primary;
}

bool br_client_device_online(const br_bacnet_client_t *client) {
    return client != NULL && client->online;
}

/* ------------------------------------------------------------------ */
/* Modbus legacy register decode                                       */
/* ------------------------------------------------------------------ */

static br_err_t modbus_decode_common(double raw,
                                     const br_modbus_decode_cfg_t *cfg,
                                     double *out_value) {
    if (!cfg || !out_value) return BR_ERR_INVALID_ARG;
    if (!br_finite(cfg->scale) || !br_finite(cfg->offset) ||
        !br_finite(cfg->min) || !br_finite(cfg->max))
        return BR_ERR_CONFIG;
    if (cfg->scale == 0.0) return BR_ERR_MODBUS_SCALE;
    if (!(cfg->min < cfg->max)) return BR_ERR_CONFIG;
    double value = raw * cfg->scale + cfg->offset;
    if (!br_finite(value)) return BR_ERR_MODBUS_RANGE;
    if (value < cfg->min || value > cfg->max) return BR_ERR_MODBUS_RANGE;
    *out_value = value;
    return BR_OK;
}

br_err_t br_modbus_decode_u16(uint16_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value) {
    return modbus_decode_common((double)raw, cfg, out_value);
}

br_err_t br_modbus_decode_i16(int16_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value) {
    return modbus_decode_common((double)raw, cfg, out_value);
}

br_err_t br_modbus_decode_u32(uint32_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value) {
    return modbus_decode_common((double)raw, cfg, out_value);
}

br_err_t br_modbus_decode_i32(int32_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value) {
    return modbus_decode_common((double)raw, cfg, out_value);
}

/* ------------------------------------------------------------------ */
/* Building point semantic table                                       */
/* ------------------------------------------------------------------ */

const br_point_semantic_t br_point_semantics[BR_POINT_COUNT] = {
#define BR_POINT_ROW(h, name, sem, unit, vtype, access, otype, inst, prop, pub) \
    { (uint8_t)(h), name, sem, unit, vtype, access, (uint32_t)(otype),         \
      (uint32_t)(inst), (uint32_t)(prop), pub },
    BR_POINTS(BR_POINT_ROW)
#undef BR_POINT_ROW
};
