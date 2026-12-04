/**
 * @file dcu_698_group.c
 * @brief Class 23 总加组（2301..2308）配置表、滑差域引擎与 A2 编码实现
 */

#include "dcu_698_group.h"

#include <string.h>

#include "dlt698_codec.h"

#define DCU_GROUP_AXDR_TAG_TSA 85u

static dcu_group_state_t g_groups[DCU_GROUP_COUNT];

static bool _member_matches(const dcu_group_member_t *m, const uint8_t *tsa, uint8_t tsa_len) {
    if (!tsa || tsa_len < 2 || tsa_len > DCU_GROUP_TSA_MAX) return false;
    return m->tsa_len == tsa_len && memcmp(m->tsa, tsa, tsa_len) == 0;
}

static bool _member_valid(const dcu_group_member_t *m) {
    return m && m->total_flag <= 1 && m->operator_flag <= 1 && m->tsa_len >= 2 &&
           m->tsa_len <= DCU_GROUP_TSA_MAX;
}

static int _put_tagged_u8(uint8_t *buf, size_t cap, size_t *off, uint8_t tag, uint8_t v) {
    if (*off + 2 > cap) return -1;
    buf[(*off)++] = tag;
    buf[(*off)++] = v;
    return 0;
}

static int _put_member_tsa(uint8_t *buf, size_t cap, size_t *off, const dcu_group_member_t *m) {
    if (m->tsa_len < 2 || m->tsa_len > DCU_GROUP_TSA_MAX) return -1;
    if (*off + 2 + m->tsa_len > cap) return -1;
    buf[(*off)++] = DCU_GROUP_AXDR_TAG_TSA;
    buf[(*off)++] = m->tsa_len;
    memcpy(buf + *off, m->tsa, m->tsa_len);
    *off += m->tsa_len;
    return 0;
}

static int _encode_a2(const dcu_group_state_t *g, uint8_t *buf, size_t cap, size_t *off) {
    if (_put_tagged_u8(buf, cap, off, DLT698_TAG_ARRAY, g->member_count) != 0) return -1;
    for (uint8_t i = 0; i < g->member_count; i++) {
        const dcu_group_member_t *m = &g->members[i];
        if (_put_tagged_u8(buf, cap, off, DLT698_TAG_STRUCTURE, 3) != 0 ||
            _put_member_tsa(buf, cap, off, m) != 0 ||
            _put_tagged_u8(buf, cap, off, DLT698_TAG_ENUM, m->total_flag) != 0 ||
            _put_tagged_u8(buf, cap, off, DLT698_TAG_ENUM, m->operator_flag) != 0) {
            return -1;
        }
    }
    return 0;
}

void dcu_698_group_init(void) { memset(g_groups, 0, sizeof(g_groups)); }

int dcu_698_group_add_member(uint8_t group_idx, const dcu_group_member_t *member) {
    if (group_idx >= DCU_GROUP_COUNT || !_member_valid(member)) return -1;

    dcu_group_state_t *g = &g_groups[group_idx];
    for (uint8_t i = 0; i < g->member_count; i++) {
        if (_member_matches(&g->members[i], member->tsa, member->tsa_len)) {
            g->members[i] = *member;
            return 0;
        }
    }
    if (g->member_count >= DCU_GROUP_MAX_MEMBERS) return -1;
    g->members[g->member_count++] = *member;
    return 0;
}

int dcu_698_group_add_batch(uint8_t group_idx, const dcu_group_member_t *items, uint8_t count) {
    if (group_idx >= DCU_GROUP_COUNT || (count > 0 && !items) || count > DCU_GROUP_MAX_MEMBERS) {
        return -1;
    }
    dcu_group_state_t *g = &g_groups[group_idx];

    /* 先按 TSA 去重估算需要的槽位；任一单元非法或容量不足时整批不生效。 */
    uint8_t new_slots = 0;
    for (uint8_t i = 0; i < count; i++) {
        if (!_member_valid(&items[i])) return -1;
        bool known = false;
        for (uint8_t j = 0; j < g->member_count && !known; j++) {
            known = _member_matches(&g->members[j], items[i].tsa, items[i].tsa_len);
        }
        for (uint8_t j = 0; j < i && !known; j++) {
            known = _member_matches(&items[j], items[i].tsa, items[i].tsa_len);
        }
        if (!known) {
            if (g->member_count + new_slots >= DCU_GROUP_MAX_MEMBERS) return -1;
            new_slots++;
        }
    }

    for (uint8_t i = 0; i < count; i++) {
        if (dcu_698_group_add_member(group_idx, &items[i]) != 0) return -1;
    }
    return 0;
}

int dcu_698_group_delete_member(uint8_t group_idx, const uint8_t *tsa, uint8_t tsa_len) {
    if (group_idx >= DCU_GROUP_COUNT || !tsa || tsa_len < 2 || tsa_len > DCU_GROUP_TSA_MAX) {
        return -1;
    }
    dcu_group_state_t *g = &g_groups[group_idx];
    for (uint8_t i = 0; i < g->member_count; i++) {
        if (_member_matches(&g->members[i], tsa, tsa_len)) {
            for (uint8_t j = i + 1; j < g->member_count; j++) {
                g->members[j - 1] = g->members[j];
            }
            g->member_count--;
            memset(&g->members[g->member_count], 0, sizeof(g->members[0]));
            return 0;
        }
    }
    return -1;
}

int dcu_698_group_clear(uint8_t group_idx) {
    if (group_idx >= DCU_GROUP_COUNT) return -1;
    memset(&g_groups[group_idx], 0, sizeof(g_groups[group_idx]));
    return 0;
}

int dcu_698_group_sample(uint8_t group_idx, dcu_group_read_fn read_fn, void *ctx, uint64_t now_s) {
    if (group_idx >= DCU_GROUP_COUNT || !read_fn) return -1;
    dcu_group_state_t *g = &g_groups[group_idx];

    int64_t sum_p = 0;
    int64_t sum_q = 0;
    int64_t sum_pae = 0;
    int64_t sum_nae = 0;
    int64_t sum_pre = 0;
    int64_t sum_nre = 0;
    uint8_t valid = 0;

    for (uint8_t i = 0; i < g->member_count; i++) {
        const dcu_group_member_t *m = &g->members[i];

        dcu_group_member_reading_t r;
        memset(&r, 0, sizeof(r));
        if (read_fn(ctx, m, &r) != 0) continue;

        int64_t sign = (m->operator_flag == 1) ? -1 : 1;
        sum_p += sign * r.active_power;
        sum_q += sign * r.reactive_power;
        sum_pae += sign * r.pos_active_energy;
        sum_nae += sign * r.neg_active_energy;
        sum_pre += sign * r.pos_reactive_energy;
        sum_nre += sign * r.neg_reactive_energy;
        valid++;
    }

    if (valid == 0) return -1;

    g->active_power = sum_p;
    g->reactive_power = sum_q;
    g->pos_active_energy = sum_pae;
    g->neg_active_energy = sum_nae;
    g->pos_reactive_energy = sum_pre;
    g->neg_reactive_energy = sum_nre;

    g->slip_active_hist[g->slip_head] = sum_p;
    g->slip_reactive_hist[g->slip_head] = sum_q;
    g->slip_head = (uint8_t)((g->slip_head + 1u) % DCU_GROUP_SLIP_WINDOW);
    if (g->slip_count < DCU_GROUP_SLIP_WINDOW) g->slip_count++;

    int64_t slip_p_sum = 0;
    int64_t slip_q_sum = 0;
    for (uint8_t i = 0; i < g->slip_count; i++) {
        slip_p_sum += g->slip_active_hist[i];
        slip_q_sum += g->slip_reactive_hist[i];
    }
    g->slip_active_power = slip_p_sum / (int64_t)g->slip_count;
    g->slip_reactive_power = slip_q_sum / (int64_t)g->slip_count;
    g->last_sample_s = now_s;
    g->has_sample = true;
    return 0;
}

const dcu_group_state_t *dcu_698_group_get(uint8_t group_idx) {
    if (group_idx >= DCU_GROUP_COUNT) return NULL;
    return &g_groups[group_idx];
}

int dcu_698_group_encode_attr(uint8_t group_idx, uint8_t attr_id, uint8_t *buf, size_t cap,
                              size_t *out_len) {
    if (group_idx >= DCU_GROUP_COUNT || !buf || !out_len) return -1;
    if (attr_id != 2) return -1;

    size_t off = 0;
    if (_encode_a2(&g_groups[group_idx], buf, cap, &off) != 0) return -1;
    *out_len = off;
    return 0;
}
