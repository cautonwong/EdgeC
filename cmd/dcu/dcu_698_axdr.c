#include "dcu_698_axdr.h"

#include "dcu_698_freeze_cfg.h"
#include "dcu_698_axdr_internal.h"

#include <string.h>
#include <time.h>
#include <uv.h>

#include "dcu_comm_info.h"
#include "dcu_698_comm.h"
#include "dcu_698_file.h"
#include "dcu_698_appconn.h"
#include "dcu_698_devmgr.h"
#include "dcu_698_group.h"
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

/**
 * @brief 把 `dcu_value_t` 编成完整 A-XDR 值（含类型标签）。
 *
 * 缓冲由调用方给；任何类型放不进 `cap` 都返回 -1，不截断。
 */
static int _encode_axdr_value(const dcu_value_t *v, uint8_t *buf, size_t cap, size_t *len) {
    if (!v || !buf || !len) return -1;

    switch (v->type_tag) {
        case DCU_698_TAG_DOUBLE_LONG_UNSIGNED: {
            if (cap < 5) return -1;
            uint32_t x = (uint32_t)v->raw;
            buf[0] = DCU_698_TAG_DOUBLE_LONG_UNSIGNED;
            buf[1] = (uint8_t)(x >> 24);
            buf[2] = (uint8_t)(x >> 16);
            buf[3] = (uint8_t)(x >> 8);
            buf[4] = (uint8_t)x;
            *len = 5;
            return 0;
        }
        case DCU_698_TAG_LONG64_UNSIGNED: {
            if (cap < 9) return -1;
            uint64_t x = (uint64_t)v->raw;
            buf[0] = DCU_698_TAG_LONG64_UNSIGNED;
            for (int i = 1; i < 9; i++) buf[i] = (uint8_t)(x >> (8 * (8 - i)));
            *len = 9;
            return 0;
        }
        case DCU_698_TAG_LONG: {
            if (cap < 3) return -1;
            uint16_t x = (uint16_t)(int16_t)v->raw;
            buf[0] = DCU_698_TAG_LONG;
            buf[1] = (uint8_t)(x >> 8);
            buf[2] = (uint8_t)x;
            *len = 3;
            return 0;
        }
        case DCU_698_TAG_LONG_UNSIGNED: {
            if (cap < 3) return -1;
            uint16_t x = (uint16_t)v->raw;
            buf[0] = DCU_698_TAG_LONG_UNSIGNED;
            buf[1] = (uint8_t)(x >> 8);
            buf[2] = (uint8_t)x;
            *len = 3;
            return 0;
        }
        case DCU_698_TAG_FLOAT32: {
            if (cap < 5) return -1;
            float f = (float)v->value;
            uint32_t bits = 0;
            memcpy(&bits, &f, sizeof(bits));
            buf[0] = DCU_698_TAG_FLOAT32;
            buf[1] = (uint8_t)(bits >> 24);
            buf[2] = (uint8_t)(bits >> 16);
            buf[3] = (uint8_t)(bits >> 8);
            buf[4] = (uint8_t)bits;
            *len = 5;
            return 0;
        }
        case DCU_698_TAG_BOOLEAN:
        case DCU_698_TAG_ENUM:
        case DCU_698_TAG_UNSIGNED: {
            if (cap < 2) return -1;
            buf[0] = v->type_tag;
            buf[1] = (uint8_t)v->raw;
            *len = 2;
            return 0;
        }
        default:
            return -1;
    }
}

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

static int _accept_discovery_action(uint32_t omd, const uint8_t *axdr, size_t axdr_len) {
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);

    if (method == 127) {
        if (!axdr || axdr_len == 0 || axdr_len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        dlt698_data_t d;
        memset(&d, 0, sizeof(d));
        uint16_t off = 0;
        if (dlt698_decode_data(axdr, (uint16_t)axdr_len, &off, &d) != 0)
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

static int _accept_group_action(uint32_t omd, uint8_t method, const uint8_t *axdr, size_t axdr_len) {
    if (method == 5) {
        if (!axdr || axdr_len == 0 || axdr[0] != DLT698_TAG_NULL ||
            !_time_tag_absent(axdr, 1, axdr_len)) {
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
        return dcu_698_call(omd, NULL, NULL);
    }
    if (!axdr || axdr_len == 0 || axdr_len > UINT16_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    axdr_cursor_t c = {.p = axdr, .len = axdr_len, .off = 0};
    dcu_group_member_t member;
    memset(&member, 0, sizeof(member));
    int rc = 0;
    if (method == 3) {
        rc = _take_head(&c, DLT698_TAG_STRUCTURE, 3);
        if (rc == 0) rc = _take_group_tsa(&c, member.tsa, &member.tsa_len);
        if (rc == 0) rc = _take_u8(&c, DLT698_TAG_ENUM, &member.calc_flag);
        if (rc == 0) rc = _take_u8(&c, DLT698_TAG_ENUM, &member.add_sub_flag);
        if (rc == 0 && (member.calc_flag > 1 || member.add_sub_flag > 1)) {
            rc = EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
    } else if (method == 4) {
        rc = _take_group_tsa(&c, member.tsa, &member.tsa_len);
    } else {
        return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    }
    if (rc != 0) return rc;
    if (!_time_tag_absent(axdr, c.off, c.len)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    return dcu_698_call(omd, &member, NULL);
}

bool dcu_698_axdr_handles_action_oi(uint16_t oi) {
    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (obj && obj->action_axdr) return true;
    return oi == OI_TASK_SCHEDULER || oi == OI_NORMAL_SCHEME || oi == OI_METER_DISCOVERY ||
           oi == OI_EVENT_SCHEME || oi == OI_TRANSPARENT_SCHEME || oi == OI_REPORT_SCHEME ||
           oi == OI_RULE_LIBRARY || (oi >= 0x5000 && oi <= 0x5007);
}

static int _take_u32(axdr_cursor_t *c, uint32_t *out) {
    const uint8_t *p = NULL;
    if (!_take(c, 5, &p) || p[0] != DLT698_TAG_DOUBLE_LONG_UNSIGNED) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    *out = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | p[4];
    return 0;
}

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

int dcu_698_axdr_read_group(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                            size_t *len) {
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id < 2 || attr_id > 10) {
        return dcu_698_class_defines_attr(IC_GROUP, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                             : EDGE_SLAVE_SRC_UNDEFINED;
    }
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

int dcu_698_axdr_read_devmgr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                             size_t *len) {
    (void)obj;
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    if (attr_id < 2 || attr_id > 5) {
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

int dcu_698_accept_action_axdr(uint32_t omd, const uint8_t *axdr, size_t axdr_len) {
    const dcu_698_object_t *obj = NULL;
    int rc = dcu_698_check_call(omd, &obj);
    if (rc != 0) return rc;
    if (obj->action_axdr) return obj->action_axdr(obj, omd, axdr, axdr_len);

    uint16_t oi = (uint16_t)(omd >> 16);
    uint8_t method = (uint8_t)((omd >> 8) & 0xFF);
    if (oi == OI_METER_DISCOVERY) {
        return _accept_discovery_action(omd, axdr, axdr_len);
    }
    if (oi == OI_TASK_SCHEDULER && method == 1) {
        if (!axdr || axdr[0] != DLT698_TAG_NULL || !_time_tag_absent(axdr, 1, axdr_len))
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_call(omd, NULL, NULL);
    }
    if (oi == OI_NORMAL_SCHEME) {
        dcu_poller_t *poller = (dcu_poller_t *)obj->instance;
        if (!poller) return EDGE_SLAVE_SRC_TEMPORARY;
        rc = dcu_698_decode_scheme_op(method, axdr, axdr_len, &poller->scheme_op);
        if (rc != 0) return rc;
        return dcu_698_call(omd, &poller->scheme_op, NULL);
    }
    if (oi == OI_EVENT_SCHEME) {
        dcu_event_scheme_op_t *op = dcu_scheme_store_event_op();
        rc = dcu_698_decode_event_scheme_op(method, axdr, axdr_len, op);
        if (rc != 0) return rc;
        return dcu_698_call(omd, op, NULL);
    }
    if (oi == OI_TRANSPARENT_SCHEME) {
        dcu_transparent_op_t *op = dcu_scheme_store_transparent_op();
        rc = dcu_698_decode_transparent_op(method, axdr, axdr_len, op);
        if (rc != 0) return rc;
        return dcu_698_call(omd, op, NULL);
    }
    if (oi == OI_REPORT_SCHEME) {
        dcu_report_op_t *op = dcu_scheme_store_report_op();
        rc = dcu_698_decode_report_op(method, axdr, axdr_len, op);
        if (rc != 0) return rc;
        return dcu_698_call(omd, op, NULL);
    }
    if (oi == OI_RULE_LIBRARY) {
        dcu_rule_op_t *op = dcu_698_rules_op();
        rc = dcu_698_decode_rule_op(method, axdr, axdr_len, op);
        if (rc != 0) return rc;
        return dcu_698_call(omd, op, NULL);
    }
    if (oi >= 0x5000 && oi <= 0x5007) {
        static dcu_freeze_op_t op;
        rc = dcu_698_freeze_decode_op(method, axdr, axdr_len, &op);
        if (rc != 0) return rc;
        return dcu_698_call(omd, &op, NULL);
    }
    if (oi != OI_TASK_SCHEDULER) {
        return dcu_698_call(omd, NULL, NULL);
    }

    dcu_poller_t *poller = (dcu_poller_t *)obj->instance;
    if (!poller) return EDGE_SLAVE_SRC_TEMPORARY;
    rc = dcu_698_decode_task_op(method, axdr, axdr_len, &poller->task_op);
    if (rc != 0) return rc;
    return dcu_698_call(omd, &poller->task_op, NULL);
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
    if (*off + 8 > cap) return -1;
    buf[(*off)++] = DLT698_TAG_DATE_TIME_S;
    for (int i = 0; i < 7; i++) buf[(*off)++] = 0;
    return 0;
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

int dcu_north_resolve_axdr(void* ctx, uint32_t oad, uint8_t* buf, size_t cap, size_t* len) {
    (void)ctx;
    if (!buf || !len) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    /* Class 20 属性 2：对象列表是 ACL 的唯一来源（ADR-0015）。 */
    if (oad == 0x44000200u) {
        return dcu_698_appconn_object_list(buf, cap, len) == 0 ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }

    uint16_t oi = (uint16_t)(oad >> 16);
    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (obj && obj->read_axdr) return obj->read_axdr(obj, oad, buf, cap, len);
    if (oi == OI_METER_DISCOVERY) {
        if (!obj) return EDGE_SLAVE_SRC_NOT_FOUND;
        return dcu_698_acq_6002_encode(obj, oad, buf, cap, len);
    }
    if (dcu_698_var_is_oi(oi)) {
        return dcu_698_var_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_METER_ARCHIVE || oi == OI_ARCHIVE_UNIT) {
        return dcu_698_archive_encode_axdr(dcu_698_internal_inventory(), oad, buf, cap, len);
    }
    if (oi >= 0x5000 && oi <= 0x5007) {
        uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
        if (attr_id != 3) {
            return dcu_698_class_defines_attr(IC_RECORD, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                 : EDGE_SLAVE_SRC_UNDEFINED;
        }
        const dcu_freeze_cfg_t *cfg = dcu_698_freeze_cfg_get((uint16_t)oi);
        if (!cfg) return EDGE_SLAVE_SRC_TEMPORARY;
        if (dcu_freeze_cfg_encode(cfg, buf, cap, len) != 0) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return 0;
    }
    if (oi == OI_REMOTE_CONTROL) {
        uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
        if (attr_id == 2 || attr_id == 4 || attr_id == 5) return EDGE_SLAVE_SRC_TEMPORARY;
        return dcu_698_class_defines_attr(IC_CONTROL, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                               : EDGE_SLAVE_SRC_UNDEFINED;
    }
    if (oi == OI_POWER_SAVE) {
        uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
        if (attr_id >= 2 && attr_id <= 5) return EDGE_SLAVE_SRC_TEMPORARY;
        return dcu_698_class_defines_attr(IC_CONTROL, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                               : EDGE_SLAVE_SRC_UNDEFINED;
    }
    if (oi == OI_TERMINAL_SECURITY || oi == OI_POWER_CTRL_PERIOD || oi == OI_POWER_CTRL_ALARM ||
        oi == OI_DAILY_POWER_CTRL) {
        uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
        if (attr_id == 2) return EDGE_SLAVE_SRC_TEMPORARY;
        uint8_t class_id = oi == OI_DAILY_POWER_CTRL ? IC_CONTROL : IC_PARAM;
        return dcu_698_class_defines_attr(class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                             : EDGE_SLAVE_SRC_UNDEFINED;
    }
    const dcu_698_object_t *per = dcu_698_find(oi);
    if (per && per->class_id == IC_PERIPHERAL) {
        uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
        if (dcu_mask_test(per->attr_mask, attr_id)) return EDGE_SLAVE_SRC_TEMPORARY;
        return dcu_698_oi_defines_attr(oi, IC_PERIPHERAL, attr_id)
                   ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                   : EDGE_SLAVE_SRC_UNDEFINED;
    }
    const dcu_698_object_t *event_obj = dcu_698_find(oi);
    if (event_obj && event_obj->class_id == IC_SUB_EVENT) {
        return dcu_698_event_encode_axdr(event_obj, oad, buf, cap, len);
    }
    if (dcu_698_param_is_oi(oi)) {
        return dcu_698_param_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_NORMAL_SCHEME || oi == OI_NORMAL_SCHEME_UNIT) {
        const dcu_698_object_t *scheme_obj = dcu_698_find(OI_NORMAL_SCHEME);
        dcu_poller_t *poller = scheme_obj ? (dcu_poller_t *)scheme_obj->instance : NULL;
        if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
        return dcu_698_scheme_encode_axdr(poller, oad, buf, cap, len);
    }
    if (oi == OI_EVENT_SCHEME || oi == OI_EVENT_SCHEME_UNIT) {
        return dcu_698_event_scheme_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_TRANSPARENT_SCHEME || oi == OI_TRANSPARENT_SCHEME_UNIT) {
        return dcu_698_transparent_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_TRANSPARENT_RESULT || oi == OI_TRANSPARENT_RESULT_UNIT) {
        return dcu_698_transparent_result_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_REPORT_SCHEME || oi == OI_REPORT_SCHEME_UNIT) {
        return dcu_698_report_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_RULE_LIBRARY || oi == OI_RULE) {
        return dcu_698_rule_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_ACQ_START_TIME || oi == OI_ACQ_SUCCESS_TIME || oi == OI_ACQ_STORE_TIME) {
        uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
        if (attr_id != 2) {
            return dcu_698_class_defines_attr(IC_PARAM, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                 : EDGE_SLAVE_SRC_UNDEFINED;
        }
        const dcu_698_object_t *task_obj = dcu_698_find(OI_TASK_SCHEDULER);
        dcu_poller_t *poller = task_obj ? (dcu_poller_t *)task_obj->instance : NULL;
        if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
        uint64_t epoch = oi == OI_ACQ_START_TIME   ? dcu_poller_last_task_start_epoch(poller)
                         : oi == OI_ACQ_SUCCESS_TIME ? dcu_poller_last_success_epoch(poller)
                                                     : dcu_poller_last_store_epoch(poller);
        if (epoch == 0) return EDGE_SLAVE_SRC_TEMPORARY;
        size_t off = 0;
        if (dcu_698_put_date_time_s(epoch, buf, cap, &off) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
        *len = off;
        return 0;
    }
    if (oi == OI_TASK_MONITOR_SET || oi == OI_TASK_MONITOR) {
        return dcu_698_task_monitor_encode_axdr(oad, buf, cap, len);
    }
    if (oi == OI_ACQ_STATUS_SET || oi == OI_ACQ_STATUS) {
        uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
        if (attr_id != 2) {
            uint8_t class_id = oi == OI_ACQ_STATUS_SET ? IC_COLLECTION : IC_PARAM;
            return dcu_698_class_defines_attr(class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                 : EDGE_SLAVE_SRC_UNDEFINED;
        }
        /* 缺相序检测与中继拓扑：不返回假数据。 */
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    if (oi == OI_TASK_SCHEDULER || oi == OI_TASK_UNIT) {
        const dcu_698_object_t *task_obj = dcu_698_find(OI_TASK_SCHEDULER);
        dcu_poller_t *poller = task_obj ? (dcu_poller_t *)task_obj->instance : NULL;
        if (!poller) return EDGE_SLAVE_SRC_NOT_FOUND;
        return dcu_698_task_encode_axdr(poller, oad, buf, cap, len);
    }

    dcu_value_t v;
    int rc = dcu_698_value_for_oad(oad, &v);
    if (rc != 0) return rc;
    return (_encode_axdr_value(&v, buf, cap, len) == 0) ? 0 : EDGE_SLAVE_SRC_TYPE_MISMATCH;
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
    if (dlt698_decode_data(buf, (uint16_t)len, &off, &d) != 0) {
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

typedef enum { W_U8, W_BOOL } write_kind_t;

static int _write_kind_for(uint16_t oi, uint8_t attr_id, write_kind_t *kind) {
    if (!kind) return -1;
    if (oi == OI_VOLTAGE_DROP || oi == OI_OVER_CURRENT) {
        if (attr_id == 11) {
            *kind = W_U8;
            return 0;
        }
        if (attr_id == 12) {
            *kind = W_BOOL;
            return 0;
        }
    }
    return -1;
}

/* 处理器回 -2 表示值不合法（如枚举越界），如实报类型不匹配而非暂时失效。 */
static int _write_via_table(uint32_t oad, const void *value) {
    int rc = dcu_698_write(oad, value);
    if (rc == 0) return 0;
    return rc == -2 ? EDGE_SLAVE_SRC_TYPE_MISMATCH : EDGE_SLAVE_SRC_TEMPORARY;
}

/* 用 codec 的 A-XDR 解码器取类型与值：标签宽度只有这一处来源。 */
static int _decode_axdr_scalar(const uint8_t *p, size_t len, int64_t *i, double *f,
                               bool *is_float) {
    if (!p || !i || !f || !is_float || len == 0 || len > UINT16_MAX)
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    dlt698_data_t d;
    memset(&d, 0, sizeof(d));
    uint16_t off = 0;
    if (dlt698_decode_data(p, (uint16_t)len, &off, &d) != 0 || off != len) {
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
    if (!obj->write) return EDGE_SLAVE_SRC_DENIED;

    write_kind_t kind;
    if (_write_kind_for(oi, attr_id, &kind) != 0) return EDGE_SLAVE_SRC_DENIED;

    int64_t i = 0;
    double f = 0.0;
    bool is_float = false;
    int rc = _decode_axdr_scalar(axdr, len, &i, &f, &is_float);
    if (rc != 0) return rc;

    switch (kind) {
        case W_U8: {
            if (is_float || i < 0 || i > UINT8_MAX) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            uint8_t value = (uint8_t)i;
            return _write_via_table(oad, &value);
        }
        case W_BOOL: {
            if (is_float || (i != 0 && i != 1)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            bool value = (i != 0);
            return _write_via_table(oad, &value);
        }
        default:
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    }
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
    if (dlt698_decode_data(buf, (uint16_t)len, &off, &d) != 0) {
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

