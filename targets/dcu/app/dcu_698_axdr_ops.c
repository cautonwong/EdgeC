/**
 * @file dcu_698_axdr_ops.c
 * @brief DCU 698 ACTION dispatch, task/scheme encoders and attribute readers
 *        (split from dcu_698_axdr.c).
 */
#include "dcu_698_axdr.h"

#include "dcu_698_freeze_cfg.h"
#include "dcu_698_axdr_internal.h"

#include <string.h>
#include <time.h>
#include <uv.h>

#include "dcu_comm_info.h"
#include "dcu_698_comm.h"
#include "dcu_698_appconn.h"
#include "dcu_698_devmgr.h"
#include "dcu_698_object_internal.h"
#include "dcu_698_param.h"
#include "dcu_698_stat.h"
#include "dcu_698_var.h"
#include "dcu_driver_adapter.h"
#include "dcu_router.h"
#include "dcu_scheme_store.h"
#include "dlt698_codec.h"
#include "edge_log.h"
#include "edge_slave_plane.h"

static int _accept_discovery_action(uint32_t omd, const uint8_t *axdr, size_t axdr_len) {
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);

    if (method == 127) {
        if (!axdr || axdr_len == 0 || axdr_len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        dlt698_data_t d;
        memset(&d, 0, sizeof(d));
        dlt698_data_t pool[64] = {0};
        uint16_t off = 0;
        if (dlt698_decode_data(axdr, (uint16_t)axdr_len, &off, &d, pool, 64) != 0)
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        /* 表 A.7：搜表时长∷=long-unsigned（分钟），0 = 不限时。 */
        if (d.tag != DLT698_TAG_LONG_UNSIGNED) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        if (!_time_tag_absent(axdr, off, axdr_len)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        uint32_t duration_min = d.val.u16;
        return dcu_698_call(omd, &duration_min, NULL);
    }

    if (method == 128 || method == 129) {
        if (!axdr || axdr_len == 0 || axdr[0] != DLT698_TAG_NULL ||
            !_time_tag_absent(axdr, 1, axdr_len))
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_call(omd, NULL, NULL);
    }

    return EDGE_SLAVE_SRC_UNDEFINED;
}

int dcu_698_axdr_read_stat(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                           size_t *len) {
    (void)obj;
    return dcu_698_stat_encode_axdr(oad, buf, cap, len);
}

int dcu_698_axdr_action_stat(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                             size_t len) {
    (void)obj;
    dcu_stat_op_t op;
    int rc = dcu_698_stat_decode_op((uint16_t)(omd >> 16), (uint8_t)((omd >> 8) & 0xFF), axdr, len,
                                    &op);
    return rc == 0 ? dcu_698_call(omd, &op, NULL) : rc;
}

int dcu_698_axdr_read_devmgr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                             size_t *len) {
    (void)obj;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    /* A5 子设备列表无来源 -> DAR 5；A1/A7..A10 类定义但无来源 -> DAR 5。 */
    if (attr_id == 5 || attr_id < 2 || attr_id > 6) {
        return dcu_698_class_defines_attr(IC_DEVICE_MGMT, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                   : EDGE_SLAVE_SRC_UNDEFINED;
    }
    return dcu_698_devmgr_encode_attr(attr_id, buf, cap, len) == 0 ? 0 : EDGE_SLAVE_SRC_TEMPORARY;
}

int dcu_698_axdr_action_devmgr(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                               size_t len) {
    (void)obj;
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);
    if (method != 1 && method != 4 &&
        (!axdr || len == 0 || axdr[0] != DLT698_TAG_NULL || !_time_tag_absent(axdr, 1, len))) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    return dcu_698_call(omd, NULL, NULL);
}

int dcu_698_axdr_read_comm(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                           size_t *len) {
    if (oad == 0x45100500u) return dcu_comm_info_encode_axdr(oad, buf, cap, len);
    return dcu_698_comm_encode_attr(obj->oi, (uint8_t)((oad >> 8) & 0xFF), buf, cap, len);
}

int dcu_698_axdr_write_comm(const dcu_698_object_t *obj, uint32_t oad, const uint8_t *axdr,
                            size_t len) {
    if (oad == 0x45100500u) return EDGE_SLAVE_SRC_DENIED;
    return dcu_698_comm_decode_set(obj->oi, (uint8_t)((oad >> 8) & 0xFF), axdr, len);
}

/* A.9 的 OI 8000：参数解码后走对象表方法掩码与处理器。 */
int dcu_698_axdr_action_8000(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                             size_t len) {
    (void)obj;
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);
    dcu_action_param_t param = {0};
    int rc = dcu_698_decode_action_param(method, axdr, len, &param);
    if (rc != 0) return rc;
    return dcu_698_call(omd, &param, NULL);
}
int dcu_698_axdr_action_archive(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                                size_t len) {
    (void)obj;
    return dcu_698_accept_archive_action(omd, axdr, len);
}
int dcu_698_axdr_action_discovery(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                                  size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    return rc != 0 ? rc : _accept_discovery_action(omd, axdr, len);
}
int dcu_698_axdr_action_task(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                             size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    if (rc != 0) return rc;
    dcu_poller_t *poller = (dcu_poller_t *)checked->instance;
    if (!poller) return EDGE_SLAVE_SRC_TEMPORARY;
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);
    if (method == 1) {
        if (!axdr || axdr[0] != DLT698_TAG_NULL || !_time_tag_absent(axdr, 1, len))
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_call(omd, NULL, NULL);
    }
    rc = dcu_698_decode_task_op(method, axdr, len, &poller->task_op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, &poller->task_op, NULL);
}
int dcu_698_axdr_action_scheme(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                               size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    if (rc != 0) return rc;
    dcu_poller_t *poller = (dcu_poller_t *)checked->instance;
    if (!poller) return EDGE_SLAVE_SRC_TEMPORARY;
    rc = dcu_698_decode_scheme_op((uint8_t)((omd >> 8) & 0xFF), axdr, len, &poller->scheme_op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, &poller->scheme_op, NULL);
}
int dcu_698_axdr_action_event_scheme(const dcu_698_object_t *obj, uint32_t omd,
                                     const uint8_t *axdr, size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    if (rc != 0) return rc;
    dcu_event_scheme_op_t *op = dcu_scheme_store_event_op();
    rc = dcu_698_decode_event_scheme_op((uint8_t)((omd >> 8) & 0xFF), axdr, len, op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, op, NULL);
}
int dcu_698_axdr_action_transparent_scheme(const dcu_698_object_t *obj, uint32_t omd,
                                           const uint8_t *axdr, size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    if (rc != 0) return rc;
    dcu_transparent_op_t *op = dcu_scheme_store_transparent_op();
    rc = dcu_698_decode_transparent_op((uint8_t)((omd >> 8) & 0xFF), axdr, len, op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, op, NULL);
}
int dcu_698_axdr_action_report_scheme(const dcu_698_object_t *obj, uint32_t omd,
                                      const uint8_t *axdr, size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    if (rc != 0) return rc;
    dcu_report_op_t *op = dcu_scheme_store_report_op();
    rc = dcu_698_decode_report_op((uint8_t)((omd >> 8) & 0xFF), axdr, len, op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, op, NULL);
}
int dcu_698_axdr_action_rule(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                             size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    if (rc != 0) return rc;
    dcu_rule_op_t *op = dcu_698_rules_op();
    rc = dcu_698_decode_rule_op((uint8_t)((omd >> 8) & 0xFF), axdr, len, op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, op, NULL);
}
int dcu_698_axdr_action_freeze(const dcu_698_object_t *obj, uint32_t omd, const uint8_t *axdr,
                               size_t len) {
    (void)obj;
    const dcu_698_object_t *checked = NULL;
    int rc = dcu_698_check_call(omd, &checked);
    if (rc != 0) return rc;
    static dcu_freeze_op_t op;
    rc = dcu_698_freeze_decode_op((uint8_t)((omd >> 8) & 0xFF), axdr, len, &op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, &op, NULL);
}
/* 带长度的原始 ACTION 入口：对象表是唯一分派源，没有 OI if 链。 */
int dcu_698_accept_action_axdr(uint32_t omd, const uint8_t *axdr, size_t axdr_len) {
    uint16_t oi = (uint16_t)(omd >> 16);
    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (!obj) obj = dcu_698_registry_row(oi);
    if (!obj) return EDGE_SLAVE_SRC_NOT_FOUND;
    /* 8000 的 A.9 解码自带方法范围语义（未知方法回 DAR 6），不能先过掩码门。 */
    if (oi != OI_REMOTE_CONTROL) {
        const dcu_698_object_t *checked = NULL;
        int rc = dcu_698_check_call(omd, &checked);
        if (rc != 0) return rc;
        if (checked && checked->action_axdr) {
            return checked->action_axdr(checked, omd, axdr, axdr_len);
        }
        return dcu_698_call(omd, axdr, NULL);
    }
    if (obj->action_axdr) return obj->action_axdr(obj, omd, axdr, axdr_len);
    return dcu_698_call(omd, axdr, NULL);
}
static int _put_ti(uint8_t *buf, size_t cap, size_t *off, uint8_t unit, uint16_t value) {
    if (*off + 4 > cap) return -1;
    buf[(*off)++] = DLT698_TAG_TI;
    buf[(*off)++] = unit;
    buf[(*off)++] = (uint8_t)(value >> 8);
    buf[(*off)++] = (uint8_t)value;
    return 0;
}

static int _put_empty_time(uint8_t *buf, size_t cap, size_t *off) {
    return dcu_698_put_invalid_date_time_s(buf, cap, off);
}

/* 6013 A2：12 字段结构，与解码顺序一一对应。 */
static int _encode_task_unit(uint8_t *buf, size_t cap, size_t *off, const dcu_task_unit_t *t) {
    if (_put_tagged_u8(buf, cap, off, DLT698_TAG_STRUCTURE, 12) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_UNSIGNED, (uint8_t)t->task_id) != 0 ||
        _put_ti(buf, cap, off, t->interval_unit, t->interval_value) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_ENUM, t->scheme_type) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_UNSIGNED, (uint8_t)t->scheme_id) != 0 ||
        _put_empty_time(buf, cap, off) != 0 || _put_empty_time(buf, cap, off) != 0 ||
        _put_ti(buf, cap, off, 0, 0) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_UNSIGNED, 0) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_ENUM, t->status) != 0 ||
        _put_tagged_u16(buf, cap, off, DLT698_TAG_LONG_UNSIGNED, 0) != 0 ||
        _put_tagged_u16(buf, cap, off, DLT698_TAG_LONG_UNSIGNED, 0) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_STRUCTURE, 2) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_ENUM, t->period_type) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_ARRAY, 0) != 0) {
        return -1;
    }
    return 0;
}

static uint16_t _live_task_count(const dcu_poller_t *poller) {
    uint16_t n = 0;
    for (int i = 0; i < poller->task_count; i++) {
        if (poller->tasks[i].status != DCU_TASK_STATUS_FREE) n++;
    }
    return n;
}

static const dcu_task_unit_t *_next_task(const dcu_poller_t *poller, uint32_t after,
                                         bool have_after) {
    const dcu_task_unit_t *best = NULL;
    for (int i = 0; i < poller->task_count; i++) {
        const dcu_task_unit_t *t = &poller->tasks[i];
        if (t->status == DCU_TASK_STATUS_FREE) continue;
        if (have_after && t->task_id <= after) continue;
        if (!best || t->task_id < best->task_id) best = t;
    }
    return best;
}

int dcu_698_task_encode_axdr(const dcu_poller_t *poller, uint32_t oad, uint8_t *buf, size_t cap,
                             size_t *len) {
    if (!poller || !buf || !len) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    uint16_t oi = (uint16_t)(oad >> 16);
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    uint8_t elem = (uint8_t)(oad & 0xFF);
    size_t off = 0;

    if (oi == OI_TASK_SCHEDULER) {
        if (attr_id != 2) {
            return dcu_698_class_defines_attr(IC_ACQUISITION, attr_id)
                       ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                       : EDGE_SLAVE_SRC_UNDEFINED;
        }
        uint16_t count = _live_task_count(poller);
        if (count > 255) return EDGE_SLAVE_SRC_TEMPORARY;
        if (_put_tagged_u8(buf, cap, &off, DLT698_TAG_ARRAY, (uint8_t)count) != 0)
            return EDGE_SLAVE_SRC_TEMPORARY;
        uint32_t after = 0;
        bool have_after = false;
        for (uint16_t i = 0; i < count; i++) {
            const dcu_task_unit_t *t = _next_task(poller, after, have_after);
            if (!t) return EDGE_SLAVE_SRC_TEMPORARY;
            if (_encode_task_unit(buf, cap, &off, t) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
            after = t->task_id;
            have_after = true;
        }
    } else if (oi == OI_TASK_UNIT) {
        if (attr_id != 2) {
            return dcu_698_class_defines_attr(IC_PARAM, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                 : EDGE_SLAVE_SRC_UNDEFINED;
        }
        /* 元素索引是 task_id：0 表示最小现有 ID，绝不按数组位置寻址。 */
        const dcu_task_unit_t *t =
            elem ? dcu_poller_task_find(poller, elem) : _next_task(poller, 0, false);
        if (!t) return EDGE_SLAVE_SRC_NOT_FOUND;
        if (_encode_task_unit(buf, cap, &off, t) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
    } else {
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }

    *len = off;
    return 0;
}

/* CSD 元素固定编成 `5B 00 OAD`；tag 反查不到 OAD 是脏库，不编非标准值。 */
static int _put_csd_list(uint8_t *buf, size_t cap, size_t *off, const dcu_scheme_t *s) {
    const uint16_t n = s->data.normal.csd_count;
    if (n == 0 || n > MAX_SCHEME_OADS) return -2;
    if (_put_tagged_u8(buf, cap, off, DLT698_TAG_ARRAY, (uint8_t)n) != 0) return -1;
    for (uint16_t i = 0; i < n; i++) {
        uint32_t oad = dcu_driver_adapter_oad_to_proto("DLT698", s->data.normal.csd_list[i]);
        if (oad == 0) return -2;
        if (*off + 6 > cap) return -1;
        buf[(*off)++] = DCU_698_TAG_CSD;
        buf[(*off)++] = 0;
        buf[(*off)++] = (uint8_t)(oad >> 24);
        buf[(*off)++] = (uint8_t)(oad >> 16);
        buf[(*off)++] = (uint8_t)(oad >> 8);
        buf[(*off)++] = (uint8_t)oad;
    }
    return 0;
}

static int _encode_scheme_unit(uint8_t *buf, size_t cap, size_t *off,
                               const dcu_scheme_t *s) {
    if (s->type != SCHEME_TYPE_NORMAL || s->data.normal.capture_mode != 0 ||
        s->data.normal.storage_depth != 0 || s->data.normal.storage_time != 0 ||
        s->data.normal.ms_type != 1) {
        return -2;
    }
    if (_put_tagged_u8(buf, cap, off, DLT698_TAG_STRUCTURE, 6) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_UNSIGNED, (uint8_t)s->scheme_id) != 0 ||
        _put_tagged_u16(buf, cap, off, DLT698_TAG_LONG_UNSIGNED, s->data.normal.storage_depth) !=
            0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_STRUCTURE, 2) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_UNSIGNED, s->data.normal.capture_mode) != 0 ||
        _put_raw_u8(buf, cap, off, DLT698_TAG_NULL) != 0) {
        return -1;
    }
    int rc = _put_csd_list(buf, cap, off, s);
    if (rc != 0) return rc;
    if (_put_raw_u8(buf, cap, off, DCU_698_TAG_MS) != 0 ||
        _put_raw_u8(buf, cap, off, 1) != 0 ||
        _put_tagged_u8(buf, cap, off, DLT698_TAG_ENUM, s->data.normal.storage_time) != 0) {
        return -1;
    }
    return 0;
}

static uint16_t _live_scheme_count(const dcu_poller_t *poller) {
    return poller->scheme_count;
}

static const dcu_scheme_t *_find_scheme(const dcu_poller_t *poller, uint32_t scheme_id) {
    for (int i = 0; i < poller->scheme_count; i++) {
        if (poller->schemes[i].scheme_id == scheme_id) return &poller->schemes[i];
    }
    return NULL;
}

static const dcu_scheme_t *_next_scheme(const dcu_poller_t *poller, uint32_t after,
                                        bool have_after) {
    const dcu_scheme_t *best = NULL;
    for (int i = 0; i < poller->scheme_count; i++) {
        const dcu_scheme_t *s = &poller->schemes[i];
        if (have_after && s->scheme_id <= after) continue;
        if (!best || s->scheme_id < best->scheme_id) best = s;
    }
    return best;
}

int dcu_698_scheme_encode_axdr(const dcu_poller_t *poller, uint32_t oad, uint8_t *buf, size_t cap,
                               size_t *len) {
    if (!poller || !buf || !len) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    uint16_t oi = (uint16_t)(oad >> 16);
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    uint8_t elem = (uint8_t)(oad & 0xFF);
    size_t off = 0;
    if (oi == OI_NORMAL_SCHEME) {
        if (attr_id != 2) {
            return dcu_698_class_defines_attr(IC_COLLECTION, attr_id)
                       ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                       : EDGE_SLAVE_SRC_UNDEFINED;
        }
        uint16_t count = _live_scheme_count(poller);
        if (count > 255) return EDGE_SLAVE_SRC_TEMPORARY;
        if (_put_tagged_u8(buf, cap, &off, DLT698_TAG_ARRAY, (uint8_t)count) != 0)
            return EDGE_SLAVE_SRC_TEMPORARY;
        uint32_t after = 0;
        bool have_after = false;
        for (uint16_t i = 0; i < count; i++) {
            const dcu_scheme_t *s = _next_scheme(poller, after, have_after);
            if (!s) return EDGE_SLAVE_SRC_TEMPORARY;
            if (_encode_scheme_unit(buf, cap, &off, s) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
            after = s->scheme_id;
            have_after = true;
        }
    } else if (oi == OI_NORMAL_SCHEME_UNIT) {
        if (attr_id != 2) {
            return dcu_698_class_defines_attr(IC_PARAM, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                 : EDGE_SLAVE_SRC_UNDEFINED;
        }
        /* 元素索引是方案编号：0 表示最小现有 ID，绝不按数组位置寻址。 */
        const dcu_scheme_t *s = elem ? _find_scheme(poller, elem)
                                     : _next_scheme(poller, 0, false);
        if (!s) return EDGE_SLAVE_SRC_NOT_FOUND;
        if (_encode_scheme_unit(buf, cap, &off, s) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
    } else {
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    *len = off;
    return 0;
}

/* ---- GET 结构属性处理器：全部由声明式注册表按 OI 绑定 ---- */
int dcu_698_axdr_read_param(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                            size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_param_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_variable(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                               size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_var_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_archive(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                              size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_archive_encode_axdr(dcu_698_internal_inventory(), oad, buf, cap, len);
}
int dcu_698_axdr_read_task(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                           size_t *len) {
    (void)obj;
    const dcu_698_object_t *sched = dcu_698_find(OI_TASK_SCHEDULER);
    dcu_poller_t *poller = sched ? (dcu_poller_t *)sched->instance : NULL;
    if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
    return dcu_698_task_encode_axdr(poller, oad, buf, cap, len);
}
int dcu_698_axdr_read_scheme(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                             size_t *len) {
    (void)obj;
    const dcu_698_object_t *scheme = dcu_698_find(OI_NORMAL_SCHEME);
    dcu_poller_t *poller = scheme ? (dcu_poller_t *)scheme->instance : NULL;
    if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
    return dcu_698_scheme_encode_axdr(poller, oad, buf, cap, len);
}
int dcu_698_axdr_read_event_scheme(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                   size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_event_scheme_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_transparent_scheme(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                         size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_transparent_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_transparent_result(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                         size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_transparent_result_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_report_scheme(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                    size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_report_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_rule(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                           size_t *len) {
    (void)obj;
    return dcu_698_rule_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_task_monitor(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                   size_t cap, size_t *len) {
    (void)obj;
    return dcu_698_task_monitor_encode_axdr(oad, buf, cap, len);
}
int dcu_698_axdr_read_acq_status(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                 size_t cap, size_t *len) {
    (void)buf;
    (void)cap;
    (void)len;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id == 2) return EDGE_SLAVE_SRC_TEMPORARY;
    return dcu_698_class_defines_attr(obj->class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                              : EDGE_SLAVE_SRC_UNDEFINED;
}
int dcu_698_axdr_read_freeze_attr3(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                   size_t cap, size_t *len) {
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id != 3) {
        return dcu_698_class_defines_attr(IC_RECORD, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                              : EDGE_SLAVE_SRC_UNDEFINED;
    }
    const dcu_freeze_cfg_t *cfg = dcu_698_freeze_cfg_get(obj->oi);
    if (!cfg) return EDGE_SLAVE_SRC_TEMPORARY;
    if (dcu_freeze_cfg_encode(cfg, buf, cap, len) != 0) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    return 0;
}
/* 类定义可广告、产品无来源的 OI：掩码命中回 DAR 2，否则按类/实例定义回 5/4。 */
int dcu_698_axdr_read_unavailable(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                  size_t cap, size_t *len) {
    (void)buf;
    (void)cap;
    (void)len;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (dcu_mask_test(obj->attr_mask, attr_id)) return EDGE_SLAVE_SRC_TEMPORARY;
    return dcu_698_oi_defines_attr(obj->oi, obj->class_id, attr_id)
               ? EDGE_SLAVE_SRC_CLASS_MISMATCH
               : EDGE_SLAVE_SRC_UNDEFINED;
}
/* 8000/8001/8100..8103 的特定 DAR 语义（A.9 属性存在但无继电器输出通道）。
 * 每个 OI 家族一个处理器，分派本身只有注册表一个来源。 */
static int _advertised_attr_rc(uint8_t class_id, uint8_t attr_id) {
    return dcu_698_class_defines_attr(class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                         : EDGE_SLAVE_SRC_UNDEFINED;
}
int dcu_698_axdr_read_8000(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                           size_t *len) {
    (void)obj;
    (void)buf;
    (void)cap;
    (void)len;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id == 2 || attr_id == 4 || attr_id == 5) return EDGE_SLAVE_SRC_TEMPORARY;
    return _advertised_attr_rc(IC_CONTROL, attr_id);
}
int dcu_698_axdr_read_8001(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                           size_t *len) {
    (void)obj;
    (void)buf;
    (void)cap;
    (void)len;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id >= 2 && attr_id <= 5) return EDGE_SLAVE_SRC_TEMPORARY;
    return _advertised_attr_rc(IC_PARAM, attr_id);
}
int dcu_698_axdr_read_81_param(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                               size_t *len) {
    (void)obj;
    (void)buf;
    (void)cap;
    (void)len;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id == 2) return EDGE_SLAVE_SRC_TEMPORARY;
    return _advertised_attr_rc(IC_PARAM, attr_id);
}
int dcu_698_axdr_read_81_control(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                 size_t cap, size_t *len) {
    (void)obj;
    (void)buf;
    (void)cap;
    (void)len;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id == 2) return EDGE_SLAVE_SRC_TEMPORARY;
    return _advertised_attr_rc(IC_CONTROL, attr_id);
}
int dcu_698_axdr_read_acq_start(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                size_t cap, size_t *len) {
    (void)obj;
    (void)oad;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id != 2) return _advertised_attr_rc(IC_PARAM, attr_id);
    const dcu_698_object_t *task_obj = dcu_698_find(OI_TASK_SCHEDULER);
    dcu_poller_t *poller = task_obj ? (dcu_poller_t *)task_obj->instance : NULL;
    if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
    uint64_t epoch = dcu_poller_last_task_start_epoch(poller);
    if (epoch == 0) return EDGE_SLAVE_SRC_TEMPORARY;
    size_t off = 0;
    if (dcu_698_put_date_time_s(epoch, buf, cap, &off) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
    *len = off;
    return 0;
}
int dcu_698_axdr_read_acq_success(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                  size_t cap, size_t *len) {
    (void)obj;
    (void)oad;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id != 2) return _advertised_attr_rc(IC_PARAM, attr_id);
    const dcu_698_object_t *task_obj = dcu_698_find(OI_TASK_SCHEDULER);
    dcu_poller_t *poller = task_obj ? (dcu_poller_t *)task_obj->instance : NULL;
    if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
    uint64_t epoch = dcu_poller_last_success_epoch(poller);
    if (epoch == 0) return EDGE_SLAVE_SRC_TEMPORARY;
    size_t off = 0;
    if (dcu_698_put_date_time_s(epoch, buf, cap, &off) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
    *len = off;
    return 0;
}
int dcu_698_axdr_read_acq_store(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                size_t cap, size_t *len) {
    (void)obj;
    (void)oad;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id != 2) return _advertised_attr_rc(IC_PARAM, attr_id);
    const dcu_698_object_t *task_obj = dcu_698_find(OI_TASK_SCHEDULER);
    dcu_poller_t *poller = task_obj ? (dcu_poller_t *)task_obj->instance : NULL;
    if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
    uint64_t epoch = dcu_poller_last_store_epoch(poller);
    if (epoch == 0) return EDGE_SLAVE_SRC_TEMPORARY;
    size_t off = 0;
    if (dcu_698_put_date_time_s(epoch, buf, cap, &off) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
    *len = off;
    return 0;
}
/* GET 分派：对象表（声明式注册表生成的 function pointer）是唯一来源。 */
/* GET 分派：对象表（声明式注册表生成的 function pointer）是唯一来源。 */
int dcu_north_resolve_axdr(void* ctx, uint32_t oad, uint8_t* buf, size_t cap, size_t* len) {
    (void)ctx;
    if (!buf || !len) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    /* Class 20 属性 2：对象列表是 ACL 的唯一来源（ADR-0015）。 */
    if (oad == 0x44000200u) {
        return dcu_698_appconn_object_list(buf, cap, len) == 0 ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    uint16_t oi = (uint16_t)(oad >> 16);
    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (!obj) obj = dcu_698_registry_row(oi);
    if (!obj) return EDGE_SLAVE_SRC_NOT_FOUND;
    if (obj->read_axdr) return obj->read_axdr(obj, oad, buf, cap, len);
    return dcu_698_axdr_read_unavailable(obj, oad, buf, cap, len);
}
