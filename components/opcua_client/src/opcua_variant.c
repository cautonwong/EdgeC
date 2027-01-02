/**
 * @file opcua_variant.c
 * @brief ExtensionObject, DiagnosticInfo, Variant and DataValue codec plus
 *        typed Variant accessors/constructors.
 *
 * Bounded recursion: every nested Variant/DataValue increments depth and is
 * rejected above limits->max_nesting; DiagnosticInfo recursion is bounded by
 * limits->max_diag_depth. Non-finite values: NaN is rejected on both encode
 * and decode; +/-Infinity is accepted and preserved.
 */
#include "opcua_internal.h"

#include <float.h>
#include <limits.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* ExtensionObject (opaque)                                                  */
/* ------------------------------------------------------------------------- */
void oua_decode_ext_r(oua_reader_t *r, opcua_extension_object_t *out) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    oua_decode_nodeid_r(r, &out->type_id);
    if (r->st != OPCUA_CLIENT_OK) return;
    uint8_t encoding = oua_rd_u8(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (encoding > 2u) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    out->encoding = encoding;
    if (encoding == 0u) {
        out->body.is_null = true;
        return;
    }
    /* Encoding 1 is a ByteString, encoding 2 an XML String; same wire shape. */
    oua_rd_bytes(r, r->limits->max_bytestring_len, &out->body);
}

void oua_encode_ext_w(oua_writer_t *w, const opcua_extension_object_t *eo) {
    if (eo == NULL) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    if (eo->encoding > 2u) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    oua_encode_nodeid_w(w, &eo->type_id);
    oua_wr_u8(w, eo->encoding);
    if (eo->encoding != 0u) {
        oua_wr_bytes(w, &eo->body);
    }
}

void oua_encode_empty_extension_object_w(oua_writer_t *w) {
    opcua_nodeid_t null_id;
    memset(&null_id, 0, sizeof(null_id));
    null_id.kind = (uint8_t)OPCUA_NODEID_NUMERIC;
    null_id.ns = 0;
    null_id.id.numeric = 0;
    oua_encode_nodeid_w(w, &null_id);
    oua_wr_u8(w, 0u);
}

/* ------------------------------------------------------------------------- */
/* DiagnosticInfo (skip/validate with bounded recursion)                     */
/* ------------------------------------------------------------------------- */
void oua_skip_diag_r(oua_reader_t *r, int depth) {
    if (r->st != OPCUA_CLIENT_OK) return;
    if (depth < 0) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    uint8_t mask = oua_rd_u8(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if ((mask & 0x80u) != 0u) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    if (mask & 0x01u) (void)oua_rd_i32(r);
    if (mask & 0x02u) (void)oua_rd_i32(r);
    if (mask & 0x04u) (void)oua_rd_i32(r);
    if (mask & 0x08u) (void)oua_rd_i32(r);
    if (mask & 0x10u) {
        opcua_string_t tmp;
        oua_rd_string(r, r->limits->max_string_len, &tmp);
    }
    if (mask & 0x20u) (void)oua_rd_u32(r);
    if (mask & 0x40u) oua_skip_diag_r(r, depth - 1);
}

/* ------------------------------------------------------------------------- */
/* Variant decode                                                            */
/* ------------------------------------------------------------------------- */
static int64_t _sext8(uint8_t v) {
    return (v & 0x80u) != 0u ? (int64_t)v - 0x100 : (int64_t)v;
}

static int64_t _sext16(uint16_t v) {
    return (v & 0x8000u) != 0u ? (int64_t)v - 0x10000 : (int64_t)v;
}

static int64_t _sext32(uint32_t v) {
    return (v & 0x80000000u) != 0u ? (int64_t)v - 0x100000000LL : (int64_t)v;
}

typedef void (*oua_scalar_decoder_fn)(oua_reader_t *r, opcua_variant_t *out, int depth);

static void _dec_bool(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.b = oua_rd_bool(r);
}

static void _dec_sbyte(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.i64 = _sext8(oua_rd_u8(r));
}

static void _dec_byte(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.u64 = oua_rd_u8(r);
}

static void _dec_int16(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.i64 = _sext16(oua_rd_u16(r));
}

static void _dec_uint16(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.u64 = oua_rd_u16(r);
}

static void _dec_int32(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.i64 = _sext32(oua_rd_u32(r));
}

static void _dec_uint32(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.u64 = oua_rd_u32(r);
}

static void _dec_int64(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.i64 = oua_rd_i64(r);
}

static void _dec_uint64(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.u64 = oua_rd_u64(r);
}

static void _dec_float(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.f64 = (double)oua_rd_f32(r);
}

static void _dec_double(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    out->scalar.f64 = oua_rd_f64(r);
}

static void _dec_string(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    oua_rd_string(r, r->limits->max_string_len, &out->scalar.str);
}

static void _dec_guid(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    oua_rd_fixed(r, out->scalar.guid, sizeof(out->scalar.guid));
}

static void _dec_bytes(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    oua_rd_bytes(r, r->limits->max_bytestring_len, &out->scalar.bytes);
}

static void _dec_nodeid(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    oua_decode_nodeid_r(r, &out->scalar.nodeid);
}

static void _dec_expanded_nodeid(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    oua_decode_expanded_r(r, &out->scalar.enodeid);
}

static void _dec_qualified_name(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    oua_decode_qn_r(r, &out->scalar.qn);
}

static void _dec_localized_text(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    oua_decode_lt_r(r, &out->scalar.lt);
}

static void _capture_wire(oua_reader_t *r, opcua_variant_t *out, size_t start) {
    if (r->st == OPCUA_CLIENT_OK) {
        out->wire = r->buf + start;
        out->wire_len = r->pos - start;
    }
}

static void _dec_extension_object(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    size_t start = r->pos;
    opcua_extension_object_t eo;
    oua_decode_ext_r(r, &eo);
    _capture_wire(r, out, start);
}

static void _dec_data_value(oua_reader_t *r, opcua_variant_t *out, int depth) {
    size_t start = r->pos;
    opcua_data_value_t dv;
    oua_decode_dv_r(r, &dv, depth + 1);
    _capture_wire(r, out, start);
}

static void _dec_variant(oua_reader_t *r, opcua_variant_t *out, int depth) {
    size_t start = r->pos;
    opcua_variant_t nested;
    oua_decode_variant_r(r, &nested, depth + 1);
    _capture_wire(r, out, start);
}

static void _dec_diagnostic_info(oua_reader_t *r, opcua_variant_t *out, int depth) {
    (void)depth;
    size_t start = r->pos;
    oua_skip_diag_r(r, r->limits->max_diag_depth);
    _capture_wire(r, out, start);
}

/* Indexed by opcua_builtin_type_t; OPCUA_TYPE_NULL (0) has no scalar decoder. */
static const oua_scalar_decoder_fn k_scalar_decoders[OPCUA_TYPE_DIAGNOSTICINFO + 1] = {
    [OPCUA_TYPE_BOOLEAN] = _dec_bool,
    [OPCUA_TYPE_SBYTE] = _dec_sbyte,
    [OPCUA_TYPE_BYTE] = _dec_byte,
    [OPCUA_TYPE_INT16] = _dec_int16,
    [OPCUA_TYPE_UINT16] = _dec_uint16,
    [OPCUA_TYPE_INT32] = _dec_int32,
    [OPCUA_TYPE_UINT32] = _dec_uint32,
    [OPCUA_TYPE_INT64] = _dec_int64,
    [OPCUA_TYPE_UINT64] = _dec_uint64,
    [OPCUA_TYPE_FLOAT] = _dec_float,
    [OPCUA_TYPE_DOUBLE] = _dec_double,
    [OPCUA_TYPE_STRING] = _dec_string,
    [OPCUA_TYPE_DATETIME] = _dec_int64,
    [OPCUA_TYPE_GUID] = _dec_guid,
    [OPCUA_TYPE_BYTESTRING] = _dec_bytes,
    [OPCUA_TYPE_XMLELEMENT] = _dec_string,
    [OPCUA_TYPE_NODEID] = _dec_nodeid,
    [OPCUA_TYPE_EXPANDEDNODEID] = _dec_expanded_nodeid,
    [OPCUA_TYPE_STATUSCODE] = _dec_uint32,
    [OPCUA_TYPE_QUALIFIEDNAME] = _dec_qualified_name,
    [OPCUA_TYPE_LOCALIZEDTEXT] = _dec_localized_text,
    [OPCUA_TYPE_EXTENSIONOBJECT] = _dec_extension_object,
    [OPCUA_TYPE_DATAVALUE] = _dec_data_value,
    [OPCUA_TYPE_VARIANT] = _dec_variant,
    [OPCUA_TYPE_DIAGNOSTICINFO] = _dec_diagnostic_info,
};

static void _decode_scalar(oua_reader_t *r, opcua_variant_t *out, uint8_t type_id,
                           int depth) {
    if (r->st != OPCUA_CLIENT_OK) return;
    if (depth > r->limits->max_nesting) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (type_id > (uint8_t)OPCUA_TYPE_DIAGNOSTICINFO ||
        k_scalar_decoders[type_id] == NULL) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    k_scalar_decoders[type_id](r, out, depth);
}

void oua_decode_variant_r(oua_reader_t *r, opcua_variant_t *out, int depth) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    if (depth > r->limits->max_nesting) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    uint8_t mask = oua_rd_u8(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (mask == 0u) {
        out->type_id = (uint8_t)OPCUA_TYPE_NULL;
        return;
    }
    uint8_t type_id = (uint8_t)(mask & 0x3Fu);
    bool is_array = (mask & 0x80u) != 0u;
    bool has_dims = (mask & 0x40u) != 0u;
    if (type_id == 0u || type_id > 25u) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    if (has_dims && !is_array) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    out->type_id = type_id;
    out->is_array = is_array;
    if (!is_array) {
        out->length = 1;
        _decode_scalar(r, out, type_id, depth);
        return;
    }
    int32_t n = oua_rd_i32(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (n == -1) {
        if (has_dims) {
            r->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
        out->is_null_array = true;
        out->length = 0;
        return;
    }
    if (n < -1) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    size_t count = (size_t)(uint32_t)n;
    if (count > r->limits->max_array_items) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (r->pos > r->len || count > r->len - r->pos) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    size_t start = r->pos;
    for (size_t i = 0; i < count; i++) {
        opcua_variant_t elem;
        memset(&elem, 0, sizeof(elem));
        elem.type_id = type_id;
        elem.length = 1;
        _decode_scalar(r, &elem, type_id, depth);
        if (r->st != OPCUA_CLIENT_OK) return;
    }
    out->wire = r->buf + start;
    out->wire_len = r->pos - start;
    out->length = count;
    if (has_dims) {
        int32_t dc = oua_rd_i32(r);
        if (r->st != OPCUA_CLIENT_OK) return;
        if (dc < 1 || dc > (int32_t)OPCUA_CLIENT_MAX_ARRAY_DIMS) {
            r->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
        uint64_t product = 1;
        for (int32_t i = 0; i < dc; i++) {
            int32_t d = oua_rd_i32(r);
            if (r->st != OPCUA_CLIENT_OK) return;
            if (d <= 0) {
                r->st = OPCUA_CLIENT_ERR_PROTOCOL;
                return;
            }
            product *= (uint64_t)(uint32_t)d;
            if (product > (uint64_t)count) {
                r->st = OPCUA_CLIENT_ERR_PROTOCOL;
                return;
            }
            out->dims[i] = (uint32_t)d;
        }
        if (product != (uint64_t)count) {
            r->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
        out->dims_count = (uint8_t)dc;
    }
}

/* ------------------------------------------------------------------------- */
/* Variant encode                                                            */
/* ------------------------------------------------------------------------- */
typedef void (*oua_scalar_encoder_fn)(oua_writer_t *w, const opcua_variant_t *v, int depth);

static void _enc_bool(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_wr_bool(w, v->scalar.b);
}

static void _enc_sbyte(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->scalar.i64 < -128 || v->scalar.i64 > 127) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_i8(w, (int8_t)v->scalar.i64);
}

static void _enc_byte(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->scalar.u64 > 255u) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_u8(w, (uint8_t)v->scalar.u64);
}

static void _enc_int16(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->scalar.i64 < -32768 || v->scalar.i64 > 32767) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_i16(w, (int16_t)v->scalar.i64);
}

static void _enc_uint16(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->scalar.u64 > 65535u) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_u16(w, (uint16_t)v->scalar.u64);
}

static void _enc_int32(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->scalar.i64 < (int64_t)INT32_MIN ||
        v->scalar.i64 > (int64_t)INT32_MAX) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_i32(w, (int32_t)v->scalar.i64);
}

static void _enc_uint32(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->scalar.u64 > 0xFFFFFFFFULL) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_u32(w, (uint32_t)v->scalar.u64);
}

static void _enc_int64(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_wr_i64(w, v->scalar.i64);
}

static void _enc_uint64(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_wr_u64(w, v->scalar.u64);
}

static void _enc_float(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    double d = v->scalar.f64;
    if (d != d) {
        w->st = OPCUA_CLIENT_ERR_NAN;
        return;
    }
    /* Reject finite values outside float range; allow +/-Infinity. */
    if (d > (double)FLT_MAX || d < -(double)FLT_MAX) {
        if ((d - d) == 0.0) {
            w->st = OPCUA_CLIENT_ERR_ARG;
            return;
        }
    }
    oua_wr_f32(w, (float)d);
}

static void _enc_double(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_wr_f64(w, v->scalar.f64);
}

static void _enc_string(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_wr_string(w, &v->scalar.str);
}

static void _enc_guid(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_wr_fixed(w, v->scalar.guid, sizeof(v->scalar.guid));
}

static void _enc_bytes(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_wr_bytes(w, &v->scalar.bytes);
}

static void _enc_nodeid(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_encode_nodeid_w(w, &v->scalar.nodeid);
}

static void _enc_expanded_nodeid(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_encode_expanded_w(w, &v->scalar.enodeid);
}

static void _enc_qualified_name(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_encode_qn_w(w, &v->scalar.qn);
}

static void _enc_localized_text(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    oua_encode_lt_w(w, &v->scalar.lt);
}

static void _enc_extension_object(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->wire == NULL && v->wire_len != 0) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_reader_t r;
    oua_rd_init(&r, v->wire, v->wire_len, w->limits);
    opcua_extension_object_t eo;
    oua_decode_ext_r(&r, &eo);
    if (r.st == OPCUA_CLIENT_OK && r.pos != r.len) {
        r.st = OPCUA_CLIENT_ERR_PROTOCOL;
    }
    if (r.st != OPCUA_CLIENT_OK) {
        w->st = r.st;
        return;
    }
    oua_encode_ext_w(w, &eo);
}

static void _enc_data_value(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    if (v->wire == NULL && v->wire_len != 0) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_reader_t r;
    oua_rd_init(&r, v->wire, v->wire_len, w->limits);
    opcua_data_value_t dv;
    oua_decode_dv_r(&r, &dv, depth + 1);
    if (r.st == OPCUA_CLIENT_OK && r.pos != r.len) {
        r.st = OPCUA_CLIENT_ERR_PROTOCOL;
    }
    if (r.st != OPCUA_CLIENT_OK) {
        w->st = r.st;
        return;
    }
    oua_encode_dv_w(w, &dv, depth + 1);
}

static void _enc_variant(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    if (v->wire == NULL && v->wire_len != 0) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_reader_t r;
    oua_rd_init(&r, v->wire, v->wire_len, w->limits);
    opcua_variant_t nested;
    oua_decode_variant_r(&r, &nested, depth + 1);
    if (r.st == OPCUA_CLIENT_OK && r.pos != r.len) {
        r.st = OPCUA_CLIENT_ERR_PROTOCOL;
    }
    if (r.st != OPCUA_CLIENT_OK) {
        w->st = r.st;
        return;
    }
    oua_encode_variant_w(w, &nested, depth + 1);
}

static void _enc_diagnostic_info(oua_writer_t *w, const opcua_variant_t *v, int depth) {
    (void)depth;
    if (v->wire == NULL && v->wire_len != 0) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_reader_t r;
    oua_rd_init(&r, v->wire, v->wire_len, w->limits);
    oua_skip_diag_r(&r, w->limits->max_diag_depth);
    if (r.st == OPCUA_CLIENT_OK && r.pos != r.len) {
        r.st = OPCUA_CLIENT_ERR_PROTOCOL;
    }
    if (r.st != OPCUA_CLIENT_OK) {
        w->st = r.st;
        return;
    }
    oua_wr_fixed(w, v->wire, v->wire_len);
}

/* Indexed by opcua_builtin_type_t; OPCUA_TYPE_NULL (0) has no scalar encoder. */
static const oua_scalar_encoder_fn k_scalar_encoders[OPCUA_TYPE_DIAGNOSTICINFO + 1] = {
    [OPCUA_TYPE_BOOLEAN] = _enc_bool,
    [OPCUA_TYPE_SBYTE] = _enc_sbyte,
    [OPCUA_TYPE_BYTE] = _enc_byte,
    [OPCUA_TYPE_INT16] = _enc_int16,
    [OPCUA_TYPE_UINT16] = _enc_uint16,
    [OPCUA_TYPE_INT32] = _enc_int32,
    [OPCUA_TYPE_UINT32] = _enc_uint32,
    [OPCUA_TYPE_INT64] = _enc_int64,
    [OPCUA_TYPE_UINT64] = _enc_uint64,
    [OPCUA_TYPE_FLOAT] = _enc_float,
    [OPCUA_TYPE_DOUBLE] = _enc_double,
    [OPCUA_TYPE_STRING] = _enc_string,
    [OPCUA_TYPE_DATETIME] = _enc_int64,
    [OPCUA_TYPE_GUID] = _enc_guid,
    [OPCUA_TYPE_BYTESTRING] = _enc_bytes,
    [OPCUA_TYPE_XMLELEMENT] = _enc_string,
    [OPCUA_TYPE_NODEID] = _enc_nodeid,
    [OPCUA_TYPE_EXPANDEDNODEID] = _enc_expanded_nodeid,
    [OPCUA_TYPE_STATUSCODE] = _enc_uint32,
    [OPCUA_TYPE_QUALIFIEDNAME] = _enc_qualified_name,
    [OPCUA_TYPE_LOCALIZEDTEXT] = _enc_localized_text,
    [OPCUA_TYPE_EXTENSIONOBJECT] = _enc_extension_object,
    [OPCUA_TYPE_DATAVALUE] = _enc_data_value,
    [OPCUA_TYPE_VARIANT] = _enc_variant,
    [OPCUA_TYPE_DIAGNOSTICINFO] = _enc_diagnostic_info,
};

static void _encode_scalar(oua_writer_t *w, const opcua_variant_t *v, uint8_t type_id,
                           int depth) {
    if (w->st != OPCUA_CLIENT_OK) return;
    if (depth > w->limits->max_nesting) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (type_id > (uint8_t)OPCUA_TYPE_DIAGNOSTICINFO ||
        k_scalar_encoders[type_id] == NULL) {
        w->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    k_scalar_encoders[type_id](w, v, depth);
}

void oua_encode_variant_w(oua_writer_t *w, const opcua_variant_t *variant, int depth) {
    if (w->st != OPCUA_CLIENT_OK) return;
    if (variant == NULL) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    if (depth > w->limits->max_nesting) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (variant->type_id == (uint8_t)OPCUA_TYPE_NULL) {
        if (variant->is_array || variant->dims_count != 0u) {
            w->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
        oua_wr_u8(w, 0u);
        return;
    }
    if (variant->type_id > 25u) {
        w->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    if (!variant->is_array && variant->dims_count != 0u) {
        w->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    if (variant->dims_count > OPCUA_CLIENT_MAX_ARRAY_DIMS) {
        w->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    if (variant->is_array && variant->length > w->limits->max_array_items) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    uint8_t mask = variant->type_id;
    if (variant->is_array) {
        mask |= 0x80u;
        if (variant->dims_count > 0u) mask |= 0x40u;
    }
    oua_wr_u8(w, mask);
    if (w->st != OPCUA_CLIENT_OK) return;
    if (!variant->is_array) {
        _encode_scalar(w, variant, variant->type_id, depth);
        return;
    }
    if (variant->is_null_array) {
        if (variant->length != 0 || variant->dims_count != 0u) {
            w->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
        oua_wr_i32(w, -1);
        return;
    }
    if (variant->length > (size_t)INT32_MAX) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    oua_wr_i32(w, (int32_t)variant->length);
    if (w->st != OPCUA_CLIENT_OK) return;
    if (variant->length > 0) {
        if (variant->wire == NULL) {
            w->st = OPCUA_CLIENT_ERR_ARG;
            return;
        }
        oua_reader_t r;
        oua_rd_init(&r, variant->wire, variant->wire_len, w->limits);
        for (size_t i = 0; i < variant->length; i++) {
            opcua_variant_t elem;
            memset(&elem, 0, sizeof(elem));
            elem.type_id = variant->type_id;
            elem.length = 1;
            _decode_scalar(&r, &elem, variant->type_id, depth);
            if (r.st != OPCUA_CLIENT_OK) {
                w->st = r.st;
                return;
            }
            _encode_scalar(w, &elem, variant->type_id, depth);
            if (w->st != OPCUA_CLIENT_OK) return;
        }
        if (r.pos != variant->wire_len) {
            w->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
    }
    if (variant->dims_count > 0u) {
        uint64_t product = 1;
        for (uint8_t i = 0; i < variant->dims_count; i++) {
            uint32_t d = variant->dims[i];
            if (d == 0u) {
                w->st = OPCUA_CLIENT_ERR_PROTOCOL;
                return;
            }
            product *= (uint64_t)d;
            if (product > (uint64_t)variant->length) {
                w->st = OPCUA_CLIENT_ERR_PROTOCOL;
                return;
            }
        }
        if (product != (uint64_t)variant->length) {
            w->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
        oua_wr_i32(w, (int32_t)variant->dims_count);
        for (uint8_t i = 0; i < variant->dims_count; i++) {
            oua_wr_i32(w, (int32_t)variant->dims[i]);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* DataValue                                                                 */
/* ------------------------------------------------------------------------- */
void oua_decode_dv_r(oua_reader_t *r, opcua_data_value_t *out, int depth) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    if (depth > r->limits->max_nesting) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    uint8_t mask = oua_rd_u8(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if ((mask & 0xC0u) != 0u) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    if (mask & 0x01u) {
        out->has_value = true;
        oua_decode_variant_r(r, &out->value, depth + 1);
    }
    if (mask & 0x02u) {
        out->has_status = true;
        out->status = oua_rd_u32(r);
    }
    if (mask & 0x04u) {
        out->has_source_timestamp = true;
        out->source_timestamp = oua_rd_i64(r);
    }
    if (mask & 0x10u) {
        out->has_source_picoseconds = true;
        out->source_picoseconds = oua_rd_u16(r);
        if (r->st == OPCUA_CLIENT_OK && out->source_picoseconds > 9999u) {
            r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        }
    }
    if (mask & 0x08u) {
        out->has_server_timestamp = true;
        out->server_timestamp = oua_rd_i64(r);
    }
    if (mask & 0x20u) {
        out->has_server_picoseconds = true;
        out->server_picoseconds = oua_rd_u16(r);
        if (r->st == OPCUA_CLIENT_OK && out->server_picoseconds > 9999u) {
            r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        }
    }
}

void oua_encode_dv_w(oua_writer_t *w, const opcua_data_value_t *value, int depth) {
    if (w->st != OPCUA_CLIENT_OK) return;
    if (value == NULL) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    if (depth > w->limits->max_nesting) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (value->source_picoseconds > 9999u || value->server_picoseconds > 9999u) {
        w->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    uint8_t mask = 0;
    if (value->has_value) mask |= 0x01u;
    if (value->has_status) mask |= 0x02u;
    if (value->has_source_timestamp) mask |= 0x04u;
    if (value->has_server_timestamp) mask |= 0x08u;
    if (value->has_source_picoseconds) mask |= 0x10u;
    if (value->has_server_picoseconds) mask |= 0x20u;
    oua_wr_u8(w, mask);
    if (value->has_value) {
        oua_encode_variant_w(w, &value->value, depth + 1);
        if (w->st != OPCUA_CLIENT_OK) return;
    }
    if (value->has_status) oua_wr_u32(w, value->status);
    if (value->has_source_timestamp) oua_wr_i64(w, value->source_timestamp);
    if (value->has_source_picoseconds) oua_wr_u16(w, value->source_picoseconds);
    if (value->has_server_timestamp) oua_wr_i64(w, value->server_timestamp);
    if (value->has_server_picoseconds) oua_wr_u16(w, value->server_picoseconds);
}

/* ------------------------------------------------------------------------- */
/* Public codec wrappers                                                     */
/* ------------------------------------------------------------------------- */
static void _default_limits(oua_limits_t *limits) {
    oua_limits_defaults(limits);
}

int opcua_encode_extension_object(const opcua_extension_object_t *eo, uint8_t *out,
                                  size_t out_size, size_t *offset) {
    if (eo == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_encode_ext_w(&w, eo);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_extension_object(const uint8_t *in, size_t in_size, size_t *offset,
                                  opcua_extension_object_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_decode_ext_r(&r, out);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_encode_variant(const opcua_variant_t *variant, uint8_t *out, size_t out_size,
                         size_t *offset) {
    if (variant == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_encode_variant_w(&w, variant, 0);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_variant(const uint8_t *in, size_t in_size, size_t *offset,
                         opcua_variant_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_decode_variant_r(&r, out, 0);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_encode_data_value(const opcua_data_value_t *value, uint8_t *out,
                            size_t out_size, size_t *offset) {
    if (value == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_encode_dv_w(&w, value, 0);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_data_value(const uint8_t *in, size_t in_size, size_t *offset,
                            opcua_data_value_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_decode_dv_r(&r, out, 0);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_diagnostic_info(const uint8_t *in, size_t in_size, size_t *offset) {
    if (in == NULL || offset == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_skip_diag_r(&r, limits.max_diag_depth);
    if (r.st != OPCUA_CLIENT_OK) return (int)r.st;
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

/* ------------------------------------------------------------------------- */
/* Variant constructors                                                      */
/* ------------------------------------------------------------------------- */
void opcua_variant_init(opcua_variant_t *variant) {
    if (variant != NULL) memset(variant, 0, sizeof(*variant));
}

int opcua_variant_set_bool(opcua_variant_t *variant, bool value) {
    if (variant == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    variant->type_id = (uint8_t)OPCUA_TYPE_BOOLEAN;
    variant->length = 1;
    variant->scalar.b = value;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_set_int64(opcua_variant_t *variant, int64_t value) {
    if (variant == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    variant->type_id = (uint8_t)OPCUA_TYPE_INT64;
    variant->length = 1;
    variant->scalar.i64 = value;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_set_uint64(opcua_variant_t *variant, uint64_t value) {
    if (variant == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    variant->type_id = (uint8_t)OPCUA_TYPE_UINT64;
    variant->length = 1;
    variant->scalar.u64 = value;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_set_double(opcua_variant_t *variant, double value) {
    if (variant == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    if (value != value) return OPCUA_CLIENT_ERR_NAN;
    variant->type_id = (uint8_t)OPCUA_TYPE_DOUBLE;
    variant->length = 1;
    variant->scalar.f64 = value;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_set_float(opcua_variant_t *variant, float value) {
    if (variant == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    if (value != value) return OPCUA_CLIENT_ERR_NAN;
    variant->type_id = (uint8_t)OPCUA_TYPE_FLOAT;
    variant->length = 1;
    variant->scalar.f64 = (double)value;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_set_string(opcua_variant_t *variant, const char *data, size_t len) {
    if (variant == NULL || (len > 0 && data == NULL)) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    variant->type_id = (uint8_t)OPCUA_TYPE_STRING;
    variant->length = 1;
    variant->scalar.str.data = data;
    variant->scalar.str.len = len;
    variant->scalar.str.is_null = false;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_set_bytes(opcua_variant_t *variant, const uint8_t *data, size_t len) {
    if (variant == NULL || (len > 0 && data == NULL)) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    variant->type_id = (uint8_t)OPCUA_TYPE_BYTESTRING;
    variant->length = 1;
    variant->scalar.bytes.data = data;
    variant->scalar.bytes.len = len;
    variant->scalar.bytes.is_null = false;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_set_nodeid(opcua_variant_t *variant, const opcua_nodeid_t *node_id) {
    if (variant == NULL || node_id == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_init(variant);
    variant->type_id = (uint8_t)OPCUA_TYPE_NODEID;
    variant->length = 1;
    variant->scalar.nodeid = *node_id;
    return OPCUA_CLIENT_OK;
}

/* ------------------------------------------------------------------------- */
/* Variant accessors                                                         */
/* ------------------------------------------------------------------------- */
static opcua_status_t _variant_element(const opcua_variant_t *v, size_t index,
                                       opcua_variant_t *elem) {
    if (v == NULL || elem == NULL) return OPCUA_CLIENT_ERR_ARG;
    memset(elem, 0, sizeof(*elem));
    if (v->type_id == 0u || v->type_id > 25u) return OPCUA_CLIENT_ERR_ARG;
    if (!v->is_array) {
        if (index != 0) return OPCUA_CLIENT_ERR_ARG;
        *elem = *v;
        elem->is_array = false;
        elem->length = 1;
        return OPCUA_CLIENT_OK;
    }
    if (v->is_null_array || index >= v->length) return OPCUA_CLIENT_ERR_ARG;
    if (v->wire == NULL) return OPCUA_CLIENT_ERR_ARG;
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, v->wire, v->wire_len, &limits);
    for (size_t i = 0; i <= index; i++) {
        memset(elem, 0, sizeof(*elem));
        elem->type_id = v->type_id;
        elem->length = 1;
        _decode_scalar(&r, elem, v->type_id, 0);
        if (r.st != OPCUA_CLIENT_OK) return r.st;
    }
    return OPCUA_CLIENT_OK;
}

static opcua_status_t _decode_wire_exact(const uint8_t *wire, size_t wire_len,
                                         int kind, void *out) {
    if (wire == NULL) return OPCUA_CLIENT_ERR_PROTOCOL;
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, wire, wire_len, &limits);
    opcua_status_t st = OPCUA_CLIENT_OK;
    switch (kind) {
        case (int)OPCUA_TYPE_EXTENSIONOBJECT: {
            opcua_extension_object_t eo;
            oua_decode_ext_r(&r, &eo);
            if (r.st == OPCUA_CLIENT_OK) memcpy(out, &eo, sizeof(eo));
            st = r.st;
            break;
        }
        case (int)OPCUA_TYPE_DATAVALUE: {
            opcua_data_value_t dv;
            oua_decode_dv_r(&r, &dv, 0);
            if (r.st == OPCUA_CLIENT_OK) memcpy(out, &dv, sizeof(dv));
            st = r.st;
            break;
        }
        case (int)OPCUA_TYPE_VARIANT: {
            opcua_variant_t nested;
            oua_decode_variant_r(&r, &nested, 0);
            if (r.st == OPCUA_CLIENT_OK) memcpy(out, &nested, sizeof(nested));
            st = r.st;
            break;
        }
        default:
            return OPCUA_CLIENT_ERR_ARG;
    }
    if (st == OPCUA_CLIENT_OK && r.pos != r.len) return OPCUA_CLIENT_ERR_PROTOCOL;
    return st;
}

int opcua_variant_get_bool(const opcua_variant_t *variant, size_t index, bool *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_BOOLEAN) return OPCUA_CLIENT_ERR_ARG;
    *out = elem.scalar.b;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_int64(const opcua_variant_t *variant, size_t index, int64_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    switch ((opcua_builtin_type_t)elem.type_id) {
        case OPCUA_TYPE_SBYTE:
        case OPCUA_TYPE_INT16:
        case OPCUA_TYPE_INT32:
        case OPCUA_TYPE_INT64:
        case OPCUA_TYPE_DATETIME:
            *out = elem.scalar.i64;
            return OPCUA_CLIENT_OK;
        default:
            return OPCUA_CLIENT_ERR_ARG;
    }
}

int opcua_variant_get_uint64(const opcua_variant_t *variant, size_t index,
                             uint64_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    switch ((opcua_builtin_type_t)elem.type_id) {
        case OPCUA_TYPE_BYTE:
        case OPCUA_TYPE_UINT16:
        case OPCUA_TYPE_UINT32:
        case OPCUA_TYPE_UINT64:
        case OPCUA_TYPE_STATUSCODE:
            *out = elem.scalar.u64;
            return OPCUA_CLIENT_OK;
        default:
            return OPCUA_CLIENT_ERR_ARG;
    }
}

int opcua_variant_get_double(const opcua_variant_t *variant, size_t index,
                             double *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_FLOAT &&
        elem.type_id != (uint8_t)OPCUA_TYPE_DOUBLE) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    *out = elem.scalar.f64;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_string(const opcua_variant_t *variant, size_t index,
                             opcua_string_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_STRING &&
        elem.type_id != (uint8_t)OPCUA_TYPE_XMLELEMENT) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    *out = elem.scalar.str;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_bytes(const opcua_variant_t *variant, size_t index,
                            opcua_bytes_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_BYTESTRING) return OPCUA_CLIENT_ERR_ARG;
    *out = elem.scalar.bytes;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_guid(const opcua_variant_t *variant, size_t index,
                           uint8_t out[16]) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_GUID) return OPCUA_CLIENT_ERR_ARG;
    memcpy(out, elem.scalar.guid, 16);
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_nodeid(const opcua_variant_t *variant, size_t index,
                             opcua_nodeid_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_NODEID) return OPCUA_CLIENT_ERR_ARG;
    *out = elem.scalar.nodeid;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_expanded_nodeid(const opcua_variant_t *variant, size_t index,
                                      opcua_expanded_nodeid_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_EXPANDEDNODEID) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    *out = elem.scalar.enodeid;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_qualified_name(const opcua_variant_t *variant, size_t index,
                                     opcua_qualified_name_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_QUALIFIEDNAME) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    *out = elem.scalar.qn;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_localized_text(const opcua_variant_t *variant, size_t index,
                                     opcua_localized_text_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_LOCALIZEDTEXT) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    *out = elem.scalar.lt;
    return OPCUA_CLIENT_OK;
}

int opcua_variant_get_extension_object(const opcua_variant_t *variant, size_t index,
                                       opcua_extension_object_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_EXTENSIONOBJECT) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    return (int)_decode_wire_exact(elem.wire, elem.wire_len,
                                   (int)OPCUA_TYPE_EXTENSIONOBJECT, out);
}

int opcua_variant_get_data_value(const opcua_variant_t *variant, size_t index,
                                 opcua_data_value_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_DATAVALUE) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    return (int)_decode_wire_exact(elem.wire, elem.wire_len,
                                   (int)OPCUA_TYPE_DATAVALUE, out);
}

int opcua_variant_get_variant(const opcua_variant_t *variant, size_t index,
                              opcua_variant_t *out) {
    if (out == NULL) return OPCUA_CLIENT_ERR_ARG;
    opcua_variant_t elem;
    opcua_status_t st = _variant_element(variant, index, &elem);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    if (elem.type_id != (uint8_t)OPCUA_TYPE_VARIANT) return OPCUA_CLIENT_ERR_ARG;
    return (int)_decode_wire_exact(elem.wire, elem.wire_len,
                                   (int)OPCUA_TYPE_VARIANT, out);
}
