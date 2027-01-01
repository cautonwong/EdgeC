/**
 * @file xbus_master.c
 * @brief XBus 主站状态机：发现/地址分配/采集/参数/固件/校时/离线恢复。
 *
 * 注入式时钟（now_ms 参数）与发送回调（tx）；无堆分配，状态全在
 * xbus_master_t 静态缓冲区。响应分片按 MORE+seq 递增重组，乱序/缺片
 * 超时丢弃整组；请求超时重传上限 XBUS_MAX_RETRIES 后判从站离线。
 */
#include "xbus.h"

#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define XBUS_UNUSED __attribute__((unused))
#else
#define XBUS_UNUSED
#endif

#define XBUS_POINT_ROW(t, name, pub, sem, unit, num, den) \
    {t, name, pub, sem, unit, num, den},
const xbus_point_def_t xbus_points[XBUS_MAX_POINTS] = {
    XBUS_POINTS(XBUS_POINT_ROW)
};
#undef XBUS_POINT_ROW

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int point_index_by_type(uint8_t type) {
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        if (xbus_points[i].type == type) {
            return (int)i;
        }
    }
    return -1;
}

void xbus_master_init(xbus_master_t *m,
                      int (*tx)(void *, const uint8_t *, size_t), void *tx_ctx,
                      xbus_kv_t *kv) {
    if (m == NULL) {
        return;
    }
    memset(m, 0, sizeof(*m));
    m->tx = tx;
    m->tx_ctx = tx_ctx;
    m->kv = kv;
    m->next_seq = 1u;
    m->op = XBUS_OP_IDLE;
}

void xbus_master_reset_slaves(xbus_master_t *m) {
    if (m == NULL) {
        return;
    }
    uint8_t count = m->slave_count;
    memset(m->slaves, 0, sizeof(m->slaves));
    for (uint8_t i = 0; i < count; i++) {
        m->slaves[i].online = 1u;
    }
    m->slave_count = 0;
}

int xbus_master_busy(const xbus_master_t *m) {
    return m != NULL && m->op != XBUS_OP_IDLE;
}

int xbus_master_result(const xbus_master_t *m) {
    return m != NULL ? m->op_result : XBUS_ERR_ARG;
}

int xbus_master_find_slave(const xbus_master_t *m, uint8_t addr) {
    if (m == NULL) {
        return -1;
    }
    for (uint8_t i = 0; i < m->slave_count; i++) {
        if (m->slaves[i].addr == addr) {
            return (int)i;
        }
    }
    return -1;
}

int xbus_master_conflict_unresolved(const xbus_master_t *m, uint8_t addr) {
    if (m == NULL) {
        return 0;
    }
    for (uint8_t i = 0; i < m->slave_count; i++) {
        if (m->slaves[i].addr == addr &&
            (m->slaves[i].conflict || m->slaves[i].isolated)) {
            return 1;
        }
    }
    return 0;
}

static void reset_reasm(xbus_master_t *m) {
    m->reasm_active = 0;
    m->reasm_bad = 0;
    m->reasm_count = 0;
    m->reasm_len = 0;
    m->reasm_expected = 0;
    memset(m->reasm_got, 0, sizeof(m->reasm_got));
    memset(m->reasm_frag_len, 0, sizeof(m->reasm_frag_len));
}

static void finish_op(xbus_master_t *m, int result) {
    m->op_result = result;
    m->op = XBUS_OP_IDLE;
    m->waiting = 0;
    reset_reasm(m);
}

/* Send a fresh request (new seq) and arm timeout/retry. */
static int send_request(xbus_master_t *m, uint8_t addr, uint8_t group,
                        const uint8_t *payload, size_t len, uint64_t now_ms) {
    if (m->tx == NULL || len > XBUS_MAX_PAYLOAD) {
        return -1;
    }
    m->req_addr = addr;
    m->req_group = group;
    m->req_seq = (uint8_t)(m->next_seq++ & 0x0Fu);
    m->req_payload_len = (uint8_t)len;
    if (len > 0 && payload != NULL) {
        memcpy(m->req_payload, payload, len);
    } else if (len > 0) {
        return -1;
    }
    reset_reasm(m);
    m->waiting = 1u;
    m->has_last_rsp_seq = 0;
    m->retries = 0;
    m->sent_ms = now_ms;
    uint8_t frame[XBUS_FRAME_MAX];
    size_t flen = xbus_encode_frame(
        addr, XBUS_CTRL_MAKE(0, 0, group, m->req_seq), m->req_payload,
        m->req_payload_len, frame, sizeof(frame));
    if (flen == 0) {
        return -1;
    }
    return m->tx(m->tx_ctx, frame, flen);
}

static void resend_request(xbus_master_t *m, uint64_t now_ms) {
    uint8_t frame[XBUS_FRAME_MAX];
    size_t flen = xbus_encode_frame(
        m->req_addr, XBUS_CTRL_MAKE(0, 0, m->req_group, m->req_seq),
        m->req_payload, m->req_payload_len, frame, sizeof(frame));
    if (flen > 0 && m->tx != NULL) {
        (void)m->tx(m->tx_ctx, frame, flen);
    }
    m->sent_ms = now_ms;
}

static int send_tlv_request(xbus_master_t *m, uint8_t addr, uint8_t group,
                            uint8_t tlv_type, const uint8_t *val, size_t vlen,
                            uint64_t now_ms) {
    uint8_t payload[XBUS_MAX_PAYLOAD];
    size_t off = 0;
    if (xbus_tlv_put(payload, sizeof(payload), &off, tlv_type, val, vlen) != 0) {
        return -1;
    }
    return send_request(m, addr, group, payload, off, now_ms);
}

static void send_raw_tlv(xbus_master_t *m, uint8_t addr, uint8_t group,
                         uint8_t tlv_type, const uint8_t *val, size_t vlen,
                         uint64_t now_ms) {
    uint8_t payload[XBUS_MAX_PAYLOAD];
    size_t off = 0;
    if (xbus_tlv_put(payload, sizeof(payload), &off, tlv_type, val, vlen) != 0) {
        return;
    }
    uint8_t frame[XBUS_FRAME_MAX];
    uint8_t seq = (uint8_t)(m->next_seq++ & 0x0Fu);
    size_t flen = xbus_encode_frame(
        addr, XBUS_CTRL_MAKE(0, 0, group, seq), payload, off, frame,
        sizeof(frame));
    if (flen > 0 && m->tx != NULL) {
        (void)m->tx(m->tx_ctx, frame, flen);
    }
    (void)now_ms;
}

static void mark_offline(xbus_master_t *m, uint8_t idx, uint64_t now_ms) {
    xbus_slave_state_t *s = &m->slaves[idx];
    s->timeout_count++;
    if (s->online) {
        s->online = 0;
        s->alarm_count++;
        m->stats.offline_events++;
    }
    s->probe_due_ms = now_ms + XBUS_PROBE_PERIOD_MS;
}

static void probe_request_timeout(xbus_master_t *m, uint64_t now_ms) {
    if (m->op == XBUS_OP_PROBE || m->op == XBUS_OP_HEARTBEAT) {
        if (m->target < m->slave_count) {
            m->slaves[m->target].probe_due_ms = now_ms + XBUS_PROBE_PERIOD_MS;
        }
        finish_op(m, XBUS_ERR_TIMEOUT);
        return;
    }
    if (m->target < m->slave_count &&
        (m->op == XBUS_OP_COLLECT || m->op == XBUS_OP_PARAM_SET ||
         m->op == XBUS_OP_FW_UPDATE || m->op == XBUS_OP_CLOCK_READ)) {
        mark_offline(m, m->target, now_ms);
    }
    if (m->op == XBUS_OP_PARAM_SET) {
        m->stats.param_failures++;
    } else if (m->op == XBUS_OP_FW_UPDATE) {
        m->stats.fw_failures++;
    }
    finish_op(m, XBUS_ERR_TIMEOUT);
}

/* ---------- 请求内容构建 ---------- */

static int send_param_values(xbus_master_t *m, uint8_t addr,
                             const uint16_t values[XBUS_MAX_PARAMS],
                             uint64_t now_ms) {
    uint8_t body[2u * XBUS_MAX_PARAMS];
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        put_u16(&body[i * 2u], values[i]);
    }
    return send_tlv_request(m, addr, XBUS_GROUP_PARAM, XBUS_TLV_PARAM_WRITE,
                            body, sizeof(body), now_ms);
}

static int fw_total_blocks(const xbus_master_t *m) {
    return (int)((m->fw_len + XBUS_FW_BLOCK_SIZE - 1u) / XBUS_FW_BLOCK_SIZE);
}

static int fw_next_missing(const xbus_master_t *m) {
    int total = fw_total_blocks(m);
    for (int b = 0; b < total; b++) {
        if ((m->fw_bitmap & (uint16_t)(1u << b)) == 0u) {
            return b;
        }
    }
    return -1;
}

static int send_fw_block(xbus_master_t *m, uint8_t addr, int block,
                         uint64_t now_ms) {
    size_t off = (size_t)block * XBUS_FW_BLOCK_SIZE;
    if (off >= m->fw_len) {
        return -1;
    }
    size_t dlen = m->fw_len - off;
    if (dlen > XBUS_FW_BLOCK_SIZE) {
        dlen = XBUS_FW_BLOCK_SIZE;
    }
    uint8_t body[1u + 2u + XBUS_FW_BLOCK_SIZE];
    body[0] = (uint8_t)block;
    put_u16(&body[1], xbus_crc16(&m->fw_image[off], dlen));
    memcpy(&body[3], &m->fw_image[off], dlen);
    return send_tlv_request(m, addr, XBUS_GROUP_FW, XBUS_TLV_FW_BLOCK, body,
                            3u + dlen, now_ms);
}

static int send_fw_activate(xbus_master_t *m, uint8_t addr, uint64_t now_ms) {
    uint8_t body[10];
    put_u32(&body[0], m->fw_len);
    put_u32(&body[4], m->fw_crc32);
    put_u16(&body[8], m->fw_version);
    return send_tlv_request(m, addr, XBUS_GROUP_FW, XBUS_TLV_FW_ACTIVATE, body,
                            sizeof(body), now_ms);
}

static void update_stored_kv(xbus_master_t *m) {
    if (m->kv != NULL) {
        xbus_master_save_kv(m, m->kv);
    }
}

/* ---------- 发现 / 地址分配 ---------- */

static void rediscover_conflicts(xbus_master_t *m) {
    for (uint8_t i = 0; i < m->slave_count; i++) {
        uint8_t addr = m->slaves[i].addr;
        if (addr == XBUS_ADDR_UNASSIGNED || addr == XBUS_ADDR_BROADCAST) {
            continue;
        }
        int count = 0;
        for (uint8_t j = 0; j < m->slave_count; j++) {
            if (m->slaves[j].addr == addr) {
                count++;
            }
        }
        if (count == 1 && (m->slaves[i].conflict || m->slaves[i].isolated)) {
            m->slaves[i].conflict = 0;
            m->slaves[i].isolated = 0;
            m->stats.conflict_resolved++;
        }
    }
}

static int pick_free_addr(const xbus_master_t *m) {
    for (uint8_t cand = 1; cand <= XBUS_ADDR_MAX; cand++) {
        int used = 0;
        for (uint8_t i = 0; i < m->slave_count; i++) {
            if (m->slaves[i].addr == cand) {
                used = 1;
                break;
            }
        }
        if (!used) {
            return (int)cand;
        }
    }
    return -1;
}

static void discover_assign_next(xbus_master_t *m, uint64_t now_ms) {
    for (uint8_t i = 0; i < m->slave_count; i++) {
        if (!m->disc_need_move[i]) {
            continue;
        }
        int free_addr = pick_free_addr(m);
        if (free_addr < 0) {
            m->stats.assign_failures++;
            m->op_result = XBUS_ERR_TIMEOUT;
            m->disc_need_move[i] = 0;
            continue;
        }
        m->disc_assign_idx = i;
        m->disc_new_addr = (uint8_t)free_addr;
        uint8_t body[5];
        put_u32(&body[0], m->slaves[i].serial);
        body[4] = (uint8_t)free_addr;
        m->stats.assign_requests++;
        m->phase = 1;
        if (send_tlv_request(m, XBUS_ADDR_BROADCAST, XBUS_GROUP_ADMIN,
                             XBUS_TLV_ASSIGN_ADDR, body, sizeof(body),
                             now_ms) != 0) {
            m->stats.assign_failures++;
            m->disc_need_move[i] = 0;
            continue;
        }
        return;
    }
    /* No pending assignment: resolve conflict flags and finish. */
    rediscover_conflicts(m);
    for (uint8_t i = 0; i < m->slave_count; i++) {
        m->disc_need_move[i] = 0;
    }
    finish_op(m, m->op_result == 0 ? XBUS_OK : m->op_result);
}

static void discover_add_serial(xbus_master_t *m, const uint8_t *val,
                                size_t vlen) {
    if (vlen != 5u) {
        return;
    }
    uint8_t addr = val[0];
    uint32_t serial = get_u32(&val[1]);
    int idx = -1;
    for (uint8_t i = 0; i < m->slave_count; i++) {
        if (m->slaves[i].serial == serial) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        if (m->slave_count >= XBUS_MAX_SLAVES) {
            return;
        }
        idx = m->slave_count++;
        memset(&m->slaves[idx], 0, sizeof(m->slaves[idx]));
        m->slaves[idx].serial = serial;
        m->slaves[idx].online = 1u;
    }
    m->slaves[idx].addr = addr;
    /* Address conflict: same addr with >1 distinct serials. */
    for (uint8_t j = 0; j < m->slave_count; j++) {
        if (j == (uint8_t)idx) {
            continue;
        }
        if (addr != XBUS_ADDR_UNASSIGNED && addr != XBUS_ADDR_BROADCAST &&
            m->slaves[j].addr == addr && m->slaves[j].serial != serial) {
            if (!m->slaves[idx].conflict || !m->slaves[j].conflict) {
                m->stats.conflict_detected++;
            }
            m->slaves[idx].conflict = 1u;
            m->slaves[idx].isolated = 1u;
            m->slaves[j].conflict = 1u;
            m->slaves[j].isolated = 1u;
        }
    }
}

static void discover_finalize(xbus_master_t *m, uint64_t now_ms) {
    memset(m->disc_need_move, 0, sizeof(m->disc_need_move));
    for (uint8_t i = 0; i < m->slave_count; i++) {
        if (m->slaves[i].addr == XBUS_ADDR_UNASSIGNED) {
            m->disc_need_move[i] = 1u;
            continue;
        }
        /* For a conflicted address keep the smallest serial, move the rest. */
        if (m->slaves[i].conflict) {
            int keep = -1;
            uint32_t best_serial = 0xFFFFFFFFu;
            for (uint8_t j = 0; j < m->slave_count; j++) {
                if (m->slaves[j].addr == m->slaves[i].addr &&
                    m->slaves[j].serial < best_serial) {
                    best_serial = m->slaves[j].serial;
                    keep = j;
                }
            }
            if ((int)i != keep) {
                m->disc_need_move[i] = 1u;
            }
        }
    }
    m->op_result = XBUS_OK;
    discover_assign_next(m, now_ms);
}

int xbus_master_start_discover(xbus_master_t *m, uint64_t now_ms) {
    if (m == NULL) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    m->slave_count = 0;
    memset(m->slaves, 0, sizeof(m->slaves));
    memset(m->disc_serial_seen, 0, sizeof(m->disc_serial_seen));
    m->op = XBUS_OP_DISCOVER;
    m->phase = 0;
    m->op_result = XBUS_OK;
    m->deadline_ms = now_ms + XBUS_DISCOVER_WINDOW_MS;
    m->waiting = 0;
    if (send_tlv_request(m, XBUS_ADDR_BROADCAST, XBUS_GROUP_ADMIN,
                         XBUS_TLV_DISCOVER, NULL, 0, now_ms) != 0) {
        finish_op(m, XBUS_ERR_ARG);
        return XBUS_ERR_ARG;
    }
    m->waiting = 0; /* discovery waits on the window, not one response */
    m->has_last_rsp_seq = 0;
    return XBUS_OK;
}

/* ---------- 高层启动 API ---------- */

int xbus_master_start_collect(xbus_master_t *m, uint8_t slave_index,
                              uint64_t now_ms) {
    if (m == NULL || slave_index >= m->slave_count) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    xbus_slave_state_t *s = &m->slaves[slave_index];
    if (s->conflict || s->isolated) {
        m->stats.conflict_skipped++;
        return XBUS_ERR_CONFLICT;
    }
    m->target = slave_index;
    m->op = XBUS_OP_COLLECT;
    m->phase = 0;
    m->op_result = 0;
    uint8_t body = 0; /* READ_REQ len 0 = all points */
    (void)body;
    uint8_t payload[8];
    size_t off = 0;
    if (xbus_tlv_put(payload, sizeof(payload), &off, XBUS_TLV_READ_REQ, NULL,
                     0) != 0) {
        return XBUS_ERR_ARG;
    }
    if (send_request(m, s->addr, XBUS_GROUP_COLLECT, payload, off, now_ms) != 0) {
        finish_op(m, XBUS_ERR_ARG);
        return XBUS_ERR_ARG;
    }
    return XBUS_OK;
}

int xbus_master_start_clock_set(xbus_master_t *m, uint32_t epoch_s,
                                uint64_t now_ms) {
    if (m == NULL) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    uint8_t body[4];
    put_u32(body, epoch_s);
    m->op = XBUS_OP_CLOCK_SET;
    m->op_result = 0;
    send_raw_tlv(m, XBUS_ADDR_BROADCAST, XBUS_GROUP_ADMIN,
                 XBUS_TLV_CLOCK_SET, body, sizeof(body), now_ms);
    finish_op(m, XBUS_OK);
    return XBUS_OK;
}

int xbus_master_start_clock_read(xbus_master_t *m, uint8_t slave_index,
                                 uint64_t now_ms) {
    if (m == NULL || slave_index >= m->slave_count) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    m->target = slave_index;
    m->op = XBUS_OP_CLOCK_READ;
    m->phase = 0;
    m->op_result = 0;
    if (send_tlv_request(m, m->slaves[slave_index].addr, XBUS_GROUP_ADMIN,
                         XBUS_TLV_CLOCK_READ, NULL, 0, now_ms) != 0) {
        finish_op(m, XBUS_ERR_ARG);
        return XBUS_ERR_ARG;
    }
    return XBUS_OK;
}

int xbus_master_start_param_set(xbus_master_t *m, uint8_t slave_index,
                                const uint16_t params[XBUS_MAX_PARAMS],
                                uint64_t now_ms) {
    if (m == NULL || slave_index >= m->slave_count || params == NULL) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    memcpy(m->params_new, params, sizeof(m->params_new));
    m->target = slave_index;
    m->op = XBUS_OP_PARAM_SET;
    m->phase = 0;
    m->param_phase = 0;
    m->param_result = XBUS_OK;
    m->op_result = 0;
    if (send_param_values(m, m->slaves[slave_index].addr, m->params_new,
                          now_ms) != 0) {
        finish_op(m, XBUS_ERR_ARG);
        return XBUS_ERR_ARG;
    }
    return XBUS_OK;
}

int xbus_master_start_fw_update(xbus_master_t *m, uint8_t slave_index,
                                const uint8_t *image, uint16_t len,
                                uint16_t new_version, uint64_t now_ms) {
    if (m == NULL || slave_index >= m->slave_count || image == NULL ||
        len == 0 || len > XBUS_FW_MAX_IMAGE) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    memcpy(m->fw_image, image, len);
    m->fw_len = len;
    m->fw_version = new_version;
    m->fw_crc32 = xbus_crc32(image, len);
    m->fw_bitmap = 0;
    m->fw_hb_failures = 0;
    m->fw_block_index = 0;
    m->fw_block_attempts = 0;
    m->fw_rollback_ver = 0;
    m->target = slave_index;
    m->op = XBUS_OP_FW_UPDATE;
    m->phase = 0;
    m->op_result = 0;
    if (send_tlv_request(m, m->slaves[slave_index].addr, XBUS_GROUP_FW,
                         XBUS_TLV_FW_QUERY, NULL, 0, now_ms) != 0) {
        finish_op(m, XBUS_ERR_ARG);
        return XBUS_ERR_ARG;
    }
    return XBUS_OK;
}

int xbus_master_start_heartbeat(xbus_master_t *m, uint8_t slave_index,
                                uint64_t now_ms) {
    if (m == NULL || slave_index >= m->slave_count) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    m->target = slave_index;
    m->op = XBUS_OP_HEARTBEAT;
    m->phase = 0;
    m->op_result = 0;
    m->probe_phase = 0;
    if (send_tlv_request(m, m->slaves[slave_index].addr, XBUS_GROUP_ADMIN,
                         XBUS_TLV_HEARTBEAT, NULL, 0, now_ms) != 0) {
        finish_op(m, XBUS_ERR_ARG);
        return XBUS_ERR_ARG;
    }
    return XBUS_OK;
}

static int start_probe_internal(xbus_master_t *m, uint8_t slave_index,
                                uint64_t now_ms) {
    m->target = slave_index;
    m->op = XBUS_OP_PROBE;
    m->phase = 0;
    m->op_result = 0;
    m->stats.probes++;
    if (send_tlv_request(m, m->slaves[slave_index].addr, XBUS_GROUP_ADMIN,
                         XBUS_TLV_HEARTBEAT, NULL, 0, now_ms) != 0) {
        finish_op(m, XBUS_ERR_ARG);
        return XBUS_ERR_ARG;
    }
    return XBUS_OK;
}

int xbus_master_start_probe(xbus_master_t *m, uint8_t slave_index,
                            uint64_t now_ms) {
    if (m == NULL || slave_index >= m->slave_count) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    return start_probe_internal(m, slave_index, now_ms);
}

/* ---------- 响应处理 ---------- */

static int parse_samples(xbus_slave_state_t *s, const uint8_t *buf,
                         size_t len) {
    size_t pos = 0;
    int count = 0;
    while (pos + 2u <= len) {
        uint8_t type = buf[pos];
        uint8_t l = buf[pos + 1u];
        if (pos + 2u + l > len) {
            return -1;
        }
        if (type == XBUS_TLV_SAMPLE && l == 3u) {
            uint8_t ptype = buf[pos + 2u];
            uint16_t raw = get_u16(&buf[pos + 3u]);
            int pi = point_index_by_type(ptype);
            if (pi >= 0) {
                s->sample_raw[pi] = raw;
                s->sample_valid[pi] = 1u;
                count++;
            }
        }
        pos += 2u + l;
    }
    return count;
}

static void handle_collect_rsp(xbus_master_t *m, xbus_slave_state_t *s,
                               const uint8_t *buf, size_t len, int *done) {
    int count = parse_samples(s, buf, len);
    if (count <= 0) {
        finish_op(m, XBUS_ERR_PROTO);
        *done = 1;
        return;
    }
    s->timeout_count = 0;
    s->online = 1u;
    finish_op(m, XBUS_OK);
    *done = 1;
}

static void handle_param_rsp(xbus_master_t *m, xbus_slave_state_t *s,
                             const uint8_t *buf, size_t len, uint64_t now_ms,
                             int *done) {
    const uint8_t *val = NULL;
    size_t vlen = 0;
    if (m->phase == 0 || m->phase == 2) {
        if (xbus_tlv_find(buf, len, XBUS_TLV_PARAM_ACK, &val, &vlen) != 0 ||
            vlen != 1u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        if (m->phase == 0) {
            if (val[0] == 0u) {
                m->phase = 1;
                if (send_tlv_request(m, s->addr, XBUS_GROUP_PARAM,
                                     XBUS_TLV_PARAM_READ, NULL, 0,
                                     now_ms) != 0) {
                    finish_op(m, XBUS_ERR_ARG);
                    *done = 1;
                }
                return;
            }
            /* NAK: roll back to committed shadow. */
            m->param_result = XBUS_ERR_PARAM_NAK;
            m->phase = 2;
            if (send_param_values(m, s->addr, s->shadow, now_ms) != 0) {
                finish_op(m, XBUS_ERR_ARG);
                *done = 1;
            }
            return;
        }
        /* phase 2: ACK to rollback write */
        m->phase = 3;
        if (val[0] != 0u) {
            m->stats.param_rollbacks++;
            m->stats.param_failures++;
            finish_op(m, m->param_result);
            *done = 1;
            return;
        }
        if (send_tlv_request(m, s->addr, XBUS_GROUP_PARAM, XBUS_TLV_PARAM_READ,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    /* phase 1 (readback new) or phase 3 (readback after rollback) */
    if (xbus_tlv_find(buf, len, XBUS_TLV_PARAM_VALUE, &val, &vlen) != 0 ||
        vlen != 2u * XBUS_MAX_PARAMS) {
        finish_op(m, XBUS_ERR_PROTO);
        *done = 1;
        return;
    }
    uint16_t got[XBUS_MAX_PARAMS];
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        got[i] = get_u16(&val[i * 2u]);
    }
    if (m->phase == 1) {
        int match = 1;
        for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
            if (got[i] != m->params_new[i]) {
                match = 0;
            }
        }
        if (match) {
            memcpy(s->shadow, m->params_new, sizeof(s->shadow));
            memcpy(s->params, m->params_new, sizeof(s->params));
            s->has_shadow = 1u;
            update_stored_kv(m);
            finish_op(m, XBUS_OK);
            *done = 1;
            return;
        }
        m->param_result = XBUS_ERR_PARAM_VERIFY;
        m->phase = 2;
        if (send_param_values(m, s->addr, s->shadow, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    /* phase 3: verify rollback */
    m->stats.param_rollbacks++;
    m->stats.param_failures++;
    finish_op(m, m->param_result);
    *done = 1;
}

static void fw_send_next_or_activate(xbus_master_t *m, xbus_slave_state_t *s,
                                     uint64_t now_ms) {
    int next = fw_next_missing(m);
    if (next < 0) {
        m->phase = 2;
        if (send_fw_activate(m, s->addr, now_ms) != 0) {
            m->stats.fw_failures++;
            finish_op(m, XBUS_ERR_ARG);
        }
        return;
    }
    m->fw_block_index = (uint8_t)next;
    m->fw_block_attempts = 0;
    m->phase = 1;
    m->stats.fw_blocks_sent++;
    if (send_fw_block(m, s->addr, next, now_ms) != 0) {
        m->stats.fw_failures++;
        finish_op(m, XBUS_ERR_ARG);
    }
}

static void handle_fw_rsp(xbus_master_t *m, xbus_slave_state_t *s,
                          const uint8_t *buf, size_t len, uint64_t now_ms,
                          int *done) {
    const uint8_t *val = NULL;
    size_t vlen = 0;
    switch (m->phase) {
    case 0: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_FW_BITMAP, &val, &vlen) != 0 ||
            vlen != 2u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        m->fw_bitmap = get_u16(val);
        fw_send_next_or_activate(m, s, now_ms);
        if (!xbus_master_busy(m)) {
            *done = 1;
        }
        return;
    }
    case 1: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_FW_BLOCK_ACK, &val, &vlen) != 0 ||
            vlen != 2u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        uint8_t idx = val[0];
        uint8_t status = val[1];
        if (status == 0u && idx == m->fw_block_index) {
            m->fw_bitmap |= (uint16_t)(1u << idx);
            fw_send_next_or_activate(m, s, now_ms);
            if (!xbus_master_busy(m)) {
                *done = 1;
            }
            return;
        }
        if (status != 0u) {
            if (m->fw_block_attempts < XBUS_MAX_RETRIES) {
                m->fw_block_attempts++;
                m->stats.fw_block_retries++;
                m->stats.fw_blocks_sent++;
                if (send_fw_block(m, s->addr, m->fw_block_index, now_ms) != 0) {
                    m->stats.fw_failures++;
                    finish_op(m, XBUS_ERR_ARG);
                    *done = 1;
                }
                return;
            }
        }
        m->stats.fw_failures++;
        finish_op(m, XBUS_ERR_FW_VERIFY);
        *done = 1;
        return;
    }
    case 2: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_FW_ACTIVATE_ACK, &val, &vlen) != 0 ||
            vlen != 1u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        if (val[0] != 0u) {
            /* Overall CRC rejected: new firmware not activated. */
            m->stats.fw_failures++;
            finish_op(m, XBUS_ERR_FW_VERIFY);
            *done = 1;
            return;
        }
        m->phase = 3;
        if (send_tlv_request(m, s->addr, XBUS_GROUP_FW, XBUS_TLV_FW_VERSION,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    case 3: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_FW_INFO, &val, &vlen) != 0 ||
            vlen != 4u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        uint16_t running = get_u16(&val[0]);
        m->fw_rollback_ver = get_u16(&val[2]);
        if (running != m->fw_version) {
            m->stats.fw_failures++;
            finish_op(m, XBUS_ERR_FW_VERIFY);
            *done = 1;
            return;
        }
        m->phase = 4;
        m->fw_hb_failures = 0;
        if (send_tlv_request(m, s->addr, XBUS_GROUP_ADMIN, XBUS_TLV_HEARTBEAT,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    case 4: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_HEARTBEAT_ACK, &val, &vlen) != 0 ||
            vlen != 1u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        if (val[0] == 0u) {
            finish_op(m, XBUS_OK);
            *done = 1;
            return;
        }
        m->fw_hb_failures++;
        if (m->fw_hb_failures >= XBUS_FW_HB_FAILURE_LIMIT) {
            m->phase = 5;
            if (send_tlv_request(m, s->addr, XBUS_GROUP_FW,
                                 XBUS_TLV_FW_ROLLBACK, NULL, 0, now_ms) != 0) {
                m->stats.fw_failures++;
                finish_op(m, XBUS_ERR_ARG);
                *done = 1;
            }
            return;
        }
        if (send_tlv_request(m, s->addr, XBUS_GROUP_ADMIN, XBUS_TLV_HEARTBEAT,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    case 5: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_FW_ROLLBACK_ACK, &val, &vlen) != 0 ||
            vlen != 1u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        m->phase = 6;
        if (send_tlv_request(m, s->addr, XBUS_GROUP_FW, XBUS_TLV_FW_VERSION,
                             NULL, 0, now_ms) != 0) {
            m->stats.fw_failures++;
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    default: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_FW_INFO, &val, &vlen) != 0 ||
            vlen != 4u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        uint16_t running = get_u16(&val[0]);
        if (running == m->fw_rollback_ver) {
            m->stats.fw_rollbacks++;
            finish_op(m, XBUS_ERR_FW_HB);
        } else {
            m->stats.fw_failures++;
            finish_op(m, XBUS_ERR_FW_VERIFY);
        }
        *done = 1;
        return;
    }
    }
}

static void handle_clock_read_rsp(xbus_master_t *m, xbus_slave_state_t *s,
                                  const uint8_t *buf, size_t len,
                                  uint64_t now_ms, int *done) {
    const uint8_t *val = NULL;
    size_t vlen = 0;
    if (xbus_tlv_find(buf, len, XBUS_TLV_CLOCK_VALUE, &val, &vlen) != 0 ||
        vlen != 4u) {
        finish_op(m, XBUS_ERR_PROTO);
        *done = 1;
        return;
    }
    int32_t slave_s = (int32_t)get_u32(val);
    int32_t master_s = (int32_t)(now_ms / 1000u);
    int32_t dev = slave_s - master_s;
    s->clock_dev_s = dev;
    if (dev > XBUS_CLOCK_DEV_THRESHOLD_S || dev < -XBUS_CLOCK_DEV_THRESHOLD_S) {
        s->alarm_count++;
        m->stats.clock_alarms++;
    }
    finish_op(m, XBUS_OK);
    *done = 1;
}

static void handle_probe_rsp(xbus_master_t *m, xbus_slave_state_t *s,
                             const uint8_t *buf, size_t len, uint64_t now_ms,
                             int *done) {
    const uint8_t *val = NULL;
    size_t vlen = 0;
    switch (m->phase) {
    case 0:
        if (xbus_tlv_find(buf, len, XBUS_TLV_HEARTBEAT_ACK, &val, &vlen) != 0 ||
            vlen != 1u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        if (val[0] != 0u) {
            s->probe_due_ms = now_ms + XBUS_PROBE_PERIOD_MS;
            finish_op(m, XBUS_ERR_FW_HB);
            *done = 1;
            return;
        }
        m->phase = 1;
        if (send_tlv_request(m, s->addr, XBUS_GROUP_ADMIN, XBUS_TLV_CLOCK_READ,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    case 1: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_CLOCK_VALUE, &val, &vlen) != 0 ||
            vlen != 4u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        int32_t dev = (int32_t)get_u32(val) - (int32_t)(now_ms / 1000u);
        s->clock_dev_s = dev;
        if (dev > XBUS_CLOCK_DEV_THRESHOLD_S || dev < -XBUS_CLOCK_DEV_THRESHOLD_S) {
            s->alarm_count++;
            m->stats.clock_alarms++;
        }
        /* Resync: unicast clock set with master epoch, then read back. */
        uint8_t body[4];
        put_u32(body, (uint32_t)(now_ms / 1000u));
        send_raw_tlv(m, s->addr, XBUS_GROUP_ADMIN, XBUS_TLV_CLOCK_SET, body,
                     sizeof(body), now_ms);
        m->phase = 2;
        if (send_tlv_request(m, s->addr, XBUS_GROUP_ADMIN, XBUS_TLV_CLOCK_READ,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    case 2: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_CLOCK_VALUE, &val, &vlen) != 0 ||
            vlen != 4u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        s->clock_dev_s = (int32_t)get_u32(val) - (int32_t)(now_ms / 1000u);
        m->phase = 3;
        if (send_tlv_request(m, s->addr, XBUS_GROUP_PARAM, XBUS_TLV_PARAM_READ,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    case 3: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_PARAM_VALUE, &val, &vlen) != 0 ||
            vlen != 2u * XBUS_MAX_PARAMS) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        uint16_t got[XBUS_MAX_PARAMS];
        for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
            got[i] = get_u16(&val[i * 2u]);
        }
        int mismatch = 0;
        if (s->has_shadow) {
            for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
                if (got[i] != s->shadow[i]) {
                    mismatch = 1;
                }
            }
        }
        if (!mismatch) {
            s->online = 1u;
            s->timeout_count = 0;
            memcpy(s->params, got, sizeof(s->params));
            m->stats.recoveries++;
            finish_op(m, XBUS_OK);
            *done = 1;
            return;
        }
        m->phase = 4;
        if (send_param_values(m, s->addr, s->shadow, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    case 4: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_PARAM_ACK, &val, &vlen) != 0 ||
            vlen != 1u) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        m->phase = 5;
        if (send_tlv_request(m, s->addr, XBUS_GROUP_PARAM, XBUS_TLV_PARAM_READ,
                             NULL, 0, now_ms) != 0) {
            finish_op(m, XBUS_ERR_ARG);
            *done = 1;
        }
        return;
    }
    default: {
        if (xbus_tlv_find(buf, len, XBUS_TLV_PARAM_VALUE, &val, &vlen) != 0 ||
            vlen != 2u * XBUS_MAX_PARAMS) {
            finish_op(m, XBUS_ERR_PROTO);
            *done = 1;
            return;
        }
        int match = 1;
        for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
            if (s->has_shadow && get_u16(&val[i * 2u]) != s->shadow[i]) {
                match = 0;
            }
        }
        if (!match) {
            finish_op(m, XBUS_ERR_PARAM_VERIFY);
            *done = 1;
            return;
        }
        s->online = 1u;
        s->timeout_count = 0;
        memcpy(s->params, s->shadow, sizeof(s->params));
        m->stats.recoveries++;
        finish_op(m, XBUS_OK);
        *done = 1;
        return;
    }
    }
}

static void handle_heartbeat_rsp(xbus_master_t *m, xbus_slave_state_t *s,
                                 const uint8_t *buf, size_t len, int *done) {
    const uint8_t *val = NULL;
    size_t vlen = 0;
    if (xbus_tlv_find(buf, len, XBUS_TLV_HEARTBEAT_ACK, &val, &vlen) != 0 ||
        vlen != 1u) {
        finish_op(m, XBUS_ERR_PROTO);
        *done = 1;
        return;
    }
    if (val[0] == 0u) {
        s->online = 1u;
        s->timeout_count = 0;
        finish_op(m, XBUS_OK);
    } else {
        finish_op(m, XBUS_ERR_FW_HB);
    }
    *done = 1;
}

static void deliver_response(xbus_master_t *m, const uint8_t *buf, size_t len,
                             uint64_t now_ms) {
    if (m->target >= m->slave_count && m->op != XBUS_OP_DISCOVER) {
        finish_op(m, XBUS_ERR_PROTO);
        return;
    }
    if (m->op == XBUS_OP_DISCOVER) {
        if (m->phase == 1) {
            const uint8_t *val = NULL;
            size_t vlen = 0;
            if (xbus_tlv_find(buf, len, XBUS_TLV_ASSIGN_ACK, &val, &vlen) == 0 &&
                vlen == 1u) {
                uint8_t idx = m->disc_assign_idx;
                if (val[0] == 0u && idx < m->slave_count) {
                    m->slaves[idx].addr = m->disc_new_addr;
                    m->slaves[idx].assigned_by_master = 1u;
                    m->slaves[idx].conflict = 0u;
                    m->slaves[idx].isolated = 0u;
                    m->disc_need_move[idx] = 0u;
                    rediscover_conflicts(m);
                } else {
                    m->stats.assign_failures++;
                    m->op_result = XBUS_ERR_TIMEOUT;
                    if (idx < m->slave_count) {
                        m->disc_need_move[idx] = 0u;
                    }
                }
                m->waiting = 0;
                discover_assign_next(m, now_ms);
                return;
            }
        }
        finish_op(m, XBUS_ERR_PROTO);
        return;
    }
    xbus_slave_state_t *s = &m->slaves[m->target];
    int done = 0;
    switch (m->op) {
    case XBUS_OP_COLLECT:
        handle_collect_rsp(m, s, buf, len, &done);
        break;
    case XBUS_OP_CLOCK_READ:
        handle_clock_read_rsp(m, s, buf, len, now_ms, &done);
        break;
    case XBUS_OP_PARAM_SET:
        handle_param_rsp(m, s, buf, len, now_ms, &done);
        break;
    case XBUS_OP_FW_UPDATE:
        handle_fw_rsp(m, s, buf, len, now_ms, &done);
        break;
    case XBUS_OP_PROBE:
        handle_probe_rsp(m, s, buf, len, now_ms, &done);
        break;
    case XBUS_OP_HEARTBEAT:
        handle_heartbeat_rsp(m, s, buf, len, &done);
        break;
    default:
        finish_op(m, XBUS_ERR_PROTO);
        done = 1;
        break;
    }
    (void)done;
    (void)now_ms;
}

static void on_frame(xbus_master_t *m, const xbus_frame_t *f, uint64_t now_ms) {
    if (!(f->ctrl & XBUS_CTRL_RESPONSE)) {
        return; /* masters only consume responses */
    }
    if (m->op == XBUS_OP_DISCOVER && m->phase == 0) {
        const uint8_t *val = NULL;
        size_t vlen = 0;
        if (XBUS_CTRL_GROUP(f->ctrl) == XBUS_GROUP_ADMIN &&
            xbus_tlv_find(f->payload, f->len, XBUS_TLV_SERIAL, &val, &vlen) == 0) {
            discover_add_serial(m, val, vlen);
        }
        return;
    }
    if (!m->waiting) {
        if (m->has_last_rsp_seq && XBUS_CTRL_SEQ(f->ctrl) == m->last_rsp_seq) {
            m->stats.duplicate_response++;
        }
        return;
    }
    if (XBUS_CTRL_GROUP(f->ctrl) != m->req_group) {
        return;
    }
    if (m->req_addr != XBUS_ADDR_BROADCAST && f->addr != m->req_addr) {
        return;
    }
    uint8_t seq = XBUS_CTRL_SEQ(f->ctrl);
    uint8_t more = (uint8_t)((f->ctrl & XBUS_CTRL_MORE) ? 1u : 0u);

    if (m->reasm_bad) {
        /* Group already discarded as out-of-order; ignore until retry. */
        if (seq == m->req_seq) {
            m->stats.duplicate_fragment++;
        }
        return;
    }
    if (!m->reasm_active) {
        if (more) {
            if (seq != m->req_seq) {
                m->stats.out_of_order++;
                m->reasm_bad = 1u;
                return;
            }
            m->reasm_active = 1u;
            m->reasm_count = 1u;
            m->reasm_expected = (uint8_t)((m->req_seq + 1u) & 0x0Fu);
            m->reasm_frag_len[0] = f->len;
            memcpy(m->reasm_frag[0], f->payload, f->len);
            m->reasm_got[0] = 1u;
            m->reasm_len = f->len;
            memcpy(m->reasm_buf, f->payload, f->len);
            m->reasm_last_ms = now_ms;
            return;
        }
        if (seq != m->req_seq) {
            if (m->has_last_rsp_seq && seq == m->last_rsp_seq) {
                m->stats.duplicate_response++;
            } else {
                m->stats.seq_mismatch++;
            }
            return;
        }
        m->waiting = 0;
        m->has_last_rsp_seq = 1u;
        m->last_rsp_seq = m->req_seq;
        deliver_response(m, f->payload, f->len, now_ms);
        return;
    }
    /* Reassembly active. */
    uint8_t idx = (uint8_t)((seq - m->req_seq) & 0x0Fu);
    if (idx == m->reasm_count) {
        if (m->reasm_len + f->len > XBUS_REASSEMBLY_BYTES) {
            m->stats.reassembly_timeout++;
            reset_reasm(m);
            return;
        }
        m->reasm_frag_len[idx] = f->len;
        memcpy(m->reasm_frag[idx], f->payload, f->len);
        m->reasm_got[idx] = 1u;
        memcpy(&m->reasm_buf[m->reasm_len], f->payload, f->len);
        m->reasm_len = (uint16_t)(m->reasm_len + f->len);
        m->reasm_count++;
        m->reasm_last_ms = now_ms;
        if (more) {
            m->reasm_expected = (uint8_t)((m->req_seq + m->reasm_count) & 0x0Fu);
            return;
        }
        m->reasm_active = 0;
        m->waiting = 0;
        m->has_last_rsp_seq = 1u;
        m->last_rsp_seq = m->req_seq;
        deliver_response(m, m->reasm_buf, m->reasm_len, now_ms);
        return;
    }
    if (idx < m->reasm_count) {
        m->stats.duplicate_fragment++;
        return;
    }
    m->stats.out_of_order++;
    reset_reasm(m);
    m->reasm_bad = 1u;
}

void xbus_master_feed_byte(xbus_master_t *m, uint8_t byte, uint64_t now_ms) {
    if (m == NULL) {
        return;
    }
    uint32_t before = m->parser.crc_errors;
    xbus_frame_t frame;
    int rc = xbus_parser_feed(&m->parser, byte, &frame);
    if (rc == 1) {
        on_frame(m, &frame, now_ms);
    } else if (rc < 0 && m->parser.crc_errors > before) {
        m->stats.crc_dropped++;
    }
}

void xbus_master_tick(xbus_master_t *m, uint64_t now_ms) {
    if (m == NULL) {
        return;
    }
    if (m->reasm_active &&
        now_ms - m->reasm_last_ms >= XBUS_REASSEMBLY_TIMEOUT_MS) {
        m->stats.reassembly_timeout++;
        m->reasm_active = 0; /* discard incomplete group; request retries */
    }
    if (m->op == XBUS_OP_IDLE) {
        for (uint8_t i = 0; i < m->slave_count; i++) {
            if (!m->slaves[i].online && now_ms >= m->slaves[i].probe_due_ms) {
                (void)start_probe_internal(m, i, now_ms);
                break;
            }
        }
        return;
    }
    if (m->op == XBUS_OP_DISCOVER && m->phase == 0) {
        if (now_ms >= m->deadline_ms) {
            discover_finalize(m, now_ms);
        }
        return;
    }
    if (!m->waiting) {
        return;
    }
    if (now_ms - m->sent_ms < XBUS_REQ_TIMEOUT_MS) {
        return;
    }
    if (m->retries < XBUS_MAX_RETRIES) {
        m->retries++;
        m->stats.retransmits++;
        reset_reasm(m);
        resend_request(m, now_ms);
        return;
    }
    m->stats.timeout_exhausted++;
    if (m->op == XBUS_OP_DISCOVER && m->phase == 1) {
        uint8_t idx = m->disc_assign_idx;
        m->stats.assign_failures++;
        m->op_result = XBUS_ERR_TIMEOUT;
        if (idx < m->slave_count) {
            m->disc_need_move[idx] = 0;
        }
        m->waiting = 0;
        discover_assign_next(m, now_ms);
        return;
    }
    probe_request_timeout(m, now_ms);
}

/* ---------- 持久化影子表（kv 模拟） ---------- */

void xbus_master_save_kv(const xbus_master_t *m, xbus_kv_t *kv) {
    if (m == NULL || kv == NULL) {
        return;
    }
    memset(kv, 0, sizeof(*kv));
    for (uint8_t i = 0; i < m->slave_count && kv->count < XBUS_MAX_SLAVES; i++) {
        if (m->slaves[i].addr == XBUS_ADDR_UNASSIGNED ||
            m->slaves[i].addr == XBUS_ADDR_BROADCAST) {
            continue;
        }
        uint8_t k = kv->count++;
        kv->entries[k].addr = m->slaves[i].addr;
        kv->entries[k].serial = m->slaves[i].serial;
        kv->entries[k].has_params = m->slaves[i].has_shadow;
        memcpy(kv->entries[k].params, m->slaves[i].shadow,
               sizeof(kv->entries[k].params));
    }
}

int xbus_master_restore_kv(xbus_master_t *m, const xbus_kv_t *kv,
                           uint64_t now_ms) {
    if (m == NULL || kv == NULL) {
        return XBUS_ERR_ARG;
    }
    if (m->op != XBUS_OP_IDLE) {
        return XBUS_ERR_BUSY;
    }
    m->slave_count = 0;
    memset(m->slaves, 0, sizeof(m->slaves));
    for (uint8_t i = 0; i < kv->count && i < XBUS_MAX_SLAVES; i++) {
        xbus_slave_state_t *s = &m->slaves[m->slave_count++];
        s->addr = kv->entries[i].addr;
        s->serial = kv->entries[i].serial;
        s->online = 1u;
        s->has_shadow = kv->entries[i].has_params;
        memcpy(s->shadow, kv->entries[i].params, sizeof(s->shadow));
        memcpy(s->params, kv->entries[i].params, sizeof(s->params));
        s->probe_due_ms = now_ms + XBUS_PROBE_PERIOD_MS;
    }
    return XBUS_OK;
}
