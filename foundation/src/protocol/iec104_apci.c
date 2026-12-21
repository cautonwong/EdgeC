/**
 * @file iec104_apci.c
 * @brief IEC 104 应用规约控制信息 (APCI) 实现 (Phase 5 Task 5 - Sliding Window)
 */

#include "iec104_apci.h"

#include <string.h>
#include <time.h>

#include "edge_common_types.h"
#include "protocol_log.h"

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000;
}

struct iec104_apci_mgr {
    iec104_state_t state;

    // 序列号维护
    uint16_t ns;       /**< 发送序列号 N(S) */
    uint16_t nr;       /**< 接收序列号 N(R) */
    uint16_t acked_nr; /**< 上次对方确认到的序列号 */

    // 滑窗控制 (k, w 因子)
    uint16_t k; /**< 最大未确认发送 I 帧数 (默认 12) */
    uint16_t w; /**< 最大未确认接收 I 帧数 (默认 8) */

    // 定时器 (t0, t1, t2, t3)
    uint64_t t1_start_ts; /**< I 帧发送时间戳 (用于 t1 超时监测) */
    uint64_t t2_start_ts; /**< 未确认接收 I 帧时间戳 (用于 t2 自动发 S 帧) */
    uint64_t t3_start_ts; /**< 空闲链路时间戳 (用于 t3 发送 TESTFR) */

    // 发送备份队列 (用于重发，逻辑上暂由 Engine 协助)
    net_buf_t *unacked_frames[32];
    edge_clock_port_t clock; /**< mono_ns == NULL 时回退 CLOCK_MONOTONIC */
};

_Static_assert(sizeof(struct iec104_apci_mgr) <= sizeof(iec104_apci_mgr_storage_t),
               "iec104_apci_mgr_storage_t size is insufficient");

static uint64_t _now_ms(const iec104_apci_mgr_t *mgr) {
    if (mgr && mgr->clock.mono_ns) {
        return mgr->clock.mono_ns(mgr->clock.ctx) / 1000000ull;
    }
    return monotonic_ms();
}

static bool _release_frame(iec104_apci_mgr_t *mgr, int slot) {
    if (!mgr->unacked_frames[slot]) return false;
    net_buf_unref(mgr->unacked_frames[slot]);
    mgr->unacked_frames[slot] = NULL;
    return true;
}

static void _reclaim_acked_frames(iec104_apci_mgr_t *mgr, uint16_t nr) {
    // 处理回绕情况下的序号比较 (RFC 风格或简单的 15位对齐比较)
    uint16_t current_nr = mgr->acked_nr;
    int reclaimed = 0;

    while (current_nr != nr) {
        int slot = current_nr % 32;
        if (_release_frame(mgr, slot)) reclaimed++;
        current_nr = (uint16_t)((current_nr + 1) & 0x7FFF);

        // 安全限制，防止死循环
        if (reclaimed > 32) break;
    }

    mgr->acked_nr = nr;

    // 如果所有发送的 I 帧都已确认，停止 t1 计时
    if (mgr->acked_nr == mgr->ns) {
        mgr->t1_start_ts = 0;
    } else {
        // 如果还有未确认的，重置 t1 为当前时间（或者保持原有起始时间以防长时间未回）
        // 标准 104 建议保持第一个未确认包的时间戳
    }
}

iec104_apci_mgr_t *iec104_apci_mgr_create_in(iec104_apci_mgr_storage_t *store) {
    if (!store) {
        return NULL;
    }
    iec104_apci_mgr_t *mgr = (iec104_apci_mgr_t *)store->raw;
    iec104_apci_init(mgr);
    return mgr;
}

iec104_state_t iec104_apci_get_state(const iec104_apci_mgr_t *mgr) {
    return mgr ? mgr->state : IEC104_STATE_DISCONNECTED;
}

void iec104_apci_set_state(iec104_apci_mgr_t *mgr, iec104_state_t state) {
    if (mgr) {
        mgr->state = state;
        /* STARTDT 成功即进入空闲计时：此后即使没发过 I 帧，20s 无活动也要
         * 主动 TESTFR，否则从站在无数据链路上永远不保活。 */
        if (state == IEC104_STATE_CONNECTED) mgr->t3_start_ts = _now_ms(mgr);
    }
}

uint16_t iec104_apci_get_ns(const iec104_apci_mgr_t *mgr) {
    return mgr ? mgr->ns : 0;
}

uint16_t iec104_apci_get_nr(const iec104_apci_mgr_t *mgr) {
    return mgr ? mgr->nr : 0;
}

void iec104_apci_set_nr(iec104_apci_mgr_t *mgr, uint16_t nr) {
    if (mgr) {
        mgr->nr = nr;
        /* 收到 I 帧就欠一个确认：t2 到期还没有回 I 帧（I 帧自带 N(R)）就补 S 帧。
         * 以前这里不置位，t2 永远是 0，S 帧从不发出。 */
        if (mgr->t2_start_ts == 0) mgr->t2_start_ts = _now_ms(mgr);
    }
}

void iec104_apci_init(iec104_apci_mgr_t *mgr) {
    if (!mgr) return;
    memset(mgr, 0, sizeof(struct iec104_apci_mgr));
    mgr->state = IEC104_STATE_DISCONNECTED;
    mgr->k = 12;
    mgr->w = 8;
}

void iec104_apci_set_clock(iec104_apci_mgr_t *mgr, edge_clock_port_t clock) {
    if (!mgr) return;
    if (!clock.mono_ns) {
        memset(&mgr->clock, 0, sizeof(mgr->clock));
        return;
    }
    mgr->clock = clock;
}

void iec104_apci_release_unacked(iec104_apci_mgr_t *mgr) {
    if (!mgr) return;
    edge_clock_port_t clock = mgr->clock;
    for (size_t i = 0; i < sizeof(mgr->unacked_frames) / sizeof(mgr->unacked_frames[0]); i++) {
        _release_frame(mgr, (int)i);
    }
    /* 序号必须从 0 重来：新主站接管后不认上一会话的 N(S)/N(R) */
    iec104_apci_init(mgr);
    mgr->clock = clock;
}

static void _build_apci_header(uint8_t *p, uint8_t len, uint16_t control1, uint16_t control2) {
    p[0] = 0x68;
    p[1] = len;
    p[2] = (uint8_t)(control1 & 0xFF);
    p[3] = (uint8_t)(control1 >> 8);
    p[4] = (uint8_t)(control2 & 0xFF);
    p[5] = (uint8_t)(control2 >> 8);
}

int iec104_apci_build_u(iec104_u_type_t type, net_buf_t *out) {
    struct net_buf_simple *b = &out->b;
    net_buf_simple_reset(b);
    uint8_t *p = net_buf_simple_add(b, 6);

    uint16_t c1 = 0;
    switch (type) {
        case IEC104_U_STARTDT_ACT:
            c1 = 0x0007;
            break;
        case IEC104_U_STARTDT_CON:
            c1 = 0x000B;
            break;
        case IEC104_U_STOPDT_ACT:
            c1 = 0x0013;
            break;
        case IEC104_U_STOPDT_CON:
            c1 = 0x0023;
            break;
        case IEC104_U_TESTFR_ACT:
            c1 = 0x0043;
            break;
        case IEC104_U_TESTFR_CON:
            c1 = 0x0083;
            break;
    }
    _build_apci_header(p, 4, c1, 0);
    return 0;
}

int iec104_apci_parse_frame(const uint8_t *buf, size_t len, iec104_apci_frame_t *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (len == 0) return 1;
    if (!buf) return -1;
    if (buf[0] != 0x68) return -1;
    if (len < 2) return 1;
    size_t apci_len = buf[1];
    if (apci_len < 4 || apci_len > 253) return -1;
    size_t frame_len = apci_len + 2;
    if (len < frame_len) return 1;
    if (len != frame_len) return -1;

    uint16_t ctrl1 = (uint16_t)(buf[2] | ((uint16_t)buf[3] << 8));
    uint16_t ctrl2 = (uint16_t)(buf[4] | ((uint16_t)buf[5] << 8));
    if ((ctrl1 & 0x0001u) == 0u) {
        if ((ctrl2 & 0x0001u) != 0u) return -1;
        if (apci_len <= 4u) return -1;
        out->format = IEC104_FRAME_I;
        out->ns = (uint16_t)(ctrl1 >> 1);
        out->nr = (uint16_t)(ctrl2 >> 1);
        out->asdu = buf + 6;
        out->asdu_len = apci_len - 4u;
        return 0;
    }
    if (ctrl1 == 0x0001u) {
        if ((ctrl2 & 0x0001u) != 0u || apci_len != 4u) return -1;
        out->format = IEC104_FRAME_S;
        out->nr = (uint16_t)(ctrl2 >> 1);
        return 0;
    }
    if ((ctrl1 & 0x0003u) == 0x0003u) {
        if (ctrl2 != 0u || apci_len != 4u) return -1;
        out->format = IEC104_FRAME_U;
        switch (ctrl1) {
            case 0x0007u:
                out->u_type = IEC104_U_STARTDT_ACT;
                break;
            case 0x000Bu:
                out->u_type = IEC104_U_STARTDT_CON;
                break;
            case 0x0013u:
                out->u_type = IEC104_U_STOPDT_ACT;
                break;
            case 0x0023u:
                out->u_type = IEC104_U_STOPDT_CON;
                break;
            case 0x0043u:
                out->u_type = IEC104_U_TESTFR_ACT;
                break;
            case 0x0083u:
                out->u_type = IEC104_U_TESTFR_CON;
                break;
            default:
                return -1;
        }
        return 0;
    }
    return -1;
}

int iec104_apci_build_s(iec104_apci_mgr_t *mgr, net_buf_t *out) {
    struct net_buf_simple *b = &out->b;
    net_buf_simple_reset(b);
    uint8_t *p = net_buf_simple_add(b, 6);

    _build_apci_header(p, 4, 0x0001, (uint16_t)(mgr->nr << 1));

    // 发送 S 帧后，重置 t2 计时；链路有活动，t3 空闲计时也从头算
    mgr->t2_start_ts = 0;
    mgr->t3_start_ts = _now_ms(mgr);
    return 0;
}

int iec104_apci_handle_nr(iec104_apci_mgr_t *mgr, uint16_t nr) {
    if (!mgr || nr > 0x7FFFu) return -1;
    uint16_t unacked = (uint16_t)((mgr->ns - mgr->acked_nr + 0x8000u) & 0x7FFFu);
    uint16_t delta = (uint16_t)((nr - mgr->acked_nr + 0x8000u) & 0x7FFFu);
    if (delta > unacked) return -1;
    _reclaim_acked_frames(mgr, nr);
    return 0;
}

void iec104_apci_note_activity(iec104_apci_mgr_t *mgr) {
    if (mgr) mgr->t3_start_ts = _now_ms(mgr);
}

int iec104_apci_wrap_i(iec104_apci_mgr_t *mgr, net_buf_t *asdu) {
    size_t asdu_len = asdu->b.len;
    if (asdu_len > 249) return -1;

    // 1. 检查发送滑窗 (k 因子)
    uint16_t unacked_count = (uint16_t)((mgr->ns - mgr->acked_nr + 0x8000) & 0x7FFF);
    if (unacked_count >= mgr->k) {
        return EDGE_ERR_BUSY;
    }

    // 2. 封包
    uint8_t *p = net_buf_push(asdu, 6);
    uint16_t c1 = (uint16_t)(mgr->ns << 1);
    uint16_t c2 = (uint16_t)(mgr->nr << 1);
    _build_apci_header(p, (uint8_t)(asdu_len + 4), c1, c2);

    // 3. 备份用于重发
    int slot = mgr->ns % 32;
    if (mgr->unacked_frames[slot]) net_buf_unref(mgr->unacked_frames[slot]);
    mgr->unacked_frames[slot] = net_buf_ref(asdu);

    // 4. 时序与序号
    uint64_t now = _now_ms(mgr);
    if (mgr->t1_start_ts == 0) mgr->t1_start_ts = now;
    mgr->t3_start_ts = now;
    /* 这个 I 帧的 N(R) 已经确认了收到的 I 帧，不需要再补 S 帧 */
    mgr->t2_start_ts = 0;
    mgr->ns = (uint16_t)((mgr->ns + 1) & 0x7FFF);

    return 0;
}

iec104_apci_event_t iec104_apci_tick(iec104_apci_mgr_t *mgr, uint64_t now) {
    if (mgr->state == IEC104_STATE_DISCONNECTED) return IEC104_EVENT_NONE;

    // 1. t1 监测 (15s)
    /* t1 到期先返回，t2/t3 分支在其后判。T1_TIMEOUT 由 driver_iec104 消费：
     * close_link 断开客户端并把会话复位为 DISCONNECTED，因此 t1 不会一直遮蔽
     * t2/t3。 */
    if (mgr->t1_start_ts > 0 && (now - mgr->t1_start_ts) > 15000) {
        return IEC104_EVENT_T1_TIMEOUT;
    }

    // 2. t2 监测与 w 因子 (10s 或未确认包数达到 w)
    // 注意：w 因子判定通常在 handle_rx 中做，tick 中只看时间
    if (mgr->t2_start_ts > 0 && (now - mgr->t2_start_ts) > 10000) {
        return IEC104_EVENT_SEND_S;
    }

    // 3. t3 监测 (20s)
    if (mgr->t3_start_ts > 0 && (now - mgr->t3_start_ts) > 20000) {
        mgr->t3_start_ts = now;
        return IEC104_EVENT_SEND_TESTFR;
    }

    return IEC104_EVENT_NONE;
}