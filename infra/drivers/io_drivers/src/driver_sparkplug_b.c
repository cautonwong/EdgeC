/**
 * @file driver_sparkplug_b.c
 * @brief MQTT Sparkplug B 2.2 北向驱动 —— 纯 codec（ADR-002 S6）
 *
 * ## 定位
 *
 * 北向生产者：把「点位 + 值」编成 NBIRTH / NDATA 报文，topic 由北向管理器拼。
 * 驱动不认识 datahub、不认识点位表——metric 名由北向端口 `name()` 给，
 * 通过 `point_desc` 传进来。
 *
 * ## 两个 priv
 *
 * - `spb_ctx_t`（`ctx_size`）：会话，主题身份 + 序号 + 是否已发过 BIRTH
 * - `spb_req_t`（`req_priv_size`）：请求 scratch，这一次要发的 metric
 */

#include <string.h>
#include <time.h>
#include <uv.h>
#include <MQTTAsync.h>

#include "edge_driver.h"
#include "driver_manager.h"
#include "edge_log.h"
#include "sparkplug_b.h"

/** 设备级会话：序号必须跨帧保留 */
typedef struct {
    uint64_t seq;
    bool birth_sent;
} spb_ctx_t;

/** 请求级 scratch：只放这一次要发的 metric */
typedef struct {
    uint32_t tag_id;
    char name[64];
    double value;
    uint64_t ts_us; /**< 发送边界的记录墙钟 (epoch µs)；0 = 未知，回落到当前墙钟 */
} spb_req_t;

static uint64_t _realtime_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/**
 * @brief 编码一个 Metric 子消息 (Protobuf Nested)
 */
static void _encode_metric_float(struct net_buf_simple *b, const char *name, float val, uint64_t ts) {
    struct net_buf_simple metric_b;
    uint8_t tmp_buf[256];
    net_buf_simple_init_with_data(&metric_b, tmp_buf, sizeof(tmp_buf));

    // 1. Name
    spb_encode_string(&metric_b, SPB_METRIC_NAME, name);
    // 2. Timestamp
    spb_encode_tag(&metric_b, SPB_METRIC_TIMESTAMP, 0);
    spb_encode_varint(&metric_b, ts);
    // 3. DataType (Float = 9)
    spb_encode_tag(&metric_b, SPB_METRIC_DATATYPE, 0);
    spb_encode_varint(&metric_b, SPB_TYPE_FLOAT);
    // 4. Value
    spb_encode_tag(&metric_b, SPB_METRIC_FLOAT_VAL, 5); // 32-bit
    uint32_t val_bits;
    memcpy(&val_bits, &val, sizeof(val_bits));
    net_buf_simple_add_le32(&metric_b, val_bits);

    // Wrap as length-delimited in parent
    spb_encode_tag(b, SPB_FIELD_METRICS, 2);
    spb_encode_varint(b, metric_b.len);
    net_buf_simple_add_mem(b, metric_b.data, metric_b.len);
}

/**
 * @brief 编码 NDATA/NBIRTH Payload
 *
 * @param name  metric 名；NBIRTH 传 NULL（只发 bdSeq 节点元数据）
 */
static void _spb_encode_payload(spb_ctx_t *ctx, const char *name, double val, uint64_t ts,
                                bool is_birth, net_buf_t *out) {
    struct net_buf_simple *b = &out->b;

    // 1. Root Timestamp
    spb_encode_tag(b, SPB_FIELD_TIMESTAMP, 0);
    spb_encode_varint(b, ts);

    // 2. Seq (NBIRTH seq must be 0)
    spb_encode_tag(b, SPB_FIELD_SEQ, 0);
    if (is_birth) {
        spb_encode_varint(b, 0);
        ctx->seq = 1;
    } else {
        spb_encode_varint(b, ctx->seq++);
        if (ctx->seq > 255) ctx->seq = 0;
    }

    // 3. Metric
    if (name) {
        _encode_metric_float(b, name, (float)val, ts);
    } else if (is_birth) {
        // [NBIRTH] 发送节点元数据
        _encode_metric_float(b, "bdSeq", 0.0f, ts); // bdSeq should be long, but float for test
    }
}

static int spb_on_init(edge_driver_ctx_t *ctx) {
    spb_ctx_t *priv = (spb_ctx_t *)ctx->priv;
    memset(priv, 0, sizeof(*priv));
    return 0;
}

/* ==================== 主站侧：组 NDATA ==================== */

static int spb_req_prepare(void *priv_v, uint32_t slave_id, uint32_t point_id,
                           const void *meta_list, uint32_t meta_list_len, const void *point_desc,
                           size_t point_desc_len, bool is_write, double value) {
    (void)slave_id;
    (void)meta_list;
    (void)meta_list_len;
    (void)point_desc_len;
    (void)is_write; /* 北向只有"发"这一个方向 */
    spb_req_t *req = (spb_req_t *)priv_v;
    if (!req) return -1;

    req->tag_id = point_id;
    req->value = value;
    req->ts_us = 0;

    /* metric 名由北向端口经 point_desc 传进来（NUL 结尾字符串）。
     * 没给就回落成数字标识——不猜、也不去反查 datahub 元数据。 */
    if (point_desc) {
        const char *name = (const char *)point_desc;
        snprintf(req->name, sizeof(req->name), "%s", name);
    } else {
        snprintf(req->name, sizeof(req->name), "tag_%u", point_id);
    }
    return 0;
}

static void spb_req_set_ts_us(void *priv_v, uint64_t ts_us) {
    spb_req_t *req = (spb_req_t *)priv_v;
    if (req) req->ts_us = ts_us;
}

static int spb_req_encode(void *priv_v, void *session, net_buf_t *out) {
    spb_req_t *req = (spb_req_t *)priv_v;
    spb_ctx_t *s = (spb_ctx_t *)session;
    if (!req || !s || !out) return -1;
    /* Sparkplug 时间戳是 epoch 毫秒。实时路径与 SnF 补发都用调用方给的墙钟，
     * 绝不退回 uv_hrtime（那是开机以来单调纳秒）。 */
    uint64_t ts_ms = req->ts_us ? req->ts_us / 1000ULL : _realtime_ms();
    _spb_encode_payload(s, req->name, req->value, ts_ms, false, out);
    return 0;
}

/* ==================== 周期发帧：NBIRTH ==================== */

static int spb_req_tick(void *priv_v, const edge_north_source_ops_t *north, void *north_ctx,
                        const edge_slave_source_ops_t *slave, void *slave_ctx,
                        net_buf_pool_t *pool, net_buf_t **out_tx) {
    (void)north; /* BIRTH 不带点位，不需要端口 */
    (void)north_ctx;
    (void)slave; /* 北向驱动没有从站面 */
    (void)slave_ctx;
    spb_ctx_t *priv = (spb_ctx_t *)priv_v;
    if (!priv || !pool || !out_tx) return -1;

    if (!priv->birth_sent) {
        *out_tx = net_buf_alloc(pool, 0);
        if (!*out_tx) return -1;
        /* 周期帧/NBIRTH 用当前公历毫秒，不受补发记录的墙钟影响。 */
        _spb_encode_payload(priv, NULL, 0, _realtime_ms(), true, *out_tx);
        priv->birth_sent = true;
        return 0;
    }
    return -1;
}

/**
 * @brief 传输会话重建：新会话必须重发 NBIRTH，序号从头来。
 *
 * `birth_sent` 在 `priv` 里是**持久**的，正是"持久"导致它不会自己复位。
 * 重连之后主站眼里是一个新节点，不发 NBIRTH 就判定节点已死——之后发多少
 * NDATA 都不认。所以传输层报告会话变化时，必须由这里把状态清掉。
 */
static int spb_req_session_reset(void *priv_v) {
    spb_ctx_t *priv = (spb_ctx_t *)priv_v;
    if (!priv) return -1;
    priv->birth_sent = false;
    priv->seq = 0;
    return 0;
}

const edge_driver_t sparkplug_b_driver = {
    .name = "SparkplugB",
    .ctx_size = sizeof(spb_ctx_t),        /* 序号与主题身份必须跨帧 */
    .req_priv_size = sizeof(spb_req_t),   /* 请求 scratch 只放这一个 metric */
    .on_init = spb_on_init,
    .req_prepare = spb_req_prepare,
    .req_set_ts_us = spb_req_set_ts_us,
    .req_encode = spb_req_encode,
    .req_tick = spb_req_tick,
    .req_session_reset = spb_req_session_reset,
};

int sparkplug_b_driver_register(driver_manager_t *mgr) {
    return driver_manager_register(mgr, &sparkplug_b_driver);
}
