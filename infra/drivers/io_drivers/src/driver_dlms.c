/**
 * @file driver_dlms.c
 * @brief DLMS/COSEM over HDLC 驱动 —— 纯 codec（ADR-002 S3-c3）
 *
 * ## 点位标识：为什么用点位描述而不是 native_id
 *
 * DLMS 的一个点位是 **OBIS(6 字节) + class_id(2) + attribute_index(1)**，
 * 光 OBIS 就 48 位，`native_id`（uint32）装不下；扩到 64 位也不够（要 72 位）。
 *
 * 所以走 `point_desc` 通道：调用方把**这一个点**的描述递进来，
 * 驱动不查表、不反查、也不需要知道表里还有什么。
 *
 * ## 会话
 *
 * HDLC 建链 → COSEM 关联 → READY 是跨帧的状态机，放在驱动的持久上下文里
 * （`ctx_size`），`req_tick` 驱动它推进。这与 IEC104 的「请求级会话」不同。
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <uv.h>

#include "contract_data_types.h"
#include "dlms_codec.h"
#include "dlms_cosem.h"
#include "dlms_hdlc.h"
#include "driver_dlms.h"
#include "driver_dlms_security.h"
#include "driver_manager.h"
#include "edge_driver.h"
#include "edge_log.h"
#include "net_buf.h"

typedef enum {
    DLMS_SESSION_IDLE,
    DLMS_SESSION_HDLC_CONNECTING,
    DLMS_SESSION_COSEM_ASSOCIATING,
    DLMS_SESSION_READY,
    DLMS_SESSION_ERROR
} dlms_session_state_t;

/* 设备级会话（ctx_size）：跨帧状态，随 SessionManager 的会话存活 */
typedef struct {
    dlms_hdlc_manager_t hdlc;
    dlms_cosem_ctx_t cosem;
    net_buf_pool_t *pool; /* 解包重组用；on_init 时从 ctx->pool 取得 */
    dlms_session_state_t session_state;
    uint64_t last_step_ts;
    dlms_security_cfg_t sec;
    dlms_security_replay_t rx_replay;
    uint32_t tx_ic;
} dlms_session_t;

/* 请求级 scratch（req_priv_size）：只放"这一帧要读/写哪个点" */
typedef struct {
    dlms_point_t cur;
    bool cur_valid;
    bool is_write;
    uint8_t write_type;   /**< Data 类型标签（dlms_write_type_t） */
    double write_value;   /**< 写入值（raw） */
} dlms_req_t;

static int dlms_on_init(edge_driver_ctx_t *ctx) {
    if (!ctx || !ctx->priv) return -1;
    dlms_session_t *priv = (dlms_session_t *)ctx->priv;
    /* on_init 会 memset 整个会话；池是设备级配置，ctx->pool 为空时保留既有值 */
    net_buf_pool_t *saved_pool = priv->pool;
    memset(priv, 0, sizeof(*priv));
    priv->pool = ctx->pool ? ctx->pool : saved_pool;

    priv->hdlc.client_addr = 0x01;
    priv->hdlc.server_addr = 0x03;

    dlms_hdlc_reset(&priv->hdlc);
    dlms_cosem_reset(&priv->cosem);
    priv->session_state = DLMS_SESSION_IDLE;
    return 0;
}

int dlms_driver_set_security(edge_driver_ctx_t *ctx, const dlms_security_cfg_t *cfg) {
    if (!ctx || !ctx->priv || !cfg) return -1;
    if (cfg->key_len != 16 && cfg->key_len != 32) return -1;
    bool local_nonzero = false, peer_nonzero = false;
    for (size_t i = 0; i < 8; i++) {
        local_nonzero |= cfg->local_sys_title[i] != 0;
        peer_nonzero |= cfg->peer_sys_title[i] != 0;
    }
    if (!local_nonzero || !peer_nonzero) return -1;

    dlms_session_t *priv = (dlms_session_t *)ctx->priv;
    memset(&priv->sec, 0, sizeof(priv->sec));
    memcpy(priv->sec.ek, cfg->ek, cfg->key_len);
    priv->sec.key_len = cfg->key_len;
    memcpy(priv->sec.local_sys_title, cfg->local_sys_title, 8);
    memcpy(priv->sec.peer_sys_title, cfg->peer_sys_title, 8);
    priv->sec.provisioned = true;
    memset(&priv->rx_replay, 0, sizeof(priv->rx_replay));
    priv->tx_ic = 0;
    return 0;
}

/* ==================== 主站：组请求 ==================== */

static int dlms_req_prepare(void *priv_v, uint32_t slave_id, uint32_t point_id,
                            const void *meta_list, uint32_t meta_list_len,
                            const void *point_desc, size_t point_desc_len,
                              bool is_write, double value) {
    (void)slave_id;
    (void)point_id;
    (void)meta_list;
    (void)meta_list_len;
    dlms_req_t *priv = (dlms_req_t *)priv_v;
    if (!priv) return -1;

    /* 点位描述是必须的：DLMS 没有 native_id 可用的 32 位标识。
     * 尺寸不对就拒绝——void* 不校验长度就是隐患。 */
    if (!point_desc || point_desc_len != sizeof(dlms_point_t)) return -1;
    memcpy(&priv->cur, point_desc, sizeof(dlms_point_t));
    priv->cur_valid = true;

    priv->is_write = is_write;
    priv->write_type = 0;
    priv->write_value = 0.0;
    if (is_write) {
        /* 写还要知道值的 Data 类型：同一个 OBIS 在不同表上类型可能不同，
         * 驱动猜不了。类型/值域不合法就拒绝。 */
        if (priv->cur.class_id == 0) return -1;
        /* 类型是点位描述的一部分（同一个 OBIS 在不同表上类型可能不同），
         * 所以放在 point_desc 里而不是 meta_list（meta_list 是设备附加信息）。 */
        uint8_t type = priv->cur.data_type;
        if (type == 0) {
            LOG_WARN(LOG_CAT_IO, "DLMS: 写请求缺少 Data 类型描述");
            return -1;
        }
        if (type == DLMS_WRITE_LONG_UNSIGNED) {
            if (value < 0.0 || value > 65535.0) {
                LOG_WARN(LOG_CAT_IO, "DLMS: long-unsigned 越界 %.0f", value);
                return -1;
            }
        } else if (type == DLMS_WRITE_DOUBLE_LONG_UNSIGNED) {
            if (value < 0.0 || value > 4294967295.0) {
                LOG_WARN(LOG_CAT_IO, "DLMS: double-long-unsigned 越界 %.0f", value);
                return -1;
            }
        } else {
            LOG_WARN(LOG_CAT_IO, "DLMS: 不支持的 Data 类型 0x%02X", type);
            return -1;
        }
        priv->write_type = type;
        priv->write_value = value;
    }
    return 0;
}

static int dlms_req_encode(void *priv_v, void *session, net_buf_t *out) {
    dlms_req_t *req = (dlms_req_t *)priv_v;
    dlms_session_t *priv = (dlms_session_t *)session;
    if (!req || !priv || !out || !req->cur_valid) return -1;
    if (priv->session_state != DLMS_SESSION_READY) return -1;

    char obis_str[32];
    snprintf(obis_str, sizeof(obis_str), "%d.%d.%d.%d.%d.%d", req->cur.obis[0],
             req->cur.obis[1], req->cur.obis[2], req->cur.obis[3], req->cur.obis[4],
             req->cur.obis[5]);

    net_buf_t *apdu = net_buf_alloc(out->pool, 0);
    if (!apdu) return -1;

    int rc;
    if (!req->is_write) {
        rc = dlms_cosem_build_get_request(&priv->cosem, req->cur.class_id, obis_str,
                                          req->cur.attribute_index, NULL, apdu);
    } else {
        /* SET：Data = 类型标签 + 大端值。只编 prepare 校验过的两种类型。 */
        uint8_t data[8];
        size_t n = 0;
        data[n++] = req->write_type;
        if (req->write_type == DLMS_WRITE_LONG_UNSIGNED) {
            uint16_t v = (uint16_t)req->write_value;
            data[n++] = (uint8_t)(v >> 8);
            data[n++] = (uint8_t)(v & 0xFF);
        } else {
            uint32_t v = (uint32_t)req->write_value;
            data[n++] = (uint8_t)(v >> 24);
            data[n++] = (uint8_t)(v >> 16);
            data[n++] = (uint8_t)(v >> 8);
            data[n++] = (uint8_t)(v & 0xFF);
        }
        rc = dlms_cosem_build_set_request(&priv->cosem, req->cur.class_id, obis_str,
                                          req->cur.attribute_index, data, n, apdu);
    }

    if (rc == 0) dlms_hdlc_send_iframe(&priv->hdlc, apdu, out);
    net_buf_unref(apdu);
    return rc == 0 ? 0 : -1;
}

/* ==================== 主站：解应答 ==================== */

/* 标量整型转 double：大端字节序与 COSEM Data 一致；不支持的类型返回 -1 而不是静默 0。 */
static int _decode_scalar_to_double(const dlms_variant_t *var, double *out) {
    if (!var || !out) return -1;
    /* SET-Response 成功没有 Data 值（decode_response 归零 variant），不是错误 */
    if (var->type == DLMS_TYPE_NULL) {
        if (var->length != 0) return -1;
        *out = 0.0;
        return 0;
    }
    if (!var->payload) return -1;

    switch (var->type) {
        case DLMS_TYPE_UINT8:
        case DLMS_TYPE_ENUM:
            if (var->length < 1) return -1;
            *out = (double)var->payload[0];
            return 0;
        case DLMS_TYPE_INT8:
            if (var->length < 1) return -1;
            {
                int v = var->payload[0];
                if (v >= 0x80) v -= 0x100;
                *out = (double)v;
            }
            return 0;
        case DLMS_TYPE_UINT16: {
            if (var->length < 2) return -1;
            uint16_t u = (uint16_t)(((uint16_t)var->payload[0] << 8) | var->payload[1]);
            *out = (double)u;
            return 0;
        }
        case DLMS_TYPE_INT16: {
            if (var->length < 2) return -1;
            uint16_t u = (uint16_t)(((uint16_t)var->payload[0] << 8) | var->payload[1]);
            int32_t v = (int32_t)u;
            if (v >= 0x8000) v -= 0x10000;
            *out = (double)v;
            return 0;
        }
        case DLMS_TYPE_UINT32: {
            if (var->length < 4) return -1;
            uint32_t u = ((uint32_t)var->payload[0] << 24) |
                         ((uint32_t)var->payload[1] << 16) |
                         ((uint32_t)var->payload[2] << 8) | var->payload[3];
            *out = (double)u;
            return 0;
        }
        case DLMS_TYPE_INT32: {
            if (var->length < 4) return -1;
            uint32_t u = ((uint32_t)var->payload[0] << 24) |
                         ((uint32_t)var->payload[1] << 16) |
                         ((uint32_t)var->payload[2] << 8) | var->payload[3];
            int64_t v = (int64_t)u;
            if (v >= 0x80000000LL) v -= 0x100000000LL;
            *out = (double)v;
            return 0;
        }
        case DLMS_TYPE_UINT64: {
            if (var->length < 8) return -1;
            uint64_t u = 0;
            for (int i = 0; i < 8; i++) u = (u << 8) | var->payload[i];
            *out = (double)u;
            return 0;
        }
        case DLMS_TYPE_INT64: {
            if (var->length < 8) return -1;
            uint64_t u = 0;
            for (int i = 0; i < 8; i++) u = (u << 8) | var->payload[i];
            if (u & 0x8000000000000000ULL) {
                *out = -(double)(~u) - 1.0;
            } else {
                *out = (double)u;
            }
            return 0;
        }
        default:
            return -1;
    }
}

static int dlms_req_decode(void *priv_v, void *session, const uint8_t *buf, size_t len,
                           size_t *consumed, double *out_value) {
    (void)priv_v; /* 应答解析不需要"读哪个点"——序号与关联状态都在 session 里 */
    dlms_session_t *priv = (dlms_session_t *)session;
    if (!priv || !buf || !consumed) return -1;
    *consumed = 0;

    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, (void *)buf, len);
    nb.len = (uint16_t)len; /* init_with_data 只设 size */

    net_buf_t *apdu = NULL;
    int rc = dlms_hdlc_depacketize(&priv->hdlc, &nb, priv->pool, &apdu);
    *consumed = len - nb.len;
    if (rc == 1) return EDGE_ERR_INCOMPLETE; /* 不完整/分帧：只消耗了标志与完整分帧 */
    if (rc == 2) return EDGE_ERR_INCOMPLETE; /* 控制帧（如 UA）：tick 据 hdlc.state 推进 */
    if (rc < 0) {
        /* 坏帧：跳一格重找帧首，与 dlt698 一致 */
        *consumed = len > 0 ? 1 : 0;
        return EDGE_ERR_INCOMPLETE;
    }
    if (!apdu) return -1;

    if (priv->session_state == DLMS_SESSION_COSEM_ASSOCIATING) {
        int arc = dlms_cosem_parse_aare(&priv->cosem, &apdu->b);
        *consumed = len - nb.len;
        net_buf_unref(apdu);
        if (arc != 0) priv->session_state = DLMS_SESSION_IDLE; /* 别空等 10s 超时 */
        return EDGE_ERR_INCOMPLETE; /* 关联应答不是测量值 */
    }

    dlms_variant_t var;
    int drc = dlms_cosem_decode_response(&priv->cosem, &apdu->b, &var);
    *consumed = len - nb.len;
    if (drc != 0) {
        net_buf_unref(apdu);
        return -1;
    }

    double val = 0;
    if (_decode_scalar_to_double(&var, &val) != 0) {
        net_buf_unref(apdu);
        return -1;
    }
    net_buf_unref(apdu);
    if (out_value) *out_value = val; /* 标定归调用方 */
    return 0;
}

/* ==================== 从站：应答 ==================== */

/* 解 SET 的 Data 值（支持整数类型；越界即失败）。 */
static int _decode_set_value(struct net_buf_simple *b, double *out) {
    if (b->len < 1) return -1;
    uint8_t type = net_buf_simple_pull_u8(b);
    switch (type) {
        case DLMS_TYPE_UINT8:
            if (b->len < 1) return -1;
            *out = (double)net_buf_simple_pull_u8(b);
            return 0;
        case DLMS_TYPE_INT8:
            if (b->len < 1) return -1;
            *out = (double)(int8_t)net_buf_simple_pull_u8(b);
            return 0;
        case DLMS_TYPE_UINT16:
            if (b->len < 2) return -1;
            *out = (double)net_buf_simple_pull_be16(b);
            return 0;
        case DLMS_TYPE_INT16:
            if (b->len < 2) return -1;
            *out = (double)(int16_t)net_buf_simple_pull_be16(b);
            return 0;
        case DLMS_TYPE_UINT32:
            if (b->len < 4) return -1;
            *out = (double)net_buf_simple_pull_be32(b);
            return 0;
        case DLMS_TYPE_INT32:
            if (b->len < 4) return -1;
            *out = (double)(int32_t)net_buf_simple_pull_be32(b);
            return 0;
        default:
            return -1;
    }
}

static int dlms_req_slave_exchange(void *priv_v, void *session, const uint8_t *in, size_t in_len,
                                   const edge_slave_source_ops_t *src, void *src_ctx,
                                   net_buf_t *out, size_t *consumed) {
    (void)priv_v; /* HDLC 帧序号是跨帧状态，只能放 session */
    dlms_session_t *priv = (dlms_session_t *)session;
    if (!priv || !in || !out || !consumed) return -1;
    *consumed = 0;

    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, (void *)in, in_len);
    nb.len = (uint16_t)in_len;

    net_buf_pool_t *pool = priv->pool ? priv->pool : out->pool;
    net_buf_t *apdu_in = NULL;
    int rc = dlms_hdlc_depacketize(&priv->hdlc, &nb, pool, &apdu_in);
    *consumed = in_len - nb.len;
    if (rc == 1) {
        /* 不完整/分帧：等更多字节，不再盲目回 RR */
        return EDGE_ERR_INCOMPLETE;
    }
    if (rc == 2) {
        /* 控制帧：SNRM 回 UA；DISC/DM 重置 COSEM 且不应答 */
        uint8_t cu = (uint8_t)(priv->hdlc.last_ctrl & 0xEFu);
        if (cu == (0x93u & 0xEFu)) {
            dlms_hdlc_build_ua(&priv->hdlc, out);
        } else if (cu == (0x53u & 0xEFu) || cu == (0x1Fu & 0xEFu)) {
            dlms_cosem_reset(&priv->cosem);
        }
        return 0;
    }
    if (rc < 0 || !apdu_in) return -1;
    if (apdu_in->b.len < 1) {
        net_buf_unref(apdu_in);
        return -1;
    }

    uint8_t tag = apdu_in->b.data[0];
    bool secure = priv->cosem.security_level >= DLMS_SEC_AUTHENTICATED;
    if (tag == 0x21 || tag == 0x28) {
        if (!priv->sec.provisioned) {
            net_buf_unref(apdu_in);
            return -1;
        }
        dlms_security_level_t clevel = DLMS_SEC_NONE;
        int rrc = dlms_security_remove(apdu_in, &clevel, priv->sec.ek, priv->sec.key_len,
                                       priv->sec.peer_sys_title, &priv->rx_replay);
        if (rrc != 0 || apdu_in->b.len < 1) {
            net_buf_unref(apdu_in);
            return -1;
        }
        /* A frame may not negotiate below the session's security level; a
         * cleartext authenticated frame is not acceptable after -encrypted. */
        if (secure ? clevel < priv->cosem.security_level
                   : clevel < DLMS_SEC_AUTHENTICATED) {
            net_buf_unref(apdu_in);
            return -1;
        }
        tag = apdu_in->b.data[0];
    } else if (secure) {
        /* A secure association must never accept a plaintext APDU. */
        net_buf_unref(apdu_in);
        return -1;
    }
    net_buf_t *apdu_out = net_buf_alloc(out->pool, 0);
    if (!apdu_out) {
        net_buf_unref(apdu_in);
        return -1;
    }

    int build_rc = 0;
    if (tag == DLMS_SERVICE_AARQ) {
        if (dlms_cosem_parse_aarq(&priv->cosem, &apdu_in->b) != 0) {
            net_buf_unref(apdu_in);
            net_buf_unref(apdu_out);
            return -1;
        }
        build_rc = dlms_cosem_build_aare(&priv->cosem, apdu_out);
    } else if (tag == DLMS_SERVICE_GET_REQUEST || tag == DLMS_SERVICE_SET_REQUEST) {
        uint8_t req_tag = 0;
        uint16_t cid = 0;
        uint8_t obis[6] = {0};
        uint8_t attr = 0;
        if (dlms_cosem_parse_request(&priv->cosem, &apdu_in->b, &req_tag, &cid, obis, &attr) != 0) {
            net_buf_unref(apdu_in);
            net_buf_unref(apdu_out);
            return -1;
        }

        /* 安全策略：OBIS 首字节为 1 表示受保护对象，未认证不给读 */
        if (obis[0] == 1 && priv->cosem.security_level < DLMS_SEC_AUTHENTICATED) {
            LOG_WARN(LOG_CAT_IO, "DLMS: 未认证访问受保护对象 %d.%d...", obis[0], obis[1]);
            net_buf_unref(apdu_in);
            net_buf_unref(apdu_out);
            return -1;
        }

        dlms_point_t pt;
        memset(&pt, 0, sizeof(pt));
        memcpy(pt.obis, obis, 6);
        pt.class_id = cid;
        pt.attribute_index = attr;

        if (req_tag == DLMS_SERVICE_GET_REQUEST) {
            edge_point_value_t v;
            memset(&v, 0, sizeof(v));
            uint16_t rv = 0;
            /* point_id 传 0：DLMS 的点位标识全在描述里 */
            if (src && src->resolve && src->resolve(src_ctx, 0, &pt, sizeof(pt), &v) == 0) {
                rv = (uint16_t)v.raw;
            }
            build_rc = dlms_cosem_build_get_response(&priv->cosem, DLMS_TYPE_UINT16, &rv, 2,
                                                     apdu_out);
        } else {
            /* SET：访问选择字节后是 Data；selector 00 才接受写值 */
            uint8_t result = 3; /* read-write-denied / 格式错误 */
            if (apdu_in->b.len >= 1) {
                uint8_t selector = net_buf_simple_pull_u8(&apdu_in->b);
                if (selector == 0x00) {
                    double val = 0.0;
                    if (_decode_set_value(&apdu_in->b, &val) == 0) {
                        int accept_rc = (src && src->accept)
                                            ? src->accept(src_ctx, 0, val)
                                            : -1;
                        result = (accept_rc == 0) ? 0 : 3;
                    }
                }
            }
            build_rc = dlms_cosem_build_set_response(&priv->cosem, result, apdu_out);
        }
    }

    if (build_rc != 0) {
        net_buf_unref(apdu_in);
        net_buf_unref(apdu_out);
        return -1;
    }

    if (apdu_out->b.len > 0) {
        if (priv->cosem.security_level >= DLMS_SEC_AUTHENTICATED) {
            if (!priv->sec.provisioned || priv->tx_ic == UINT32_MAX) {
                net_buf_unref(apdu_in);
                net_buf_unref(apdu_out);
                return -1;
            }
            uint32_t next_ic = priv->tx_ic + 1;
            int arc = dlms_security_apply(apdu_out, priv->cosem.security_level, next_ic,
                                          priv->sec.ek, priv->sec.key_len,
                                          priv->sec.local_sys_title);
            if (arc != 0) {
                net_buf_unref(apdu_in);
                net_buf_unref(apdu_out);
                return -1;
            }
            priv->tx_ic = next_ic;
        }
        dlms_hdlc_send_iframe(&priv->hdlc, apdu_out, out);
    }

    net_buf_unref(apdu_in);
    net_buf_unref(apdu_out);
    return 0;
}

/* ==================== 会话推进 ==================== */

static int dlms_req_tick(void *priv_v, const edge_north_source_ops_t *src, void *src_ctx,
                    const edge_slave_source_ops_t *slave, void *slave_ctx,
                    net_buf_pool_t *pool, net_buf_t **out_tx) {
    (void)slave; /* 这一路只发北向报文，不用从站端口 */
    (void)slave_ctx;
    (void)src;
    (void)src_ctx;
    dlms_session_t *priv = (dlms_session_t *)priv_v;
    if (!priv || !pool || !out_tx) return -1;

    uint64_t now = uv_hrtime() / 1000000;

    switch (priv->session_state) {
        case DLMS_SESSION_IDLE:
            *out_tx = net_buf_alloc(pool, 0);
            if (!*out_tx) return -1;
            dlms_hdlc_build_snrm(&priv->hdlc, *out_tx);
            priv->session_state = DLMS_SESSION_HDLC_CONNECTING;
            priv->last_step_ts = now;
            return 0;

        case DLMS_SESSION_HDLC_CONNECTING:
            if (priv->hdlc.state == HDLC_STATE_CONNECTED) {
                net_buf_t *apdu = net_buf_alloc(pool, 0);
                if (!apdu) return -1;
                *out_tx = net_buf_alloc(pool, 0);
                if (!*out_tx) {
                    net_buf_unref(apdu);
                    return -1;
                }
                dlms_cosem_build_aarq(&priv->cosem, apdu);
                dlms_hdlc_send_iframe(&priv->hdlc, apdu, *out_tx);
                net_buf_unref(apdu);
                priv->session_state = DLMS_SESSION_COSEM_ASSOCIATING;
                priv->last_step_ts = now;
                return 0;
            }
            if (now - priv->last_step_ts > 5000) {
                dlms_hdlc_reset(&priv->hdlc);
                priv->session_state = DLMS_SESSION_IDLE;
            }
            break;

        case DLMS_SESSION_COSEM_ASSOCIATING:
            if (priv->cosem.state == COSEM_STATE_ASSOCIATED) {
                priv->session_state = DLMS_SESSION_READY;
                LOG_INFO(LOG_CAT_IO, "DLMS: 会话就绪");
            } else if (now - priv->last_step_ts > 10000) {
                dlms_hdlc_reset(&priv->hdlc);
                dlms_cosem_reset(&priv->cosem);
                priv->session_state = DLMS_SESSION_IDLE;
            }
            break;

        case DLMS_SESSION_READY:
            /* 保活：空闲 30s 发 RR */
            if (now - priv->last_step_ts > 30000) {
                *out_tx = net_buf_alloc(pool, 0);
                if (!*out_tx) return -1;
                dlms_hdlc_build_rr(&priv->hdlc, *out_tx);
                priv->last_step_ts = now;
                return 0;
            }
            break;

        default:
            break;
    }
    return -1;
}

const edge_driver_t dlms_driver = {
    .name = "DLMS",
    .ctx_size = sizeof(dlms_session_t),      /* 会话是跨帧状态，必须持久 */
    .req_priv_size = sizeof(dlms_req_t),    /* 请求 scratch 只放这一个点 */
    .on_init = dlms_on_init,
    .req_prepare = dlms_req_prepare,
    .req_encode = dlms_req_encode,
    .req_decode = dlms_req_decode,
    .req_slave_exchange = dlms_req_slave_exchange,
    .req_tick = dlms_req_tick,
};


/* File-local prototypes. */
int dlms_driver_register(driver_manager_t *mgr);
int dlms_driver_register(driver_manager_t *mgr) {    return driver_manager_register(mgr, &dlms_driver);
}
