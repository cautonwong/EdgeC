/**
 * @file dcu_698_group_axdr.c
 * @brief Class 23 总加组 A-XDR 参数解码与属性读取分发
 *
 * 从 `dcu_698_axdr.c` 拆出，避免 SRP 1500 行上限；公开原型仍在 `dcu_698_axdr.h`。
 */

#include "dcu_698_axdr.h"

#include <string.h>

#include "dcu_698_axdr_internal.h"
#include "dcu_698_group.h"

#define AXDR_TAG_TSA 85

static int _take_group_tsa(axdr_cursor_t *c, uint8_t tsa[DCU_GROUP_TSA_MAX], uint8_t *tsa_len) {
    const uint8_t *p = NULL;
    if (!_take(c, 2, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (p[0] != AXDR_TAG_TSA && p[0] != DLT698_TAG_OCTET_STRING)
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    uint8_t len = p[1];
    if (len < 2 || len > DCU_GROUP_TSA_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    const uint8_t *bytes = NULL;
    if (!_take(c, len, &bytes)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    memcpy(tsa, bytes, len);
    *tsa_len = len;
    return 0;
}

/* 表191：总加组配置单元∷=structure{TSA, 总加标志, 运算符}。 */
static int _take_group_unit(axdr_cursor_t *c, dcu_group_member_t *m) {
    memset(m, 0, sizeof(*m));
    int rc = _take_head(c, DLT698_TAG_STRUCTURE, 3);
    if (rc == 0) rc = _take_group_tsa(c, m->tsa, &m->tsa_len);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_ENUM, &m->total_flag);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_ENUM, &m->operator_flag);
    if (rc == 0 && (m->total_flag > 1 || m->operator_flag > 1))
        rc = EDGE_SLAVE_SRC_TYPE_MISMATCH;
    return rc;
}

static int _accept_group_action(uint32_t omd, uint8_t method, const uint8_t *axdr, size_t axdr_len) {
    if (method == 1) {
        if (!axdr || axdr_len == 0 || axdr[0] != DLT698_TAG_NULL ||
            !_time_tag_absent(axdr, 1, axdr_len)) {
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
        return dcu_698_call(omd, NULL, NULL);
    }
    if (!axdr || axdr_len == 0 || axdr_len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    axdr_cursor_t c = {.p = axdr, .len = axdr_len, .off = 0};
    if (method == 3) {
        dcu_group_member_t member;
        int rc = _take_group_unit(&c, &member);
        if (rc != 0) return rc;
        if (!_time_tag_absent(axdr, c.off, c.len)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_call(omd, &member, NULL);
    }
    if (method == 4) {
        uint8_t count = 0;
        int rc = _take_array(&c, &count);
        if (rc != 0) return rc;
        if (count > DCU_GROUP_MAX_MEMBERS) return EDGE_SLAVE_SRC_TEMPORARY;
        dcu_group_member_t items[DCU_GROUP_MAX_MEMBERS];
        for (uint8_t i = 0; i < count; i++) {
            rc = _take_group_unit(&c, &items[i]);
            if (rc != 0) return rc;
        }
        if (!_time_tag_absent(axdr, c.off, c.len)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        dcu_group_batch_t batch = {.items = count > 0 ? items : NULL, .count = count};
        return dcu_698_call(omd, &batch, NULL);
    }
    if (method == 5) {
        dcu_group_member_t member;
        memset(&member, 0, sizeof(member));
        int rc = _take_group_tsa(&c, member.tsa, &member.tsa_len);
        if (rc != 0) return rc;
        if (!_time_tag_absent(axdr, c.off, c.len)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_call(omd, &member, NULL);
    }
    return EDGE_SLAVE_SRC_CLASS_MISMATCH;
}

int dcu_698_axdr_read_group(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                            size_t *len) {
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id < 2 || attr_id > 18) {
        return dcu_698_class_defines_attr(IC_GROUP, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                             : EDGE_SLAVE_SRC_UNDEFINED;
    }
    /* A3..A10 没有总加值 producer；A1/A11..A18 本单未实现。 */
    if (attr_id != 2) return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    return dcu_698_group_encode_attr((uint8_t)(obj->oi - DCU_GROUP_OI_BASE), attr_id, buf, cap,
                                     len) == 0
               ? 0
               : EDGE_SLAVE_SRC_TEMPORARY;
}

int dcu_698_axdr_action_group(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                              size_t len) {
    (void)obj;
    return _accept_group_action(omd, (uint8_t)((omd >> 8) & 0xFF), axdr, len);
}
