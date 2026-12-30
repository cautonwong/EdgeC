#include "dlms_cosem.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "dlms_codec.h"
#include "protocol_log.h"

/* 下一个请求的 invoke-id-and-priority：高半字节 0xC（confirmed + priority），低半字节序号。 */
static uint8_t _next_invoke(dlms_cosem_ctx_t *ctx) {
    uint8_t v = (uint8_t)(0xC0 | (ctx->invoke_id & 0x0F));
    ctx->invoke_id = (uint8_t)((ctx->invoke_id + 1) & 0x0F);
    return v;
}

static uint8_t _reply_invoke(const dlms_cosem_ctx_t *ctx) {
    return (ctx && ctx->last_invoke) ? ctx->last_invoke : 0xC1;
}

void dlms_cosem_reset(dlms_cosem_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->accumulated_buf) {
        net_buf_unref(ctx->accumulated_buf);
        ctx->accumulated_buf = NULL;
    }
    ctx->state = COSEM_STATE_IDLE;
    ctx->classic_block.active = false;
    ctx->gbt.active = false;
    ctx->invoke_id = 1;
    ctx->last_invoke = 0;
}

int dlms_cosem_build_aarq(dlms_cosem_ctx_t *ctx, net_buf_t *out) {
    net_buf_reserve(out, DLMS_MAX_LINK_HEADER);
    dlms_encoder_t enc;
    dlms_encoder_init(&enc, &out->b);
    net_buf_simple_add_u8(enc.buf, (uint8_t)DLMS_SERVICE_AARQ);

    // [Aetheris] 构造符合 BlueBook 标准的 AARQ
    // 应用上下文: LN，security byte 由协商等级决定（0x01 无保护 / 0x02 认证加密）
    uint8_t app_ctx[] = {0x60, 0x85, 0x74, 0x05, 0x08, 0x01,
                         ctx->security_level >= DLMS_SEC_AUTHENTICATED ? 0x02 : 0x01};
    dlms_encode_octet_string(&enc, app_ctx, sizeof(app_ctx));

    // User Information: xDLMS InitiatRequest
    dlms_encode_begin(&enc, DLMS_TYPE_OCTET_STRING);
    net_buf_simple_add_u8(enc.buf, 0x01); // tag: initiateRequest
    net_buf_simple_add_u8(enc.buf, 0x00); // dedicated-key: none
    net_buf_simple_add_u8(enc.buf, 0x00); // response-allowed: false
    net_buf_simple_add_u8(enc.buf, 0x06); // proposed-quality-of-service: none
    net_buf_simple_add_u8(enc.buf, 0x5F); // proposed-dlms-version-number: 6

    // Proposed conformance (GET, SET, ACTION, etc)
    uint8_t conformance[] = {0x1F, 0x04, 0x00}; // 举例：支持基本读写
    net_buf_simple_add_mem(enc.buf, conformance, sizeof(conformance));

    net_buf_simple_add_be16(enc.buf, 1024); // client-max-receive-pdu-size
    dlms_encode_end(&enc);

    ctx->state = COSEM_STATE_ASSOCIATING;
    return 0;
}

/* 解析 BER 长度头：返回内容长度，*off 前进到内容起点。 */
static int _parse_ber_len(const uint8_t *p, size_t len, size_t *off, size_t *n_out) {
    if (*off >= len) return -1;
    uint8_t lb = p[(*off)++];
    size_t n = 0;
    if (lb < 0x80) {
        n = lb;
    } else if (lb == 0x81) {
        if (*off + 1 > len) return -1;
        n = p[(*off)++];
    } else if (lb == 0x82) {
        if (*off + 2 > len) return -1;
        n = ((size_t)p[*off] << 8) | p[*off + 1];
        *off += 2;
    } else {
        return -1;
    }
    if (n > len - *off) return -1;
    *n_out = n;
    return 0;
}

/* 读一个 TLV，返回 tag/值指针/值长度；越界或长度非法返回 -1。 */
static int _tlv_next(const uint8_t *p, size_t end, size_t *pos, uint8_t *tag,
                     const uint8_t **val, size_t *vlen) {
    if (*pos >= end) return -1;
    *tag = p[(*pos)++];
    size_t n = 0;
    if (_parse_ber_len(p, end, pos, &n) != 0) return -1;
    *val = p + *pos;
    *vlen = n;
    *pos += n;
    return 0;
}

int dlms_cosem_parse_aare(dlms_cosem_ctx_t *ctx, struct net_buf_simple *in) {
    if (!ctx || !in || in->len == 0) return -1;
    uint8_t tag = net_buf_simple_pull_u8(in);
    if (tag != DLMS_SERVICE_AARE) return -1;

    /* AARE ::= 61 len { A1 ... | A2 03 02 01 result }；没有 result=accepted 不能算关联 */
    size_t off = 0;
    size_t clen = 0;
    if (_parse_ber_len(in->data, in->len, &off, &clen) != 0) return -1;
    const uint8_t *p = in->data + off;
    size_t pos = 0;
    bool found = false;
    uint8_t result = 0;
    while (pos < clen) {
        uint8_t t = 0;
        const uint8_t *v = NULL;
        size_t vl = 0;
        if (_tlv_next(p, clen, &pos, &t, &v, &vl) != 0) return -1;
        if (t == 0xA2) {
            if (vl != 3 || v[0] != 0x02 || v[1] != 0x01) return -1;
            found = true;
            result = v[2];
        }
    }
    if (!found) return -1; /* 没有 result 字段，无法确认接受 */
    if (result != 0) {
        PROTO_LOG_WARN("DLMS: AARE rejected (result=%u)", result);
        return -1;
    }

    ctx->state = COSEM_STATE_ASSOCIATED;
    ctx->max_pdu_send = 1024;
    PROTO_LOG_INFO("DLMS: COSEM Associated.");
    return 0;
}

int dlms_cosem_build_get_request(dlms_cosem_ctx_t *ctx, uint16_t class_id, const char *obis,
                                 uint8_t attr_id, net_buf_t *access_params, net_buf_t *out) {
    if (!ctx || ctx->state != COSEM_STATE_ASSOCIATED) return -1;

    uint8_t obis_bytes[6];
    int p[6];
    if (!obis || sscanf(obis, "%d.%d.%d.%d.%d.%d", &p[0], &p[1], &p[2], &p[3], &p[4], &p[5]) != 6) {
        return -1;
    }
    for (int i = 0; i < 6; i++) obis_bytes[i] = (uint8_t)p[i];

    net_buf_reserve(out, DLMS_MAX_LINK_HEADER);
    struct net_buf_simple *b = &out->b;
    net_buf_simple_add_u8(b, (uint8_t)DLMS_SERVICE_GET_REQUEST);
    net_buf_simple_add_u8(b, 0x01);              /* Normal */
    net_buf_simple_add_u8(b, _next_invoke(ctx)); /* invoke-id-and-priority */
    net_buf_simple_add_be16(b, class_id);
    net_buf_simple_add_mem(b, obis_bytes, 6);
    net_buf_simple_add_u8(b, attr_id);

    if (access_params && access_params->b.len > 0) {
        net_buf_simple_add_u8(b, 0x01);
        net_buf_simple_add_mem(b, access_params->b.data, access_params->b.len);
    } else {
        net_buf_simple_add_u8(b, 0x00);
    }
    return 0;
}

int dlms_cosem_build_set_request(dlms_cosem_ctx_t *ctx, uint16_t class_id, const char *obis,
                                 uint8_t attr_id, const uint8_t *data, size_t dlen,
                                 net_buf_t *out) {
    if (!ctx || ctx->state != COSEM_STATE_ASSOCIATED) return -1;
    if (dlen > 0 && !data) return -1;

    uint8_t obis_bytes[6];
    int p[6];
    if (!obis || sscanf(obis, "%d.%d.%d.%d.%d.%d", &p[0], &p[1], &p[2], &p[3], &p[4], &p[5]) != 6) {
        return -1;
    }
    for (int i = 0; i < 6; i++) obis_bytes[i] = (uint8_t)p[i];

    net_buf_reserve(out, DLMS_MAX_LINK_HEADER);
    struct net_buf_simple *b = &out->b;

    /* SET-Request ::= SEQUENCE { type(choice), invoke-id, class-id, OBIS, attribute-id,
     *                            access-selection, value } —— 与 GET 同构，尾部换成 value */
    net_buf_simple_add_u8(b, (uint8_t)DLMS_SERVICE_SET_REQUEST);
    net_buf_simple_add_u8(b, 0x01);              /* Normal */
    net_buf_simple_add_u8(b, _next_invoke(ctx)); /* invoke-id-and-priority */
    net_buf_simple_add_be16(b, class_id);
    net_buf_simple_add_mem(b, obis_bytes, 6);
    net_buf_simple_add_u8(b, attr_id);

    /* 无选择访问；值由调用方给（含类型标签），codec 不猜类型 */
    net_buf_simple_add_u8(b, 0x00);
    if (dlen > 0) net_buf_simple_add_mem(b, data, dlen);
    return 0;
}

int dlms_cosem_decode_response(dlms_cosem_ctx_t *ctx, struct net_buf_simple *apdu,
                               dlms_variant_t *out) {
    (void)ctx; /* 保留签名与 decode_response_semantic 对齐，当前不读会话态 */
    if (!apdu || !out || apdu->len < 1) return -1;
    uint8_t service_tag = net_buf_simple_pull_u8(apdu);

    if (service_tag == DLMS_SERVICE_GET_RESPONSE) {
        if (apdu->len < 2) return -1; /* type + invoke */
        uint8_t response_type = net_buf_simple_pull_u8(apdu);
        net_buf_simple_pull_u8(apdu); /* invoke-id-and-priority */

        if (response_type == 0x01) { /* Normal */
            if (apdu->len < 1) return -1;
            uint8_t result = net_buf_simple_pull_u8(apdu);
            if (result == 0x01) { /* [1] DAR：后面跟 DAR 字节 */
                if (apdu->len < 1) return -1;
                net_buf_simple_pull_u8(apdu);
                return -2;
            }
            if (result != 0x00) return -1;
            dlms_decoder_t dec;
            dlms_decoder_init(&dec, apdu);
            return dlms_decode_variant(&dec, out);
        } else if (response_type == 0x02) { /* with datablock */
            /* 重组需要可增长的缓冲，当前 ctx 没有可用内存池；明确拒绝而不是解引用空指针 */
            return -4;
        }
        return -1;
    } else if (service_tag == DLMS_SERVICE_SET_RESPONSE) {
        /* SET-Response-Normal ::= C5 | 01 | invoke-id-and-priority | result（4 字节，没有值） */
        if (apdu->len < 3) return -1;
        uint8_t choice = net_buf_simple_pull_u8(apdu);
        if (choice != 0x01) return -1;
        net_buf_simple_pull_u8(apdu); /* invoke-id-and-priority */
        uint8_t result = net_buf_simple_pull_u8(apdu);
        if (result != 0x00) return -2;
        memset(out, 0, sizeof(*out));
        return 0;
    } else if (service_tag == 194) {  // Event-Notification
        if (apdu->len < 1) return -1;
        uint8_t time_present = net_buf_simple_pull_u8(apdu);
        size_t need = (time_present ? 12 : 0) + 2 + 6 + 1;
        if (apdu->len < need) return -1;
        if (time_present) net_buf_simple_pull(apdu, 12);
        net_buf_simple_pull_be16(apdu);  // Class ID
        net_buf_simple_pull(apdu, 6);    // OBIS
        net_buf_simple_pull_u8(apdu);    // Attr ID
        dlms_decoder_t dec;
        dlms_decoder_init(&dec, apdu);
        return dlms_decode_variant(&dec, out);
    }

    return -5;
}

static int _variant_to_double(const dlms_variant_t *var, double *out) {
    if (var->type == DLMS_TYPE_UINT8)
        *out = (double)var->payload[0];
    else if (var->type == DLMS_TYPE_UINT16)
        *out = (double)((var->payload[0] << 8) | var->payload[1]);
    else if (var->type == DLMS_TYPE_UINT32)
        *out = (double)(((uint32_t)var->payload[0] << 24) | ((uint32_t)var->payload[1] << 16) |
                        ((uint32_t)var->payload[2] << 8) | var->payload[3]);
    else if (var->type == DLMS_TYPE_INT8)
        *out = (double)((int8_t)var->payload[0]);
    else if (var->type == DLMS_TYPE_INT16)
        *out = (double)((int16_t)((var->payload[0] << 8) | var->payload[1]));
    else if (var->type == DLMS_TYPE_INT32)
        *out = (double)((int32_t)(((uint32_t)var->payload[0] << 24) |
                                  ((uint32_t)var->payload[1] << 16) |
                                  ((uint32_t)var->payload[2] << 8) | var->payload[3]));
    else
        return -1;
    return 0;
}

int dlms_cosem_decode_response_semantic(dlms_cosem_ctx_t *ctx, struct net_buf_simple *apdu,
                                        uint8_t expected_type, double *out_val) {
    dlms_variant_t var;
    int ret = dlms_cosem_decode_response(ctx, apdu, &var);
    if (ret != 0) return ret;

    if (expected_type != 0 && var.type != expected_type) return -10;
    return _variant_to_double(&var, out_val);
}

int dlms_cosem_build_get_next(dlms_cosem_ctx_t *ctx, net_buf_t *out) {
    if (!ctx || !out) return -1;
    net_buf_reserve(out, DLMS_MAX_LINK_HEADER);
    struct net_buf_simple *b = &out->b;
    net_buf_simple_add_u8(b, (uint8_t)DLMS_SERVICE_GET_REQUEST);
    net_buf_simple_add_u8(b, 0x02);              /* Get-Request-Next */
    net_buf_simple_add_u8(b, _next_invoke(ctx)); /* invoke-id-and-priority */
    net_buf_simple_add_be32(b, ctx->classic_block.current_block + 1);
    return 0;
}

int dlms_cosem_encode_range_descriptor(const uint8_t *start_time, const uint8_t *end_time,
                                       net_buf_t *out) {
    dlms_encoder_t enc;
    dlms_encoder_init(&enc, &out->b);
    net_buf_simple_add_u8(enc.buf, 0x01);
    dlms_encode_begin(&enc, DLMS_TYPE_STRUCTURE);
    net_buf_simple_add_u8(enc.buf, 4);
    dlms_encode_begin(&enc, DLMS_TYPE_STRUCTURE);
    net_buf_simple_add_u8(enc.buf, 4);
    dlms_encode_u16(&enc, 8);
    uint8_t clock_obis[] = {0, 0, 1, 0, 0, 255};
    dlms_encode_octet_string(&enc, clock_obis, 6);
    net_buf_simple_add_u8(enc.buf, (uint8_t)DLMS_TYPE_INT8);
    net_buf_simple_add_u8(enc.buf, 2);
    dlms_encode_u16(&enc, 0);
    dlms_encode_end(&enc);
    dlms_encode_octet_string(&enc, start_time, 12);
    dlms_encode_octet_string(&enc, end_time, 12);
    dlms_encode_begin(&enc, DLMS_TYPE_ARRAY);
    net_buf_simple_add_u8(enc.buf, 0);
    dlms_encode_end(&enc);
    dlms_encode_end(&enc);
    return 0;
}

/* --- 从站逻辑 (Slave Role) --- */

int dlms_cosem_parse_aarq(dlms_cosem_ctx_t *ctx, struct net_buf_simple *in) {
    if (!ctx || !in || in->len < 8) return -1;
    uint8_t tag = net_buf_simple_pull_u8(in);
    if (tag != DLMS_SERVICE_AARQ) return -1;

    /* 应用上下文 OID：60 85 74 05 08 01 xx，xx 必须是 01（无保护）或 02（认证加密） */
    const uint8_t *p = in->data;
    for (size_t i = 0; i + 7 <= in->len; i++) {
        if (p[i] == 0x60 && p[i + 1] == 0x85 && p[i + 2] == 0x74 && p[i + 3] == 0x05 &&
            p[i + 4] == 0x08 && p[i + 5] == 0x01) {
            if (p[i + 6] == 0x01) {
                ctx->security_level = DLMS_SEC_NONE;
            } else if (p[i + 6] == 0x02) {
                ctx->security_level = DLMS_SEC_AUTHENTICATED_ENCRYPTED;
            } else {
                return -1;
            }
            ctx->state = COSEM_STATE_ASSOCIATED;
            return 0;
        }
    }
    return -1;
}

int dlms_cosem_build_aare(dlms_cosem_ctx_t *ctx, net_buf_t *out) {
    if (!out) return -1;
    net_buf_reserve(out, DLMS_MAX_LINK_HEADER);
    struct net_buf_simple *b = &out->b;
    uint8_t sec = (ctx && ctx->security_level >= DLMS_SEC_AUTHENTICATED) ? 0x02 : 0x01;

    /* AARE ::= 61 len | A1 09 06 07 60 85 74 05 08 01 sec | A2 03 02 01 00 */
    net_buf_simple_add_u8(b, (uint8_t)DLMS_SERVICE_AARE);
    net_buf_simple_add_u8(b, 0x10); /* 11 + 5 */
    net_buf_simple_add_u8(b, 0xA1);
    net_buf_simple_add_u8(b, 0x09);
    const uint8_t oid[] = {0x06, 0x07, 0x60, 0x85, 0x74, 0x05, 0x08, 0x01, sec};
    net_buf_simple_add_mem(b, oid, sizeof(oid));
    const uint8_t result[] = {0xA2, 0x03, 0x02, 0x01, 0x00};
    net_buf_simple_add_mem(b, result, sizeof(result));
    return 0;
}

int dlms_cosem_parse_request(dlms_cosem_ctx_t *ctx, struct net_buf_simple *in, uint8_t *tag_out,
                             uint16_t *class_id, uint8_t *obis, uint8_t *attr_id) {
    /* tag + type + invoke-id-and-priority + class-id(2) + OBIS(6) + attribute-id */
    if (!in || !class_id || !obis || !attr_id) return -1;
    if (in->len < 12) return -1;
    uint8_t tag = net_buf_simple_pull_u8(in);
    if (tag != DLMS_SERVICE_GET_REQUEST && tag != DLMS_SERVICE_SET_REQUEST) return -1;
    uint8_t type = net_buf_simple_pull_u8(in);
    if (type != 0x01) return -1;
    uint8_t invoke = net_buf_simple_pull_u8(in);
    *class_id = net_buf_simple_pull_be16(in);
    memcpy(obis, net_buf_simple_pull(in, 6), 6);
    *attr_id = net_buf_simple_pull_u8(in);
    if (tag_out) *tag_out = tag;
    if (ctx) ctx->last_invoke = invoke;
    return 0;
}

int dlms_cosem_parse_get_request(struct net_buf_simple *in, uint16_t *class_id, uint8_t *obis,
                                 uint8_t *attr_id) {
    uint8_t tag = 0;
    if (dlms_cosem_parse_request(NULL, in, &tag, class_id, obis, attr_id) != 0) return -1;
    return tag == DLMS_SERVICE_GET_REQUEST ? 0 : -1;
}

int dlms_cosem_build_get_response(dlms_cosem_ctx_t *ctx, dlms_data_type_t type, const void *val,
                                  size_t val_len, net_buf_t *out) {
    if (!out) return -1;
    uint16_t v16 = 0;
    if (type == DLMS_TYPE_UINT16) {
        if (!val || val_len < 2) return -1;
        memcpy(&v16, val, sizeof(v16));
    } else if (type == DLMS_TYPE_OCTET_STRING) {
        if (val_len > 0 && !val) return -1;
    } else {
        return -1; /* 未知类型：不吐只有头的假帧 */
    }
    const uint8_t empty = 0;

    net_buf_reserve(out, DLMS_MAX_LINK_HEADER);
    struct net_buf_simple *b = &out->b;
    /* Get-Response-Normal ::= C4 | 01 | invoke | 00(CHOICE [0] Data) | data */
    net_buf_simple_add_u8(b, (uint8_t)DLMS_SERVICE_GET_RESPONSE);
    net_buf_simple_add_u8(b, 0x01);
    net_buf_simple_add_u8(b, _reply_invoke(ctx));
    net_buf_simple_add_u8(b, 0x00);
    dlms_encoder_t enc;
    dlms_encoder_init(&enc, b);
    if (type == DLMS_TYPE_OCTET_STRING)
        dlms_encode_octet_string(&enc, val ? (const uint8_t *)val : &empty, val_len);
    else
        dlms_encode_u16(&enc, v16);
    return 0;
}

int dlms_cosem_build_set_response(dlms_cosem_ctx_t *ctx, uint8_t result, net_buf_t *out) {
    if (!out) return -1;
    net_buf_reserve(out, DLMS_MAX_LINK_HEADER);
    struct net_buf_simple *b = &out->b;
    /* Set-Response-Normal ::= C5 | 01 | invoke | result（4 字节，result 0=成功，其余为 DAR） */
    net_buf_simple_add_u8(b, (uint8_t)DLMS_SERVICE_SET_RESPONSE);
    net_buf_simple_add_u8(b, 0x01);
    net_buf_simple_add_u8(b, _reply_invoke(ctx));
    net_buf_simple_add_u8(b, result);
    return 0;
}
