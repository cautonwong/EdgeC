#include "bacnet_codec.h"

#include <limits.h>
#include <math.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Byte writer with fail-closed bounds checking                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    int err;
} bw_t;

static void bw_init(bw_t *w, uint8_t *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    w->err = BACNET_OK;
}

static void bw_fail(bw_t *w, int err) {
    if (w->err == BACNET_OK) {
        w->err = err;
    }
}

static void bw_u8(bw_t *w, uint8_t v) {
    if (w->err != BACNET_OK) {
        return;
    }
    if (!w->buf || w->pos >= w->cap) {
        bw_fail(w, BACNET_ERR_NO_SPACE);
        return;
    }
    w->buf[w->pos] = v;
    w->pos++;
}

static void bw_bytes(bw_t *w, const uint8_t *data, size_t len) {
    if (w->err != BACNET_OK) {
        return;
    }
    if (len == 0) {
        return;
    }
    if (!data) {
        bw_fail(w, BACNET_ERR_ARG);
        return;
    }
    if (len > w->cap - w->pos) {
        bw_fail(w, BACNET_ERR_NO_SPACE);
        return;
    }
    memcpy(w->buf + w->pos, data, len);
    w->pos += len;
}

static void bw_u16(bw_t *w, uint16_t v) {
    bw_u8(w, (uint8_t)(v >> 8));
    bw_u8(w, (uint8_t)(v & 0xFFu));
}

static void bw_u32(bw_t *w, uint32_t v) {
    bw_u8(w, (uint8_t)(v >> 24));
    bw_u8(w, (uint8_t)((v >> 16) & 0xFFu));
    bw_u8(w, (uint8_t)((v >> 8) & 0xFFu));
    bw_u8(w, (uint8_t)(v & 0xFFu));
}

static void bw_u64(bw_t *w, uint64_t v) {
    bw_u8(w, (uint8_t)(v >> 56));
    bw_u8(w, (uint8_t)((v >> 48) & 0xFFu));
    bw_u8(w, (uint8_t)((v >> 40) & 0xFFu));
    bw_u8(w, (uint8_t)((v >> 32) & 0xFFu));
    bw_u8(w, (uint8_t)((v >> 24) & 0xFFu));
    bw_u8(w, (uint8_t)((v >> 16) & 0xFFu));
    bw_u8(w, (uint8_t)((v >> 8) & 0xFFu));
    bw_u8(w, (uint8_t)(v & 0xFFu));
}

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint64_t rd_u64(const uint8_t *p) {
    return ((uint64_t)rd_u32(p) << 32) | (uint64_t)rd_u32(p + 4);
}

static void bw_ext_len(bw_t *w, size_t len) {
    if (len <= 253u) {
        bw_u8(w, (uint8_t)len);
    } else if (len <= 65535u) {
        bw_u8(w, 254u);
        bw_u16(w, (uint16_t)len);
    } else if (len <= 0xFFFFFFFFu) {
        bw_u8(w, 255u);
        bw_u32(w, (uint32_t)len);
    } else {
        bw_fail(w, BACNET_ERR_ARG);
    }
}

static void bw_tag_primitive_header(bw_t *w, uint8_t tag, bool context, size_t len) {
    uint8_t cls = context ? 0x08u : 0x00u;
    if (tag < 15u) {
        if (len <= 4u) {
            bw_u8(w, (uint8_t)(((unsigned)tag << 4) | (unsigned)cls | (unsigned)len));
        } else {
            bw_u8(w, (uint8_t)(((unsigned)tag << 4) | (unsigned)cls | 5u));
            bw_ext_len(w, len);
        }
        return;
    }
    if (len <= 4u) {
        bw_u8(w, (uint8_t)(0xF0u | cls | (uint8_t)len));
    } else {
        bw_u8(w, (uint8_t)(0xF0u | cls | 5u));
    }
    bw_u8(w, tag);
    if (len > 4u) {
        bw_ext_len(w, len);
    }
}

static void bw_opening_tag(bw_t *w, uint8_t tag) {
    if (tag < 15u) {
        bw_u8(w, (uint8_t)(((unsigned)tag << 4) | 0x08u | 6u));
    } else {
        bw_u8(w, (uint8_t)(0xF0u | 0x08u | 6u));
        bw_u8(w, tag);
    }
}

static void bw_closing_tag(bw_t *w, uint8_t tag) {
    if (tag < 15u) {
        bw_u8(w, (uint8_t)(((unsigned)tag << 4) | 0x08u | 7u));
    } else {
        bw_u8(w, (uint8_t)(0xF0u | 0x08u | 7u));
        bw_u8(w, tag);
    }
}

/* ------------------------------------------------------------------------- */
/* Tag header decoding                                                        */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t tag;
    bool context;
    uint8_t lvt;
    size_t header_len;
    size_t data_len;
} tag_info_t;

static int parse_tag_header(const uint8_t *buf, size_t len, tag_info_t *ti) {
    if (!buf || !ti) {
        return BACNET_ERR_ARG;
    }
    if (len < 1u) {
        return BACNET_ERR_TRUNCATED;
    }
    uint8_t first = buf[0];
    uint8_t tag = (uint8_t)(first >> 4);
    bool context = (first & 0x08u) != 0;
    uint8_t lvt = (uint8_t)(first & 0x07u);
    size_t pos = 1;
    if (tag == 15u) {
        if (pos >= len) {
            return BACNET_ERR_TRUNCATED;
        }
        tag = buf[pos];
        pos++;
    }
    size_t data_len = 0;
    if (lvt <= 4u) {
        data_len = (size_t)lvt;
    } else if (lvt == 5u) {
        if (pos >= len) {
            return BACNET_ERR_TRUNCATED;
        }
        uint8_t ext = buf[pos];
        pos++;
        if (ext < 254u) {
            data_len = (size_t)ext;
        } else if (ext == 254u) {
            if (len - pos < 2u) {
                return BACNET_ERR_TRUNCATED;
            }
            data_len = (size_t)rd_u16(buf + pos);
            pos += 2;
        } else {
            if (len - pos < 4u) {
                return BACNET_ERR_TRUNCATED;
            }
            data_len = (size_t)rd_u32(buf + pos);
            pos += 4;
        }
    }
    ti->tag = tag;
    ti->context = context;
    ti->lvt = lvt;
    ti->header_len = pos;
    ti->data_len = data_len;
    return BACNET_OK;
}

static int check_payload_bounds(size_t len, const tag_info_t *ti, const uint8_t **payload) {
    if (ti->header_len > len) {
        return BACNET_ERR_TRUNCATED;
    }
    if (ti->data_len > len - ti->header_len) {
        return BACNET_ERR_TRUNCATED;
    }
    if (payload) {
        *payload = NULL;
        if (ti->data_len > 0) {
            /* caller adds buf + header_len */
            *payload = NULL;
        }
    }
    return BACNET_OK;
}

/* ------------------------------------------------------------------------- */
/* Application value encoding/decoding                                        */
/* ------------------------------------------------------------------------- */

static size_t minimal_unsigned_bytes(uint32_t value, uint8_t out[4]) {
    size_t n;
    if (value <= 0xFFu) {
        n = 1;
    } else if (value <= 0xFFFFu) {
        n = 2;
    } else if (value <= 0xFFFFFFu) {
        n = 3;
    } else {
        n = 4;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned shift = (unsigned)(8u * (n - 1u - i));
        out[i] = (uint8_t)((value >> shift) & 0xFFu);
    }
    return n;
}

static void bw_unsigned_like(bw_t *w, uint8_t tag, bool context, uint32_t value) {
    uint8_t bytes[4];
    size_t n = minimal_unsigned_bytes(value, bytes);
    bw_tag_primitive_header(w, tag, context, n);
    bw_bytes(w, bytes, n);
}

typedef int (*encode_app_value_fn)(bw_t *w, const bacnet_value_t *v);

static int encode_app_null_w(bw_t *w, const bacnet_value_t *v) {
    (void)v;
    bw_tag_primitive_header(w, 0u, false, 0);
    return w->err;
}

static int encode_app_boolean_w(bw_t *w, const bacnet_value_t *v) {
    uint8_t b = (uint8_t)(0x10u | (v->boolean ? 1u : 0u));
    bw_u8(w, b);
    return w->err;
}

static int encode_app_unsigned_w(bw_t *w, const bacnet_value_t *v) {
    bw_unsigned_like(w, 2u, false, v->unsigned_);
    return w->err;
}

static int encode_app_signed_w(bw_t *w, const bacnet_value_t *v) {
    int64_t sv = (int64_t)v->signed_;
    size_t n;
    if (sv >= -128 && sv <= 127) {
        n = 1;
    } else if (sv >= -32768 && sv <= 32767) {
        n = 2;
    } else if (sv >= -8388608 && sv <= 8388607) {
        n = 3;
    } else {
        n = 4;
    }
    uint32_t bits = (uint32_t)v->signed_;
    uint8_t bytes[4];
    for (size_t i = 0; i < n; i++) {
        unsigned shift = (unsigned)(8u * (n - 1u - i));
        bytes[i] = (uint8_t)((bits >> shift) & 0xFFu);
    }
    bw_tag_primitive_header(w, 3u, false, n);
    bw_bytes(w, bytes, n);
    return w->err;
}

static int encode_app_real_w(bw_t *w, const bacnet_value_t *v) {
    if (!isfinite(v->real)) {
        bw_fail(w, BACNET_ERR_VALUE);
        return BACNET_ERR_VALUE;
    }
    uint32_t bits = 0;
    memcpy(&bits, &v->real, sizeof(bits));
    bw_tag_primitive_header(w, 4u, false, 4);
    bw_u32(w, bits);
    return w->err;
}

static int encode_app_double_w(bw_t *w, const bacnet_value_t *v) {
    if (!isfinite(v->double_)) {
        bw_fail(w, BACNET_ERR_VALUE);
        return BACNET_ERR_VALUE;
    }
    uint64_t bits = 0;
    memcpy(&bits, &v->double_, sizeof(bits));
    bw_tag_primitive_header(w, 5u, false, 8);
    bw_u64(w, bits);
    return w->err;
}

static int encode_app_octet_string_w(bw_t *w, const bacnet_value_t *v) {
    if (v->octets.len > 0 && !v->octets.data) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    bw_tag_primitive_header(w, 6u, false, (size_t)v->octets.len);
    bw_bytes(w, v->octets.data, (size_t)v->octets.len);
    return w->err;
}

static int encode_app_character_string_w(bw_t *w, const bacnet_value_t *v) {
    if (v->chars.len > 0 && !v->chars.data) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    if (v->chars.len == UINT32_MAX) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    bw_tag_primitive_header(w, 7u, false, (size_t)v->chars.len + 1u);
    bw_u8(w, 0u);
    bw_bytes(w, v->chars.data, (size_t)v->chars.len);
    return w->err;
}

static int encode_app_bit_string_w(bw_t *w, const bacnet_value_t *v) {
    if (v->bits.unused > 7u) {
        bw_fail(w, BACNET_ERR_VALUE);
        return BACNET_ERR_VALUE;
    }
    if (v->bits.len == 0 && v->bits.unused != 0) {
        bw_fail(w, BACNET_ERR_VALUE);
        return BACNET_ERR_VALUE;
    }
    if (v->bits.len > 0 && !v->bits.data) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    if (v->bits.len == UINT32_MAX) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    bw_tag_primitive_header(w, 8u, false, (size_t)v->bits.len + 1u);
    bw_u8(w, v->bits.unused);
    bw_bytes(w, v->bits.data, (size_t)v->bits.len);
    return w->err;
}

static int encode_app_enumerated_w(bw_t *w, const bacnet_value_t *v) {
    bw_unsigned_like(w, 9u, false, v->enumerated);
    return w->err;
}

static int encode_app_date_w(bw_t *w, const bacnet_value_t *v) {
    bw_tag_primitive_header(w, 10u, false, 4);
    bw_bytes(w, v->date, 4);
    return w->err;
}

static int encode_app_time_w(bw_t *w, const bacnet_value_t *v) {
    bw_tag_primitive_header(w, 11u, false, 4);
    bw_bytes(w, v->time, 4);
    return w->err;
}

static int encode_app_object_identifier_w(bw_t *w, const bacnet_value_t *v) {
    if (v->object_id.type > 0x3FFu || v->object_id.instance > 0x3FFFFFu) {
        bw_fail(w, BACNET_ERR_VALUE);
        return BACNET_ERR_VALUE;
    }
    bw_tag_primitive_header(w, 12u, false, 4);
    bw_u32(w, bacnet_object_id_to_u32(v->object_id));
    return w->err;
}

#define BACNET_APP_TYPE_COUNT ((size_t)BACNET_APP_OBJECT_IDENTIFIER + 1u)

static const encode_app_value_fn encode_app_value_table[BACNET_APP_TYPE_COUNT] = {
    [BACNET_APP_NULL] = encode_app_null_w,
    [BACNET_APP_BOOLEAN] = encode_app_boolean_w,
    [BACNET_APP_UNSIGNED] = encode_app_unsigned_w,
    [BACNET_APP_SIGNED] = encode_app_signed_w,
    [BACNET_APP_REAL] = encode_app_real_w,
    [BACNET_APP_DOUBLE] = encode_app_double_w,
    [BACNET_APP_OCTET_STRING] = encode_app_octet_string_w,
    [BACNET_APP_CHARACTER_STRING] = encode_app_character_string_w,
    [BACNET_APP_BIT_STRING] = encode_app_bit_string_w,
    [BACNET_APP_ENUMERATED] = encode_app_enumerated_w,
    [BACNET_APP_DATE] = encode_app_date_w,
    [BACNET_APP_TIME] = encode_app_time_w,
    [BACNET_APP_OBJECT_IDENTIFIER] = encode_app_object_identifier_w,
};

static int encode_app_value_w(bw_t *w, const bacnet_value_t *v) {
    if (!w || !v) {
        return BACNET_ERR_ARG;
    }
    if ((size_t)v->type >= BACNET_APP_TYPE_COUNT) {
        bw_fail(w, BACNET_ERR_UNSUPPORTED);
        return BACNET_ERR_UNSUPPORTED;
    }
    encode_app_value_fn fn = encode_app_value_table[v->type];
    if (!fn) {
        bw_fail(w, BACNET_ERR_UNSUPPORTED);
        return BACNET_ERR_UNSUPPORTED;
    }
    return fn(w, v);
}

int bacnet_encode_app_value(const bacnet_value_t *value, uint8_t *out, size_t cap,
                            size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (!value) {
        return BACNET_ERR_ARG;
    }
    bw_t w;
    bw_init(&w, out, cap);
    int rc = encode_app_value_w(&w, value);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    *out_len = w.pos;
    return BACNET_OK;
}

static int decode_unsigned_payload(const uint8_t *payload, size_t n, uint32_t *out) {
    if (n < 1u || n > 4u) {
        return BACNET_ERR_MALFORMED;
    }
    uint32_t value = 0;
    for (size_t i = 0; i < n; i++) {
        value = (value << 8) | (uint32_t)payload[i];
    }
    *out = value;
    return BACNET_OK;
}

int bacnet_decode_app_value(const uint8_t *buf, size_t len, bacnet_value_t *out,
                            size_t *consumed) {
    if (!buf || !out || !consumed) {
        return BACNET_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));
    *consumed = 0;
    tag_info_t ti;
    int rc = parse_tag_header(buf, len, &ti);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (ti.context) {
        return BACNET_ERR_MALFORMED;
    }
    if (ti.lvt == 6u || ti.lvt == 7u) {
        return BACNET_ERR_MALFORMED;
    }
    if (ti.tag > 12u) {
        return BACNET_ERR_UNSUPPORTED;
    }
    out->type = ti.tag;
    if (ti.tag == BACNET_APP_BOOLEAN) {
        if (ti.lvt > 1u) {
            return BACNET_ERR_MALFORMED;
        }
        out->boolean = ti.lvt == 1u;
        *consumed = ti.header_len;
        return BACNET_OK;
    }
    if (check_payload_bounds(len, &ti, NULL) != BACNET_OK) {
        return BACNET_ERR_TRUNCATED;
    }
    const uint8_t *payload = buf + ti.header_len;
    size_t n = ti.data_len;
    switch (ti.tag) {
    case BACNET_APP_NULL:
        if (n != 0) {
            return BACNET_ERR_MALFORMED;
        }
        break;
    case BACNET_APP_UNSIGNED:
        rc = decode_unsigned_payload(payload, n, &out->unsigned_);
        if (rc != BACNET_OK) {
            return rc;
        }
        break;
    case BACNET_APP_SIGNED: {
        if (n < 1u || n > 4u) {
            return BACNET_ERR_MALFORMED;
        }
        uint32_t raw = 0;
        for (size_t i = 0; i < n; i++) {
            raw = (raw << 8) | (uint32_t)payload[i];
        }
        if (n < 4u && (raw & (0x80u << (8u * (n - 1u)))) != 0) {
            unsigned shift = 8u * (unsigned)n;
            raw |= (0xFFFFFFFFu << shift);
        }
        int32_t sv = 0;
        memcpy(&sv, &raw, sizeof(sv));
        out->signed_ = sv;
        break;
    }
    case BACNET_APP_REAL: {
        if (n != 4u) {
            return BACNET_ERR_MALFORMED;
        }
        uint32_t bits = rd_u32(payload);
        float fv = 0.0f;
        memcpy(&fv, &bits, sizeof(fv));
        if (!isfinite(fv)) {
            return BACNET_ERR_VALUE;
        }
        out->real = fv;
        break;
    }
    case BACNET_APP_DOUBLE: {
        if (n != 8u) {
            return BACNET_ERR_MALFORMED;
        }
        uint64_t bits = rd_u64(payload);
        double dv = 0.0;
        memcpy(&dv, &bits, sizeof(dv));
        if (!isfinite(dv)) {
            return BACNET_ERR_VALUE;
        }
        out->double_ = dv;
        break;
    }
    case BACNET_APP_OCTET_STRING:
        out->octets.data = payload;
        out->octets.len = (uint32_t)n;
        break;
    case BACNET_APP_CHARACTER_STRING:
        if (n < 1u) {
            return BACNET_ERR_MALFORMED;
        }
        if (payload[0] != 0u) {
            return BACNET_ERR_UNSUPPORTED;
        }
        out->chars.data = payload + 1;
        out->chars.len = (uint32_t)(n - 1u);
        break;
    case BACNET_APP_BIT_STRING: {
        if (n < 1u) {
            return BACNET_ERR_MALFORMED;
        }
        uint8_t unused = payload[0];
        if (unused > 7u) {
            return BACNET_ERR_MALFORMED;
        }
        size_t data_len = n - 1u;
        if (data_len == 0 && unused != 0) {
            return BACNET_ERR_MALFORMED;
        }
        out->bits.data = payload + 1;
        out->bits.len = (uint32_t)data_len;
        out->bits.unused = unused;
        break;
    }
    case BACNET_APP_ENUMERATED:
        rc = decode_unsigned_payload(payload, n, &out->enumerated);
        if (rc != BACNET_OK) {
            return rc;
        }
        break;
    case BACNET_APP_DATE:
        if (n != 4u) {
            return BACNET_ERR_MALFORMED;
        }
        memcpy(out->date, payload, 4);
        break;
    case BACNET_APP_TIME:
        if (n != 4u) {
            return BACNET_ERR_MALFORMED;
        }
        memcpy(out->time, payload, 4);
        break;
    case BACNET_APP_OBJECT_IDENTIFIER: {
        if (n != 4u) {
            return BACNET_ERR_MALFORMED;
        }
        out->object_id = bacnet_object_id_from_u32(rd_u32(payload));
        break;
    }
    default:
        return BACNET_ERR_UNSUPPORTED;
    }
    *consumed = ti.header_len + n;
    return BACNET_OK;
}

/* ------------------------------------------------------------------------- */
/* Context tag helpers                                                        */
/* ------------------------------------------------------------------------- */

static int make_writer_result(bw_t *w, size_t *out_len) {
    if (w->err != BACNET_OK) {
        *out_len = 0;
        return w->err;
    }
    *out_len = w->pos;
    return BACNET_OK;
}

int bacnet_encode_context_unsigned(uint8_t tag, uint32_t value, uint8_t *out, size_t cap,
                                   size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_unsigned_like(&w, tag, true, value);
    return make_writer_result(&w, out_len);
}

int bacnet_encode_context_enumerated(uint8_t tag, uint32_t value, uint8_t *out, size_t cap,
                                     size_t *out_len) {
    return bacnet_encode_context_unsigned(tag, value, out, cap, out_len);
}

int bacnet_encode_context_boolean(uint8_t tag, bool value, uint8_t *out, size_t cap,
                                  size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_tag_primitive_header(&w, tag, true, 1);
    bw_u8(&w, value ? 1u : 0u);
    return make_writer_result(&w, out_len);
}

int bacnet_encode_context_object_id(uint8_t tag, bacnet_object_id_t id, uint8_t *out,
                                    size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (id.type > 0x3FFu || id.instance > 0x3FFFFFu) {
        return BACNET_ERR_VALUE;
    }
    bw_t w;
    bw_init(&w, out, cap);
    bw_tag_primitive_header(&w, tag, true, 4);
    bw_u32(&w, bacnet_object_id_to_u32(id));
    return make_writer_result(&w, out_len);
}

static int decode_context_header(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                 tag_info_t *ti, const uint8_t **payload, size_t *consumed) {
    if (!buf || !ti || !payload || !consumed) {
        return BACNET_ERR_ARG;
    }
    *consumed = 0;
    *payload = NULL;
    int rc = parse_tag_header(buf, len, ti);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (!ti->context || ti->lvt == 6u || ti->lvt == 7u) {
        return BACNET_ERR_MALFORMED;
    }
    if (ti->tag != expected_tag) {
        return BACNET_ERR_MALFORMED;
    }
    rc = check_payload_bounds(len, ti, NULL);
    if (rc != BACNET_OK) {
        return rc;
    }
    *payload = buf + ti->header_len;
    *consumed = ti->header_len + ti->data_len;
    return BACNET_OK;
}

int bacnet_decode_context_unsigned(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                   uint32_t *out, size_t *consumed) {
    if (!out || !consumed) {
        return BACNET_ERR_ARG;
    }
    *out = 0;
    *consumed = 0;
    tag_info_t ti;
    const uint8_t *payload = NULL;
    size_t used = 0;
    int rc = decode_context_header(expected_tag, buf, len, &ti, &payload, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (ti.data_len < 1u || ti.data_len > 4u) {
        return BACNET_ERR_MALFORMED;
    }
    rc = decode_unsigned_payload(payload, ti.data_len, out);
    if (rc != BACNET_OK) {
        return rc;
    }
    *consumed = used;
    return BACNET_OK;
}

int bacnet_decode_context_enumerated(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                     uint32_t *out, size_t *consumed) {
    return bacnet_decode_context_unsigned(expected_tag, buf, len, out, consumed);
}

int bacnet_decode_context_boolean(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                  bool *out, size_t *consumed) {
    if (!out || !consumed) {
        return BACNET_ERR_ARG;
    }
    *out = false;
    *consumed = 0;
    tag_info_t ti;
    const uint8_t *payload = NULL;
    size_t used = 0;
    int rc = decode_context_header(expected_tag, buf, len, &ti, &payload, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (ti.lvt != 1u || ti.data_len != 1u) {
        return BACNET_ERR_MALFORMED;
    }
    if (payload[0] > 1u) {
        return BACNET_ERR_MALFORMED;
    }
    *out = payload[0] == 1u;
    *consumed = used;
    return BACNET_OK;
}

int bacnet_decode_context_object_id(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                    bacnet_object_id_t *out, size_t *consumed) {
    if (!out || !consumed) {
        return BACNET_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));
    *consumed = 0;
    tag_info_t ti;
    const uint8_t *payload = NULL;
    size_t used = 0;
    int rc = decode_context_header(expected_tag, buf, len, &ti, &payload, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (ti.data_len != 4u) {
        return BACNET_ERR_MALFORMED;
    }
    *out = bacnet_object_id_from_u32(rd_u32(payload));
    *consumed = used;
    return BACNET_OK;
}

int bacnet_encode_opening_tag(uint8_t tag, uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_opening_tag(&w, tag);
    return make_writer_result(&w, out_len);
}

int bacnet_encode_closing_tag(uint8_t tag, uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_closing_tag(&w, tag);
    return make_writer_result(&w, out_len);
}

static int decode_structural_tag(uint8_t expected_tag, uint8_t expected_lvt, const uint8_t *buf,
                                 size_t len, size_t *consumed) {
    if (!buf || !consumed) {
        return BACNET_ERR_ARG;
    }
    *consumed = 0;
    tag_info_t ti;
    int rc = parse_tag_header(buf, len, &ti);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (!ti.context || ti.lvt != expected_lvt || ti.tag != expected_tag) {
        return BACNET_ERR_MALFORMED;
    }
    *consumed = ti.header_len;
    return BACNET_OK;
}

int bacnet_decode_opening_tag(uint8_t expected_tag, const uint8_t *buf, size_t len,
                              size_t *consumed) {
    return decode_structural_tag(expected_tag, 6u, buf, len, consumed);
}

int bacnet_decode_closing_tag(uint8_t expected_tag, const uint8_t *buf, size_t len,
                              size_t *consumed) {
    return decode_structural_tag(expected_tag, 7u, buf, len, consumed);
}

/* ------------------------------------------------------------------------- */
/* Generic value skipping with nesting limit                                  */
/* ------------------------------------------------------------------------- */

static int skip_value_at(const uint8_t *buf, size_t len, size_t *consumed, int depth) {
    tag_info_t ti;
    int rc = parse_tag_header(buf, len, &ti);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (ti.lvt == 7u) {
        return BACNET_ERR_MALFORMED;
    }
    if (ti.lvt == 6u) {
        if (!ti.context) {
            return BACNET_ERR_MALFORMED;
        }
        if (depth + 1 > BACNET_MAX_NESTING) {
            return BACNET_ERR_TOO_DEEP;
        }
        size_t pos = ti.header_len;
        for (;;) {
            if (pos >= len) {
                return BACNET_ERR_TRUNCATED;
            }
            tag_info_t inner;
            rc = parse_tag_header(buf + pos, len - pos, &inner);
            if (rc != BACNET_OK) {
                return rc;
            }
            if (inner.lvt == 7u) {
                if (!inner.context || inner.tag != ti.tag) {
                    return BACNET_ERR_MALFORMED;
                }
                pos += inner.header_len;
                break;
            }
            size_t sub = 0;
            rc = skip_value_at(buf + pos, len - pos, &sub, depth + 1);
            if (rc != BACNET_OK) {
                return rc;
            }
            pos += sub;
        }
        *consumed = pos;
        return BACNET_OK;
    }
    if (!ti.context && ti.tag == BACNET_APP_BOOLEAN) {
        if (ti.lvt > 1u) {
            return BACNET_ERR_MALFORMED;
        }
        *consumed = ti.header_len;
        return BACNET_OK;
    }
    rc = check_payload_bounds(len, &ti, NULL);
    if (rc != BACNET_OK) {
        return rc;
    }
    *consumed = ti.header_len + ti.data_len;
    return BACNET_OK;
}

int bacnet_skip_value(const uint8_t *buf, size_t len, size_t *consumed) {
    if (!buf || !consumed) {
        return BACNET_ERR_ARG;
    }
    *consumed = 0;
    if (len == 0) {
        return BACNET_ERR_TRUNCATED;
    }
    return skip_value_at(buf, len, consumed, 0);
}

/* ------------------------------------------------------------------------- */
/* Object id and scalar conversion helpers                                    */
/* ------------------------------------------------------------------------- */

uint32_t bacnet_object_id_to_u32(bacnet_object_id_t id) {
    return ((id.type & 0x3FFu) << 22) | (id.instance & 0x3FFFFFu);
}

bacnet_object_id_t bacnet_object_id_from_u32(uint32_t raw) {
    bacnet_object_id_t id;
    id.type = (raw >> 22) & 0x3FFu;
    id.instance = raw & 0x3FFFFFu;
    return id;
}

int bacnet_value_to_double(const bacnet_value_t *value, double *out) {
    if (!value || !out) {
        return BACNET_ERR_ARG;
    }
    switch (value->type) {
    case BACNET_APP_REAL:
        *out = (double)value->real;
        return BACNET_OK;
    case BACNET_APP_DOUBLE:
        *out = value->double_;
        return BACNET_OK;
    case BACNET_APP_UNSIGNED:
        *out = (double)value->unsigned_;
        return BACNET_OK;
    case BACNET_APP_SIGNED:
        *out = (double)value->signed_;
        return BACNET_OK;
    case BACNET_APP_ENUMERATED:
        *out = (double)value->enumerated;
        return BACNET_OK;
    case BACNET_APP_BOOLEAN:
        *out = value->boolean ? 1.0 : 0.0;
        return BACNET_OK;
    default:
        return BACNET_ERR_UNSUPPORTED;
    }
}

int bacnet_value_from_double(uint8_t type, double value, bacnet_value_t *out) {
    if (!out) {
        return BACNET_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (!isfinite(value)) {
        return BACNET_ERR_VALUE;
    }
    out->type = type;
    switch (type) {
    case BACNET_APP_REAL: {
        float fv = (float)value;
        if (!isfinite(fv)) {
            return BACNET_ERR_VALUE;
        }
        out->real = fv;
        return BACNET_OK;
    }
    case BACNET_APP_DOUBLE:
        out->double_ = value;
        return BACNET_OK;
    case BACNET_APP_UNSIGNED:
        if (value < 0.0 || value > 4294967295.0) {
            return BACNET_ERR_VALUE;
        }
        out->unsigned_ = (uint32_t)value;
        return BACNET_OK;
    case BACNET_APP_SIGNED:
        if (value < -2147483648.0 || value > 2147483647.0) {
            return BACNET_ERR_VALUE;
        }
        out->signed_ = (int32_t)value;
        return BACNET_OK;
    case BACNET_APP_ENUMERATED:
        if (value < 0.0 || value > 4294967295.0) {
            return BACNET_ERR_VALUE;
        }
        out->enumerated = (uint32_t)value;
        return BACNET_OK;
    case BACNET_APP_BOOLEAN:
        if (value == 0.0) {
            out->boolean = false;
        } else if (value == 1.0) {
            out->boolean = true;
        } else {
            return BACNET_ERR_VALUE;
        }
        return BACNET_OK;
    default:
        return BACNET_ERR_UNSUPPORTED;
    }
}

/* ------------------------------------------------------------------------- */
/* BVLL                                                                       */
/* ------------------------------------------------------------------------- */

static bool bvll_function_valid(uint8_t function) {
    return function == BACNET_BVLL_ORIGINAL_UNICAST_NPDU ||
           function == BACNET_BVLL_ORIGINAL_BROADCAST_NPDU ||
           function == BACNET_BVLL_FORWARDED_NPDU;
}

int bacnet_bvll_encode(uint8_t function, const uint8_t *origin_addr, const uint8_t *npdu,
                       size_t npdu_len, uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (!bvll_function_valid(function)) {
        return BACNET_ERR_UNSUPPORTED;
    }
    if (!npdu || npdu_len == 0) {
        return BACNET_ERR_ARG;
    }
    if (function == BACNET_BVLL_FORWARDED_NPDU && !origin_addr) {
        return BACNET_ERR_ARG;
    }
    size_t prefix = function == BACNET_BVLL_FORWARDED_NPDU ? 10u : 4u;
    if (npdu_len > 0xFFFFu - prefix) {
        return BACNET_ERR_NO_SPACE;
    }
    size_t total = prefix + npdu_len;
    if (cap < total) {
        return BACNET_ERR_NO_SPACE;
    }
    out[0] = (uint8_t)BACNET_BVLL_TYPE;
    out[1] = function;
    out[2] = (uint8_t)(total >> 8);
    out[3] = (uint8_t)(total & 0xFFu);
    if (function == BACNET_BVLL_FORWARDED_NPDU) {
        memcpy(out + 4, origin_addr, 6);
        memcpy(out + 10, npdu, npdu_len);
    } else {
        memcpy(out + 4, npdu, npdu_len);
    }
    *out_len = total;
    return BACNET_OK;
}

int bacnet_bvll_decode(const uint8_t *buf, size_t len, uint8_t *function,
                       const uint8_t **origin_addr, size_t *npdu_offset, size_t *npdu_len) {
    if (!buf || !function || !npdu_offset || !npdu_len) {
        return BACNET_ERR_ARG;
    }
    if (len < 4u) {
        return BACNET_ERR_TRUNCATED;
    }
    if (buf[0] != (uint8_t)BACNET_BVLL_TYPE) {
        return BACNET_ERR_MALFORMED;
    }
    uint8_t fn = buf[1];
    if (!bvll_function_valid(fn)) {
        return BACNET_ERR_UNSUPPORTED;
    }
    if (fn == BACNET_BVLL_FORWARDED_NPDU && len < 10u) {
        return BACNET_ERR_TRUNCATED;
    }
    size_t declared = (size_t)rd_u16(buf + 2);
    if (declared != len) {
        return BACNET_ERR_MALFORMED;
    }
    size_t offset = fn == BACNET_BVLL_FORWARDED_NPDU ? 10u : 4u;
    size_t payload_len = len - offset;
    if (payload_len == 0) {
        return BACNET_ERR_MALFORMED;
    }
    *function = fn;
    if (origin_addr) {
        *origin_addr = fn == BACNET_BVLL_FORWARDED_NPDU ? buf + 4 : NULL;
    }
    *npdu_offset = offset;
    *npdu_len = payload_len;
    return BACNET_OK;
}

/* ------------------------------------------------------------------------- */
/* NPDU                                                                       */
/* ------------------------------------------------------------------------- */

int bacnet_npdu_encode(const bacnet_npdu_t *npdu, uint8_t *out, size_t cap, size_t *out_len) {
    if (!npdu || !out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (npdu->has_dest) {
        if (npdu->dlen > BACNET_MAX_MAC_LEN) {
            return BACNET_ERR_MALFORMED;
        }
        if (npdu->dlen > 0 && !npdu->dadr) {
            return BACNET_ERR_ARG;
        }
    }
    if (npdu->has_src) {
        if (npdu->slen > BACNET_MAX_MAC_LEN) {
            return BACNET_ERR_MALFORMED;
        }
        if (npdu->slen > 0 && !npdu->sadr) {
            return BACNET_ERR_ARG;
        }
    }
    if (npdu->payload_len > 0 && !npdu->payload) {
        return BACNET_ERR_ARG;
    }
    size_t total = 2;
    if (npdu->has_dest) {
        total += 3u + (size_t)npdu->dlen + 1u;
    }
    if (npdu->has_src) {
        total += 3u + (size_t)npdu->slen;
    }
    if (npdu->is_network_message) {
        total += 1u;
        if (npdu->message_type >= 0x80u) {
            total += 2u;
        }
    }
    if (npdu->payload_len > SIZE_MAX - total) {
        return BACNET_ERR_ARG;
    }
    total += npdu->payload_len;
    if (cap < total) {
        return BACNET_ERR_NO_SPACE;
    }
    uint8_t control = 0;
    if (npdu->is_network_message) {
        control |= 0x80u;
    }
    if (npdu->has_dest) {
        control |= 0x20u;
    }
    if (npdu->has_src) {
        control |= 0x08u;
    }
    if (npdu->expecting_reply) {
        control |= 0x04u;
    }
    control |= (uint8_t)(npdu->priority & 0x03u);

    bw_t w;
    bw_init(&w, out, cap);
    bw_u8(&w, (uint8_t)BACNET_NPDU_VERSION);
    bw_u8(&w, control);
    if (npdu->has_dest) {
        bw_u16(&w, npdu->dnet);
        bw_u8(&w, npdu->dlen);
        bw_bytes(&w, npdu->dadr, (size_t)npdu->dlen);
    }
    if (npdu->has_src) {
        bw_u16(&w, npdu->snet);
        bw_u8(&w, npdu->slen);
        bw_bytes(&w, npdu->sadr, (size_t)npdu->slen);
    }
    if (npdu->has_dest) {
        bw_u8(&w, npdu->hop_count);
    }
    if (npdu->is_network_message) {
        bw_u8(&w, npdu->message_type);
        if (npdu->message_type >= 0x80u) {
            bw_u16(&w, npdu->vendor_id);
        }
    }
    bw_bytes(&w, npdu->payload, npdu->payload_len);
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    *out_len = w.pos;
    return BACNET_OK;
}

int bacnet_npdu_decode(const uint8_t *buf, size_t len, bacnet_npdu_t *out) {
    if (!buf || !out) {
        return BACNET_ERR_ARG;
    }
    if (len < 2u) {
        return BACNET_ERR_TRUNCATED;
    }
    if (buf[0] != (uint8_t)BACNET_NPDU_VERSION) {
        return BACNET_ERR_MALFORMED;
    }
    memset(out, 0, sizeof(*out));
    out->version = buf[0];
    out->control = buf[1];
    out->is_network_message = (out->control & 0x80u) != 0;
    out->has_dest = (out->control & 0x20u) != 0;
    out->has_src = (out->control & 0x08u) != 0;
    out->expecting_reply = (out->control & 0x04u) != 0;
    out->priority = (uint8_t)(out->control & 0x03u);
    size_t pos = 2;
    if (out->has_dest) {
        if (len - pos < 3u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->dnet = rd_u16(buf + pos);
        pos += 2;
        out->dlen = buf[pos];
        pos++;
        if (out->dlen > BACNET_MAX_MAC_LEN) {
            return BACNET_ERR_MALFORMED;
        }
        if (len - pos < (size_t)out->dlen) {
            return BACNET_ERR_TRUNCATED;
        }
        out->dadr = out->dlen > 0 ? buf + pos : NULL;
        pos += (size_t)out->dlen;
    }
    if (out->has_src) {
        if (len - pos < 3u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->snet = rd_u16(buf + pos);
        pos += 2;
        out->slen = buf[pos];
        pos++;
        if (out->slen > BACNET_MAX_MAC_LEN) {
            return BACNET_ERR_MALFORMED;
        }
        if (len - pos < (size_t)out->slen) {
            return BACNET_ERR_TRUNCATED;
        }
        out->sadr = out->slen > 0 ? buf + pos : NULL;
        pos += (size_t)out->slen;
    }
    if (out->has_dest) {
        if (len - pos < 1u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->hop_count = buf[pos];
        pos++;
    }
    if (out->is_network_message) {
        if (len - pos < 1u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->message_type = buf[pos];
        pos++;
        if (out->message_type >= 0x80u) {
            if (len - pos < 2u) {
                return BACNET_ERR_TRUNCATED;
            }
            out->vendor_id = rd_u16(buf + pos);
            pos += 2;
        }
    }
    out->payload = buf + pos;
    out->payload_len = len - pos;
    return BACNET_OK;
}

/* ------------------------------------------------------------------------- */
/* APDU header and generic control PDUs                                       */
/* ------------------------------------------------------------------------- */

int bacnet_apdu_decode_header(const uint8_t *buf, size_t len, bacnet_apdu_header_t *out) {
    if (!buf || !out) {
        return BACNET_ERR_ARG;
    }
    if (len < 1u) {
        return BACNET_ERR_TRUNCATED;
    }
    memset(out, 0, sizeof(*out));
    out->invoke_id = -1;
    out->service = -1;
    uint8_t first = buf[0];
    uint8_t pdu_type = (uint8_t)(first >> 4);
    if (pdu_type > (uint8_t)BACNET_PDU_ABORT) {
        return BACNET_ERR_MALFORMED;
    }
    out->pdu_type = pdu_type;
    switch (pdu_type) {
    case BACNET_PDU_CONFIRMED_REQUEST:
        if ((first & 0x01u) != 0) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 4u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->segmented = (first & 0x08u) != 0;
        out->more_follows = (first & 0x04u) != 0;
        out->segmented_response_accepted = (first & 0x02u) != 0;
        out->max_segments = (uint8_t)(buf[1] >> 4);
        out->max_apdu_size_code = (uint8_t)(buf[1] & 0x0Fu);
        if (out->max_apdu_size_code > 5u) {
            return BACNET_ERR_MALFORMED;
        }
        out->invoke_id = (int)buf[2];
        if (out->segmented) {
            if (len < 6u) {
                return BACNET_ERR_TRUNCATED;
            }
            out->sequence = buf[3];
            out->window = buf[4];
            out->service = (int)buf[5];
            out->body_offset = 6u;
        } else {
            out->service = (int)buf[3];
            out->body_offset = 4u;
        }
        return BACNET_OK;
    case BACNET_PDU_UNCONFIRMED_REQUEST:
        if (first != 0x10u) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 2u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->service = (int)buf[1];
        out->body_offset = 2u;
        return BACNET_OK;
    case BACNET_PDU_SIMPLE_ACK:
        if ((first & 0x0Fu) != 0) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 3u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->invoke_id = (int)buf[1];
        out->service = (int)buf[2];
        out->body_offset = 3u;
        return BACNET_OK;
    case BACNET_PDU_COMPLEX_ACK:
        if ((first & 0x03u) != 0) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 3u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->segmented = (first & 0x08u) != 0;
        out->more_follows = (first & 0x04u) != 0;
        out->invoke_id = (int)buf[1];
        out->service = (int)buf[2];
        if (out->segmented) {
            if (len < 5u) {
                return BACNET_ERR_TRUNCATED;
            }
            out->sequence = buf[3];
            out->window = buf[4];
            out->body_offset = 5u;
        } else {
            out->body_offset = 3u;
        }
        return BACNET_OK;
    case BACNET_PDU_SEGMENT_ACK:
        if ((first & 0x0Cu) != 0) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 4u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->server = (first & 0x01u) != 0;
        out->more_follows = (first & 0x02u) != 0;
        out->invoke_id = (int)buf[1];
        out->sequence = buf[2];
        out->window = buf[3];
        out->body_offset = 4u;
        return BACNET_OK;
    case BACNET_PDU_ERROR:
        if (first != 0x50u) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 3u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->invoke_id = (int)buf[1];
        out->service = (int)buf[2];
        out->body_offset = 3u;
        return BACNET_OK;
    case BACNET_PDU_REJECT:
        if (first != 0x60u) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 3u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->invoke_id = (int)buf[1];
        out->reason = buf[2];
        out->body_offset = 3u;
        return BACNET_OK;
    case BACNET_PDU_ABORT:
        if ((first & 0x0Eu) != 0) {
            return BACNET_ERR_MALFORMED;
        }
        if (len < 3u) {
            return BACNET_ERR_TRUNCATED;
        }
        out->server = (first & 0x01u) != 0;
        out->invoke_id = (int)buf[1];
        out->reason = buf[2];
        out->body_offset = 3u;
        return BACNET_OK;
    default:
        return BACNET_ERR_MALFORMED;
    }
}

int bacnet_simple_ack_encode(uint8_t invoke_id, uint8_t service, uint8_t *out, size_t cap,
                             size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (cap < 3u) {
        return BACNET_ERR_NO_SPACE;
    }
    out[0] = 0x20u;
    out[1] = invoke_id;
    out[2] = service;
    *out_len = 3u;
    return BACNET_OK;
}

int bacnet_error_apdu_encode(uint8_t invoke_id, uint8_t service, uint32_t error_class,
                             uint32_t error_code, uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_u8(&w, 0x50u);
    bw_u8(&w, invoke_id);
    bw_u8(&w, service);
    bacnet_value_t cls;
    memset(&cls, 0, sizeof(cls));
    cls.type = BACNET_APP_ENUMERATED;
    cls.enumerated = error_class;
    int rc = encode_app_value_w(&w, &cls);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    bacnet_value_t code;
    memset(&code, 0, sizeof(code));
    code.type = BACNET_APP_ENUMERATED;
    code.enumerated = error_code;
    rc = encode_app_value_w(&w, &code);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_error_apdu_decode(const uint8_t *buf, size_t len, uint8_t *invoke_id,
                             uint8_t *service, uint32_t *error_class, uint32_t *error_code) {
    if (!buf || !invoke_id || !service || !error_class || !error_code) {
        return BACNET_ERR_ARG;
    }
    if (len < 3u) {
        return BACNET_ERR_TRUNCATED;
    }
    if (buf[0] != 0x50u) {
        return BACNET_ERR_MALFORMED;
    }
    uint8_t inv = buf[1];
    uint8_t svc = buf[2];
    size_t off = 3u;
    bacnet_value_t cv;
    size_t used = 0;
    int rc = bacnet_decode_app_value(buf + off, len - off, &cv, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (cv.type != BACNET_APP_ENUMERATED) {
        return BACNET_ERR_MALFORMED;
    }
    uint32_t eclass = cv.enumerated;
    off += used;
    if (off >= len) {
        return BACNET_ERR_TRUNCATED;
    }
    bacnet_value_t cdv;
    used = 0;
    rc = bacnet_decode_app_value(buf + off, len - off, &cdv, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (cdv.type != BACNET_APP_ENUMERATED) {
        return BACNET_ERR_MALFORMED;
    }
    off += used;
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    *invoke_id = inv;
    *service = svc;
    *error_class = eclass;
    *error_code = cdv.enumerated;
    return BACNET_OK;
}

int bacnet_reject_apdu_encode(uint8_t invoke_id, uint8_t reason, uint8_t *out, size_t cap,
                              size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (cap < 3u) {
        return BACNET_ERR_NO_SPACE;
    }
    out[0] = 0x60u;
    out[1] = invoke_id;
    out[2] = reason;
    *out_len = 3u;
    return BACNET_OK;
}

int bacnet_reject_apdu_decode(const uint8_t *buf, size_t len, uint8_t *invoke_id,
                              uint8_t *reason) {
    if (!buf || !invoke_id || !reason) {
        return BACNET_ERR_ARG;
    }
    if (len < 3u) {
        return BACNET_ERR_TRUNCATED;
    }
    if (len != 3u) {
        return BACNET_ERR_MALFORMED;
    }
    if (buf[0] != 0x60u) {
        return BACNET_ERR_MALFORMED;
    }
    *invoke_id = buf[1];
    *reason = buf[2];
    return BACNET_OK;
}

int bacnet_abort_apdu_encode(uint8_t invoke_id, bool server, uint8_t reason, uint8_t *out,
                             size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (cap < 3u) {
        return BACNET_ERR_NO_SPACE;
    }
    out[0] = (uint8_t)(0x70u | (server ? 0x01u : 0x00u));
    out[1] = invoke_id;
    out[2] = reason;
    *out_len = 3u;
    return BACNET_OK;
}

int bacnet_abort_apdu_decode(const uint8_t *buf, size_t len, uint8_t *invoke_id, bool *server,
                             uint8_t *reason) {
    if (!buf || !invoke_id || !server || !reason) {
        return BACNET_ERR_ARG;
    }
    if (len < 3u) {
        return BACNET_ERR_TRUNCATED;
    }
    if (len != 3u) {
        return BACNET_ERR_MALFORMED;
    }
    if ((buf[0] & 0xFEu) != 0x70u) {
        return BACNET_ERR_MALFORMED;
    }
    *server = (buf[0] & 0x01u) != 0;
    *invoke_id = buf[1];
    *reason = buf[2];
    return BACNET_OK;
}

/* ------------------------------------------------------------------------- */
/* Service bodies                                                             */
/* ------------------------------------------------------------------------- */

/* Who-Is */

static int write_who_is_body(bw_t *w, bool has_limits, uint32_t low, uint32_t high) {
    if (!has_limits) {
        return BACNET_OK;
    }
    if (low > high) {
        bw_fail(w, BACNET_ERR_MALFORMED);
        return BACNET_ERR_MALFORMED;
    }
    bw_unsigned_like(w, 0u, true, low);
    bw_unsigned_like(w, 1u, true, high);
    return w->err;
}

int bacnet_who_is_encode(bool has_limits, uint32_t low, uint32_t high, uint8_t *out,
                         size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_who_is_body(&w, has_limits, low, high);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_who_is_decode(const uint8_t *buf, size_t len, bool *has_limits, uint32_t *low,
                         uint32_t *high) {
    if (!has_limits || !low || !high) {
        return BACNET_ERR_ARG;
    }
    *has_limits = false;
    *low = 0;
    *high = 0;
    if (len == 0) {
        return BACNET_OK;
    }
    if (!buf) {
        return BACNET_ERR_ARG;
    }
    size_t off = 0;
    uint32_t lo = 0;
    uint32_t hi = 0;
    size_t used = 0;
    int rc = bacnet_decode_context_unsigned(0u, buf, len, &lo, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    if (off >= len) {
        return BACNET_ERR_MALFORMED;
    }
    rc = bacnet_decode_context_unsigned(1u, buf + off, len - off, &hi, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    if (lo > hi) {
        return BACNET_ERR_MALFORMED;
    }
    *has_limits = true;
    *low = lo;
    *high = hi;
    return BACNET_OK;
}

/* I-Am */

static int write_i_am_body(bw_t *w, bacnet_object_id_t device_id, uint32_t max_apdu,
                           uint32_t segmentation, uint32_t vendor_id) {
    if (device_id.type != (uint32_t)BACNET_OBJ_DEVICE) {
        bw_fail(w, BACNET_ERR_MALFORMED);
        return BACNET_ERR_MALFORMED;
    }
    if (segmentation > 3u) {
        bw_fail(w, BACNET_ERR_MALFORMED);
        return BACNET_ERR_MALFORMED;
    }
    bacnet_value_t v;
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_OBJECT_IDENTIFIER;
    v.object_id = device_id;
    int rc = encode_app_value_w(w, &v);
    if (rc != BACNET_OK) {
        return rc;
    }
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_UNSIGNED;
    v.unsigned_ = max_apdu;
    rc = encode_app_value_w(w, &v);
    if (rc != BACNET_OK) {
        return rc;
    }
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_ENUMERATED;
    v.enumerated = segmentation;
    rc = encode_app_value_w(w, &v);
    if (rc != BACNET_OK) {
        return rc;
    }
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_UNSIGNED;
    v.unsigned_ = vendor_id;
    rc = encode_app_value_w(w, &v);
    if (rc != BACNET_OK) {
        return rc;
    }
    return w->err;
}

int bacnet_i_am_encode(bacnet_object_id_t device_id, uint32_t max_apdu,
                       uint32_t segmentation, uint32_t vendor_id, uint8_t *out, size_t cap,
                       size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_i_am_body(&w, device_id, max_apdu, segmentation, vendor_id);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_i_am_decode(const uint8_t *buf, size_t len, bacnet_object_id_t *device_id,
                       uint32_t *max_apdu, uint32_t *segmentation, uint32_t *vendor_id) {
    if (!buf || !device_id || !max_apdu || !segmentation || !vendor_id) {
        return BACNET_ERR_ARG;
    }
    size_t off = 0;
    bacnet_value_t v;
    size_t used = 0;
    int rc = bacnet_decode_app_value(buf, len, &v, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (v.type != BACNET_APP_OBJECT_IDENTIFIER ||
        v.object_id.type != (uint32_t)BACNET_OBJ_DEVICE) {
        return BACNET_ERR_MALFORMED;
    }
    bacnet_object_id_t dev = v.object_id;
    off += used;
    if (off >= len) {
        return BACNET_ERR_TRUNCATED;
    }
    rc = bacnet_decode_app_value(buf + off, len - off, &v, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (v.type != BACNET_APP_UNSIGNED) {
        return BACNET_ERR_MALFORMED;
    }
    uint32_t max_a = v.unsigned_;
    off += used;
    if (off >= len) {
        return BACNET_ERR_TRUNCATED;
    }
    rc = bacnet_decode_app_value(buf + off, len - off, &v, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (v.type != BACNET_APP_ENUMERATED || v.enumerated > 3u) {
        return BACNET_ERR_MALFORMED;
    }
    uint32_t seg = v.enumerated;
    off += used;
    if (off >= len) {
        return BACNET_ERR_TRUNCATED;
    }
    rc = bacnet_decode_app_value(buf + off, len - off, &v, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (v.type != BACNET_APP_UNSIGNED) {
        return BACNET_ERR_MALFORMED;
    }
    off += used;
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    *device_id = dev;
    *max_apdu = max_a;
    *segmentation = seg;
    *vendor_id = v.unsigned_;
    return BACNET_OK;
}

/* ReadProperty request */

static void bw_ctx_unsigned(bw_t *w, uint8_t tag, uint32_t value) {
    bw_unsigned_like(w, tag, true, value);
}

static void bw_ctx_object_id(bw_t *w, uint8_t tag, bacnet_object_id_t id) {
    bw_tag_primitive_header(w, tag, true, 4);
    bw_u32(w, bacnet_object_id_to_u32(id));
}

static int write_rp_request_body(bw_t *w, bacnet_object_id_t object_id, uint32_t property_id,
                                 int32_t array_index) {
    if (array_index < -1) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    bw_ctx_object_id(w, 0u, object_id);
    bw_ctx_unsigned(w, 1u, property_id);
    if (array_index >= 0) {
        bw_ctx_unsigned(w, 2u, (uint32_t)array_index);
    }
    return w->err;
}

int bacnet_read_property_request_encode(bacnet_object_id_t object_id, uint32_t property_id,
                                        int32_t array_index, uint8_t *out, size_t cap,
                                        size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_rp_request_body(&w, object_id, property_id, array_index);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

static int decode_optional_array_index(const uint8_t *buf, size_t len, size_t *off,
                                       int32_t *array_index) {
    *array_index = -1;
    if (*off >= len) {
        return BACNET_OK;
    }
    tag_info_t ti;
    int rc = parse_tag_header(buf + *off, len - *off, &ti);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (ti.context && ti.tag == 2u && ti.lvt != 6u && ti.lvt != 7u) {
        uint32_t idx = 0;
        size_t used = 0;
        rc = bacnet_decode_context_unsigned(2u, buf + *off, len - *off, &idx, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        if (idx > 0x7FFFFFFFu) {
            return BACNET_ERR_MALFORMED;
        }
        *array_index = (int32_t)idx;
        *off += used;
    }
    return BACNET_OK;
}

int bacnet_read_property_request_decode(const uint8_t *buf, size_t len,
                                        bacnet_object_id_t *object_id, uint32_t *property_id,
                                        int32_t *array_index) {
    if (!buf || !object_id || !property_id || !array_index) {
        return BACNET_ERR_ARG;
    }
    size_t off = 0;
    size_t used = 0;
    int rc = bacnet_decode_context_object_id(0u, buf, len, object_id, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    uint32_t prop = 0;
    rc = bacnet_decode_context_enumerated(1u, buf + off, len - off, &prop, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    int32_t idx = -1;
    rc = decode_optional_array_index(buf, len, &off, &idx);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    *property_id = prop;
    *array_index = idx;
    return BACNET_OK;
}

/* ReadProperty ACK */

static void bw_rp_ack_prefix(bw_t *w, bacnet_object_id_t object_id, uint32_t property_id,
                             int32_t array_index) {
    bw_ctx_object_id(w, 0u, object_id);
    bw_ctx_unsigned(w, 1u, property_id);
    if (array_index >= 0) {
        bw_ctx_unsigned(w, 2u, (uint32_t)array_index);
    }
    bw_opening_tag(w, 3u);
}

int bacnet_read_property_ack_encode(bacnet_object_id_t object_id, uint32_t property_id,
                                    int32_t array_index, const bacnet_value_t *values,
                                    size_t value_count, uint8_t *out, size_t cap,
                                    size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (!values || value_count == 0 || array_index < -1) {
        return BACNET_ERR_ARG;
    }
    bw_t w;
    bw_init(&w, out, cap);
    bw_rp_ack_prefix(&w, object_id, property_id, array_index);
    for (size_t i = 0; i < value_count; i++) {
        int rc = encode_app_value_w(&w, &values[i]);
        if (rc != BACNET_OK) {
            *out_len = 0;
            return rc;
        }
    }
    bw_closing_tag(&w, 3u);
    return make_writer_result(&w, out_len);
}

int bacnet_read_property_ack_decode(const uint8_t *buf, size_t len,
                                    bacnet_object_id_t *object_id, uint32_t *property_id,
                                    int32_t *array_index, bacnet_value_t *values,
                                    size_t max_values, size_t *value_count) {
    if (!buf || !object_id || !property_id || !array_index || !value_count) {
        return BACNET_ERR_ARG;
    }
    if (max_values > 0 && !values) {
        return BACNET_ERR_ARG;
    }
    *value_count = 0;
    size_t off = 0;
    size_t used = 0;
    int rc = bacnet_decode_context_object_id(0u, buf, len, object_id, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    uint32_t prop = 0;
    rc = bacnet_decode_context_enumerated(1u, buf + off, len - off, &prop, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    int32_t idx = -1;
    rc = decode_optional_array_index(buf, len, &off, &idx);
    if (rc != BACNET_OK) {
        return rc;
    }
    rc = bacnet_decode_opening_tag(3u, buf + off, len - off, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    size_t count = 0;
    for (;;) {
        if (off >= len) {
            return BACNET_ERR_TRUNCATED;
        }
        tag_info_t ti;
        rc = parse_tag_header(buf + off, len - off, &ti);
        if (rc != BACNET_OK) {
            return rc;
        }
        if (ti.lvt == 7u) {
            if (!ti.context || ti.tag != 3u) {
                return BACNET_ERR_MALFORMED;
            }
            off += ti.header_len;
            break;
        }
        if (count >= max_values) {
            return BACNET_ERR_NO_SPACE;
        }
        size_t val_used = 0;
        rc = bacnet_decode_app_value(buf + off, len - off, &values[count], &val_used);
        if (rc != BACNET_OK) {
            return rc;
        }
        count++;
        off += val_used;
    }
    if (count == 0) {
        return BACNET_ERR_MALFORMED;
    }
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    *property_id = prop;
    *array_index = idx;
    *value_count = count;
    return BACNET_OK;
}

/* WriteProperty request */

static int write_wp_request_body(bw_t *w, bacnet_object_id_t object_id, uint32_t property_id,
                                 int32_t array_index, const bacnet_value_t *value,
                                 int priority) {
    if (!value || array_index < -1) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    if (priority != 0 && (priority < 1 || priority > 16)) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    bw_ctx_object_id(w, 0u, object_id);
    bw_ctx_unsigned(w, 1u, property_id);
    if (array_index >= 0) {
        bw_ctx_unsigned(w, 2u, (uint32_t)array_index);
    }
    bw_opening_tag(w, 3u);
    int rc = encode_app_value_w(w, value);
    if (rc != BACNET_OK) {
        return rc;
    }
    bw_closing_tag(w, 3u);
    if (priority != 0) {
        bw_ctx_unsigned(w, 4u, (uint32_t)priority);
    }
    return w->err;
}

int bacnet_write_property_request_encode(bacnet_object_id_t object_id, uint32_t property_id,
                                         int32_t array_index, const bacnet_value_t *value,
                                         int priority, uint8_t *out, size_t cap,
                                         size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_wp_request_body(&w, object_id, property_id, array_index, value, priority);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_write_property_request_decode(const uint8_t *buf, size_t len,
                                         bacnet_object_id_t *object_id, uint32_t *property_id,
                                         int32_t *array_index, bacnet_value_t *value,
                                         int *priority) {
    if (!buf || !object_id || !property_id || !array_index || !value || !priority) {
        return BACNET_ERR_ARG;
    }
    *priority = 0;
    size_t off = 0;
    size_t used = 0;
    int rc = bacnet_decode_context_object_id(0u, buf, len, object_id, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    uint32_t prop = 0;
    rc = bacnet_decode_context_enumerated(1u, buf + off, len - off, &prop, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    int32_t idx = -1;
    rc = decode_optional_array_index(buf, len, &off, &idx);
    if (rc != BACNET_OK) {
        return rc;
    }
    rc = bacnet_decode_opening_tag(3u, buf + off, len - off, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    size_t val_used = 0;
    bacnet_value_t incoming;
    rc = bacnet_decode_app_value(buf + off, len - off, &incoming, &val_used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += val_used;
    rc = bacnet_decode_closing_tag(3u, buf + off, len - off, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    int prio = 0;
    if (off < len) {
        uint32_t pval = 0;
        rc = bacnet_decode_context_unsigned(4u, buf + off, len - off, &pval, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        if (pval < 1u || pval > 16u) {
            return BACNET_ERR_MALFORMED;
        }
        prio = (int)pval;
        off += used;
    }
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    *property_id = prop;
    *array_index = idx;
    *value = incoming;
    *priority = prio;
    return BACNET_OK;
}

/* ReadPropertyMultiple request */

static bool same_object_id(bacnet_object_id_t a, bacnet_object_id_t b) {
    return a.type == b.type && a.instance == b.instance;
}

static int write_rpm_request_body(bw_t *w, const bacnet_rpm_req_entry_t *entries,
                                  size_t entry_count) {
    if (!entries || entry_count == 0) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    size_t i = 0;
    while (i < entry_count) {
        if (entries[i].array_index < -1) {
            bw_fail(w, BACNET_ERR_ARG);
            return BACNET_ERR_ARG;
        }
        bacnet_object_id_t obj = entries[i].object_id;
        bw_ctx_object_id(w, 0u, obj);
        bw_opening_tag(w, 1u);
        do {
            if (entries[i].array_index < -1) {
                bw_fail(w, BACNET_ERR_ARG);
                return BACNET_ERR_ARG;
            }
            bw_ctx_unsigned(w, 0u, entries[i].property_id);
            if (entries[i].array_index >= 0) {
                bw_ctx_unsigned(w, 1u, (uint32_t)entries[i].array_index);
            }
            i++;
        } while (i < entry_count && same_object_id(entries[i].object_id, obj));
        bw_closing_tag(w, 1u);
    }
    return w->err;
}

int bacnet_rpm_request_encode(const bacnet_rpm_req_entry_t *entries, size_t entry_count,
                              uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_rpm_request_body(&w, entries, entry_count);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_rpm_request_decode(const uint8_t *buf, size_t len, bacnet_rpm_req_entry_t *entries,
                              size_t max_entries, size_t *entry_count) {
    if (!buf || !entry_count) {
        return BACNET_ERR_ARG;
    }
    if (max_entries > 0 && !entries) {
        return BACNET_ERR_ARG;
    }
    *entry_count = 0;
    if (len == 0) {
        return BACNET_ERR_MALFORMED;
    }
    size_t off = 0;
    size_t count = 0;
    while (off < len) {
        bacnet_object_id_t obj;
        size_t used = 0;
        int rc = bacnet_decode_context_object_id(0u, buf + off, len - off, &obj, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        off += used;
        rc = bacnet_decode_opening_tag(1u, buf + off, len - off, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        off += used;
        size_t prop_count = 0;
        for (;;) {
            if (off >= len) {
                return BACNET_ERR_TRUNCATED;
            }
            tag_info_t ti;
            rc = parse_tag_header(buf + off, len - off, &ti);
            if (rc != BACNET_OK) {
                return rc;
            }
            if (ti.lvt == 7u) {
                if (!ti.context || ti.tag != 1u) {
                    return BACNET_ERR_MALFORMED;
                }
                off += ti.header_len;
                break;
            }
            uint32_t prop = 0;
            rc = bacnet_decode_context_enumerated(0u, buf + off, len - off, &prop, &used);
            if (rc != BACNET_OK) {
                return rc;
            }
            off += used;
            int32_t idx = -1;
            if (off < len) {
                tag_info_t next;
                rc = parse_tag_header(buf + off, len - off, &next);
                if (rc != BACNET_OK) {
                    return rc;
                }
                if (next.context && next.tag == 1u && next.lvt != 6u && next.lvt != 7u) {
                    uint32_t ival = 0;
                    rc = bacnet_decode_context_unsigned(1u, buf + off, len - off, &ival,
                                                        &used);
                    if (rc != BACNET_OK) {
                        return rc;
                    }
                    if (ival > 0x7FFFFFFFu) {
                        return BACNET_ERR_MALFORMED;
                    }
                    idx = (int32_t)ival;
                    off += used;
                }
            }
            if (count >= max_entries) {
                return BACNET_ERR_NO_SPACE;
            }
            entries[count].object_id = obj;
            entries[count].property_id = prop;
            entries[count].array_index = idx;
            count++;
            prop_count++;
        }
        if (prop_count == 0) {
            return BACNET_ERR_MALFORMED;
        }
    }
    *entry_count = count;
    return BACNET_OK;
}

/* ReadPropertyMultiple ACK */

static int write_rpm_ack_body(bw_t *w, const bacnet_rpm_result_t *results,
                              size_t result_count) {
    if (!results || result_count == 0) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    size_t i = 0;
    while (i < result_count) {
        bacnet_object_id_t obj = results[i].object_id;
        bw_ctx_object_id(w, 0u, obj);
        bw_opening_tag(w, 1u);
        do {
            const bacnet_rpm_result_t *res = &results[i];
            if (res->array_index < -1) {
                bw_fail(w, BACNET_ERR_ARG);
                return BACNET_ERR_ARG;
            }
            bw_ctx_unsigned(w, 2u, res->property_id);
            if (res->array_index >= 0) {
                bw_ctx_unsigned(w, 3u, (uint32_t)res->array_index);
            }
            if (res->is_error) {
                bw_opening_tag(w, 5u);
                bacnet_value_t ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = BACNET_APP_ENUMERATED;
                ev.enumerated = res->error_class;
                int rc = encode_app_value_w(w, &ev);
                if (rc != BACNET_OK) {
                    return rc;
                }
                memset(&ev, 0, sizeof(ev));
                ev.type = BACNET_APP_ENUMERATED;
                ev.enumerated = res->error_code;
                rc = encode_app_value_w(w, &ev);
                if (rc != BACNET_OK) {
                    return rc;
                }
                bw_closing_tag(w, 5u);
            } else {
                if (!res->values || res->value_count == 0) {
                    bw_fail(w, BACNET_ERR_ARG);
                    return BACNET_ERR_ARG;
                }
                bw_opening_tag(w, 4u);
                for (size_t k = 0; k < res->value_count; k++) {
                    int rc = encode_app_value_w(w, &res->values[k]);
                    if (rc != BACNET_OK) {
                        return rc;
                    }
                }
                bw_closing_tag(w, 4u);
            }
            i++;
        } while (i < result_count && same_object_id(results[i].object_id, obj));
        bw_closing_tag(w, 1u);
    }
    return w->err;
}

int bacnet_rpm_ack_encode(const bacnet_rpm_result_t *results, size_t result_count,
                          uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_rpm_ack_body(&w, results, result_count);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_rpm_ack_decode(const uint8_t *buf, size_t len, bacnet_rpm_ack_entry_t *entries,
                          size_t max_entries, size_t *entry_count) {
    if (!buf || !entry_count) {
        return BACNET_ERR_ARG;
    }
    if (max_entries > 0 && !entries) {
        return BACNET_ERR_ARG;
    }
    *entry_count = 0;
    if (len == 0) {
        return BACNET_ERR_MALFORMED;
    }
    size_t off = 0;
    size_t count = 0;
    while (off < len) {
        bacnet_object_id_t obj;
        size_t used = 0;
        int rc = bacnet_decode_context_object_id(0u, buf + off, len - off, &obj, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        off += used;
        rc = bacnet_decode_opening_tag(1u, buf + off, len - off, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        off += used;
        size_t prop_count = 0;
        for (;;) {
            if (off >= len) {
                return BACNET_ERR_TRUNCATED;
            }
            tag_info_t ti;
            rc = parse_tag_header(buf + off, len - off, &ti);
            if (rc != BACNET_OK) {
                return rc;
            }
            if (ti.lvt == 7u) {
                if (!ti.context || ti.tag != 1u) {
                    return BACNET_ERR_MALFORMED;
                }
                off += ti.header_len;
                break;
            }
            uint32_t prop = 0;
            rc = bacnet_decode_context_enumerated(2u, buf + off, len - off, &prop, &used);
            if (rc != BACNET_OK) {
                return rc;
            }
            off += used;
            int32_t idx = -1;
            if (off < len) {
                tag_info_t next;
                rc = parse_tag_header(buf + off, len - off, &next);
                if (rc != BACNET_OK) {
                    return rc;
                }
                if (next.context && next.tag == 3u && next.lvt != 6u && next.lvt != 7u) {
                    uint32_t ival = 0;
                    rc = bacnet_decode_context_unsigned(3u, buf + off, len - off, &ival,
                                                        &used);
                    if (rc != BACNET_OK) {
                        return rc;
                    }
                    if (ival > 0x7FFFFFFFu) {
                        return BACNET_ERR_MALFORMED;
                    }
                    idx = (int32_t)ival;
                    off += used;
                }
            }
            if (off >= len) {
                return BACNET_ERR_TRUNCATED;
            }
            tag_info_t block;
            rc = parse_tag_header(buf + off, len - off, &block);
            if (rc != BACNET_OK) {
                return rc;
            }
            if (!block.context || block.lvt != 6u || (block.tag != 4u && block.tag != 5u)) {
                return BACNET_ERR_MALFORMED;
            }
            bacnet_rpm_ack_entry_t entry;
            memset(&entry, 0, sizeof(entry));
            entry.object_id = obj;
            entry.property_id = prop;
            entry.array_index = idx;
            if (block.tag == 4u) {
                rc = bacnet_decode_opening_tag(4u, buf + off, len - off, &used);
                if (rc != BACNET_OK) {
                    return rc;
                }
                off += used;
                for (;;) {
                    if (off >= len) {
                        return BACNET_ERR_TRUNCATED;
                    }
                    tag_info_t vti;
                    rc = parse_tag_header(buf + off, len - off, &vti);
                    if (rc != BACNET_OK) {
                        return rc;
                    }
                    if (vti.lvt == 7u) {
                        if (!vti.context || vti.tag != 4u) {
                            return BACNET_ERR_MALFORMED;
                        }
                        off += vti.header_len;
                        break;
                    }
                    bacnet_value_t val;
                    size_t val_used = 0;
                    rc = bacnet_decode_app_value(buf + off, len - off, &val, &val_used);
                    if (rc != BACNET_OK) {
                        return rc;
                    }
                    if (entry.value_count == 0) {
                        entry.first_value = val;
                    }
                    entry.value_count++;
                    off += val_used;
                }
                if (entry.value_count == 0) {
                    return BACNET_ERR_MALFORMED;
                }
            } else {
                rc = bacnet_decode_opening_tag(5u, buf + off, len - off, &used);
                if (rc != BACNET_OK) {
                    return rc;
                }
                off += used;
                bacnet_value_t ecv;
                bacnet_value_t ecv2;
                size_t vused = 0;
                rc = bacnet_decode_app_value(buf + off, len - off, &ecv, &vused);
                if (rc != BACNET_OK) {
                    return rc;
                }
                if (ecv.type != BACNET_APP_ENUMERATED) {
                    return BACNET_ERR_MALFORMED;
                }
                off += vused;
                rc = bacnet_decode_app_value(buf + off, len - off, &ecv2, &vused);
                if (rc != BACNET_OK) {
                    return rc;
                }
                if (ecv2.type != BACNET_APP_ENUMERATED) {
                    return BACNET_ERR_MALFORMED;
                }
                off += vused;
                rc = bacnet_decode_closing_tag(5u, buf + off, len - off, &used);
                if (rc != BACNET_OK) {
                    return rc;
                }
                off += used;
                entry.is_error = true;
                entry.error_class = ecv.enumerated;
                entry.error_code = ecv2.enumerated;
                entry.value_count = 0;
            }
            if (count >= max_entries) {
                return BACNET_ERR_NO_SPACE;
            }
            entries[count] = entry;
            count++;
            prop_count++;
        }
        if (prop_count == 0) {
            return BACNET_ERR_MALFORMED;
        }
    }
    *entry_count = count;
    return BACNET_OK;
}

/* SubscribeCOV request */

static int write_subscribe_cov_body(bw_t *w, const bacnet_subscribe_cov_t *req) {
    if (!req) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    bw_ctx_unsigned(w, 0u, req->process_id);
    bw_ctx_object_id(w, 1u, req->monitored_object);
    if (req->has_issue_confirmed) {
        bw_tag_primitive_header(w, 2u, true, 1u);
        bw_u8(w, req->issue_confirmed ? 1u : 0u);
    }
    if (req->has_lifetime) {
        bw_ctx_unsigned(w, 3u, req->lifetime);
    }
    return w->err;
}

int bacnet_subscribe_cov_encode(const bacnet_subscribe_cov_t *req, uint8_t *out, size_t cap,
                                size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_subscribe_cov_body(&w, req);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_subscribe_cov_decode(const uint8_t *buf, size_t len, bacnet_subscribe_cov_t *out) {
    if (!buf || !out) {
        return BACNET_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));
    size_t off = 0;
    size_t used = 0;
    uint32_t proc = 0;
    int rc = bacnet_decode_context_unsigned(0u, buf, len, &proc, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    bacnet_object_id_t obj;
    rc = bacnet_decode_context_object_id(1u, buf + off, len - off, &obj, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    bool has_issue = false;
    bool issue = false;
    bool has_life = false;
    uint32_t life = 0;
    if (off < len) {
        tag_info_t ti;
        rc = parse_tag_header(buf + off, len - off, &ti);
        if (rc != BACNET_OK) {
            return rc;
        }
        if (ti.context && ti.tag == 2u && ti.lvt != 6u && ti.lvt != 7u) {
            rc = bacnet_decode_context_boolean(2u, buf + off, len - off, &issue, &used);
            if (rc != BACNET_OK) {
                return rc;
            }
            has_issue = true;
            off += used;
        }
    }
    if (off < len) {
        rc = bacnet_decode_context_unsigned(3u, buf + off, len - off, &life, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        has_life = true;
        off += used;
    }
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    out->process_id = proc;
    out->monitored_object = obj;
    out->has_issue_confirmed = has_issue;
    out->issue_confirmed = issue;
    out->has_lifetime = has_life;
    out->lifetime = life;
    return BACNET_OK;
}

bool bacnet_subscribe_cov_is_cancel(const bacnet_subscribe_cov_t *req) {
    if (!req) {
        return false;
    }
    if (!req->has_issue_confirmed && !req->has_lifetime) {
        return true;
    }
    if (req->has_lifetime && req->lifetime == 0) {
        return true;
    }
    return false;
}

/* COV notification body */

static int write_cov_notification_body(bw_t *w, uint32_t process_id,
                                       bacnet_object_id_t initiating_device,
                                       bacnet_object_id_t monitored_object,
                                       uint32_t time_remaining,
                                       const bacnet_cov_property_t *props, size_t prop_count) {
    if (!props || prop_count == 0) {
        bw_fail(w, BACNET_ERR_ARG);
        return BACNET_ERR_ARG;
    }
    bw_ctx_unsigned(w, 0u, process_id);
    bw_ctx_object_id(w, 1u, initiating_device);
    bw_ctx_object_id(w, 2u, monitored_object);
    bw_ctx_unsigned(w, 3u, time_remaining);
    bw_opening_tag(w, 4u);
    for (size_t i = 0; i < prop_count; i++) {
        if (props[i].array_index < -1) {
            bw_fail(w, BACNET_ERR_ARG);
            return BACNET_ERR_ARG;
        }
        bw_ctx_unsigned(w, 0u, props[i].property_id);
        if (props[i].array_index >= 0) {
            bw_ctx_unsigned(w, 1u, (uint32_t)props[i].array_index);
        }
        bw_opening_tag(w, 2u);
        int rc = encode_app_value_w(w, &props[i].value);
        if (rc != BACNET_OK) {
            return rc;
        }
        bw_closing_tag(w, 2u);
    }
    bw_closing_tag(w, 4u);
    return w->err;
}

int bacnet_cov_notification_encode(uint32_t process_id, bacnet_object_id_t initiating_device,
                                   bacnet_object_id_t monitored_object,
                                   uint32_t time_remaining,
                                   const bacnet_cov_property_t *props, size_t prop_count,
                                   uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    int rc = write_cov_notification_body(&w, process_id, initiating_device, monitored_object,
                                         time_remaining, props, prop_count);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

int bacnet_cov_notification_decode(const uint8_t *buf, size_t len, uint32_t *process_id,
                                   bacnet_object_id_t *initiating_device,
                                   bacnet_object_id_t *monitored_object,
                                   uint32_t *time_remaining, bacnet_cov_property_t *props,
                                   size_t max_props, size_t *prop_count) {
    if (!buf || !process_id || !initiating_device || !monitored_object || !time_remaining ||
        !prop_count) {
        return BACNET_ERR_ARG;
    }
    if (max_props > 0 && !props) {
        return BACNET_ERR_ARG;
    }
    *prop_count = 0;
    size_t off = 0;
    size_t used = 0;
    uint32_t proc = 0;
    int rc = bacnet_decode_context_unsigned(0u, buf, len, &proc, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    bacnet_object_id_t init_dev;
    rc = bacnet_decode_context_object_id(1u, buf + off, len - off, &init_dev, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    bacnet_object_id_t mon_obj;
    rc = bacnet_decode_context_object_id(2u, buf + off, len - off, &mon_obj, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    uint32_t remaining = 0;
    rc = bacnet_decode_context_unsigned(3u, buf + off, len - off, &remaining, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    rc = bacnet_decode_opening_tag(4u, buf + off, len - off, &used);
    if (rc != BACNET_OK) {
        return rc;
    }
    off += used;
    size_t count = 0;
    bool count_only = props == NULL;
    for (;;) {
        if (off >= len) {
            return BACNET_ERR_TRUNCATED;
        }
        tag_info_t ti;
        rc = parse_tag_header(buf + off, len - off, &ti);
        if (rc != BACNET_OK) {
            return rc;
        }
        if (ti.lvt == 7u) {
            if (!ti.context || ti.tag != 4u) {
                return BACNET_ERR_MALFORMED;
            }
            off += ti.header_len;
            break;
        }
        uint32_t prop = 0;
        rc = bacnet_decode_context_enumerated(0u, buf + off, len - off, &prop, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        off += used;
        int32_t idx = -1;
        if (off < len) {
            tag_info_t next;
            rc = parse_tag_header(buf + off, len - off, &next);
            if (rc != BACNET_OK) {
                return rc;
            }
            if (next.context && next.tag == 1u && next.lvt != 6u && next.lvt != 7u) {
                uint32_t ival = 0;
                rc = bacnet_decode_context_unsigned(1u, buf + off, len - off, &ival, &used);
                if (rc != BACNET_OK) {
                    return rc;
                }
                if (ival > 0x7FFFFFFFu) {
                    return BACNET_ERR_MALFORMED;
                }
                idx = (int32_t)ival;
                off += used;
            }
        }
        rc = bacnet_decode_opening_tag(2u, buf + off, len - off, &used);
        if (rc != BACNET_OK) {
            return rc;
        }
        off += used;
        bacnet_value_t first;
        memset(&first, 0, sizeof(first));
        size_t values_seen = 0;
        for (;;) {
            if (off >= len) {
                return BACNET_ERR_TRUNCATED;
            }
            tag_info_t vti;
            rc = parse_tag_header(buf + off, len - off, &vti);
            if (rc != BACNET_OK) {
                return rc;
            }
            if (vti.lvt == 7u) {
                if (!vti.context || vti.tag != 2u) {
                    return BACNET_ERR_MALFORMED;
                }
                off += vti.header_len;
                break;
            }
            bacnet_value_t val;
            size_t val_used = 0;
            rc = bacnet_decode_app_value(buf + off, len - off, &val, &val_used);
            if (rc != BACNET_OK) {
                return rc;
            }
            if (values_seen == 0) {
                first = val;
            }
            values_seen++;
            off += val_used;
        }
        if (values_seen == 0) {
            return BACNET_ERR_MALFORMED;
        }
        if (!count_only) {
            if (count >= max_props) {
                return BACNET_ERR_NO_SPACE;
            }
            props[count].property_id = prop;
            props[count].array_index = idx;
            props[count].value = first;
            props[count].value_count = values_seen;
        }
        count++;
    }
    if (off != len) {
        return BACNET_ERR_MALFORMED;
    }
    if (count == 0) {
        return BACNET_ERR_MALFORMED;
    }
    *process_id = proc;
    *initiating_device = init_dev;
    *monitored_object = mon_obj;
    *time_remaining = remaining;
    *prop_count = count;
    return BACNET_OK;
}

int bacnet_cov_notification_apdu_encode(bool confirmed, uint8_t invoke_id,
                                        uint32_t process_id,
                                        bacnet_object_id_t initiating_device,
                                        bacnet_object_id_t monitored_object,
                                        uint32_t time_remaining,
                                        const bacnet_cov_property_t *props, size_t prop_count,
                                        uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    if (confirmed) {
        bw_u8(&w, 0x00u);
        bw_u8(&w, 0x03u);
        bw_u8(&w, invoke_id);
        bw_u8(&w, (uint8_t)BACNET_SVC_CONFIRMED_COV_NOTIFICATION);
    } else {
        bw_u8(&w, 0x10u);
        bw_u8(&w, (uint8_t)BACNET_SVC_UNCONFIRMED_COV_NOTIFICATION);
    }
    int rc = write_cov_notification_body(&w, process_id, initiating_device, monitored_object,
                                         time_remaining, props, prop_count);
    if (rc != BACNET_OK) {
        *out_len = 0;
        return rc;
    }
    return make_writer_result(&w, out_len);
}

/* ------------------------------------------------------------------------- */
/* Built-in object type property templates                                    */
/* ------------------------------------------------------------------------- */

static const bacnet_property_template_t k_ai_properties[] = {
    {BACNET_PROP_OBJECT_IDENTIFIER, BACNET_APP_OBJECT_IDENTIFIER, false},
    {BACNET_PROP_OBJECT_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_OBJECT_TYPE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_PRESENT_VALUE, BACNET_APP_REAL, false},
    {BACNET_PROP_DESCRIPTION, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_STATUS_FLAGS, BACNET_APP_BIT_STRING, false},
    {BACNET_PROP_EVENT_STATE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_OUT_OF_SERVICE, BACNET_APP_BOOLEAN, true},
    {BACNET_PROP_UNITS, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_RELIABILITY, BACNET_APP_ENUMERATED, false},
};

static const bacnet_property_template_t k_ao_properties[] = {
    {BACNET_PROP_OBJECT_IDENTIFIER, BACNET_APP_OBJECT_IDENTIFIER, false},
    {BACNET_PROP_OBJECT_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_OBJECT_TYPE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_PRESENT_VALUE, BACNET_APP_REAL, true},
    {BACNET_PROP_DESCRIPTION, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_STATUS_FLAGS, BACNET_APP_BIT_STRING, false},
    {BACNET_PROP_EVENT_STATE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_OUT_OF_SERVICE, BACNET_APP_BOOLEAN, true},
    {BACNET_PROP_UNITS, BACNET_APP_ENUMERATED, true},
    {BACNET_PROP_RELIABILITY, BACNET_APP_ENUMERATED, false},
};

static const bacnet_property_template_t k_av_properties[] = {
    {BACNET_PROP_OBJECT_IDENTIFIER, BACNET_APP_OBJECT_IDENTIFIER, false},
    {BACNET_PROP_OBJECT_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_OBJECT_TYPE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_PRESENT_VALUE, BACNET_APP_REAL, true},
    {BACNET_PROP_DESCRIPTION, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_STATUS_FLAGS, BACNET_APP_BIT_STRING, false},
    {BACNET_PROP_EVENT_STATE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_OUT_OF_SERVICE, BACNET_APP_BOOLEAN, true},
    {BACNET_PROP_UNITS, BACNET_APP_ENUMERATED, true},
    {BACNET_PROP_RELIABILITY, BACNET_APP_ENUMERATED, false},
};

static const bacnet_property_template_t k_bi_properties[] = {
    {BACNET_PROP_OBJECT_IDENTIFIER, BACNET_APP_OBJECT_IDENTIFIER, false},
    {BACNET_PROP_OBJECT_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_OBJECT_TYPE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_PRESENT_VALUE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_DESCRIPTION, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_STATUS_FLAGS, BACNET_APP_BIT_STRING, false},
    {BACNET_PROP_EVENT_STATE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_OUT_OF_SERVICE, BACNET_APP_BOOLEAN, true},
    {BACNET_PROP_RELIABILITY, BACNET_APP_ENUMERATED, false},
};

static const bacnet_property_template_t k_bo_properties[] = {
    {BACNET_PROP_OBJECT_IDENTIFIER, BACNET_APP_OBJECT_IDENTIFIER, false},
    {BACNET_PROP_OBJECT_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_OBJECT_TYPE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_PRESENT_VALUE, BACNET_APP_ENUMERATED, true},
    {BACNET_PROP_DESCRIPTION, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_STATUS_FLAGS, BACNET_APP_BIT_STRING, false},
    {BACNET_PROP_EVENT_STATE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_OUT_OF_SERVICE, BACNET_APP_BOOLEAN, true},
    {BACNET_PROP_RELIABILITY, BACNET_APP_ENUMERATED, false},
};

static const bacnet_property_template_t k_bv_properties[] = {
    {BACNET_PROP_OBJECT_IDENTIFIER, BACNET_APP_OBJECT_IDENTIFIER, false},
    {BACNET_PROP_OBJECT_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_OBJECT_TYPE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_PRESENT_VALUE, BACNET_APP_ENUMERATED, true},
    {BACNET_PROP_DESCRIPTION, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_STATUS_FLAGS, BACNET_APP_BIT_STRING, false},
    {BACNET_PROP_EVENT_STATE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_OUT_OF_SERVICE, BACNET_APP_BOOLEAN, true},
    {BACNET_PROP_RELIABILITY, BACNET_APP_ENUMERATED, false},
};

static const bacnet_property_template_t k_device_properties[] = {
    {BACNET_PROP_OBJECT_IDENTIFIER, BACNET_APP_OBJECT_IDENTIFIER, false},
    {BACNET_PROP_OBJECT_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_OBJECT_TYPE, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_SYSTEM_STATUS, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_VENDOR_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_VENDOR_IDENTIFIER, BACNET_APP_UNSIGNED, false},
    {BACNET_PROP_MODEL_NAME, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_FIRMWARE_REVISION, BACNET_APP_CHARACTER_STRING, false},
    {BACNET_PROP_PROTOCOL_VERSION, BACNET_APP_UNSIGNED, false},
    {BACNET_PROP_PROTOCOL_REVISION, BACNET_APP_UNSIGNED, false},
    {BACNET_PROP_MAX_APDU_LENGTH_ACCEPTED, BACNET_APP_UNSIGNED, false},
    {BACNET_PROP_SEGMENTATION_SUPPORTED, BACNET_APP_ENUMERATED, false},
    {BACNET_PROP_OBJECT_LIST, BACNET_APP_OBJECT_IDENTIFIER, false},
};

const bacnet_property_template_t *bacnet_object_type_properties(uint32_t object_type,
                                                                size_t *count) {
    if (count) {
        *count = 0;
    }
    const bacnet_property_template_t *table = NULL;
    size_t n = 0;
    switch (object_type) {
    case BACNET_OBJ_ANALOG_INPUT:
        table = k_ai_properties;
        n = sizeof(k_ai_properties) / sizeof(k_ai_properties[0]);
        break;
    case BACNET_OBJ_ANALOG_OUTPUT:
        table = k_ao_properties;
        n = sizeof(k_ao_properties) / sizeof(k_ao_properties[0]);
        break;
    case BACNET_OBJ_ANALOG_VALUE:
        table = k_av_properties;
        n = sizeof(k_av_properties) / sizeof(k_av_properties[0]);
        break;
    case BACNET_OBJ_BINARY_INPUT:
        table = k_bi_properties;
        n = sizeof(k_bi_properties) / sizeof(k_bi_properties[0]);
        break;
    case BACNET_OBJ_BINARY_OUTPUT:
        table = k_bo_properties;
        n = sizeof(k_bo_properties) / sizeof(k_bo_properties[0]);
        break;
    case BACNET_OBJ_BINARY_VALUE:
        table = k_bv_properties;
        n = sizeof(k_bv_properties) / sizeof(k_bv_properties[0]);
        break;
    case BACNET_OBJ_DEVICE:
        table = k_device_properties;
        n = sizeof(k_device_properties) / sizeof(k_device_properties[0]);
        break;
    default:
        return NULL;
    }
    if (count) {
        *count = n;
    }
    return table;
}

int bacnet_property_value_type(uint32_t object_type, uint32_t property_id) {
    size_t count = 0;
    const bacnet_property_template_t *table = bacnet_object_type_properties(object_type,
                                                                            &count);
    if (!table) {
        return BACNET_ERR_NOT_FOUND;
    }
    for (size_t i = 0; i < count; i++) {
        if (table[i].property_id == property_id) {
            return (int)table[i].value_type;
        }
    }
    return BACNET_ERR_NOT_FOUND;
}

/* ------------------------------------------------------------------------- */
/* Codec state, COV subscriptions and dispatch                                */
/* ------------------------------------------------------------------------- */

typedef struct {
    bool active;
    uint32_t process_id;
    bacnet_object_id_t monitored_object;
    bool confirmed;
    uint32_t lifetime_remaining_s; /* 0 = indefinite */
} cov_subscription_t;

struct bacnet_codec_s {
    bacnet_cfg_t cfg;
    uint8_t next_invoke_id;
    cov_subscription_t cov[BACNET_MAX_COV_SUBSCRIPTIONS];
};

static bool cfg_valid(const bacnet_cfg_t *cfg) {
    if (!cfg) {
        return false;
    }
    if (cfg->device_instance > 0x3FFFFFu) {
        return false;
    }
    if (cfg->max_apdu < 50u || cfg->max_apdu > (uint16_t)BACNET_MAX_APDU) {
        return false;
    }
    if (cfg->segmentation > 3u) {
        return false;
    }
    if (cfg->object_count > 0 && !cfg->objects) {
        return false;
    }
    for (size_t i = 0; i < cfg->object_count; i++) {
        const bacnet_object_t *obj = &cfg->objects[i];
        if (obj->object_type > 0x3FFu || obj->instance > 0x3FFFFFu) {
            return false;
        }
        if (obj->property_count > 0 && !obj->properties) {
            return false;
        }
    }
    return true;
}

size_t bacnet_codec_storage_size(void) {
    return sizeof(struct bacnet_codec_s);
}

bacnet_codec_t *bacnet_codec_create_in(void *storage, size_t storage_size,
                                       const bacnet_cfg_t *cfg) {
    if (!storage || storage_size < sizeof(struct bacnet_codec_s)) {
        return NULL;
    }
    if (((uintptr_t)storage % _Alignof(struct bacnet_codec_s)) != 0u) {
        return NULL;
    }
    if (!cfg_valid(cfg)) {
        return NULL;
    }
    bacnet_codec_t *st = (bacnet_codec_t *)storage;
    memset(st, 0, sizeof(*st));
    st->cfg = *cfg;
    st->next_invoke_id = 0;
    return st;
}

static uint8_t max_apdu_size_code(uint16_t max_apdu) {
    static const uint16_t sizes[6] = {50u, 128u, 206u, 480u, 1024u, 1476u};
    uint8_t code = 0;
    for (uint8_t i = 0; i < 6u; i++) {
        if (max_apdu >= sizes[i]) {
            code = i;
        } else {
            break;
        }
    }
    return code;
}

static bacnet_object_t *find_object(bacnet_codec_t *st, bacnet_object_id_t id) {
    for (size_t i = 0; i < st->cfg.object_count; i++) {
        bacnet_object_t *obj = &st->cfg.objects[i];
        if ((uint32_t)obj->object_type == id.type && obj->instance == id.instance) {
            return obj;
        }
    }
    return NULL;
}

static bacnet_property_t *find_property(bacnet_object_t *obj, uint32_t property_id) {
    for (uint16_t i = 0; i < obj->property_count; i++) {
        if (obj->properties[i].property_id == property_id) {
            return &obj->properties[i];
        }
    }
    return NULL;
}

static bool device_synth_property(const bacnet_codec_t *st, uint32_t property_id,
                                  bacnet_value_t *out) {
    memset(out, 0, sizeof(*out));
    switch (property_id) {
    case BACNET_PROP_OBJECT_IDENTIFIER:
        out->type = BACNET_APP_OBJECT_IDENTIFIER;
        out->object_id.type = (uint32_t)BACNET_OBJ_DEVICE;
        out->object_id.instance = st->cfg.device_instance;
        return true;
    case BACNET_PROP_OBJECT_TYPE:
        out->type = BACNET_APP_ENUMERATED;
        out->enumerated = (uint32_t)BACNET_OBJ_DEVICE;
        return true;
    case BACNET_PROP_MAX_APDU_LENGTH_ACCEPTED:
        out->type = BACNET_APP_UNSIGNED;
        out->unsigned_ = st->cfg.max_apdu;
        return true;
    case BACNET_PROP_SEGMENTATION_SUPPORTED:
        out->type = BACNET_APP_ENUMERATED;
        out->enumerated = st->cfg.segmentation;
        return true;
    case BACNET_PROP_VENDOR_IDENTIFIER:
        out->type = BACNET_APP_UNSIGNED;
        out->unsigned_ = st->cfg.vendor_id;
        return true;
    case BACNET_PROP_PROTOCOL_VERSION:
        out->type = BACNET_APP_UNSIGNED;
        out->unsigned_ = 1u;
        return true;
    default:
        return false;
    }
}

typedef struct {
    bool is_error;
    uint32_t error_class;
    uint32_t error_code;
    bool multi_list;
    bacnet_value_t single;
} read_result_t;

static void set_read_error(read_result_t *res, uint32_t err_class, uint32_t err_code) {
    res->is_error = true;
    res->error_class = err_class;
    res->error_code = err_code;
}

static void resolve_object_property(bacnet_codec_t *st, bacnet_object_id_t oid,
                                    uint32_t property_id, int32_t array_index,
                                    read_result_t *res) {
    memset(res, 0, sizeof(*res));
    bool is_device = oid.type == (uint32_t)BACNET_OBJ_DEVICE &&
                     oid.instance == st->cfg.device_instance;
    bacnet_object_t *obj = find_object(st, oid);
    if (!obj && !is_device) {
        set_read_error(res, BACNET_ERR_CLASS_OBJECT, BACNET_ERR_CODE_UNKNOWN_OBJECT);
        return;
    }
    if (is_device && property_id == BACNET_PROP_OBJECT_LIST) {
        if (array_index == 0) {
            if (st->cfg.object_count > UINT32_MAX) {
                set_read_error(res, BACNET_ERR_CLASS_PROPERTY,
                               BACNET_ERR_CODE_VALUE_OUT_OF_RANGE);
                return;
            }
            res->single.type = BACNET_APP_UNSIGNED;
            res->single.unsigned_ = (uint32_t)st->cfg.object_count;
            return;
        }
        if (array_index > 0) {
            if ((size_t)array_index > st->cfg.object_count) {
                set_read_error(res, BACNET_ERR_CLASS_PROPERTY,
                               BACNET_ERR_CODE_INVALID_ARRAY_INDEX);
                return;
            }
            const bacnet_object_t *item = &st->cfg.objects[(size_t)array_index - 1u];
            res->single.type = BACNET_APP_OBJECT_IDENTIFIER;
            res->single.object_id.type = (uint32_t)item->object_type;
            res->single.object_id.instance = item->instance;
            return;
        }
        if (st->cfg.object_count == 0) {
            set_read_error(res, BACNET_ERR_CLASS_OBJECT, BACNET_ERR_CODE_OTHER);
            return;
        }
        res->multi_list = true;
        return;
    }
    if (is_device && device_synth_property(st, property_id, &res->single)) {
        if (array_index >= 0) {
            set_read_error(res, BACNET_ERR_CLASS_PROPERTY,
                           BACNET_ERR_CODE_INVALID_ARRAY_INDEX);
        }
        return;
    }
    bacnet_property_t *prop = obj ? find_property(obj, property_id) : NULL;
    if (!prop) {
        set_read_error(res, BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_UNKNOWN_PROPERTY);
        return;
    }
    if (array_index >= 0) {
        set_read_error(res, BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_INVALID_ARRAY_INDEX);
        return;
    }
    res->single = prop->value;
}

static int write_app_enum_w(bw_t *w, uint32_t value) {
    bacnet_value_t v;
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_ENUMERATED;
    v.enumerated = value;
    return encode_app_value_w(w, &v);
}

static int write_read_result_values(bw_t *w, const bacnet_codec_t *st,
                                   const read_result_t *res) {
    if (res->multi_list) {
        for (size_t i = 0; i < st->cfg.object_count; i++) {
            bacnet_value_t v;
            memset(&v, 0, sizeof(v));
            v.type = BACNET_APP_OBJECT_IDENTIFIER;
            v.object_id.type = (uint32_t)st->cfg.objects[i].object_type;
            v.object_id.instance = st->cfg.objects[i].instance;
            int rc = encode_app_value_w(w, &v);
            if (rc != BACNET_OK) {
                return rc;
            }
        }
        return w->err;
    }
    return encode_app_value_w(w, &res->single);
}

static int resp_finish(bw_t *w, size_t *resp_len, bool *has_response) {
    if (w->err != BACNET_OK) {
        *resp_len = 0;
        *has_response = false;
        return w->err;
    }
    *resp_len = w->pos;
    *has_response = true;
    return BACNET_OK;
}

static int send_simple_ack_resp(uint8_t invoke, uint8_t service, uint8_t *resp, size_t cap,
                                size_t *resp_len, bool *has_response) {
    bw_t w;
    bw_init(&w, resp, cap);
    bw_u8(&w, 0x20u);
    bw_u8(&w, invoke);
    bw_u8(&w, service);
    return resp_finish(&w, resp_len, has_response);
}

static int send_error_resp(uint8_t invoke, uint8_t service, uint32_t err_class,
                           uint32_t err_code, uint8_t *resp, size_t cap, size_t *resp_len,
                           bool *has_response) {
    bw_t w;
    bw_init(&w, resp, cap);
    bw_u8(&w, 0x50u);
    bw_u8(&w, invoke);
    bw_u8(&w, service);
    int rc = write_app_enum_w(&w, err_class);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    } else {
        rc = write_app_enum_w(&w, err_code);
        if (rc != BACNET_OK) {
            bw_fail(&w, rc);
        }
    }
    return resp_finish(&w, resp_len, has_response);
}

static int send_reject_resp(uint8_t invoke, uint8_t reason, uint8_t *resp, size_t cap,
                            size_t *resp_len, bool *has_response) {
    bw_t w;
    bw_init(&w, resp, cap);
    bw_u8(&w, 0x60u);
    bw_u8(&w, invoke);
    bw_u8(&w, reason);
    return resp_finish(&w, resp_len, has_response);
}

static int send_abort_resp(uint8_t invoke, bool server, uint8_t reason, uint8_t *resp,
                           size_t cap, size_t *resp_len, bool *has_response) {
    bw_t w;
    bw_init(&w, resp, cap);
    bw_u8(&w, (uint8_t)(0x70u | (server ? 0x01u : 0x00u)));
    bw_u8(&w, invoke);
    bw_u8(&w, reason);
    return resp_finish(&w, resp_len, has_response);
}

static uint8_t reject_reason_for_error(int rc) {
    switch (rc) {
    case BACNET_ERR_TRUNCATED:
        return (uint8_t)BACNET_REJECT_MISSING_REQUIRED_PARAMETER;
    case BACNET_ERR_VALUE:
        return (uint8_t)BACNET_REJECT_INVALID_PARAMETER_DATA_TYPE;
    case BACNET_ERR_TOO_DEEP:
    case BACNET_ERR_MALFORMED:
    case BACNET_ERR_UNSUPPORTED:
        return (uint8_t)BACNET_REJECT_INVALID_TAG;
    case BACNET_ERR_NO_SPACE:
        return (uint8_t)BACNET_REJECT_BUFFER_OVERFLOW;
    default:
        return (uint8_t)BACNET_REJECT_OTHER;
    }
}

static bool value_type_is_scalar_write(uint8_t type) {
    return type == BACNET_APP_BOOLEAN || type == BACNET_APP_UNSIGNED ||
           type == BACNET_APP_SIGNED || type == BACNET_APP_REAL ||
           type == BACNET_APP_DOUBLE || type == BACNET_APP_ENUMERATED;
}

#define BACNET_RPM_DISPATCH_MAX 16u

static int dispatch_read_property(bacnet_codec_t *st, const bacnet_apdu_header_t *hdr,
                                  const uint8_t *body, size_t body_len, uint8_t *resp,
                                  size_t cap, size_t *resp_len, bool *has_response) {
    bacnet_object_id_t oid;
    uint32_t property_id = 0;
    int32_t array_index = -1;
    int rc = bacnet_read_property_request_decode(body, body_len, &oid, &property_id,
                                                 &array_index);
    if (rc != BACNET_OK) {
        return send_reject_resp((uint8_t)hdr->invoke_id, reject_reason_for_error(rc), resp,
                                cap, resp_len, has_response);
    }
    read_result_t res;
    resolve_object_property(st, oid, property_id, array_index, &res);
    if (res.is_error) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_READ_PROPERTY, res.error_class,
                               res.error_code, resp, cap, resp_len, has_response);
    }
    bw_t w;
    bw_init(&w, resp, cap);
    bw_u8(&w, 0x30u);
    bw_u8(&w, (uint8_t)hdr->invoke_id);
    bw_u8(&w, (uint8_t)BACNET_SVC_READ_PROPERTY);
    bw_rp_ack_prefix(&w, oid, property_id, array_index);
    rc = write_read_result_values(&w, st, &res);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    } else {
        bw_closing_tag(&w, 3u);
    }
    return resp_finish(&w, resp_len, has_response);
}

static int dispatch_write_property(bacnet_codec_t *st, const bacnet_apdu_header_t *hdr,
                                   const uint8_t *body, size_t body_len, uint8_t *resp,
                                   size_t cap, size_t *resp_len, bool *has_response) {
    bacnet_object_id_t oid;
    uint32_t property_id = 0;
    int32_t array_index = -1;
    bacnet_value_t incoming;
    int priority = 0;
    int rc = bacnet_write_property_request_decode(body, body_len, &oid, &property_id,
                                                  &array_index, &incoming, &priority);
    if (rc != BACNET_OK) {
        return send_reject_resp((uint8_t)hdr->invoke_id, reject_reason_for_error(rc), resp,
                                cap, resp_len, has_response);
    }
    (void)priority; /* subset: accept 1..16 and ignore (no priority array) */
    bool is_device = oid.type == (uint32_t)BACNET_OBJ_DEVICE &&
                     oid.instance == st->cfg.device_instance;
    bacnet_object_t *obj = find_object(st, oid);
    if (!obj && !is_device) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_WRITE_PROPERTY,
                               BACNET_ERR_CLASS_OBJECT, BACNET_ERR_CODE_UNKNOWN_OBJECT, resp,
                               cap, resp_len, has_response);
    }
    bacnet_value_t synth;
    if (is_device && (property_id == BACNET_PROP_OBJECT_LIST ||
                      device_synth_property(st, property_id, &synth))) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_WRITE_PROPERTY,
                               BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_WRITE_ACCESS_DENIED,
                               resp, cap, resp_len, has_response);
    }
    bacnet_property_t *prop = obj ? find_property(obj, property_id) : NULL;
    if (!prop) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_WRITE_PROPERTY,
                               BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_UNKNOWN_PROPERTY,
                               resp, cap, resp_len, has_response);
    }
    if (array_index >= 0) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_WRITE_PROPERTY,
                               BACNET_ERR_CLASS_PROPERTY,
                               BACNET_ERR_CODE_INVALID_ARRAY_INDEX, resp, cap, resp_len,
                               has_response);
    }
    if (!prop->writable) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_WRITE_PROPERTY,
                               BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_WRITE_ACCESS_DENIED,
                               resp, cap, resp_len, has_response);
    }
    if (!value_type_is_scalar_write(incoming.type) ||
        !value_type_is_scalar_write(prop->value.type)) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_WRITE_PROPERTY,
                               BACNET_ERR_CLASS_PROPERTY,
                               BACNET_ERR_CODE_DATATYPE_NOT_SUPPORTED, resp, cap, resp_len,
                               has_response);
    }
    if (incoming.type != prop->value.type) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_WRITE_PROPERTY,
                               BACNET_ERR_CLASS_PROPERTY,
                               BACNET_ERR_CODE_INVALID_PARAMETER_DATA_TYPE, resp, cap, resp_len,
                               has_response);
    }
    prop->value = incoming;
    return send_simple_ack_resp((uint8_t)hdr->invoke_id,
                                (uint8_t)BACNET_SVC_WRITE_PROPERTY, resp, cap, resp_len,
                                has_response);
}

static int dispatch_rpm(bacnet_codec_t *st, const bacnet_apdu_header_t *hdr,
                        const uint8_t *body, size_t body_len, uint8_t *resp, size_t cap,
                        size_t *resp_len, bool *has_response) {
    bacnet_rpm_req_entry_t reqs[BACNET_RPM_DISPATCH_MAX];
    size_t req_count = 0;
    int rc = bacnet_rpm_request_decode(body, body_len, reqs, BACNET_RPM_DISPATCH_MAX,
                                       &req_count);
    if (rc != BACNET_OK) {
        return send_reject_resp((uint8_t)hdr->invoke_id, reject_reason_for_error(rc), resp,
                                cap, resp_len, has_response);
    }
    bw_t w;
    bw_init(&w, resp, cap);
    bw_u8(&w, 0x30u);
    bw_u8(&w, (uint8_t)hdr->invoke_id);
    bw_u8(&w, (uint8_t)BACNET_SVC_READ_PROPERTY_MULTIPLE);
    size_t i = 0;
    while (i < req_count) {
        bacnet_object_id_t obj = reqs[i].object_id;
        bw_ctx_object_id(&w, 0u, obj);
        bw_opening_tag(&w, 1u);
        do {
            const bacnet_rpm_req_entry_t *req = &reqs[i];
            bw_ctx_unsigned(&w, 2u, req->property_id);
            if (req->array_index >= 0) {
                bw_ctx_unsigned(&w, 3u, (uint32_t)req->array_index);
            }
            read_result_t res;
            resolve_object_property(st, req->object_id, req->property_id,
                                    req->array_index, &res);
            if (res.is_error) {
                bw_opening_tag(&w, 5u);
                rc = write_app_enum_w(&w, res.error_class);
                if (rc != BACNET_OK) {
                    bw_fail(&w, rc);
                } else {
                    rc = write_app_enum_w(&w, res.error_code);
                    if (rc != BACNET_OK) {
                        bw_fail(&w, rc);
                    }
                }
                bw_closing_tag(&w, 5u);
            } else {
                bw_opening_tag(&w, 4u);
                rc = write_read_result_values(&w, st, &res);
                if (rc != BACNET_OK) {
                    bw_fail(&w, rc);
                }
                bw_closing_tag(&w, 4u);
            }
            i++;
        } while (i < req_count && same_object_id(reqs[i].object_id, obj));
        bw_closing_tag(&w, 1u);
    }
    return resp_finish(&w, resp_len, has_response);
}

static int cov_remove_matching(bacnet_codec_t *st, uint32_t process_id,
                               bacnet_object_id_t monitored_object) {
    for (size_t i = 0; i < BACNET_MAX_COV_SUBSCRIPTIONS; i++) {
        cov_subscription_t *sub = &st->cov[i];
        if (sub->active && sub->process_id == process_id &&
            same_object_id(sub->monitored_object, monitored_object)) {
            sub->active = false;
            return 1;
        }
    }
    return 0;
}

static int dispatch_subscribe_cov(bacnet_codec_t *st, const bacnet_apdu_header_t *hdr,
                                  const uint8_t *body, size_t body_len, uint8_t *resp,
                                  size_t cap, size_t *resp_len, bool *has_response) {
    bacnet_subscribe_cov_t req;
    int rc = bacnet_subscribe_cov_decode(body, body_len, &req);
    if (rc != BACNET_OK) {
        return send_reject_resp((uint8_t)hdr->invoke_id, reject_reason_for_error(rc), resp,
                                cap, resp_len, has_response);
    }
    if (bacnet_subscribe_cov_is_cancel(&req)) {
        (void)cov_remove_matching(st, req.process_id, req.monitored_object);
        return send_simple_ack_resp((uint8_t)hdr->invoke_id,
                                    (uint8_t)BACNET_SVC_SUBSCRIBE_COV, resp, cap, resp_len,
                                    has_response);
    }
    if (!find_object(st, req.monitored_object)) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_SUBSCRIBE_COV,
                               BACNET_ERR_CLASS_OBJECT, BACNET_ERR_CODE_UNKNOWN_OBJECT, resp,
                               cap, resp_len, has_response);
    }
    cov_subscription_t *slot = NULL;
    for (size_t i = 0; i < BACNET_MAX_COV_SUBSCRIPTIONS; i++) {
        cov_subscription_t *sub = &st->cov[i];
        if (sub->active && sub->process_id == req.process_id &&
            same_object_id(sub->monitored_object, req.monitored_object)) {
            slot = sub;
            break;
        }
    }
    if (!slot) {
        for (size_t i = 0; i < BACNET_MAX_COV_SUBSCRIPTIONS; i++) {
            if (!st->cov[i].active) {
                slot = &st->cov[i];
                break;
            }
        }
    }
    if (!slot) {
        return send_error_resp((uint8_t)hdr->invoke_id,
                               (uint8_t)BACNET_SVC_SUBSCRIBE_COV, BACNET_ERR_CLASS_RESOURCES,
                               BACNET_ERR_CODE_NO_SPACE_TO_ADD_LIST_ELEMENT, resp, cap,
                               resp_len, has_response);
    }
    memset(slot, 0, sizeof(*slot));
    slot->active = true;
    slot->process_id = req.process_id;
    slot->monitored_object = req.monitored_object;
    slot->confirmed = req.has_issue_confirmed && req.issue_confirmed;
    slot->lifetime_remaining_s = req.has_lifetime ? req.lifetime : 0u;
    return send_simple_ack_resp((uint8_t)hdr->invoke_id,
                                (uint8_t)BACNET_SVC_SUBSCRIBE_COV, resp, cap, resp_len,
                                has_response);
}

int bacnet_handle_apdu(bacnet_codec_t *st, const uint8_t *apdu, size_t len, uint8_t *resp,
                       size_t cap, size_t *resp_len, bool *has_response) {
    if (!st || !apdu || !resp || !resp_len || !has_response) {
        return BACNET_ERR_ARG;
    }
    *resp_len = 0;
    *has_response = false;
    if (len == 0u) {
        return BACNET_ERR_MALFORMED;
    }
    bacnet_apdu_header_t hdr;
    int rc = bacnet_apdu_decode_header(apdu, len, &hdr);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (hdr.pdu_type == BACNET_PDU_CONFIRMED_REQUEST) {
        if (hdr.segmented) {
            return send_abort_resp((uint8_t)hdr.invoke_id, true,
                                   (uint8_t)BACNET_ABORT_SEGMENTATION_NOT_SUPPORTED, resp,
                                   cap, resp_len, has_response);
        }
        if (hdr.body_offset > len) {
            return BACNET_ERR_TRUNCATED;
        }
        const uint8_t *body = apdu + hdr.body_offset;
        size_t body_len = len - hdr.body_offset;
        switch (hdr.service) {
        case BACNET_SVC_READ_PROPERTY:
            return dispatch_read_property(st, &hdr, body, body_len, resp, cap, resp_len,
                                          has_response);
        case BACNET_SVC_WRITE_PROPERTY:
            return dispatch_write_property(st, &hdr, body, body_len, resp, cap, resp_len,
                                           has_response);
        case BACNET_SVC_READ_PROPERTY_MULTIPLE:
            return dispatch_rpm(st, &hdr, body, body_len, resp, cap, resp_len, has_response);
        case BACNET_SVC_SUBSCRIBE_COV:
            return dispatch_subscribe_cov(st, &hdr, body, body_len, resp, cap, resp_len,
                                          has_response);
        case BACNET_SVC_CONFIRMED_COV_NOTIFICATION: {
            uint32_t process_id = 0;
            bacnet_object_id_t init_dev;
            bacnet_object_id_t mon_obj;
            uint32_t remaining = 0;
            size_t prop_count = 0;
            rc = bacnet_cov_notification_decode(body, body_len, &process_id, &init_dev,
                                               &mon_obj, &remaining, NULL, 0, &prop_count);
            if (rc != BACNET_OK) {
                return send_reject_resp((uint8_t)hdr.invoke_id,
                                        reject_reason_for_error(rc), resp, cap, resp_len,
                                        has_response);
            }
            return BACNET_OK;
        }
        default:
            return send_reject_resp((uint8_t)hdr.invoke_id,
                                    (uint8_t)BACNET_REJECT_UNRECOGNIZED_SERVICE, resp, cap,
                                    resp_len, has_response);
        }
    }
    if (hdr.pdu_type == BACNET_PDU_UNCONFIRMED_REQUEST) {
        if (hdr.body_offset > len) {
            return BACNET_ERR_TRUNCATED;
        }
        const uint8_t *body = apdu + hdr.body_offset;
        size_t body_len = len - hdr.body_offset;
        switch (hdr.service) {
        case BACNET_SVC_WHO_IS: {
            bool has_limits = false;
            uint32_t low = 0;
            uint32_t high = 0;
            rc = bacnet_who_is_decode(body, body_len, &has_limits, &low, &high);
            if (rc != BACNET_OK) {
                return rc;
            }
            bool match = !has_limits ||
                         (st->cfg.device_instance >= low && st->cfg.device_instance <= high);
            if (!match) {
                return BACNET_OK;
            }
            bw_t w;
            bw_init(&w, resp, cap);
            bw_u8(&w, 0x10u);
            bw_u8(&w, (uint8_t)BACNET_SVC_I_AM);
            bacnet_object_id_t dev;
            dev.type = (uint32_t)BACNET_OBJ_DEVICE;
            dev.instance = st->cfg.device_instance;
            rc = write_i_am_body(&w, dev, st->cfg.max_apdu, st->cfg.segmentation,
                                 st->cfg.vendor_id);
            if (rc != BACNET_OK) {
                bw_fail(&w, rc);
            }
            return resp_finish(&w, resp_len, has_response);
        }
        case BACNET_SVC_I_AM: {
            bacnet_object_id_t dev;
            uint32_t max_a = 0;
            uint32_t seg = 0;
            uint32_t vendor = 0;
            return bacnet_i_am_decode(body, body_len, &dev, &max_a, &seg, &vendor);
        }
        case BACNET_SVC_UNCONFIRMED_COV_NOTIFICATION: {
            uint32_t process_id = 0;
            bacnet_object_id_t init_dev;
            bacnet_object_id_t mon_obj;
            uint32_t remaining = 0;
            size_t prop_count = 0;
            return bacnet_cov_notification_decode(body, body_len, &process_id, &init_dev,
                                                  &mon_obj, &remaining, NULL, 0,
                                                  &prop_count);
        }
        default:
            return BACNET_ERR_UNSUPPORTED;
        }
    }
    return BACNET_ERR_UNSUPPORTED;
}

int bacnet_cov_notify_encode(bacnet_codec_t *st, uint32_t process_id,
                             bacnet_object_id_t monitored_object, uint8_t *out, size_t cap,
                             size_t *out_len) {
    if (!st || !out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    cov_subscription_t *sub = NULL;
    for (size_t i = 0; i < BACNET_MAX_COV_SUBSCRIPTIONS; i++) {
        cov_subscription_t *cand = &st->cov[i];
        if (cand->active && cand->process_id == process_id &&
            same_object_id(cand->monitored_object, monitored_object)) {
            sub = cand;
            break;
        }
    }
    if (!sub) {
        return BACNET_ERR_NOT_FOUND;
    }
    bacnet_object_t *obj = find_object(st, monitored_object);
    if (!obj) {
        return BACNET_ERR_NOT_FOUND;
    }
    bacnet_property_t *pv = find_property(obj, BACNET_PROP_PRESENT_VALUE);
    if (!pv) {
        return BACNET_ERR_NOT_FOUND;
    }
    bacnet_cov_property_t props[2];
    memset(props, 0, sizeof(props));
    size_t prop_count = 0;
    props[prop_count].property_id = BACNET_PROP_PRESENT_VALUE;
    props[prop_count].array_index = -1;
    props[prop_count].value = pv->value;
    props[prop_count].value_count = 1u;
    prop_count++;
    bacnet_property_t *sf = find_property(obj, BACNET_PROP_STATUS_FLAGS);
    if (sf) {
        props[prop_count].property_id = BACNET_PROP_STATUS_FLAGS;
        props[prop_count].array_index = -1;
        props[prop_count].value = sf->value;
        props[prop_count].value_count = 1u;
        prop_count++;
    }
    bacnet_object_id_t init_dev;
    init_dev.type = (uint32_t)BACNET_OBJ_DEVICE;
    init_dev.instance = st->cfg.device_instance;
    bw_t w;
    bw_init(&w, out, cap);
    if (sub->confirmed) {
        uint8_t invoke = st->next_invoke_id;
        bw_u8(&w, 0x00u);
        bw_u8(&w, max_apdu_size_code(st->cfg.max_apdu));
        bw_u8(&w, invoke);
        bw_u8(&w, (uint8_t)BACNET_SVC_CONFIRMED_COV_NOTIFICATION);
    } else {
        bw_u8(&w, 0x10u);
        bw_u8(&w, (uint8_t)BACNET_SVC_UNCONFIRMED_COV_NOTIFICATION);
    }
    int rc = write_cov_notification_body(&w, process_id, init_dev, monitored_object,
                                         sub->lifetime_remaining_s, props, prop_count);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    }
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    if (sub->confirmed) {
        st->next_invoke_id = (uint8_t)(st->next_invoke_id + 1u);
    }
    *out_len = w.pos;
    return BACNET_OK;
}

int bacnet_tick(bacnet_codec_t *st, uint32_t elapsed_s) {
    if (!st) {
        return BACNET_ERR_ARG;
    }
    for (size_t i = 0; i < BACNET_MAX_COV_SUBSCRIPTIONS; i++) {
        cov_subscription_t *sub = &st->cov[i];
        if (!sub->active || sub->lifetime_remaining_s == 0u) {
            continue;
        }
        if (elapsed_s >= sub->lifetime_remaining_s) {
            sub->lifetime_remaining_s = 0u;
            sub->active = false;
        } else {
            sub->lifetime_remaining_s -= elapsed_s;
        }
    }
    return BACNET_OK;
}

size_t bacnet_cov_subscription_count(const bacnet_codec_t *st) {
    if (!st) {
        return 0;
    }
    size_t count = 0;
    for (size_t i = 0; i < BACNET_MAX_COV_SUBSCRIPTIONS; i++) {
        if (st->cov[i].active) {
            count++;
        }
    }
    return count;
}

uint8_t bacnet_next_invoke_id(const bacnet_codec_t *st) {
    if (!st) {
        return 0;
    }
    return st->next_invoke_id;
}

/* ------------------------------------------------------------------------- */
/* Client request builders                                                    */
/* ------------------------------------------------------------------------- */

static void bw_confirmed_req_header(bw_t *w, const bacnet_codec_t *st, uint8_t service) {
    bw_u8(w, 0x00u);
    bw_u8(w, max_apdu_size_code(st->cfg.max_apdu));
    bw_u8(w, st->next_invoke_id);
    bw_u8(w, service);
}

int bacnet_build_who_is(bacnet_codec_t *st, bool has_limits, uint32_t low, uint32_t high,
                        uint8_t *out, size_t cap, size_t *out_len) {
    (void)st;
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_u8(&w, 0x10u);
    bw_u8(&w, (uint8_t)BACNET_SVC_WHO_IS);
    int rc = write_who_is_body(&w, has_limits, low, high);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    }
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    *out_len = w.pos;
    return BACNET_OK;
}

int bacnet_build_read_property(bacnet_codec_t *st, bacnet_object_id_t object_id,
                               uint32_t property_id, int32_t array_index, uint8_t *out,
                               size_t cap, size_t *out_len) {
    if (!st || !out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_confirmed_req_header(&w, st, (uint8_t)BACNET_SVC_READ_PROPERTY);
    int rc = write_rp_request_body(&w, object_id, property_id, array_index);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    }
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    st->next_invoke_id = (uint8_t)(st->next_invoke_id + 1u);
    *out_len = w.pos;
    return BACNET_OK;
}

int bacnet_build_write_property(bacnet_codec_t *st, bacnet_object_id_t object_id,
                                uint32_t property_id, int32_t array_index,
                                const bacnet_value_t *value, int priority, uint8_t *out,
                                size_t cap, size_t *out_len) {
    if (!st || !out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_confirmed_req_header(&w, st, (uint8_t)BACNET_SVC_WRITE_PROPERTY);
    int rc = write_wp_request_body(&w, object_id, property_id, array_index, value, priority);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    }
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    st->next_invoke_id = (uint8_t)(st->next_invoke_id + 1u);
    *out_len = w.pos;
    return BACNET_OK;
}

int bacnet_build_rpm(bacnet_codec_t *st, const bacnet_rpm_req_entry_t *entries,
                     size_t entry_count, uint8_t *out, size_t cap, size_t *out_len) {
    if (!st || !out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_confirmed_req_header(&w, st, (uint8_t)BACNET_SVC_READ_PROPERTY_MULTIPLE);
    int rc = write_rpm_request_body(&w, entries, entry_count);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    }
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    st->next_invoke_id = (uint8_t)(st->next_invoke_id + 1u);
    *out_len = w.pos;
    return BACNET_OK;
}

int bacnet_build_subscribe_cov(bacnet_codec_t *st, const bacnet_subscribe_cov_t *req,
                               uint8_t *out, size_t cap, size_t *out_len) {
    if (!st || !out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    bw_t w;
    bw_init(&w, out, cap);
    bw_confirmed_req_header(&w, st, (uint8_t)BACNET_SVC_SUBSCRIBE_COV);
    int rc = write_subscribe_cov_body(&w, req);
    if (rc != BACNET_OK) {
        bw_fail(&w, rc);
    }
    if (w.err != BACNET_OK) {
        *out_len = 0;
        return w.err;
    }
    st->next_invoke_id = (uint8_t)(st->next_invoke_id + 1u);
    *out_len = w.pos;
    return BACNET_OK;
}

int bacnet_wrap_ip(uint8_t function, const uint8_t *origin_addr, bool expecting_reply,
                   const uint8_t *apdu, size_t apdu_len, uint8_t *out, size_t cap,
                   size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (!bvll_function_valid(function)) {
        return BACNET_ERR_UNSUPPORTED;
    }
    if (apdu_len == 0u || !apdu) {
        return BACNET_ERR_ARG;
    }
    if (function == BACNET_BVLL_FORWARDED_NPDU && !origin_addr) {
        return BACNET_ERR_ARG;
    }
    size_t prefix = function == BACNET_BVLL_FORWARDED_NPDU ? 10u : 4u;
    if (apdu_len > SIZE_MAX - prefix - 2u) {
        return BACNET_ERR_ARG;
    }
    size_t total = prefix + 2u + apdu_len;
    if (total > 0xFFFFu) {
        return BACNET_ERR_NO_SPACE;
    }
    if (cap < total) {
        return BACNET_ERR_NO_SPACE;
    }
    bw_t w;
    bw_init(&w, out, cap);
    bw_u8(&w, (uint8_t)BACNET_BVLL_TYPE);
    bw_u8(&w, function);
    bw_u16(&w, (uint16_t)total);
    if (function == BACNET_BVLL_FORWARDED_NPDU) {
        bw_bytes(&w, origin_addr, 6u);
    }
    bw_u8(&w, (uint8_t)BACNET_NPDU_VERSION);
    bw_u8(&w, expecting_reply ? 0x04u : 0x00u);
    bw_bytes(&w, apdu, apdu_len);
    return make_writer_result(&w, out_len);
}

int bacnet_unwrap_ip(const uint8_t *buf, size_t len, uint8_t *function,
                     const uint8_t **origin_addr, bacnet_npdu_t *npdu, const uint8_t **apdu,
                     size_t *apdu_len) {
    if (!buf || !function || !npdu || !apdu || !apdu_len) {
        return BACNET_ERR_ARG;
    }
    const uint8_t *origin = NULL;
    size_t npdu_offset = 0;
    size_t npdu_len = 0;
    int rc = bacnet_bvll_decode(buf, len, function, &origin, &npdu_offset, &npdu_len);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (origin_addr) {
        *origin_addr = origin;
    }
    rc = bacnet_npdu_decode(buf + npdu_offset, npdu_len, npdu);
    if (rc != BACNET_OK) {
        return rc;
    }
    if (npdu->is_network_message) {
        *apdu = NULL;
        *apdu_len = 0;
        return BACNET_OK;
    }
    if (npdu->payload_len == 0u) {
        return BACNET_ERR_MALFORMED;
    }
    *apdu = npdu->payload;
    *apdu_len = npdu->payload_len;
    return BACNET_OK;
}

/* ------------------------------------------------------------------------- */
/* MS/TP frame codec                                                          */
/* ------------------------------------------------------------------------- */

/*
 * Header CRC-8 per ASHRAE 135 Annex G: reflected (LSB-first) polynomial
 * x^8 + x^7 + 1, i.e. reflected constant 0x81, init 0xFF, xorout 0xFF.
 * Standard vector: crc8(00 05 04 00 00) == 0x37.
 */
uint8_t bacnet_mstp_crc8(const uint8_t *buf, size_t len) {
    if (!buf && len > 0) {
        return 0;
    }
    uint8_t crc = 0xFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (unsigned bit = 0; bit < 8u; bit++) {
            if ((crc & 0x01u) != 0) {
                crc = (uint8_t)((crc >> 1) ^ 0x81u);
            } else {
                crc = (uint8_t)(crc >> 1);
            }
        }
    }
    return (uint8_t)(crc ^ 0xFFu);
}

/*
 * Data CRC-16 per ASHRAE 135 Annex G: reflected polynomial 0x8408
 * (x^16 + x^12 + x^5 + 1), init 0xFFFF, xorout 0xFFFF.
 * Standard vector: crc16(01 00 10 08) == 0xF9BC.
 * The returned value is NOT byte-swapped: on the wire it is transmitted
 * little-endian (low byte first), so 0xF9BC is written BC F9 by
 * bacnet_mstp_encode() and reassembled little-endian by bacnet_mstp_decode().
 */
uint16_t bacnet_mstp_crc16(const uint8_t *buf, size_t len) {
    if (!buf && len > 0) {
        return 0;
    }
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i];
        for (unsigned bit = 0; bit < 8u; bit++) {
            if ((crc & 0x0001u) != 0) {
                crc = (uint16_t)((crc >> 1) ^ 0x8408u);
            } else {
                crc = (uint16_t)(crc >> 1);
            }
        }
    }
    return (uint16_t)(crc ^ 0xFFFFu);
}

static bool mstp_type_valid(uint8_t frame_type) {
    return frame_type <= 7u || frame_type >= BACNET_MSTP_PROPRIETARY_MIN;
}

static bool mstp_type_data_forbidden(uint8_t frame_type) {
    return frame_type == BACNET_MSTP_TOKEN ||
           frame_type == BACNET_MSTP_POLL_FOR_MASTER ||
           frame_type == BACNET_MSTP_REPLY_TO_POLL_FOR_MASTER ||
           frame_type == BACNET_MSTP_REPLY_POSTPONED;
}

int bacnet_mstp_encode(uint8_t frame_type, uint8_t dest, uint8_t src, const uint8_t *data,
                       size_t data_len, uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) {
        return BACNET_ERR_ARG;
    }
    *out_len = 0;
    if (!mstp_type_valid(frame_type)) {
        return BACNET_ERR_UNSUPPORTED;
    }
    if (data_len > BACNET_MAX_MSTP_DATA) {
        return BACNET_ERR_ARG;
    }
    if (mstp_type_data_forbidden(frame_type) && data_len > 0) {
        return BACNET_ERR_ARG;
    }
    if (data_len > 0 && !data) {
        return BACNET_ERR_ARG;
    }
    size_t total = 8u + data_len + (data_len > 0 ? 2u : 0u);
    if (cap < total) {
        return BACNET_ERR_NO_SPACE;
    }
    out[0] = 0x55u;
    out[1] = 0xFFu;
    out[2] = frame_type;
    out[3] = dest;
    out[4] = src;
    out[5] = (uint8_t)((data_len >> 8) & 0xFFu);
    out[6] = (uint8_t)(data_len & 0xFFu);
    out[7] = bacnet_mstp_crc8(out + 2, 5u);
    if (data_len > 0) {
        memcpy(out + 8, data, data_len);
        uint16_t crc16 = bacnet_mstp_crc16(out + 8, data_len);
        /* CRC-16 wire byte order is little-endian: low byte (crc16 & 0xFF) first. */
        out[8 + data_len] = (uint8_t)(crc16 & 0xFFu);
        out[9 + data_len] = (uint8_t)(crc16 >> 8);
    }
    *out_len = total;
    return BACNET_OK;
}

int bacnet_mstp_decode(const uint8_t *buf, size_t len, bacnet_mstp_frame_t *out) {
    if (!buf || !out) {
        return BACNET_ERR_ARG;
    }
    if (len < 8u) {
        return BACNET_ERR_TRUNCATED;
    }
    if (buf[0] != 0x55u || buf[1] != 0xFFu) {
        return BACNET_ERR_MALFORMED;
    }
    uint8_t frame_type = buf[2];
    uint16_t data_len = rd_u16(buf + 5);
    if (data_len > (uint16_t)BACNET_MAX_MSTP_DATA) {
        return BACNET_ERR_MALFORMED;
    }
    size_t total = 8u + (size_t)data_len + (data_len > 0 ? 2u : 0u);
    if (len < total) {
        return BACNET_ERR_TRUNCATED;
    }
    if (len > total) {
        return BACNET_ERR_MALFORMED;
    }
    if (bacnet_mstp_crc8(buf + 2, 5u) != buf[7]) {
        return BACNET_ERR_MALFORMED;
    }
    if (!mstp_type_valid(frame_type)) {
        return BACNET_ERR_UNSUPPORTED;
    }
    if (mstp_type_data_forbidden(frame_type) && data_len > 0) {
        return BACNET_ERR_MALFORMED;
    }
    if (data_len > 0) {
        uint16_t expected = bacnet_mstp_crc16(buf + 8, (size_t)data_len);
        /* Reassemble the wire CRC-16 little-endian (low byte first) to compare. */
        uint16_t got = (uint16_t)((uint16_t)buf[8 + data_len] |
                                  ((uint16_t)buf[9 + data_len] << 8));
        if (expected != got) {
            return BACNET_ERR_MALFORMED;
        }
    }
    out->frame_type = frame_type;
    out->dest = buf[3];
    out->src = buf[4];
    out->data_len = data_len;
    out->data = data_len > 0 ? buf + 8 : NULL;
    return BACNET_OK;
}

int bacnet_mstp_find_frame(const uint8_t *buf, size_t len, size_t *offset) {
    if (!buf || !offset) {
        return BACNET_ERR_ARG;
    }
    if (len < 2u) {
        return BACNET_ERR_NOT_FOUND;
    }
    for (size_t i = 0; i + 1u < len; i++) {
        if (buf[i] == 0x55u && buf[i + 1u] == 0xFFu) {
            *offset = i;
            return BACNET_OK;
        }
    }
    return BACNET_ERR_NOT_FOUND;
}


