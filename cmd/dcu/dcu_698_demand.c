/**
 * @file dcu_698_demand.c
 * @brief Class 2 最大需量 15 分钟滑差引擎，见 dcu_698_demand.h。
 */

#include "dcu_698_demand.h"

#include <math.h>
#include <string.h>

#include "dcu_698_axdr.h"
#include "edge_slave_plane.h"

#define AXDR_ARRAY 0x01
#define AXDR_STRUCTURE 0x02
#define AXDR_NULL 0x00
#define AXDR_DOUBLE_LONG_UNSIGNED 0x06

typedef struct {
    uint64_t minute;
    double sum;
    uint32_t count;
} sub_period_t;

typedef struct {
    double max_kw[DCU_DEMAND_ENTRIES];
    uint64_t max_ts_s[DCU_DEMAND_ENTRIES];
    sub_period_t ring[DCU_DEMAND_WINDOW_MIN];
    uint64_t latest_minute;
    bool has_sample;
} channel_t;

static channel_t g_ch[DCU_DEMAND_MAX_METERS][DCU_DEMAND_CHANNELS];

bool dcu_698_demand_is_oi(uint16_t oi) {
    unsigned family = (unsigned)(oi >> 4);
    return (oi >> 8) == 0x10u && family >= 0x101 && family <= 0x104 && (oi & 0x0Fu) <= 3u;
}

static int channel_index(uint16_t oi) {
    if (!dcu_698_demand_is_oi(oi)) return -1;
    return (int)(((oi >> 4) & 0x0Fu) - 1u) * 4 + (int)(oi & 0x0Fu);
}

static channel_t *channel_of(int meter_slot, uint16_t oi) {
    int idx = channel_index(oi);
    if (idx < 0 || meter_slot < 0 || meter_slot >= DCU_DEMAND_MAX_METERS) return NULL;
    return &g_ch[meter_slot][idx];
}

void dcu_698_demand_reset(int meter_slot) {
    if (meter_slot < 0) {
        memset(g_ch, 0, sizeof(g_ch));
    } else if (meter_slot < DCU_DEMAND_MAX_METERS) {
        memset(g_ch[meter_slot], 0, sizeof(g_ch[meter_slot]));
    }
}

static bool window_demand(const channel_t *c, uint64_t minute, double *out) {
    double total = 0.0;
    for (uint64_t k = 0; k < DCU_DEMAND_WINDOW_MIN; k++) {
        if (minute < k) return false;
        uint64_t m = minute - k;
        const sub_period_t *s = &c->ring[m % DCU_DEMAND_WINDOW_MIN];
        if (s->minute != m || s->count == 0) return false;
        total += s->sum / (double)s->count;
    }
    *out = total / (double)DCU_DEMAND_WINDOW_MIN;
    return true;
}

static void update_max(channel_t *c, int entry, double kw, uint64_t ts_s) {
    if (c->max_ts_s[entry] == 0 || kw > c->max_kw[entry]) {
        c->max_kw[entry] = kw;
        c->max_ts_s[entry] = ts_s;
    }
}

int dcu_698_demand_ingest(int meter_slot, uint16_t oad_class, double power_kw, uint8_t tariff_idx,
                          uint64_t ts_s) {
    channel_t *c = channel_of(meter_slot, oad_class);
    if (!c || tariff_idx >= DCU_DEMAND_TARIFFS) return -1;
    if (!isfinite(power_kw) || power_kw < 0.0 || ts_s == 0) return -1;

    uint64_t minute = ts_s / 60u;
    if (c->has_sample && minute < c->latest_minute) return -1;

    sub_period_t *s = &c->ring[minute % DCU_DEMAND_WINDOW_MIN];
    if (s->minute != minute || s->count == 0) {
        s->minute = minute;
        s->sum = 0.0;
        s->count = 0;
    }
    s->sum += power_kw;
    s->count++;
    c->latest_minute = minute;
    c->has_sample = true;

    double demand;
    if (window_demand(c, minute, &demand)) {
        update_max(c, 0, demand, ts_s);
        update_max(c, 1 + tariff_idx, demand, ts_s);
    }
    return 0;
}

int dcu_698_demand_get(int meter_slot, uint16_t oad_class, uint8_t entry, double *max_kw,
                       uint64_t *ts_s) {
    channel_t *c = channel_of(meter_slot, oad_class);
    if (!c || entry >= DCU_DEMAND_ENTRIES || !max_kw || !ts_s) return -1;
    *max_kw = c->max_kw[entry];
    *ts_s = c->max_ts_s[entry];
    return 0;
}

static int put_entry(const channel_t *c, int entry, uint8_t *buf, size_t cap, size_t *off) {
    if (*off + 7 > cap) return -1;
    double scaled = c->max_kw[entry] * DCU_DEMAND_SCALE + 0.5;
    uint32_t v = scaled >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)scaled;
    buf[(*off)++] = AXDR_STRUCTURE;
    buf[(*off)++] = 2;
    buf[(*off)++] = AXDR_DOUBLE_LONG_UNSIGNED;
    buf[(*off)++] = (uint8_t)(v >> 24);
    buf[(*off)++] = (uint8_t)(v >> 16);
    buf[(*off)++] = (uint8_t)(v >> 8);
    buf[(*off)++] = (uint8_t)v;
    if (c->max_ts_s[entry] == 0) {
        if (*off + 1 > cap) return -1;
        buf[(*off)++] = AXDR_NULL;
        return 0;
    }
    return dcu_698_put_date_time_s(c->max_ts_s[entry], buf, cap, off);
}

int dcu_698_demand_encode_attr(int meter_slot, uint32_t oad, uint8_t *buf, size_t cap, size_t *len) {
    if (!buf || !len || ((oad >> 8) & 0xFFu) != 2u) return -1;
    channel_t *c = channel_of(meter_slot, (uint16_t)(oad >> 16));
    if (!c || cap < 2) return -1;
    size_t off = 0;
    buf[off++] = AXDR_ARRAY;
    buf[off++] = DCU_DEMAND_ENTRIES;
    for (int e = 0; e < DCU_DEMAND_ENTRIES; e++) {
        if (put_entry(c, e, buf, cap, &off) != 0) return -1;
    }
    *len = off;
    return 0;
}

int dcu_698_demand_read_axdr(const struct dcu_698_object_s *obj, uint32_t oad, uint8_t *buf,
                             size_t cap, size_t *len) {
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFFu);
    if (attr_id != 2u) {
        return dcu_698_class_defines_attr(obj->class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                  : EDGE_SLAVE_SRC_UNDEFINED;
    }
    /* 槽位 0 是终端计量点；OAD 的 OI 与对象不一致按对象不存在，不猜表号。 */
    if ((uint16_t)(oad >> 16) != obj->oi) return EDGE_SLAVE_SRC_NOT_FOUND;
    return dcu_698_demand_encode_attr(0, oad, buf, cap, len) == 0 ? 0 : EDGE_SLAVE_SRC_TEMPORARY;
}
