/**
 * @file dcu_698_file_axdr.c
 * @brief Class 18 F001 文件分块传输的 A-XDR 参数解码与 ACTION 应答数据
 *
 * 从 `dcu_698_axdr.c` 拆出，避免 SRP 1500 行上限；公开原型仍在 `dcu_698_axdr.h`。
 */

#include "dcu_698_axdr.h"

#include <string.h>

#include "dcu_698_axdr_internal.h"
#include "dcu_698_file.h"

static int _take_u32(axdr_cursor_t *c, uint32_t *out) {
    const uint8_t *p = NULL;
    if (!_take(c, 5, &p) || p[0] != DLT698_TAG_DOUBLE_LONG_UNSIGNED) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    *out = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | p[4];
    return 0;
}

/* dst 为 NULL 时只校验长度并跳过（文件版本等不落字段的字符串）。 */
static int _take_bytes(axdr_cursor_t *c, uint8_t tag, uint8_t *dst, size_t cap, uint16_t *n) {
    const uint8_t *p = NULL;
    if (!_take(c, 2, &p) || p[0] != tag) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    size_t l = p[1];
    if (l == 0x81u || l == 0x82u) {
        const uint8_t *e = NULL;
        size_t w = l - 0x80u;
        if (!_take(c, w, &e)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        l = (w == 1) ? e[0] : (size_t)((e[0] << 8) | e[1]);
    } else if (l > 0x7Fu) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    if (dst && l > cap) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (!_take(c, l, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (l > 0 && dst) memcpy(dst, p, l);
    if (n) *n = (uint16_t)l;
    return 0;
}

/* BIT STRING 的长度以比特计，字节数 = ceil(bits/8)；A-XDR 长度前缀规则同 octet-string。 */
static int _take_bit_string(axdr_cursor_t *c, uint16_t *bits_out, uint8_t *dst, size_t cap,
                            uint16_t *nbytes_out) {
    const uint8_t *p = NULL;
    if (!_take(c, 2, &p) || p[0] != DLT698_TAG_BIT_STRING) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    size_t bits = p[1];
    if (bits == 0x81u || bits == 0x82u) {
        const uint8_t *e = NULL;
        size_t w = bits - 0x80u;
        if (!_take(c, w, &e)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        bits = (w == 1) ? e[0] : (size_t)((e[0] << 8) | e[1]);
    } else if (bits > 0x7Fu) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    size_t bytes = (bits + 7u) / 8u;
    if (!_take(c, bytes, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (dst) {
        if (bytes > cap) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        if (bytes > 0) memcpy(dst, p, bytes);
    }
    if (bits_out) *bits_out = (uint16_t)bits;
    if (nbytes_out) *nbytes_out = (uint16_t)bytes;
    return 0;
}

static int _decode_file_op(uint8_t method, const uint8_t *buf, size_t len, dcu_file_op_t *op) {
    axdr_cursor_t c = {.p = buf, .len = len, .off = 0};
    uint16_t n = 0;
    int rc = 0;
    memset(op, 0, sizeof(*op));
    if (!buf) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (method == 7) {
        uint16_t attr_bits = 0;
        uint16_t attr_bytes = 0;
        uint8_t attr_val[1] = {0};
        uint8_t src[DCU_FILE_NAME_MAX] = {0};
        uint8_t dst[DCU_FILE_NAME_MAX] = {0};
        uint16_t src_len = 0;
        uint16_t dst_len = 0;
        uint8_t file_class = 0;
        rc = _take_head(&c, DLT698_TAG_STRUCTURE, 3);
        if (rc == 0) rc = _take_head(&c, DLT698_TAG_STRUCTURE, 6);
        if (rc == 0) rc = _take_bytes(&c, DLT698_TAG_VISIBLE_STRING, src, sizeof(src) - 1u,
                                      &src_len);
        if (rc == 0) rc = _take_bytes(&c, DLT698_TAG_VISIBLE_STRING, dst, sizeof(dst) - 1u,
                                      &dst_len);
        if (rc == 0) rc = _take_u32(&c, &op->total);
        if (rc == 0) {
            rc = _take_bit_string(&c, &attr_bits, attr_val, sizeof(attr_val), &attr_bytes);
            if (rc == 0 && (attr_bits != 3u || attr_bytes != 1u))
                rc = EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
        if (rc == 0) rc = _take_bytes(&c, DLT698_TAG_VISIBLE_STRING, NULL, 0, &n);
        if (rc == 0) rc = _take_u8(&c, DLT698_TAG_ENUM, &file_class);
        if (rc == 0) rc = _take_u16(&c, DLT698_TAG_LONG_UNSIGNED, &op->block);
        if (rc == 0) rc = _take_head(&c, DLT698_TAG_STRUCTURE, 2);
        if (rc == 0) rc = _take_u8(&c, DLT698_TAG_ENUM, &op->check_type);
        if (rc == 0 && op->check_type != 0u) {
            /* md5/SHA1/其他：形状照读，产品无实现来源 → DAR 5。 */
            rc = _take_bytes(&c, DLT698_TAG_OCTET_STRING, NULL, 0, &n);
            if (rc == 0) rc = EDGE_SLAVE_SRC_CLASS_MISMATCH;
        } else if (rc == 0) {
            rc = _take_bytes(&c, DLT698_TAG_OCTET_STRING, op->check_val, sizeof(op->check_val),
                             &op->check_len);
            if (rc == 0 && op->check_len != 4u) rc = EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
        if (rc == 0) {
            size_t name_len = dst_len > 0u ? dst_len : src_len;
            if (name_len == 0u) {
                rc = EDGE_SLAVE_SRC_CLASS_MISMATCH;
            } else {
                memcpy(op->name, dst_len > 0u ? dst : src, name_len);
                op->name[name_len] = '\0';
                op->crc32 = ((uint32_t)op->check_val[0] << 24) |
                            ((uint32_t)op->check_val[1] << 16) |
                            ((uint32_t)op->check_val[2] << 8) | op->check_val[3];
            }
        }
    } else if (method == 8) {
        rc = _take_head(&c, DLT698_TAG_STRUCTURE, 2);
        if (rc == 0) rc = _take_u16(&c, DLT698_TAG_LONG_UNSIGNED, &op->idx);
        if (rc == 0) rc = _take_bytes(&c, DLT698_TAG_OCTET_STRING, op->data, sizeof(op->data), &op->len);
    } else if (method == 9) {
        rc = _take_head(&c, DLT698_TAG_STRUCTURE, 1);
        if (rc == 0) rc = _take_u16(&c, DLT698_TAG_LONG_UNSIGNED, &op->idx);
    } else if (method == 10) {
        uint32_t addr = 0;
        rc = _take_head(&c, DLT698_TAG_STRUCTURE, 5);
        if (rc == 0) rc = _take_u8(&c, DLT698_TAG_UNSIGNED, NULL);
        if (rc == 0) rc = _take_u8(&c, DLT698_TAG_UNSIGNED, NULL);
        if (rc == 0) rc = _take_u32(&c, &addr);
        if (rc == 0) rc = _take_u32(&c, &addr);
        if (rc == 0) rc = _take_u16(&c, DLT698_TAG_LONG_UNSIGNED, NULL);
    } else {
        rc = (c.len > 0 && buf[0] == DLT698_TAG_NULL && _take(&c, 1, NULL)) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    if (rc != 0) return rc;
    return _time_tag_absent(buf, c.off, c.len) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
}

int dcu_698_axdr_read_file(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                           size_t *len) {
    uint8_t fa = (uint8_t)((oad >> 8) & 0xFF);
    if (!dcu_mask_test(obj->attr_mask, fa)) {
        return dcu_698_oi_defines_attr(obj->oi, obj->class_id, fa) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                   : EDGE_SLAVE_SRC_UNDEFINED;
    }
    return dcu_698_file_encode_attr(obj->oi, fa, buf, cap, len);
}

static uint32_t s_action_result_omd;
static size_t s_action_result_len;
static uint8_t s_action_result[EDGE_SLAVE_ACTION_RESULT_MAX];

static void _clear_action_result(void) {
    s_action_result_omd = 0;
    s_action_result_len = 0u;
}

/* M9 应答 structure(1){octet-string}；长度前缀按 A-XDR（<128 / 0x81 / 0x82）。 */
static int _stage_m9_response(uint32_t omd, const dcu_file_op_t *op) {
    size_t off = 0;
    if (op->len > sizeof(s_action_result) - 6u) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    s_action_result[off++] = DLT698_TAG_STRUCTURE;
    s_action_result[off++] = 1;
    s_action_result[off++] = DLT698_TAG_OCTET_STRING;
    if (op->len < 0x80u) {
        s_action_result[off++] = (uint8_t)op->len;
    } else if (op->len <= 0xFFu) {
        s_action_result[off++] = 0x81u;
        s_action_result[off++] = (uint8_t)op->len;
    } else {
        s_action_result[off++] = 0x82u;
        s_action_result[off++] = (uint8_t)(op->len >> 8);
        s_action_result[off++] = (uint8_t)op->len;
    }
    if (op->len > 0u) memcpy(s_action_result + off, op->data, op->len);
    off += op->len;
    s_action_result_omd = omd;
    s_action_result_len = off;
    return 0;
}

int dcu_698_axdr_take_action_result(uint32_t omd, uint8_t *buf, size_t cap, size_t *len) {
    if (len) *len = 0u;
    if (s_action_result_len == 0u || s_action_result_omd != omd) {
        _clear_action_result();
        return 0;
    }
    size_t n = s_action_result_len;
    _clear_action_result();
    if (!buf || !len || cap < n) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    memcpy(buf, s_action_result, n);
    *len = n;
    return 0;
}

/* `edge_slave_source_ops_t.action_result` 的端口形状；直接注册，避免组合根再包一层。 */
int dcu_698_axdr_action_result(void *ctx, uint32_t omd, uint8_t *buf, size_t cap, size_t *len) {
    (void)ctx;
    return dcu_698_axdr_take_action_result(omd, buf, cap, len);
}

int dcu_698_axdr_action_file(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                             size_t len) {
    (void)obj;
    static dcu_file_op_t file_op;
    static dcu_file_op_t file_result;
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);
    _clear_action_result();
    memset(&file_result, 0, sizeof(file_result));
    int rc = _decode_file_op(method, axdr, len, &file_op);
    if (rc != 0) return rc;
    rc = dcu_698_call(omd, &file_op, &file_result);
    if (rc != 0 || method != 9u) return rc;
    return _stage_m9_response(omd, &file_result);
}
