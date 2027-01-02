/**
 * @file opcua_codec.c
 * @brief OPC UA Part 6 primitives, NodeId/ExpandedNodeId, QualifiedName,
 *        LocalizedText and textual NodeId parse/format.
 *
 * Pure functions on caller buffers; zero heap. Views point into the input
 * buffer (or caller scratch for parse()).
 */
#include "opcua_internal.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Limits and small helpers                                                  */
/* ------------------------------------------------------------------------- */
void oua_limits_defaults(oua_limits_t *limits) {
    limits->send_buffer_size = OPCUA_CLIENT_DEFAULT_SEND_BUFFER_SIZE;
    limits->recv_buffer_size = OPCUA_CLIENT_DEFAULT_RECV_BUFFER_SIZE;
    limits->max_message_size = OPCUA_CLIENT_DEFAULT_MAX_MESSAGE_SIZE;
    limits->max_chunk_count = OPCUA_CLIENT_DEFAULT_MAX_CHUNK_COUNT;
    limits->max_string_len = OPCUA_CLIENT_DEFAULT_MAX_STRING_LEN;
    limits->max_bytestring_len = OPCUA_CLIENT_DEFAULT_MAX_BYTESTRING_LEN;
    limits->max_array_items = OPCUA_CLIENT_DEFAULT_MAX_ARRAY_ITEMS;
    limits->max_results = OPCUA_CLIENT_DEFAULT_MAX_RESULTS;
    limits->max_references = OPCUA_CLIENT_DEFAULT_MAX_REFERENCES;
    limits->max_notifications = OPCUA_CLIENT_DEFAULT_MAX_NOTIFICATIONS;
    limits->max_nesting = (int)OPCUA_CLIENT_MAX_NESTING_DEPTH;
    limits->max_diag_depth = (int)OPCUA_CLIENT_MAX_DIAG_DEPTH;
}

static void _default_limits(oua_limits_t *limits) {
    oua_limits_defaults(limits);
}

static uint32_t _f32_bits(float v) {
    uint32_t u = 0;
    memcpy(&u, &v, sizeof(u));
    return u;
}

static float _bits_f32(uint32_t u) {
    float v = 0.0f;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static uint64_t _f64_bits(double v) {
    uint64_t u = 0;
    memcpy(&u, &v, sizeof(u));
    return u;
}

static double _bits_f64(uint64_t u) {
    double v = 0.0;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static int64_t _sext8(uint8_t v) {
    return (v & 0x80u) != 0u ? (int64_t)v - 0x100 : (int64_t)v;
}

static int64_t _sext16(uint16_t v) {
    return (v & 0x8000u) != 0u ? (int64_t)v - 0x10000 : (int64_t)v;
}

static int64_t _sext32(uint32_t v) {
    return (v & 0x80000000u) != 0u ? (int64_t)v - 0x100000000LL : (int64_t)v;
}

void oua_datetime_from_now_ms(uint64_t now_ms, int64_t *out) {
    uint64_t ticks = now_ms * 10000ULL + OPCUA_DATETIME_EPOCH_OFFSET;
    int64_t signed_ticks = 0;
    memcpy(&signed_ticks, &ticks, sizeof(signed_ticks));
    *out = signed_ticks;
}

const char *opcua_client_status_name(opcua_client_status_t status) {
    switch (status) {
        case OPCUA_CLIENT_OK: return "OK";
        case OPCUA_CLIENT_ERR_ARG: return "ERR_ARG";
        case OPCUA_CLIENT_ERR_STATE: return "ERR_STATE";
        case OPCUA_CLIENT_ERR_BUSY: return "ERR_BUSY";
        case OPCUA_CLIENT_ERR_TIMEOUT: return "ERR_TIMEOUT";
        case OPCUA_CLIENT_ERR_TRANSPORT: return "ERR_TRANSPORT";
        case OPCUA_CLIENT_ERR_PROTOCOL: return "ERR_PROTOCOL";
        case OPCUA_CLIENT_ERR_TOO_LARGE: return "ERR_TOO_LARGE";
        case OPCUA_CLIENT_ERR_UNKNOWN_TYPE: return "ERR_UNKNOWN_TYPE";
        case OPCUA_CLIENT_ERR_NAN: return "ERR_NAN";
        case OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED: return "ERR_SECURITY_UNSUPPORTED";
        case OPCUA_CLIENT_ERR_SERVICE: return "ERR_SERVICE";
        case OPCUA_CLIENT_ERR_ABORTED: return "ERR_ABORTED";
        default: return "ERR_UNKNOWN";
    }
}

/* ------------------------------------------------------------------------- */
/* Reader                                                                    */
/* ------------------------------------------------------------------------- */
void oua_rd_init(oua_reader_t *r, const uint8_t *buf, size_t len,
                 const oua_limits_t *limits) {
    r->buf = buf;
    r->len = len;
    r->pos = 0;
    r->st = OPCUA_CLIENT_OK;
    r->limits = limits;
}

static void _rd_need(oua_reader_t *r, size_t n) {
    if (r->st != OPCUA_CLIENT_OK) return;
    if (r->pos > r->len || n > r->len - r->pos) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
    }
}

uint8_t oua_rd_u8(oua_reader_t *r) {
    _rd_need(r, 1);
    if (r->st != OPCUA_CLIENT_OK) return 0;
    uint8_t v = r->buf[r->pos];
    r->pos++;
    return v;
}

uint16_t oua_rd_u16(oua_reader_t *r) {
    _rd_need(r, 2);
    if (r->st != OPCUA_CLIENT_OK) return 0;
    uint16_t v = (uint16_t)((uint16_t)r->buf[r->pos] |
                            (uint16_t)((uint16_t)r->buf[r->pos + 1] << 8));
    r->pos += 2;
    return v;
}

uint32_t oua_rd_u32(oua_reader_t *r) {
    _rd_need(r, 4);
    if (r->st != OPCUA_CLIENT_OK) return 0;
    uint32_t v = (uint32_t)r->buf[r->pos] |
                 ((uint32_t)r->buf[r->pos + 1] << 8) |
                 ((uint32_t)r->buf[r->pos + 2] << 16) |
                 ((uint32_t)r->buf[r->pos + 3] << 24);
    r->pos += 4;
    return v;
}

uint64_t oua_rd_u64(oua_reader_t *r) {
    _rd_need(r, 8);
    if (r->st != OPCUA_CLIENT_OK) return 0;
    uint64_t v = 0;
    for (size_t i = 0; i < 8; i++) {
        v |= (uint64_t)r->buf[r->pos + i] << (8u * (unsigned)i);
    }
    r->pos += 8;
    return v;
}

int8_t oua_rd_i8(oua_reader_t *r) {
    return (int8_t)_sext8(oua_rd_u8(r));
}

int16_t oua_rd_i16(oua_reader_t *r) {
    return (int16_t)_sext16(oua_rd_u16(r));
}

int32_t oua_rd_i32(oua_reader_t *r) {
    return (int32_t)_sext32(oua_rd_u32(r));
}

int64_t oua_rd_i64(oua_reader_t *r) {
    uint64_t bits = oua_rd_u64(r);
    int64_t v = 0;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

float oua_rd_f32(oua_reader_t *r) {
    uint32_t bits = oua_rd_u32(r);
    float v = _bits_f32(bits);
    if (r->st == OPCUA_CLIENT_OK && v != v) r->st = OPCUA_CLIENT_ERR_NAN;
    return v;
}

double oua_rd_f64(oua_reader_t *r) {
    uint64_t bits = oua_rd_u64(r);
    double v = _bits_f64(bits);
    if (r->st == OPCUA_CLIENT_OK && v != v) r->st = OPCUA_CLIENT_ERR_NAN;
    return v;
}

bool oua_rd_bool(oua_reader_t *r) {
    /* Part 6: any non-zero byte decodes as true; encode writes 0/1. */
    return oua_rd_u8(r) != 0u;
}

void oua_rd_fixed(oua_reader_t *r, uint8_t *out, size_t n) {
    _rd_need(r, n);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (n > 0) memcpy(out, r->buf + r->pos, n);
    r->pos += n;
}

void oua_rd_string(oua_reader_t *r, size_t max_len, opcua_string_t *out) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    int32_t n = oua_rd_i32(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (n == -1) {
        out->is_null = true;
        return;
    }
    if (n < -1) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    size_t len = (size_t)(uint32_t)n;
    if (len > max_len) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (r->pos > r->len || len > r->len - r->pos) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    out->data = (const char *)(const void *)(r->buf + r->pos);
    out->len = len;
    out->is_null = false;
    r->pos += len;
}

void oua_rd_bytes(oua_reader_t *r, size_t max_len, opcua_bytes_t *out) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    int32_t n = oua_rd_i32(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (n == -1) {
        out->is_null = true;
        return;
    }
    if (n < -1) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    size_t len = (size_t)(uint32_t)n;
    if (len > max_len) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (r->pos > r->len || len > r->len - r->pos) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    out->data = r->buf + r->pos;
    out->len = len;
    out->is_null = false;
    r->pos += len;
}

void oua_rd_array_count(oua_reader_t *r, size_t max_items, bool *is_null,
                        size_t *count) {
    *is_null = false;
    *count = 0;
    if (r->st != OPCUA_CLIENT_OK) return;
    int32_t n = oua_rd_i32(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (n == -1) {
        *is_null = true;
        return;
    }
    if (n < -1) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    size_t c = (size_t)(uint32_t)n;
    if (c > max_items) {
        r->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (r->pos > r->len || c > r->len - r->pos) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    *count = c;
}

/* ------------------------------------------------------------------------- */
/* Writer                                                                    */
/* ------------------------------------------------------------------------- */
void oua_wr_init(oua_writer_t *w, uint8_t *buf, size_t cap,
                 const oua_limits_t *limits) {
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    w->st = OPCUA_CLIENT_OK;
    w->limits = limits;
}

static void _wr_need(oua_writer_t *w, size_t n) {
    if (w->st != OPCUA_CLIENT_OK) return;
    if (w->pos > w->cap || n > w->cap - w->pos) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
    }
}

void oua_wr_u8(oua_writer_t *w, uint8_t v) {
    _wr_need(w, 1);
    if (w->st != OPCUA_CLIENT_OK) return;
    w->buf[w->pos++] = v;
}

void oua_wr_u16(oua_writer_t *w, uint16_t v) {
    _wr_need(w, 2);
    if (w->st != OPCUA_CLIENT_OK) return;
    w->buf[w->pos++] = (uint8_t)(v & 0xFFu);
    w->buf[w->pos++] = (uint8_t)((v >> 8) & 0xFFu);
}

void oua_wr_u32(oua_writer_t *w, uint32_t v) {
    _wr_need(w, 4);
    if (w->st != OPCUA_CLIENT_OK) return;
    w->buf[w->pos++] = (uint8_t)(v & 0xFFu);
    w->buf[w->pos++] = (uint8_t)((v >> 8) & 0xFFu);
    w->buf[w->pos++] = (uint8_t)((v >> 16) & 0xFFu);
    w->buf[w->pos++] = (uint8_t)((v >> 24) & 0xFFu);
}

void oua_wr_u64(oua_writer_t *w, uint64_t v) {
    _wr_need(w, 8);
    if (w->st != OPCUA_CLIENT_OK) return;
    for (size_t i = 0; i < 8; i++) {
        w->buf[w->pos++] = (uint8_t)((v >> (8u * (unsigned)i)) & 0xFFu);
    }
}

void oua_wr_i8(oua_writer_t *w, int8_t v) {
    oua_wr_u8(w, (uint8_t)v);
}

void oua_wr_i16(oua_writer_t *w, int16_t v) {
    oua_wr_u16(w, (uint16_t)v);
}

void oua_wr_i32(oua_writer_t *w, int32_t v) {
    oua_wr_u32(w, (uint32_t)v);
}

void oua_wr_i64(oua_writer_t *w, int64_t v) {
    uint64_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    oua_wr_u64(w, bits);
}

void oua_wr_f32(oua_writer_t *w, float v) {
    if (v != v) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_NAN;
        return;
    }
    oua_wr_u32(w, _f32_bits(v));
}

void oua_wr_f64(oua_writer_t *w, double v) {
    if (v != v) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_NAN;
        return;
    }
    oua_wr_u64(w, _f64_bits(v));
}

void oua_wr_bool(oua_writer_t *w, bool v) {
    oua_wr_u8(w, v ? 1u : 0u);
}

void oua_wr_fixed(oua_writer_t *w, const uint8_t *data, size_t n) {
    _wr_need(w, n);
    if (w->st != OPCUA_CLIENT_OK) return;
    if (n > 0) {
        if (data == NULL) {
            w->st = OPCUA_CLIENT_ERR_ARG;
            return;
        }
        memcpy(w->buf + w->pos, data, n);
    }
    w->pos += n;
}

void oua_wr_string(oua_writer_t *w, const opcua_string_t *s) {
    if (w->st != OPCUA_CLIENT_OK) return;
    if (s == NULL || s->is_null) {
        oua_wr_i32(w, -1);
        return;
    }
    if (s->len > w->limits->max_string_len) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (s->len > (size_t)INT32_MAX) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (s->len > 0 && s->data == NULL) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_i32(w, (int32_t)s->len);
    if (w->st != OPCUA_CLIENT_OK) return;
    if (s->len > 0) {
        oua_wr_fixed(w, (const uint8_t *)(const void *)s->data, s->len);
    }
}

void oua_wr_bytes(oua_writer_t *w, const opcua_bytes_t *b) {
    if (w->st != OPCUA_CLIENT_OK) return;
    if (b == NULL || b->is_null) {
        oua_wr_i32(w, -1);
        return;
    }
    if (b->len > w->limits->max_bytestring_len) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (b->len > (size_t)INT32_MAX) {
        w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    if (b->len > 0 && b->data == NULL) {
        w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_i32(w, (int32_t)b->len);
    if (w->st != OPCUA_CLIENT_OK) return;
    if (b->len > 0) oua_wr_fixed(w, b->data, b->len);
}

void oua_wr_cstring(oua_writer_t *w, const char *s) {
    opcua_string_t v;
    if (s == NULL) {
        v.data = NULL;
        v.len = 0;
        v.is_null = true;
    } else {
        v.data = s;
        v.len = strlen(s);
        v.is_null = false;
    }
    oua_wr_string(w, &v);
}

void oua_wr_array_count(oua_writer_t *w, size_t count) {
    if (count > (size_t)INT32_MAX) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    oua_wr_i32(w, (int32_t)count);
}

/* ------------------------------------------------------------------------- */
/* NodeId / ExpandedNodeId                                                   */
/* ------------------------------------------------------------------------- */
bool opcua_nodeid_equal(const opcua_nodeid_t *a, const opcua_nodeid_t *b) {
    if (a == NULL || b == NULL) return false;
    if (a->kind != b->kind || a->ns != b->ns) return false;
    switch ((opcua_nodeid_kind_t)a->kind) {
        case OPCUA_NODEID_NUMERIC:
            return a->id.numeric == b->id.numeric;
        case OPCUA_NODEID_STRING:
            if (a->id.str.is_null != b->id.str.is_null) return false;
            if (a->id.str.len != b->id.str.len) return false;
            if (a->id.str.len == 0) return true;
            return memcmp(a->id.str.data, b->id.str.data, a->id.str.len) == 0;
        case OPCUA_NODEID_GUID:
            return memcmp(a->id.guid, b->id.guid, sizeof(a->id.guid)) == 0;
        case OPCUA_NODEID_BYTESTRING:
            if (a->id.bytes.is_null != b->id.bytes.is_null) return false;
            if (a->id.bytes.len != b->id.bytes.len) return false;
            if (a->id.bytes.len == 0) return true;
            return memcmp(a->id.bytes.data, b->id.bytes.data, a->id.bytes.len) == 0;
        default:
            return false;
    }
}

static uint8_t _nodeid_base_encoding(const opcua_nodeid_t *node_id) {
    switch ((opcua_nodeid_kind_t)node_id->kind) {
        case OPCUA_NODEID_NUMERIC:
            if (node_id->ns == 0 && node_id->id.numeric <= 255u) return 0u;
            if (node_id->ns <= 255u && node_id->id.numeric <= 65535u) return 1u;
            return 2u;
        case OPCUA_NODEID_STRING: return 3u;
        case OPCUA_NODEID_GUID: return 4u;
        case OPCUA_NODEID_BYTESTRING: return 5u;
        default: return 0xFFu;
    }
}

static void _encode_nodeid_with_byte(oua_writer_t *w, const opcua_nodeid_t *node_id,
                                     uint8_t extra_flags) {
    uint8_t base = _nodeid_base_encoding(node_id);
    if (base == 0xFFu) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_u8(w, (uint8_t)(base | extra_flags));
    switch (base) {
        case 0u:
            oua_wr_u8(w, (uint8_t)node_id->id.numeric);
            break;
        case 1u:
            oua_wr_u8(w, (uint8_t)node_id->ns);
            oua_wr_u16(w, (uint16_t)node_id->id.numeric);
            break;
        case 2u:
            oua_wr_u16(w, node_id->ns);
            oua_wr_u32(w, node_id->id.numeric);
            break;
        case 3u:
            oua_wr_u16(w, node_id->ns);
            oua_wr_string(w, &node_id->id.str);
            break;
        case 4u:
            oua_wr_u16(w, node_id->ns);
            oua_wr_fixed(w, node_id->id.guid, sizeof(node_id->id.guid));
            break;
        case 5u:
            oua_wr_u16(w, node_id->ns);
            oua_wr_bytes(w, &node_id->id.bytes);
            break;
        default:
            break;
    }
}

void oua_encode_nodeid_w(oua_writer_t *w, const opcua_nodeid_t *node_id) {
    if (node_id == NULL) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    _encode_nodeid_with_byte(w, node_id, 0u);
}

static void _decode_nodeid_body(oua_reader_t *r, uint8_t base, opcua_nodeid_t *out) {
    memset(out, 0, sizeof(*out));
    switch (base) {
        case 0u:
            out->kind = (uint8_t)OPCUA_NODEID_NUMERIC;
            out->ns = 0;
            out->id.numeric = oua_rd_u8(r);
            break;
        case 1u:
            out->kind = (uint8_t)OPCUA_NODEID_NUMERIC;
            out->ns = (uint16_t)oua_rd_u8(r);
            out->id.numeric = oua_rd_u16(r);
            break;
        case 2u:
            out->kind = (uint8_t)OPCUA_NODEID_NUMERIC;
            out->ns = oua_rd_u16(r);
            out->id.numeric = oua_rd_u32(r);
            break;
        case 3u:
            out->kind = (uint8_t)OPCUA_NODEID_STRING;
            out->ns = oua_rd_u16(r);
            oua_rd_string(r, r->limits->max_string_len, &out->id.str);
            break;
        case 4u:
            out->kind = (uint8_t)OPCUA_NODEID_GUID;
            out->ns = oua_rd_u16(r);
            oua_rd_fixed(r, out->id.guid, sizeof(out->id.guid));
            break;
        case 5u:
            out->kind = (uint8_t)OPCUA_NODEID_BYTESTRING;
            out->ns = oua_rd_u16(r);
            oua_rd_bytes(r, r->limits->max_bytestring_len, &out->id.bytes);
            break;
        default:
            if (r->st == OPCUA_CLIENT_OK) r->st = OPCUA_CLIENT_ERR_PROTOCOL;
            break;
    }
}

void oua_decode_nodeid_r(oua_reader_t *r, opcua_nodeid_t *out) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    uint8_t enc = oua_rd_u8(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if ((enc & 0x3Fu) > 5u || (enc & 0xC0u) != 0u) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    _decode_nodeid_body(r, enc, out);
}

void oua_encode_expanded_w(oua_writer_t *w, const opcua_expanded_nodeid_t *node_id) {
    if (node_id == NULL) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    uint8_t flags = 0;
    if (node_id->has_namespace_uri) flags |= 0x80u;
    if (node_id->has_server_index) flags |= 0x40u;
    _encode_nodeid_with_byte(w, &node_id->node_id, flags);
    if (w->st != OPCUA_CLIENT_OK) return;
    if (node_id->has_namespace_uri) {
        oua_wr_string(w, &node_id->namespace_uri);
    }
    if (node_id->has_server_index) {
        oua_wr_u32(w, node_id->server_index);
    }
}

void oua_decode_expanded_r(oua_reader_t *r, opcua_expanded_nodeid_t *out) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    uint8_t enc = oua_rd_u8(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    uint8_t base = (uint8_t)(enc & 0x3Fu);
    if (base > 5u) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    bool ns_uri = (enc & 0x80u) != 0u;
    bool server_index = (enc & 0x40u) != 0u;
    _decode_nodeid_body(r, base, &out->node_id);
    if (r->st != OPCUA_CLIENT_OK) return;
    if (ns_uri) {
        out->has_namespace_uri = true;
        oua_rd_string(r, r->limits->max_string_len, &out->namespace_uri);
        if (r->st != OPCUA_CLIENT_OK) return;
        /* Part 6: namespace index in the NodeId is ignored/zeroed when the
         * namespace URI form is used. */
        out->node_id.ns = 0;
    }
    if (server_index) {
        out->has_server_index = true;
        out->server_index = oua_rd_u32(r);
    }
}

/* ------------------------------------------------------------------------- */
/* QualifiedName / LocalizedText                                             */
/* ------------------------------------------------------------------------- */
void oua_encode_qn_w(oua_writer_t *w, const opcua_qualified_name_t *qn) {
    if (qn == NULL) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    oua_wr_u16(w, qn->ns);
    oua_wr_string(w, &qn->name);
}

void oua_decode_qn_r(oua_reader_t *r, opcua_qualified_name_t *out) {
    memset(out, 0, sizeof(*out));
    if (r->st != OPCUA_CLIENT_OK) return;
    out->ns = oua_rd_u16(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    oua_rd_string(r, r->limits->max_string_len, &out->name);
}

void oua_encode_lt_w(oua_writer_t *w, const opcua_localized_text_t *lt) {
    if (lt == NULL) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_ARG;
        return;
    }
    uint8_t mask = 0;
    if (!lt->locale.is_null) mask |= 0x01u;
    if (!lt->text.is_null) mask |= 0x02u;
    oua_wr_u8(w, mask);
    if (mask & 0x01u) oua_wr_string(w, &lt->locale);
    if (mask & 0x02u) oua_wr_string(w, &lt->text);
}

void oua_decode_lt_r(oua_reader_t *r, opcua_localized_text_t *out) {
    memset(out, 0, sizeof(*out));
    out->locale.is_null = true;
    out->text.is_null = true;
    if (r->st != OPCUA_CLIENT_OK) return;
    uint8_t mask = oua_rd_u8(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    if ((mask & 0xFCu) != 0u) {
        r->st = OPCUA_CLIENT_ERR_PROTOCOL;
        return;
    }
    if (mask & 0x01u) {
        oua_rd_string(r, r->limits->max_string_len, &out->locale);
        if (r->st != OPCUA_CLIENT_OK) return;
        if (out->locale.is_null) {
            r->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
    }
    if (mask & 0x02u) {
        oua_rd_string(r, r->limits->max_string_len, &out->text);
        if (r->st != OPCUA_CLIENT_OK) return;
        if (out->text.is_null) {
            r->st = OPCUA_CLIENT_ERR_PROTOCOL;
            return;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Public codec wrappers                                                     */
/* ------------------------------------------------------------------------- */
int opcua_encode_nodeid(const opcua_nodeid_t *node_id, uint8_t *out, size_t out_size,
                        size_t *offset) {
    if (node_id == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_encode_nodeid_w(&w, node_id);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_nodeid(const uint8_t *in, size_t in_size, size_t *offset,
                        opcua_nodeid_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_decode_nodeid_r(&r, out);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_encode_expanded_nodeid(const opcua_expanded_nodeid_t *node_id, uint8_t *out,
                                 size_t out_size, size_t *offset) {
    if (node_id == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_encode_expanded_w(&w, node_id);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_expanded_nodeid(const uint8_t *in, size_t in_size, size_t *offset,
                                 opcua_expanded_nodeid_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_decode_expanded_r(&r, out);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_encode_qualified_name(const opcua_qualified_name_t *qn, uint8_t *out,
                                size_t out_size, size_t *offset) {
    if (qn == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_encode_qn_w(&w, qn);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_qualified_name(const uint8_t *in, size_t in_size, size_t *offset,
                                opcua_qualified_name_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_decode_qn_r(&r, out);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_encode_localized_text(const opcua_localized_text_t *lt, uint8_t *out,
                                size_t out_size, size_t *offset) {
    if (lt == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_encode_lt_w(&w, lt);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_localized_text(const uint8_t *in, size_t in_size, size_t *offset,
                                opcua_localized_text_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_decode_lt_r(&r, out);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_encode_string(const opcua_string_t *value, uint8_t *out, size_t out_size,
                        size_t *offset) {
    if (value == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_wr_string(&w, value);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_string(const uint8_t *in, size_t in_size, size_t *offset,
                        opcua_string_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_rd_string(&r, limits.max_string_len, out);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_encode_bytes(const opcua_bytes_t *value, uint8_t *out, size_t out_size,
                       size_t *offset) {
    if (value == NULL || out == NULL || offset == NULL || *offset > out_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_writer_t w;
    oua_wr_init(&w, out + *offset, out_size - *offset, &limits);
    oua_wr_bytes(&w, value);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    *offset += w.pos;
    return OPCUA_CLIENT_OK;
}

int opcua_decode_bytes(const uint8_t *in, size_t in_size, size_t *offset,
                       opcua_bytes_t *out) {
    if (in == NULL || offset == NULL || out == NULL || *offset > in_size) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    oua_limits_t limits;
    _default_limits(&limits);
    oua_reader_t r;
    oua_rd_init(&r, in, in_size, &limits);
    r.pos = *offset;
    oua_rd_bytes(&r, limits.max_bytestring_len, out);
    if (r.st != OPCUA_CLIENT_OK) {
        memset(out, 0, sizeof(*out));
        return (int)r.st;
    }
    *offset = r.pos;
    return OPCUA_CLIENT_OK;
}

/* ------------------------------------------------------------------------- */
/* Textual NodeId parse / format                                             */
/* ------------------------------------------------------------------------- */
static bool _parse_dec_u32(const char *s, size_t len, uint32_t *out) {
    if (len == 0) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (uint64_t)(s[i] - '0');
        if (v > 0xFFFFFFFFULL) return false;
    }
    *out = (uint32_t)v;
    return true;
}

static int _hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool _parse_hex_bytes(const char *s, size_t len, uint8_t *out) {
    if (len % 2u != 0u) return false;
    for (size_t i = 0; i < len / 2u; i++) {
        int hi = _hex_nibble(s[2 * i]);
        int lo = _hex_nibble(s[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static bool _parse_guid_text(const char *s, size_t len, uint8_t out[16]) {
    if (len != 36u) return false;
    if (s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-') return false;
    uint8_t d1[4], d2[2], d3[2], d4[8];
    if (!_parse_hex_bytes(s, 8, d1)) return false;
    if (!_parse_hex_bytes(s + 9, 4, d2)) return false;
    if (!_parse_hex_bytes(s + 14, 4, d3)) return false;
    if (!_parse_hex_bytes(s + 19, 4, d4)) return false;
    if (!_parse_hex_bytes(s + 24, 12, d4 + 2)) return false;
    /* Textual GUID is big-endian in each field; UA binary wire is little-endian
     * for the first three numeric fields and byte-order for data4. */
    out[0] = d1[3];
    out[1] = d1[2];
    out[2] = d1[1];
    out[3] = d1[0];
    out[4] = d2[1];
    out[5] = d2[0];
    out[6] = d3[1];
    out[7] = d3[0];
    memcpy(out + 8, d4, 8);
    return true;
}

static int _b64_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool _b64_decode(const char *s, size_t len, uint8_t *out, size_t out_cap,
                        size_t *out_len) {
    if (len == 0) {
        *out_len = 0;
        return true;
    }
    if (len % 4u != 0u) return false;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 4u) {
        char c0 = s[i], c1 = s[i + 1], c2 = s[i + 2], c3 = s[i + 3];
        int v0 = _b64_value(c0), v1 = _b64_value(c1);
        if (v0 < 0 || v1 < 0) return false;
        bool pad2 = c2 == '=';
        bool pad3 = c3 == '=';
        if (pad2 && !pad3) return false;
        if ((pad2 || pad3) && i + 4u != len) return false;
        int v2 = 0, v3 = 0;
        if (!pad2) {
            v2 = _b64_value(c2);
            if (v2 < 0) return false;
        }
        if (!pad3) {
            v3 = _b64_value(c3);
            if (v3 < 0) return false;
        }
        uint32_t triple = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) |
                          ((uint32_t)v2 << 6) | (uint32_t)v3;
        uint8_t bytes[3];
        bytes[0] = (uint8_t)((triple >> 16) & 0xFFu);
        bytes[1] = (uint8_t)((triple >> 8) & 0xFFu);
        bytes[2] = (uint8_t)(triple & 0xFFu);
        size_t emit = pad2 ? 1u : (pad3 ? 2u : 3u);
        if (o + emit > out_cap) return false;
        memcpy(out + o, bytes, emit);
        o += emit;
    }
    *out_len = o;
    return true;
}

static size_t _b64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = ((len + 2u) / 3u) * 4u;
    if (need + 1u > out_cap) return 0;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3u) {
        uint32_t triple = (uint32_t)in[i] << 16;
        if (i + 1u < len) triple |= (uint32_t)in[i + 1u] << 8;
        if (i + 2u < len) triple |= (uint32_t)in[i + 2u];
        out[o++] = tbl[(triple >> 18) & 0x3Fu];
        out[o++] = tbl[(triple >> 12) & 0x3Fu];
        out[o++] = (i + 1u < len) ? tbl[(triple >> 6) & 0x3Fu] : '=';
        out[o++] = (i + 2u < len) ? tbl[triple & 0x3Fu] : '=';
    }
    out[o] = '\0';
    return o;
}

int opcua_nodeid_parse(const char *text, opcua_nodeid_t *out, void *scratch,
                       size_t scratch_size) {
    if (text == NULL || out == NULL) return OPCUA_CLIENT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    const char *p = text;
    size_t remaining = strlen(text);
    uint32_t ns = 0;
    if (remaining >= 3u && strncmp(p, "ns=", 3) == 0) {
        p += 3;
        remaining -= 3u;
        const char *semi = memchr(p, ';', remaining);
        if (semi == NULL) return OPCUA_CLIENT_ERR_PROTOCOL;
        size_t nslen = (size_t)(semi - p);
        if (!_parse_dec_u32(p, nslen, &ns) || ns > 65535u) {
            return OPCUA_CLIENT_ERR_PROTOCOL;
        }
        p = semi + 1;
        remaining -= nslen + 1u;
    }
    if (remaining < 2u || p[1] != '=') return OPCUA_CLIENT_ERR_PROTOCOL;
    char kind = p[0];
    const char *val = p + 2;
    size_t vlen = remaining - 2u;
    out->ns = (uint16_t)ns;
    switch (kind) {
        case 'i': {
            uint32_t num = 0;
            if (!_parse_dec_u32(val, vlen, &num)) return OPCUA_CLIENT_ERR_PROTOCOL;
            out->kind = (uint8_t)OPCUA_NODEID_NUMERIC;
            out->id.numeric = num;
            return OPCUA_CLIENT_OK;
        }
        case 's': {
            if (vlen > scratch_size || (vlen > 0 && scratch == NULL)) {
                return OPCUA_CLIENT_ERR_TOO_LARGE;
            }
            if (vlen > 0) memcpy(scratch, val, vlen);
            out->kind = (uint8_t)OPCUA_NODEID_STRING;
            out->id.str.data = (const char *)scratch;
            out->id.str.len = vlen;
            out->id.str.is_null = false;
            return OPCUA_CLIENT_OK;
        }
        case 'g': {
            uint8_t guid[16];
            if (!_parse_guid_text(val, vlen, guid)) return OPCUA_CLIENT_ERR_PROTOCOL;
            out->kind = (uint8_t)OPCUA_NODEID_GUID;
            memcpy(out->id.guid, guid, sizeof(guid));
            return OPCUA_CLIENT_OK;
        }
        case 'b': {
            if (scratch == NULL && vlen > 0) return OPCUA_CLIENT_ERR_TOO_LARGE;
            size_t olen = 0;
            if (!_b64_decode(val, vlen, (uint8_t *)scratch, scratch_size, &olen)) {
                return OPCUA_CLIENT_ERR_PROTOCOL;
            }
            out->kind = (uint8_t)OPCUA_NODEID_BYTESTRING;
            out->id.bytes.data = (const uint8_t *)scratch;
            out->id.bytes.len = olen;
            out->id.bytes.is_null = false;
            return OPCUA_CLIENT_OK;
        }
        default:
            return OPCUA_CLIENT_ERR_PROTOCOL;
    }
}

int opcua_nodeid_format(const opcua_nodeid_t *node_id, char *out, size_t out_size) {
    if (node_id == NULL || out == NULL || out_size == 0) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    int n = 0;
    switch ((opcua_nodeid_kind_t)node_id->kind) {
        case OPCUA_NODEID_NUMERIC:
            n = snprintf(out, out_size, "ns=%u;i=%u", (unsigned)node_id->ns,
                         (unsigned)node_id->id.numeric);
            break;
        case OPCUA_NODEID_STRING: {
            const opcua_string_t *s = &node_id->id.str;
            if (s->is_null) return OPCUA_CLIENT_ERR_PROTOCOL;
            char prefix[32];
            int pn = snprintf(prefix, sizeof(prefix), "ns=%u;s=",
                              (unsigned)node_id->ns);
            if (pn < 0) return OPCUA_CLIENT_ERR_ARG;
            size_t need = (size_t)pn + s->len + 1u;
            if (need > out_size) return OPCUA_CLIENT_ERR_TOO_LARGE;
            if ((size_t)pn > out_size) return OPCUA_CLIENT_ERR_TOO_LARGE;
            memcpy(out, prefix, (size_t)pn);
            if (s->len > 0) memcpy(out + pn, s->data, s->len);
            out[need - 1u] = '\0';
            n = (int)need - 1;
            break;
        }
        case OPCUA_NODEID_GUID: {
            const uint8_t *g = node_id->id.guid;
            n = snprintf(out, out_size,
                         "ns=%u;g=%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
                         "%02x%02x%02x%02x%02x%02x",
                         (unsigned)node_id->ns, (unsigned)g[3], (unsigned)g[2],
                         (unsigned)g[1], (unsigned)g[0], (unsigned)g[5],
                         (unsigned)g[4], (unsigned)g[7], (unsigned)g[6],
                         (unsigned)g[8], (unsigned)g[9], (unsigned)g[10],
                         (unsigned)g[11], (unsigned)g[12], (unsigned)g[13],
                         (unsigned)g[14], (unsigned)g[15]);
            break;
        }
        case OPCUA_NODEID_BYTESTRING: {
            const opcua_bytes_t *b = &node_id->id.bytes;
            if (b->is_null) return OPCUA_CLIENT_ERR_PROTOCOL;
            char prefix[32];
            int pn = snprintf(prefix, sizeof(prefix), "ns=%u;b=",
                              (unsigned)node_id->ns);
            if (pn < 0) return OPCUA_CLIENT_ERR_ARG;
            if ((size_t)pn >= out_size) return OPCUA_CLIENT_ERR_TOO_LARGE;
            size_t written = _b64_encode(b->data, b->len, out + pn,
                                         out_size - (size_t)pn);
            if (written == 0 && b->len != 0) return OPCUA_CLIENT_ERR_TOO_LARGE;
            memcpy(out, prefix, (size_t)pn);
            n = (int)((size_t)pn + written);
            break;
        }
        default:
            return OPCUA_CLIENT_ERR_PROTOCOL;
    }
    if (n < 0 || (size_t)n >= out_size) return OPCUA_CLIENT_ERR_TOO_LARGE;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_copy_nodeid_owned(const opcua_nodeid_t *src, opcua_nodeid_t *dst,
                                     char *str_buf, size_t str_cap, uint8_t *bytes_buf,
                                     size_t bytes_cap) {
    memset(dst, 0, sizeof(*dst));
    dst->kind = src->kind;
    dst->ns = src->ns;
    switch ((opcua_nodeid_kind_t)src->kind) {
        case OPCUA_NODEID_NUMERIC:
            dst->id.numeric = src->id.numeric;
            return OPCUA_CLIENT_OK;
        case OPCUA_NODEID_GUID:
            memcpy(dst->id.guid, src->id.guid, sizeof(dst->id.guid));
            return OPCUA_CLIENT_OK;
        case OPCUA_NODEID_STRING:
            if (src->id.str.is_null) {
                dst->id.str.is_null = true;
                return OPCUA_CLIENT_OK;
            }
            if (src->id.str.len > str_cap) return OPCUA_CLIENT_ERR_TOO_LARGE;
            if (src->id.str.len > 0) {
                memcpy(str_buf, src->id.str.data, src->id.str.len);
            }
            dst->id.str.data = str_buf;
            dst->id.str.len = src->id.str.len;
            dst->id.str.is_null = false;
            return OPCUA_CLIENT_OK;
        case OPCUA_NODEID_BYTESTRING:
            if (src->id.bytes.is_null) {
                dst->id.bytes.is_null = true;
                return OPCUA_CLIENT_OK;
            }
            if (src->id.bytes.len > bytes_cap) return OPCUA_CLIENT_ERR_TOO_LARGE;
            if (src->id.bytes.len > 0) {
                memcpy(bytes_buf, src->id.bytes.data, src->id.bytes.len);
            }
            dst->id.bytes.data = bytes_buf;
            dst->id.bytes.len = src->id.bytes.len;
            dst->id.bytes.is_null = false;
            return OPCUA_CLIENT_OK;
        default:
            return OPCUA_CLIENT_ERR_PROTOCOL;
    }
}
