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

/* 表49 的 date_time_s 不带时区，主站要看到设备本地民用时间：经 localtime_r/mktime
 * 展开，进程 TZ 即设备配置的时区。部署时必须配置 TZ，否则主站读到的是 UTC。 */
#define DCU_698_EPOCH_MIN 946684800ULL  /* 2000-01-01T00:00:00Z */
#define DCU_698_EPOCH_MAX 4102444800ULL /* 2100-01-01T00:00:00Z */

int dcu_698_epoch_is_civil(uint64_t epoch_s) {
    return epoch_s >= DCU_698_EPOCH_MIN && epoch_s < DCU_698_EPOCH_MAX;
}

int dcu_698_date_time_s_to_epoch(const uint8_t *data, uint8_t len, uint64_t *out) {
    if (!data || !out) return -1;
    int offset;
    if (len == 11 && data[0] == DLT698_TAG_DATE_TIME) {
        /* 表48：year(2) month day weekday hour minute second millisecond(2) */
        offset = 1;
    } else if (len == 8 && data[0] == DLT698_TAG_DATE_TIME_S) {
        offset = 0;
    } else {
        return -1;
    }
    int year = ((int)data[1] << 8) | data[2];
    int month = data[3], day = data[4];
    int hour = data[5 + offset], minute = data[6 + offset], sec = data[7 + offset];
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || sec > 59) {
        return -1;
    }
    struct tm tm = {0};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = sec;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    if (t == (time_t)-1) return -1;
    uint64_t epoch = (uint64_t)t;
    if (!dcu_698_epoch_is_civil(epoch)) return -1;
    *out = epoch;
    return 0;
}

int dcu_698_put_date_time_s(uint64_t epoch_s, uint8_t *buf, size_t cap, size_t *off) {
    if (!buf || !off || !dcu_698_epoch_is_civil(epoch_s)) return -1;
    if (*off + 8 > cap) return -1;
    time_t t = (time_t)epoch_s;
    struct tm tm;
    if (!localtime_r(&t, &tm)) return -1;
    int year = tm.tm_year + 1900;
    buf[(*off)++] = DLT698_TAG_DATE_TIME_S;
    buf[(*off)++] = (uint8_t)((unsigned)year >> 8);
    buf[(*off)++] = (uint8_t)year;
    buf[(*off)++] = (uint8_t)(tm.tm_mon + 1);
    buf[(*off)++] = (uint8_t)tm.tm_mday;
    buf[(*off)++] = (uint8_t)tm.tm_hour;
    buf[(*off)++] = (uint8_t)tm.tm_min;
    buf[(*off)++] = (uint8_t)tm.tm_sec;
    return 0;
}

int dcu_698_put_invalid_date_time_s(uint8_t *buf, size_t cap, size_t *off) {
    if (!buf || !off) return -1;
    if (*off + 8 > cap) return -1;
    buf[(*off)++] = DLT698_TAG_DATE_TIME_S;
    for (int i = 0; i < 7; i++) buf[(*off)++] = 0xFF;
    return 0;
}

/**
 * @brief 把 `dcu_value_t` 编成完整 A-XDR 值（含类型标签）。
 *
 * 缓冲由调用方给；任何类型放不进 `cap` 都返回 -1，不截断。
 */
static int _take_date_time(axdr_cursor_t *c, uint8_t out[7]) {
    const uint8_t *p = NULL;
    if (!_take(c, 8, &p) || p[0] != DLT698_TAG_DATE_TIME_S) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    memcpy(out, p + 1, 7);
    return 0;
}

static int _decode_task_unit(axdr_cursor_t *c, dcu_task_config_t *u) {
    uint8_t delay_unit = 0;
    uint16_t delay_value = 0;
    int rc = _take_head(c, DLT698_TAG_STRUCTURE, 12);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_UNSIGNED, &u->task_id);
    if (rc == 0) rc = _take_ti(c, &u->interval_unit, &u->interval_value);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_ENUM, &u->scheme_type);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_UNSIGNED, &u->scheme_id);
    if (rc == 0) rc = _take_date_time(c, u->start_time);
    if (rc == 0) rc = _take_date_time(c, u->end_time);
    if (rc == 0) rc = _take_ti(c, &delay_unit, &delay_value);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_UNSIGNED, &u->priority);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_ENUM, &u->status);
    if (rc == 0) rc = _take_u16(c, DLT698_TAG_LONG_UNSIGNED, &u->pre_script);
    if (rc == 0) rc = _take_u16(c, DLT698_TAG_LONG_UNSIGNED, &u->post_script);
    if (rc != 0) return rc;

    /* 时段表：structure{enum type, array<4 字节时段>}。数量解码后用，存储拒绝非空。 */
    uint8_t count = 0;
    rc = _take_head(c, DLT698_TAG_STRUCTURE, 2);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_ENUM, &u->period_type);
    if (rc == 0) rc = _take_array(c, &count);
    if (rc == 0 && !_take(c, (size_t)count * 4u, NULL)) rc = EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (rc != 0) return rc;

    u->delay_unit = delay_unit;
    u->delay_value = delay_value;
    u->period_count = count;

    /* 枚举越界是形状错误（7）；标准允许但产品不支持的取值留给 store 报 2。 */
    if (u->interval_unit > 5 || u->delay_unit > 5) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (u->scheme_type < 1 || u->scheme_type > 5) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (u->status != DCU_TASK_STATUS_NORMAL && u->status != DCU_TASK_STATUS_DISABLED)
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (u->period_type > 3) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    return 0;
}

int dcu_698_decode_task_op(uint8_t method, const uint8_t *buf, size_t len, dcu_task_op_t *out) {
    if (!buf || !out || len == 0 || len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    axdr_cursor_t c = {.p = buf, .len = len, .off = 0};
    memset(out, 0, sizeof(*out));
    out->method = method;

    uint8_t count = 0;
    int rc = 0;
    switch (method) {
        case 127:
            rc = _take_array(&c, &count);
            if (rc != 0) return rc;
            if (count == 0) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            if (count > MAX_TASKS) return EDGE_SLAVE_SRC_TEMPORARY;
            for (uint8_t i = 0; i < count; i++) {
                rc = _decode_task_unit(&c, &out->units[i]);
                if (rc != 0) return rc;
                for (uint8_t j = 0; j < i; j++) {
                    if (out->units[j].task_id == out->units[i].task_id)
                        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
                }
            }
            out->unit_count = count;
            break;
        case 128:
            rc = _take_array(&c, &count);
            if (rc != 0) return rc;
            if (count == 0) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            if (count > MAX_TASKS) return EDGE_SLAVE_SRC_TEMPORARY;
            for (uint8_t i = 0; i < count; i++) {
                rc = _take_u8(&c, DLT698_TAG_UNSIGNED, &out->ids[i]);
                if (rc != 0) return rc;
            }
            out->id_count = count;
            break;
        case 129: {
            const uint8_t *p = NULL;
            if (!_take(&c, 1, &p) || p[0] != DLT698_TAG_NULL) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            break;
        }
        case 130: {
            rc = _take_head(&c, DLT698_TAG_STRUCTURE, 2);
            if (rc == 0) rc = _take_u8(&c, DLT698_TAG_UNSIGNED, &out->units[0].task_id);
            if (rc == 0) rc = _take_u8(&c, DLT698_TAG_ENUM, &out->units[0].status);
            if (rc != 0) return rc;
            if (out->units[0].status != DCU_TASK_STATUS_NORMAL &&
                out->units[0].status != DCU_TASK_STATUS_DISABLED) {
                return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            }
            out->unit_count = 1;
            break;
        }
        default:
            return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    }

    return _time_tag_absent(buf, c.off, c.len) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
}

/* 类型表里有独立标签、但 codec 枚举未列出的构造类型。 */
#define AXDR_TAG_DATE_TIME 25
#define AXDR_TAG_DATE 26
#define AXDR_TAG_TIME 27
#define AXDR_TAG_OI 80
#define AXDR_TAG_TSA 85

static const struct {
    uint8_t tag;
    uint8_t len;
} k_axdr_fixed_len[] = {
    {DLT698_TAG_NULL, 0},
    {DLT698_TAG_BOOLEAN, 1},
    {DLT698_TAG_UNSIGNED, 1},
    {DLT698_TAG_ENUM, 1},
    {DLT698_TAG_INTEGER, 1},
    {DLT698_TAG_LONG, 2},
    {DLT698_TAG_LONG_UNSIGNED, 2},
    {DLT698_TAG_DOUBLE_LONG, 4},
    {DLT698_TAG_DOUBLE_LONG_UNSIGNED, 4},
    {DLT698_TAG_FLOAT32, 4},
    {DLT698_TAG_LONG64, 8},
    {DLT698_TAG_LONG64_UNSIGNED, 8},
    {DLT698_TAG_FLOAT64, 8},
    {AXDR_TAG_DATE_TIME, 8},
    {DLT698_TAG_DATE_TIME_S, 7},
    {AXDR_TAG_DATE, 5},
    {AXDR_TAG_TIME, 3},
    {AXDR_TAG_OI, 2},
    {DLT698_TAG_OAD, 4},
    {DLT698_TAG_TI, 3},
};

static int _skip_value(axdr_cursor_t *c, int depth) {
    if (depth > 8) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    const uint8_t *p = NULL;
    if (!_take(c, 1, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    uint8_t tag = p[0];
    for (size_t i = 0; i < sizeof(k_axdr_fixed_len) / sizeof(k_axdr_fixed_len[0]); i++) {
        if (k_axdr_fixed_len[i].tag == tag)
            return _take(c, k_axdr_fixed_len[i].len, NULL) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    if (tag == DLT698_TAG_ARRAY || tag == DLT698_TAG_STRUCTURE) {
        if (!_take(c, 1, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        for (uint8_t i = 0; i < p[0]; i++) {
            int rc = _skip_value(c, depth + 1);
            if (rc != 0) return rc;
        }
        return 0;
    }
    if (tag == AXDR_TAG_TSA || tag == DLT698_TAG_OCTET_STRING || tag == DLT698_TAG_VISIBLE_STRING) {
        if (!_take(c, 1, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return _take(c, p[0], NULL) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    return EDGE_SLAVE_SRC_TYPE_MISMATCH;
}

/* 类型 > 4 在调用方已按 DAR 7 拒绝，这里只处理 0..4。 */
static int _decode_capture_content(axdr_cursor_t *c, uint8_t type) {
    switch (type) {
        case 0:
        case 2: {
            const uint8_t *p = NULL;
            if (!_take(c, 1, &p) || p[0] != DLT698_TAG_NULL)
                return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            return 0;
        }
        case 1:
            return _take_u8(c, DLT698_TAG_UNSIGNED, NULL);
        case 3:
            return _take_ti(c, NULL, NULL);
        case 4: {
            int rc = _take_head(c, DLT698_TAG_STRUCTURE, 2);
            if (rc == 0) rc = _take_ti(c, NULL, NULL);
            if (rc == 0) rc = _take_u16(c, DLT698_TAG_LONG_UNSIGNED, NULL);
            return rc;
        }
        default:
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
}

/* array CSD：`01 count`，元素 `5B 00 OAD` 或 `5B 01 ROAD(裸 OAD+count+OAD*)`。 */
static int _decode_csd_list(axdr_cursor_t *c, dcu_scheme_cfg_t *u) {
    uint8_t count = 0;
    int rc = _take_array(c, &count);
    if (rc != 0) return rc;
    if (count > MAX_SCHEME_OADS) return EDGE_SLAVE_SRC_TEMPORARY;
    u->csd_count = count;
    for (uint8_t i = 0; i < count; i++) {
        const uint8_t *p = NULL;
        if (!_take(c, 2, &p) || p[0] != DCU_698_TAG_CSD)
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        if (p[1] == 0) {
            if (!_take(c, 4, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            u->csd_oads[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                             ((uint32_t)p[2] << 8) | (uint32_t)p[3];
        } else if (p[1] == 1) {
            /* ROAD 只解析形状；产品没有记录型列选择，store 报 DAR 2。 */
            if (!_take(c, 5, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            u->has_road = true;
            if (!_take(c, (size_t)p[4] * 4u, NULL)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        } else {
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
    }
    return 0;
}

/* MS：`5C choice`。choice 2..7 的 SEQUENCE OF 用裸个数，不重复 array 标签。 */
int dcu_698_axdr_take_ms(axdr_cursor_t *c, uint8_t *ms_choice) {
    const uint8_t *p = NULL;
    if (!_take(c, 2, &p) || p[0] != DCU_698_TAG_MS) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    uint8_t choice = p[1];
    if (choice > 7) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    *ms_choice = choice;
    switch (choice) {
        case 0:
        case 1:
            return 0;
        case 2:
            if (!_take(c, 1, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            return _take(c, p[0], NULL) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
        case 3:
            if (!_take(c, 1, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            for (uint8_t i = 0; i < p[0]; i++) {
                const uint8_t *q = NULL;
                /* TSA 是 octet-string(2..17)，线上只写长度和地址。 */
                if (!_take(c, 1, &q) || q[0] < 2 || q[0] > 17)
                    return EDGE_SLAVE_SRC_TYPE_MISMATCH;
                if (!_take(c, q[0], NULL)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            }
            return 0;
        case 4:
            if (!_take(c, 1, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            return _take(c, (size_t)p[0] * 2u, NULL) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
        default:
            if (!_take(c, 1, &p)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            for (uint8_t i = 0; i < p[0]; i++) {
                int rc = _take_head(c, DLT698_TAG_STRUCTURE, 3);
                if (rc == 0) rc = _take_u8(c, DLT698_TAG_ENUM, NULL);
                if (rc == 0) rc = _skip_value(c, 0);
                if (rc == 0) rc = _skip_value(c, 0);
                if (rc != 0) return rc;
            }
            return 0;
    }
}

/* 6015 单元：structure 6 {编号, 深度, {类型, 内容}, CSD, MS, 时标}。 */
static int _decode_scheme_unit(axdr_cursor_t *c, dcu_scheme_cfg_t *u) {
    uint8_t capture_type = 0;
    int rc = _take_head(c, DLT698_TAG_STRUCTURE, 6);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_UNSIGNED, &u->scheme_id);
    if (rc == 0) rc = _take_u16(c, DLT698_TAG_LONG_UNSIGNED, &u->storage_depth);
    if (rc == 0) rc = _take_head(c, DLT698_TAG_STRUCTURE, 2);
    if (rc == 0) rc = _take_u8(c, DLT698_TAG_UNSIGNED, &capture_type);
    if (rc != 0) return rc;
    if (capture_type > 4) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    rc = _decode_capture_content(c, capture_type);
    if (rc != 0) return rc;
    u->capture_type = capture_type;
    rc = _decode_csd_list(c, u);
    if (rc != 0) return rc;
    rc = dcu_698_axdr_take_ms(c, &u->ms_choice);
    if (rc != 0) return rc;
    rc = _take_u8(c, DLT698_TAG_ENUM, &u->storage_time);
    if (rc != 0) return rc;
    if (u->storage_time > 7) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    return 0;
}

int dcu_698_decode_scheme_op(uint8_t method, const uint8_t *buf, size_t len,
                             dcu_scheme_op_t *out) {
    if (!buf || !out || len == 0 || len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    axdr_cursor_t c = {.p = buf, .len = len, .off = 0};
    memset(out, 0, sizeof(*out));
    out->method = method;
    uint8_t count = 0;
    int rc = 0;
    switch (method) {
        case 127:
            rc = _take_array(&c, &count);
            if (rc != 0) return rc;
            if (count == 0) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            if (count > MAX_SCHEMES) return EDGE_SLAVE_SRC_TEMPORARY;
            for (uint8_t i = 0; i < count; i++) {
                rc = _decode_scheme_unit(&c, &out->units[i]);
                if (rc != 0) return rc;
                for (uint8_t j = 0; j < i; j++) {
                    if (out->units[j].scheme_id == out->units[i].scheme_id)
                        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
                }
            }
            out->unit_count = count;
            break;
        case 128:
            rc = _take_array(&c, &count);
            if (rc != 0) return rc;
            if (count == 0) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            if (count > MAX_SCHEMES) return EDGE_SLAVE_SRC_TEMPORARY;
            for (uint8_t i = 0; i < count; i++) {
                rc = _take_u8(&c, DLT698_TAG_UNSIGNED, &out->ids[i]);
                if (rc != 0) return rc;
            }
            out->id_count = count;
            break;
        case 129: {
            const uint8_t *p = NULL;
            if (!_take(&c, 1, &p) || p[0] != DLT698_TAG_NULL)
                return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            break;
        }
        case 130:
            rc = _take_head(&c, DLT698_TAG_STRUCTURE, 2);
            if (rc == 0) rc = _take_u8(&c, DLT698_TAG_UNSIGNED, &out->units[0].scheme_id);
            if (rc == 0) rc = _decode_csd_list(&c, &out->units[0]);
            if (rc != 0) return rc;
            out->unit_count = 1;
            break;
        default:
            return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    }
    return _time_tag_absent(buf, c.off, c.len) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
}

/* 表 A.9：8000 的告警状态与命令状态都是 8 路继电器，一次操作最多 8 项。 */
#define ACTION_MAX_ITEMS 8

static int _decode_action_item(uint8_t method, const dlt698_data_t *item, dcu_action_param_t *out) {
    uint8_t want = (method == 129) ? 4 : (method == 130) ? 2 : 3;
    if (item->tag != DLT698_TAG_STRUCTURE || item->val.container.count != want ||
        !item->val.container.items) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    const dlt698_data_t *f = item->val.container.items;
    if (f[0].tag != DLT698_TAG_OAD) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    out->relay_oad = f[0].val.u32;

    if (method == 129) {
        if (f[1].tag != DLT698_TAG_UNSIGNED || f[2].tag != DLT698_TAG_LONG_UNSIGNED ||
            f[3].tag != DLT698_TAG_BOOLEAN) {
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
        out->alarm_delay_min = f[1].val.u8;
        out->limit_minutes = f[2].val.u16;
        out->auto_close = f[3].val.u8 != 0;
        return 0;
    }

    if (f[1].tag != DLT698_TAG_ENUM) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    out->command = f[1].val.u8;
    if (method == 131 && f[2].tag != DLT698_TAG_VISIBLE_STRING) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    return 0;
}

int dcu_698_decode_action_param(uint8_t method, const uint8_t *buf, size_t len,
                                dcu_action_param_t *out) {
    if (!buf || !out || len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    uint16_t off = 0;
    dlt698_data_t d;
    memset(&d, 0, sizeof(d));
    dlt698_data_t pool[64] = {0};
    if (dlt698_decode_data(buf, (uint16_t)len, &off, &d, pool, 64) != 0) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    if (!_time_tag_absent(buf, off, len)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    if (method == DCU_ACTION_METHOD_FIRST || method == DCU_ACTION_METHOD_FIRST + 1) {
        return (d.tag == DLT698_TAG_NULL) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    if (method < DCU_ACTION_METHOD_FIRST || method > DCU_ACTION_METHOD_LAST) {
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    if (d.tag != DLT698_TAG_ARRAY || !d.val.container.items || d.val.container.count == 0 ||
        d.val.container.count > ACTION_MAX_ITEMS) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }

    uint8_t count = (uint8_t)d.val.container.count;
    dcu_action_param_t first = {0};
    for (uint8_t i = 0; i < count; i++) {
        dcu_action_param_t item = {0};
        int rc = _decode_action_item(method, &d.val.container.items[i], &item);
        if (rc != 0) return rc;
        if (i == 0) first = item;
    }
    *out = first;
    out->count = count;
    return 0;
}


/* 用 codec 的 A-XDR 解码器取类型与值：标签宽度只有这一处来源。 */
static int _decode_axdr_scalar(const uint8_t *p, size_t len, int64_t *i, double *f,
                               bool *is_float) {
    if (!p || !i || !f || !is_float || len == 0 || len > UINT16_MAX)
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    dlt698_data_t d;
    memset(&d, 0, sizeof(d));
    dlt698_data_t pool[64] = {0};
    uint16_t off = 0;
    if (dlt698_decode_data(p, (uint16_t)len, &off, &d, pool, 64) != 0 || off != len) {
        dlt698_free_data(&d);
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }

    *is_float = false;
    int rc = 0;
    switch (d.tag) {
        case DLT698_TAG_BOOLEAN:
        case DLT698_TAG_UNSIGNED:
        case DLT698_TAG_ENUM:
            *i = d.val.u8;
            break;
        case DLT698_TAG_INTEGER:
            *i = d.val.i8;
            break;
        case DLT698_TAG_LONG:
            *i = d.val.i16;
            break;
        case DLT698_TAG_LONG_UNSIGNED:
            *i = d.val.u16;
            break;
        case DLT698_TAG_DOUBLE_LONG:
            *i = d.val.i32;
            break;
        case DLT698_TAG_DOUBLE_LONG_UNSIGNED:
            *i = d.val.u32;
            break;
        case DLT698_TAG_LONG64:
            *i = d.val.i64;
            break;
        case DLT698_TAG_LONG64_UNSIGNED:
            *i = (int64_t)d.val.u64;
            break;
        case DLT698_TAG_FLOAT32:
            *f = d.val.f32;
            *is_float = true;
            break;
        case DLT698_TAG_FLOAT64:
            *f = d.val.f64;
            *is_float = true;
            break;
        default:
            rc = EDGE_SLAVE_SRC_TYPE_MISMATCH;
            break;
    }
    dlt698_free_data(&d);
    return rc;
}

/* 3000/3005 的 SET 参数（A11 enum / A12 bool）由注册表绑定到本处理器。 */
int dcu_698_axdr_write_event(const dcu_698_object_t *obj, uint32_t oad, const uint8_t *axdr,
                             size_t len) {
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    uint8_t elem_idx = (uint8_t)(oad & 0xFF);
    if (attr_id != 11 && attr_id != 12) return EDGE_SLAVE_SRC_DENIED;
    int64_t i = 0;
    double f = 0.0;
    bool is_float = false;
    int rc = _decode_axdr_scalar(axdr, len, &i, &f, &is_float);
    if (rc != 0) return rc;
    if (attr_id == 11) {
        if (is_float || i < 0 || i > UINT8_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        uint8_t value = (uint8_t)i;
        rc = obj->write(obj, attr_id, elem_idx, &value);
    } else if (attr_id == 12) {
        if (is_float || (i != 0 && i != 1)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        bool value = (i != 0);
        rc = obj->write(obj, attr_id, elem_idx, &value);
    } else {
        return EDGE_SLAVE_SRC_DENIED;
    }
    if (rc == 0) return 0;
    return rc == -2 ? EDGE_SLAVE_SRC_TYPE_MISMATCH : EDGE_SLAVE_SRC_TEMPORARY;
}
int dcu_north_accept_axdr(void *ctx, uint32_t oad, const uint8_t *axdr, size_t len) {
    (void)ctx;
    if (!axdr || len == 0) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    uint16_t oi = (uint16_t)(oad >> 16);
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (!obj) return EDGE_SLAVE_SRC_NOT_FOUND;
    if (dcu_698_param_is_oi(oi)) return dcu_698_param_accept_axdr(oad, axdr, len);
    if (!dcu_mask_test(obj->attr_mask, attr_id))
        return dcu_698_class_defines_attr(obj->class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                  : EDGE_SLAVE_SRC_UNDEFINED;
    if (obj->write_axdr) return obj->write_axdr(obj, oad, axdr, len);
    return EDGE_SLAVE_SRC_DENIED;
}

static int _octets_text(const dlt698_data_t *d, char *out, size_t cap) {
    if (d->tag != DLT698_TAG_OCTET_STRING || !out || cap == 0) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    size_t n = d->val.str.len;
    if (n >= cap) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (n > 0) memcpy(out, d->val.str.ptr, n);
    out[n] = '\0';
    return 0;
}

static int _decode_basic(const dlt698_data_t *d, dcu_archive_unit_t *unit) {
    if (d->tag != DLT698_TAG_STRUCTURE || d->val.container.count != 10 || !d->val.container.items) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    const dlt698_data_t *f = d->val.container.items;
    int rc = _octets_text(&f[0], unit->address, sizeof(unit->address));
    if (rc != 0) return rc;
    if (f[1].tag != DLT698_TAG_ENUM || f[2].tag != DLT698_TAG_ENUM || f[3].tag != DLT698_TAG_OAD ||
        f[5].tag != DLT698_TAG_UNSIGNED || f[6].tag != DLT698_TAG_UNSIGNED ||
        f[7].tag != DLT698_TAG_ENUM || f[8].tag != DLT698_TAG_LONG_UNSIGNED ||
        f[9].tag != DLT698_TAG_LONG_UNSIGNED) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    unit->baud_code = f[1].val.u8;
    unit->protocol_code = f[2].val.u8;
    unit->port = (uint8_t)(f[3].val.u32 & 0xFF);
    rc = _octets_text(&f[4], unit->password, sizeof(unit->password));
    if (rc != 0) return rc;
    unit->tariff_count = f[5].val.u8;
    unit->user_type = f[6].val.u8;
    unit->wiring_mode = f[7].val.u8;
    unit->rated_voltage = f[8].val.u16;
    unit->rated_current = f[9].val.u16;
    return 0;
}

static int _decode_extended(const dlt698_data_t *d, dcu_archive_unit_t *unit) {
    if (d->tag != DLT698_TAG_STRUCTURE || d->val.container.count != 4 || !d->val.container.items) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    const dlt698_data_t *f = d->val.container.items;
    if (f[2].tag != DLT698_TAG_LONG_UNSIGNED || f[3].tag != DLT698_TAG_LONG_UNSIGNED) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    int rc = _octets_text(&f[0], unit->collector_addr, sizeof(unit->collector_addr));
    if (rc != 0) return rc;
    rc = _octets_text(&f[1], unit->asset_no, sizeof(unit->asset_no));
    if (rc != 0) return rc;
    unit->pt_ratio = f[2].val.u16;
    unit->ct_ratio = f[3].val.u16;
    return 0;
}

static int _decode_annex(const dlt698_data_t *d, bool *has_annex) {
    if (d->tag != DLT698_TAG_ARRAY) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    *has_annex = d->val.container.count > 0;
    return 0;
}

/* 6001 A2：structure{配置序号, Basic, Extended, Annex}。 */
static int _decode_unit(const dlt698_data_t *d, dcu_archive_unit_t *unit, bool *has_annex) {
    if (d->tag != DLT698_TAG_STRUCTURE || d->val.container.count != 4 || !d->val.container.items) {
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    const dlt698_data_t *f = d->val.container.items;
    if (f[0].tag != DLT698_TAG_LONG_UNSIGNED) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    unit->config_seq = f[0].val.u16;
    int rc = _decode_basic(&f[1], unit);
    if (rc != 0) return rc;
    rc = _decode_extended(&f[2], unit);
    if (rc != 0) return rc;
    return _decode_annex(&f[3], has_annex);
}

int dcu_698_accept_archive_action(uint32_t omd, const uint8_t *axdr, size_t axdr_len) {
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);
    dcu_archive_op_t op;
    int rc = dcu_698_decode_archive_op(method, axdr, axdr_len, &op);
    if (rc != 0) {
        LOG_WARN(LOG_CAT_NB, "DCU north ACTION OI=6000 method=%u：参数解码失败 rc=%d", method, rc);
        return rc;
    }
    return dcu_698_call(omd, &op, NULL);
}

int dcu_698_decode_archive_op(uint8_t method, const uint8_t *buf, size_t len,
                              dcu_archive_op_t *out) {
    if (!buf || !out || len == 0 || len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    uint16_t off = 0;
    dlt698_data_t d;
    memset(&d, 0, sizeof(d));
    dlt698_data_t pool[64] = {0};
    if (dlt698_decode_data(buf, (uint16_t)len, &off, &d, pool, 64) != 0) {
        dlt698_free_data(&d);
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
    if (!_time_tag_absent(buf, off, len)) {
        dlt698_free_data(&d);
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }

    memset(out, 0, sizeof(*out));
    out->method = method;
    int rc = EDGE_SLAVE_SRC_TYPE_MISMATCH;

    switch (method) {
        case 127:
            if (d.tag == DLT698_TAG_STRUCTURE) {
                rc = _decode_unit(&d, &out->units[0], &out->has_annex);
                if (rc == 0) out->unit_count = 1;
            }
            break;
        case 128:
            if (d.tag == DLT698_TAG_ARRAY && d.val.container.count > 0 &&
                d.val.container.count <= DCU_ARCHIVE_BATCH_MAX && d.val.container.items) {
                rc = 0;
                for (uint16_t i = 0; i < d.val.container.count; i++) {
                    bool annex = false;
                    rc = _decode_unit(&d.val.container.items[i], &out->units[i], &annex);
                    if (rc != 0) break;
                    out->has_annex = out->has_annex || annex;
                }
                if (rc == 0) out->unit_count = d.val.container.count;
            }
            break;
        case 129: {
            /* 参数 structure{配置序号, 基本信息}。 */
            if (d.tag == DLT698_TAG_STRUCTURE && d.val.container.count == 2 &&
                d.val.container.items && d.val.container.items[0].tag == DLT698_TAG_LONG_UNSIGNED) {
                out->config_seq = d.val.container.items[0].val.u16;
                rc = _decode_basic(&d.val.container.items[1], &out->units[0]);
                if (rc == 0) out->unit_count = 1;
            }
            break;
        }
        case 130: {
            /* 参数 structure{配置序号, 扩展信息, 附属信息}。 */
            if (d.tag == DLT698_TAG_STRUCTURE && d.val.container.count == 3 &&
                d.val.container.items && d.val.container.items[0].tag == DLT698_TAG_LONG_UNSIGNED) {
                out->config_seq = d.val.container.items[0].val.u16;
                rc = _decode_extended(&d.val.container.items[1], &out->units[0]);
                if (rc == 0) rc = _decode_annex(&d.val.container.items[2], &out->has_annex);
                if (rc == 0) out->unit_count = 1;
            }
            break;
        }
        case 131:
            if (d.tag == DLT698_TAG_LONG_UNSIGNED) {
                out->config_seq = d.val.u16;
                rc = 0;
            }
            break;
        case 132:
            rc = _decode_basic(&d, &out->units[0]);
            if (rc == 0) out->unit_count = 1;
            break;
        case 133: {
            /* 参数 structure{通信地址, 端口号}。 */
            if (d.tag == DLT698_TAG_STRUCTURE && d.val.container.count == 2 &&
                d.val.container.items && d.val.container.items[1].tag == DLT698_TAG_OAD) {
                rc = _octets_text(&d.val.container.items[0], out->units[0].address,
                                  sizeof(out->units[0].address));
                out->units[0].port = (uint8_t)(d.val.container.items[1].val.u32 & 0xFF);
                if (rc == 0) out->unit_count = 1;
            }
            break;
        }
        case 134:
            if (d.tag == DLT698_TAG_NULL) rc = 0;
            break;
        default:
            rc = EDGE_SLAVE_SRC_CLASS_MISMATCH;
            break;
    }

    dlt698_free_data(&d);
    return rc;
}

