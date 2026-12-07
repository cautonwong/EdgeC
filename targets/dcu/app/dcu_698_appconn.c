/**
 * @file dcu_698_appconn.c
 * @brief Class 20 应用连接对象：对象列表（属性 2）的唯一来源（ADR-0015）
 *
 * 表182 的结构按 A-XDR Data 编码：array { structure { OI, structure { 属性[], 方法[] } } }。
 * 权限值是标准枚举：0 不可访问、1 只读、2 只写、3 可读写。
 *
 * 对象列表来自 `targets/dcu/mappings/dcu_698_registry.yaml` 生成的
 * `dcu_698_acl_gen.h`；本文件不再手写 ACL 行。
 */
#include "dcu_698_appconn.h"
#include <stddef.h>
#include <stdint.h>
#include "dcu_698_object_model.h"
#include "dcu_698_acl_gen.h"
#include "edge_slave_plane.h"
static int _put(uint8_t *buf, size_t cap, size_t *off, const uint8_t *src, size_t n) {
    if (*off + n > cap) return -1;
    for (size_t i = 0; i < n; i++) buf[(*off)++] = src[i];
    return 0;
}

static int _put_u8(uint8_t *buf, size_t cap, size_t *off, uint8_t v) {
    return _put(buf, cap, off, &v, 1);
}

static int _put_object(uint8_t *buf, size_t cap, size_t *off, uint16_t oi, const acl_attr_t *attrs,
                       uint8_t n_attrs, const uint8_t *methods, uint8_t n_methods) {
    uint8_t head[5] = {0x02, 0x02, 0x50, (uint8_t)(oi >> 8), (uint8_t)oi};
    if (_put(buf, cap, off, head, sizeof(head)) != 0) return -1;
    if (_put_u8(buf, cap, off, 0x02) != 0 || _put_u8(buf, cap, off, 0x02) != 0 ||
        _put_u8(buf, cap, off, 0x01) != 0 || _put_u8(buf, cap, off, n_attrs) != 0) {
        return -1;
    }
    for (uint8_t a = 0; a < n_attrs; a++) {
        uint8_t attr[5] = {0x02, 0x02, 0x11, attrs[a].id, 0x16};
        if (_put(buf, cap, off, attr, sizeof(attr)) != 0 ||
            _put_u8(buf, cap, off, attrs[a].rights) != 0) {
            return -1;
        }
    }
    if (_put_u8(buf, cap, off, 0x01) != 0 || _put_u8(buf, cap, off, n_methods) != 0) return -1;
    for (uint8_t m = 0; m < n_methods; m++) {
        uint8_t meth[5] = {0x02, 0x02, 0x11, methods[m], 0x03};
        if (_put(buf, cap, off, meth, sizeof(meth)) != 0 || _put_u8(buf, cap, off, 1) != 0) {
            return -1;
        }
    }
    return 0;
}

int dcu_698_appconn_object_list(uint8_t *buf, size_t cap, size_t *len) {
    if (!buf || !len) return -1;
    size_t off = 0;
    if (_put_u8(buf, cap, &off, 0x01) != 0) return -1;
    if (DCU_698_ACL_OBJECTS < 0x80) {
        if (_put_u8(buf, cap, &off, (uint8_t)DCU_698_ACL_OBJECTS) != 0) return -1;
    } else {
        uint8_t len_bytes[sizeof(size_t)];
        uint8_t n = 0;
        size_t v = DCU_698_ACL_OBJECTS;
        while (v > 0) {
            len_bytes[sizeof(size_t) - 1 - n] = (uint8_t)v;
            v >>= 8;
            n++;
        }
        if (_put_u8(buf, cap, &off, (uint8_t)(0x80 | n)) != 0) return -1;
        if (_put(buf, cap, &off, len_bytes + sizeof(size_t) - n, n) != 0) return -1;
    }
    for (size_t i = 0; i < DCU_698_ACL_OBJECTS; i++) {
        const acl_object_t *obj = dcu_698_acl_object_at(i);
        if (!obj || _put_object(buf, cap, &off, obj->oi, obj->attrs, obj->n_attrs, obj->methods,
                                obj->n_methods) != 0) {
            return -1;
        }
    }
    *len = off;
    return 0;
}
int dcu_698_appconn_resolve(void *ctx, uint32_t oad, uint8_t *buf, size_t cap, size_t *len) {
    (void)ctx;
    if (oad != 0x44000200u) return -1;
    return dcu_698_appconn_object_list(buf, cap, len);
}
