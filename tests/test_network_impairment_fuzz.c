/**
 * @file test_network_impairment_fuzz.c
 * @brief #134 弱网抗扰确定性等价物（CI 可回归，不依赖 tc-netem/root/真实网络）
 *
 * 覆盖四协议（Modbus RTU/TCP、IEC104 APCI、MQTT 裸 JSON、xbus 流式帧）：
 *   - 确定性 xorshift32 PRNG（固定种子，EDGE_IMPAIR_SEED 可覆盖）
 *   - caller-allocated 损伤引擎 impair_create_in(storage, cfg)，零堆分配
 *   - 损伤类型：10% 丢包、虚拟时钟延迟/抖动队列（<=500ms）、乱序、
 *     分片/截断、噪声/字节翻转、断链重连；每类均有 stats 计数
 *   - 金帧 -> 损伤流 -> 金帧再通；fail-closed 断言；半包与噪声专项
 *   - 四协议合计注入 >= 100,000 次（逐次计数并断言）
 *
 * 只测不改：本文件不修改任何生产代码。
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "iec104_apci.h"
#include "modbus_codec.h"
#include "mqtt_json_codec.h"
#include "net_buf.h"
#include "xbus.h"

/* --- 确定性参数 --------------------------------------------------------- */
#define IMPAIR_DEFAULT_SEED 0x134F00D5u
#define IMPAIR_LOOP_ITERS 26000u
#define IMPAIR_QUEUE_CAP 96u
#define IMPAIR_MAX_FRAME 128u
#define IMPAIR_MAX_NOISE 16u
#define IMPAIR_MAX_FRAGMENTS 8u
#define IMPAIR_MAX_DELAY_MS 500u
#define IMPAIR_NS_PER_MS 1000000ull

#define IMPAIR_PROTO_MODBUS 0
#define IMPAIR_PROTO_IEC104 1
#define IMPAIR_PROTO_MQTT 2
#define IMPAIR_PROTO_XBUS 3
#define IMPAIR_PROTO_COUNT 4

/* --- 损伤引擎配置 / 统计 / 状态 ----------------------------------------- */

typedef struct {
    uint32_t seed;
    uint16_t drop_permille; /* 0..1000，默认 100 = 10% */
    uint16_t base_delay_ms;
    uint16_t jitter_ms;
    uint16_t max_delay_ms; /* 上界 500ms */
    uint16_t max_noise;    /* 1..IMPAIR_MAX_NOISE */
    uint16_t max_fragments; /* 2..IMPAIR_MAX_FRAGMENTS */
} impair_cfg_t;

typedef struct {
    uint32_t drop_checks;
    uint32_t drops;
    uint32_t delay_samples;
    uint32_t delayed_events;
    uint32_t jitter_events;
    uint32_t reorder_events;
    uint32_t deliveries;
    uint32_t max_delay_observed_ms;
    uint32_t fragment_events;
    uint32_t fragment_count;
    uint32_t truncate_events;
    uint32_t noise_events;
    uint32_t noise_bytes;
    uint32_t flip_events;
    uint32_t bad_crc_events;
    uint32_t validation_events;
    uint32_t disconnect_events;
    uint32_t reconnect_events;
} impair_stats_t;

typedef struct {
    uint8_t data[IMPAIR_MAX_FRAME];
    uint16_t len;
    uint32_t seq;
    uint32_t due_ms;
    bool used;
} impair_qentry_t;

typedef struct {
    impair_qentry_t entries[IMPAIR_QUEUE_CAP];
    uint32_t next_seq;
    uint32_t last_delivered_seq;
    bool has_delivered;
} impair_queue_t;

typedef struct impair_ctx {
    uint32_t rng_state;
    impair_cfg_t cfg;
    impair_stats_t stats;
    impair_queue_t queue;
} impair_ctx_t;

/* Caller-allocated storage：调用方持有内存，构造器内零堆分配。 */
typedef struct {
    alignas(max_align_t) uint8_t raw[sizeof(struct impair_ctx)];
} impair_storage_t;

_Static_assert(sizeof(struct impair_ctx) <= sizeof(impair_storage_t),
               "impair_storage_t must hold impair_ctx");
_Static_assert(alignof(impair_storage_t) >= alignof(max_align_t),
               "impair_storage_t must satisfy max_align_t");

/* --- 全局计数（同一测试进程内按顺序汇总） ------------------------------- */
static unsigned long g_injections[IMPAIR_PROTO_COUNT];
static impair_stats_t g_proto_stats[IMPAIR_PROTO_COUNT];

static uint32_t impair_seed_from_env(void) {
    const char* env = getenv("EDGE_IMPAIR_SEED");
    if (env == NULL || env[0] == '\0') return IMPAIR_DEFAULT_SEED;
    char* end = NULL;
    unsigned long value = strtoul(env, &end, 0);
    if (end == env || *end != '\0' || value == 0UL || value > (unsigned long)UINT32_MAX) {
        return IMPAIR_DEFAULT_SEED;
    }
    return (uint32_t)value;
}

static impair_cfg_t impair_default_cfg(void) {
    impair_cfg_t cfg;
    cfg.seed = impair_seed_from_env();
    cfg.drop_permille = 100u; /* 10% 丢包 */
    cfg.base_delay_ms = 50u;
    cfg.jitter_ms = 450u;
    cfg.max_delay_ms = IMPAIR_MAX_DELAY_MS;
    cfg.max_noise = IMPAIR_MAX_NOISE;
    cfg.max_fragments = 4u;
    return cfg;
}

static bool impair_cfg_valid(const impair_cfg_t* cfg) {
    if (cfg == NULL) return false;
    if (cfg->seed == 0u) return false;
    if ((uint32_t)cfg->drop_permille > 1000u) return false;
    if ((uint32_t)cfg->max_delay_ms > (uint32_t)IMPAIR_MAX_DELAY_MS) return false;
    if (cfg->base_delay_ms > cfg->max_delay_ms) return false;
    if (cfg->jitter_ms > cfg->max_delay_ms) return false;
    if ((uint32_t)cfg->base_delay_ms + (uint32_t)cfg->jitter_ms > (uint32_t)cfg->max_delay_ms) {
        return false;
    }
    if (cfg->max_noise == 0u || (uint32_t)cfg->max_noise > (uint32_t)IMPAIR_MAX_NOISE) {
        return false;
    }
    if ((uint32_t)cfg->max_fragments < 2u ||
        (uint32_t)cfg->max_fragments > (uint32_t)IMPAIR_MAX_FRAGMENTS) {
        return false;
    }
    return true;
}

/* 契约：NULL/非法 cfg 返回 NULL（fail-closed），零堆分配。 */
static impair_ctx_t* impair_create_in(impair_storage_t* store, const impair_cfg_t* cfg) {
    if (store == NULL || cfg == NULL || !impair_cfg_valid(cfg)) return NULL;
    memset(store, 0, sizeof(*store));
    impair_ctx_t* ctx = (impair_ctx_t*)(void*)store->raw;
    ctx->cfg = *cfg;
    ctx->rng_state = cfg->seed;
    return ctx;
}

static uint32_t impair_next_u32(impair_ctx_t* ctx) {
    uint32_t x = ctx->rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    ctx->rng_state = x;
    return x;
}

static uint32_t impair_below(impair_ctx_t* ctx, uint32_t bound) {
    if (bound == 0u) return 0u;
    return impair_next_u32(ctx) % bound;
}

static bool impair_should_drop(impair_ctx_t* ctx) {
    ctx->stats.drop_checks++;
    if (impair_below(ctx, 1000u) < (uint32_t)ctx->cfg.drop_permille) {
        ctx->stats.drops++;
        return true;
    }
    return false;
}

static uint32_t impair_sample_delay(impair_ctx_t* ctx) {
    uint32_t span = (uint32_t)ctx->cfg.jitter_ms + 1u;
    uint32_t delay = (uint32_t)ctx->cfg.base_delay_ms + impair_below(ctx, span);
    if (delay > (uint32_t)ctx->cfg.max_delay_ms) delay = (uint32_t)ctx->cfg.max_delay_ms;
    ctx->stats.delay_samples++;
    if ((uint32_t)ctx->cfg.jitter_ms > 0u) ctx->stats.jitter_events++;
    if (delay > 0u) ctx->stats.delayed_events++;
    if (delay > ctx->stats.max_delay_observed_ms) {
        ctx->stats.max_delay_observed_ms = delay;
    }
    return delay;
}

/* 虚拟时钟延迟队列：按 due_ms/seq 弹出，天然产生乱序。 */
static bool impair_queue_push(impair_ctx_t* ctx, const uint8_t* data, size_t len,
                              uint32_t now_ms, uint32_t delay_ms) {
    if (data == NULL || len == 0u || len > IMPAIR_MAX_FRAME) return false;
    for (uint32_t i = 0; i < IMPAIR_QUEUE_CAP; i++) {
        impair_qentry_t* entry = &ctx->queue.entries[i];
        if (!entry->used) {
            memcpy(entry->data, data, len);
            entry->len = (uint16_t)len;
            entry->seq = ctx->queue.next_seq++;
            entry->due_ms = now_ms + delay_ms;
            entry->used = true;
            return true;
        }
    }
    return false;
}

static bool impair_queue_pop_due(impair_ctx_t* ctx, uint32_t now_ms, uint8_t* out, size_t cap,
                                 size_t* out_len, uint32_t* out_seq) {
    uint32_t best = UINT32_MAX;
    for (uint32_t i = 0; i < IMPAIR_QUEUE_CAP; i++) {
        const impair_qentry_t* entry = &ctx->queue.entries[i];
        if (!entry->used || entry->due_ms > now_ms) continue;
        if (best == UINT32_MAX) {
            best = i;
            continue;
        }
        const impair_qentry_t* cur = &ctx->queue.entries[best];
        if (entry->due_ms < cur->due_ms ||
            (entry->due_ms == cur->due_ms && entry->seq < cur->seq)) {
            best = i;
        }
    }
    if (best == UINT32_MAX) return false;
    impair_qentry_t* entry = &ctx->queue.entries[best];
    if ((size_t)entry->len > cap) return false;
    memcpy(out, entry->data, entry->len);
    if (out_len != NULL) *out_len = (size_t)entry->len;
    if (out_seq != NULL) *out_seq = entry->seq;
    if (ctx->queue.has_delivered && entry->seq < ctx->queue.last_delivered_seq) {
        ctx->stats.reorder_events++;
    }
    ctx->queue.last_delivered_seq = entry->seq;
    ctx->queue.has_delivered = true;
    ctx->stats.deliveries++;
    entry->used = false;
    return true;
}

static uint32_t impair_queue_pending(const impair_ctx_t* ctx) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < IMPAIR_QUEUE_CAP; i++) {
        if (ctx->queue.entries[i].used) count++;
    }
    return count;
}

static void impair_note_fragments(impair_ctx_t* ctx, uint32_t pieces) {
    ctx->stats.fragment_events++;
    ctx->stats.fragment_count += pieces;
}

/* 生成随机噪声前缀并拼上金帧；force_first 非 0 时强制首字节。 */
static size_t impair_build_noisy(impair_ctx_t* ctx, uint8_t* dst, size_t cap,
                                 const uint8_t* frame, size_t frame_len, uint8_t force_first,
                                 bool avoid_sof, uint32_t* out_noise_len) {
    uint32_t n = 1u + impair_below(ctx, (uint32_t)ctx->cfg.max_noise);
    if ((size_t)n + frame_len > cap) n = (uint32_t)(cap - frame_len);
    ctx->stats.noise_events++;
    ctx->stats.noise_bytes += n;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t b = (uint8_t)(impair_next_u32(ctx) & 0xFFu);
        if (avoid_sof && b == XBUS_SOF) b = 0x7Du;
        dst[i] = b;
    }
    if (n > 0u && force_first != 0u) dst[0] = force_first;
    memcpy(dst + n, frame, frame_len);
    if (out_noise_len != NULL) *out_noise_len = n;
    return (size_t)n + frame_len;
}

static void assert_impair_stats(const impair_ctx_t* ctx) {
    assert_true(ctx->stats.drop_checks > 0u);
    assert_true(ctx->stats.drops > 0u);
    /* 10% 丢包：确定性种子下允许 5%..15% 的宽松带，防止统计口径空转。 */
    assert_true((uint64_t)ctx->stats.drops * 20u >= (uint64_t)ctx->stats.drop_checks);
    assert_true((uint64_t)ctx->stats.drops * 20u <= (uint64_t)ctx->stats.drop_checks * 3u);
    assert_true(ctx->stats.delay_samples > 0u);
    assert_true(ctx->stats.delayed_events > 0u);
    assert_true(ctx->stats.jitter_events > 0u);
    assert_true(ctx->stats.reorder_events > 0u);
    assert_true(ctx->stats.deliveries > 0u);
    assert_true(ctx->stats.max_delay_observed_ms > 0u);
    assert_true(ctx->stats.max_delay_observed_ms <= IMPAIR_MAX_DELAY_MS);
    assert_true(ctx->stats.fragment_events > 0u);
    assert_true(ctx->stats.fragment_count >= ctx->stats.fragment_events);
    assert_true(ctx->stats.truncate_events > 0u);
    assert_true(ctx->stats.noise_events > 0u);
    assert_true(ctx->stats.noise_bytes >= ctx->stats.noise_events);
    assert_true(ctx->stats.flip_events > 0u);
    assert_true(ctx->stats.disconnect_events > 0u);
    assert_true(ctx->stats.reconnect_events > 0u);
}

/* ==========================================================================
 * Modbus RTU / MBAP
 * ========================================================================== */

/* 经典 Modbus 读保持寄存器请求：slave=1, fc=3, addr=0, qty=10, CRC C5 CD。 */
static const uint8_t k_modbus_gold[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A, 0xC5, 0xCD};
#define MODBUS_GOLD_LEN (sizeof(k_modbus_gold))

static const uint8_t k_modbus_mbap_gold[] = {0x12, 0x34, 0x00, 0x00, 0x00, 0x06,
                                             0x05, 0x03, 0x00, 0x10, 0x00, 0x04};
#define MODBUS_MBAP_GOLD_LEN (sizeof(k_modbus_mbap_gold))

static int modbus_decode_rtu(uint8_t* buf, size_t len, uint8_t* slave_id, uint8_t* fc,
                             uint8_t** data_out, size_t* data_len) {
    struct net_buf_simple in;
    net_buf_simple_init_with_data(&in, buf, len);
    in.len = (uint16_t)len;
    return modbus_rtu_decode_req_frame(&in, slave_id, fc, data_out, data_len);
}

static int modbus_decode_mbap(uint8_t* buf, size_t len, uint16_t* tid, uint8_t* slave_id,
                              size_t* pdu_len) {
    struct net_buf_simple in;
    net_buf_simple_init_with_data(&in, buf, len);
    in.len = (uint16_t)len;
    return modbus_tcp_decode_mbap(&in, tid, slave_id, pdu_len);
}

static void assert_modbus_gold(const uint8_t* frame, size_t len) {
    uint8_t buf[IMPAIR_MAX_FRAME];
    assert_true(len <= sizeof(buf));
    memcpy(buf, frame, len);
    uint8_t slave_id = 0;
    uint8_t fc = 0;
    uint8_t* data = NULL;
    size_t data_len = 0;
    int rc = modbus_decode_rtu(buf, len, &slave_id, &fc, &data, &data_len);
    assert_int_equal(rc, 0);
    assert_int_equal(slave_id, 0x01u);
    assert_int_equal(fc, MODBUS_FC_READ_HOLDING_REGS);
    assert_int_equal(data_len, 4u);
    assert_non_null(data);
    static const uint8_t expect[4] = {0x00, 0x00, 0x00, 0x0A};
    assert_memory_equal(data, expect, sizeof(expect));
}

static void assert_modbus_mbap_gold(const uint8_t* frame, size_t len) {
    uint8_t buf[IMPAIR_MAX_FRAME];
    assert_true(len <= sizeof(buf));
    memcpy(buf, frame, len);
    uint16_t tid = 0;
    uint8_t slave_id = 0;
    size_t pdu_len = 0;
    int rc = modbus_decode_mbap(buf, len, &tid, &slave_id, &pdu_len);
    assert_int_equal(rc, 0);
    assert_int_equal(tid, 0x1234u);
    assert_int_equal(slave_id, 0x05u);
    assert_int_equal(pdu_len, 5u);
}

static void test_modbus_impairment_survival(void** state) {
    (void)state;
    assert_int_equal(modbus_calculate_crc(k_modbus_gold, MODBUS_GOLD_LEN - 2u), 0xCDC5u);
    assert_modbus_gold(k_modbus_gold, MODBUS_GOLD_LEN);
    assert_modbus_mbap_gold(k_modbus_mbap_gold, MODBUS_MBAP_GOLD_LEN);

    /* 坏 CRC 必须 <0 且不得当作成功帧（变异守卫锚点）。 */
    {
        uint8_t bad[IMPAIR_MAX_FRAME];
        memcpy(bad, k_modbus_gold, MODBUS_GOLD_LEN);
        bad[MODBUS_GOLD_LEN - 1u] = (uint8_t)(bad[MODBUS_GOLD_LEN - 1u] ^ 0x55u);
        uint8_t slave_id = 0;
        uint8_t fc = 0;
        uint8_t* data = NULL;
        size_t data_len = 0;
        int rc = modbus_decode_rtu(bad, MODBUS_GOLD_LEN, &slave_id, &fc, &data, &data_len);
        assert_int_equal(rc, -1);
    }

    /* 半包专项：逐字节喂入，补齐前不得成功。 */
    {
        uint8_t acc[IMPAIR_MAX_FRAME];
        size_t acc_len = 0;
        for (size_t i = 0; i < MODBUS_GOLD_LEN; i++) {
            acc[acc_len++] = k_modbus_gold[i];
            uint8_t slave_id = 0;
            uint8_t fc = 0;
            uint8_t* data = NULL;
            size_t data_len = 0;
            int rc = modbus_decode_rtu(acc, acc_len, &slave_id, &fc, &data, &data_len);
            if (i + 1u < MODBUS_GOLD_LEN) {
                assert_int_equal(rc, 1);
            } else {
                assert_int_equal(rc, 0);
                assert_int_equal(slave_id, 0x01u);
                assert_int_equal(fc, MODBUS_FC_READ_HOLDING_REGS);
                assert_int_equal(data_len, 4u);
            }
        }
        /* MBAP 同样半包：前 11 字节 incomplete，第 12 字节成功。 */
        acc_len = 0;
        for (size_t i = 0; i < MODBUS_MBAP_GOLD_LEN; i++) {
            acc[acc_len++] = k_modbus_mbap_gold[i];
            uint16_t tid = 0;
            uint8_t slave_id = 0;
            size_t pdu_len = 0;
            int rc = modbus_decode_mbap(acc, acc_len, &tid, &slave_id, &pdu_len);
            if (i + 1u < MODBUS_MBAP_GOLD_LEN) {
                assert_int_equal(rc, 1);
            } else {
                assert_int_equal(rc, 0);
                assert_int_equal(tid, 0x1234u);
                assert_int_equal(pdu_len, 5u);
            }
        }
    }

    /* 噪声专项：前导噪声必须被拒绝；粘包按首帧正确字段解析，不把噪声当帧。 */
    {
        uint8_t pkt[IMPAIR_MAX_FRAME];
        uint8_t slave_id = 0;
        uint8_t fc = 0;
        uint8_t* data = NULL;
        size_t data_len = 0;
        static const uint8_t noise[3] = {0xAA, 0x55, 0x00};
        memcpy(pkt, noise, sizeof(noise));
        memcpy(pkt + sizeof(noise), k_modbus_gold, MODBUS_GOLD_LEN);
        int rc = modbus_decode_rtu(pkt, sizeof(noise) + MODBUS_GOLD_LEN, &slave_id, &fc, &data,
                                   &data_len);
        assert_true(rc < 0);
        assert_int_equal(rc, -2);

        memcpy(pkt, k_modbus_gold, MODBUS_GOLD_LEN);
        memcpy(pkt + MODBUS_GOLD_LEN, k_modbus_gold, MODBUS_GOLD_LEN);
        rc = modbus_decode_rtu(pkt, 2u * MODBUS_GOLD_LEN, &slave_id, &fc, &data, &data_len);
        assert_int_equal(rc, 0);
        assert_int_equal(slave_id, 0x01u);
        assert_int_equal(fc, MODBUS_FC_READ_HOLDING_REGS);

        /* MBAP 前导噪声导致 protocol id 错位：拒绝。 */
        memcpy(pkt, noise, sizeof(noise));
        memcpy(pkt + sizeof(noise), k_modbus_mbap_gold, MODBUS_MBAP_GOLD_LEN);
        uint16_t tid = 0;
        size_t pdu_len = 0;
        rc = modbus_decode_mbap(pkt, sizeof(noise) + MODBUS_MBAP_GOLD_LEN, &tid, &slave_id,
                                &pdu_len);
        assert_true(rc < 0);
    }

    impair_storage_t store;
    impair_cfg_t cfg = impair_default_cfg();
    impair_ctx_t* ctx = impair_create_in(&store, &cfg);
    assert_non_null(ctx);

    uint32_t now_ms = 0;
    for (uint32_t iter = 0; iter < IMPAIR_LOOP_ITERS; iter++) {
        g_injections[IMPAIR_PROTO_MODBUS]++;
        if (impair_should_drop(ctx)) continue;
        uint32_t kind = impair_below(ctx, 6u);
        uint8_t pkt[IMPAIR_MAX_FRAME];
        uint8_t slave_id = 0;
        uint8_t fc = 0;
        uint8_t* data = NULL;
        size_t data_len = 0;
        int rc = 0;

        if (kind == 0u) {
            /* 坏 CRC：必须 -1，不得 0。 */
            memcpy(pkt, k_modbus_gold, MODBUS_GOLD_LEN);
            uint32_t crc_idx = (uint32_t)(MODBUS_GOLD_LEN - 2u) + impair_below(ctx, 2u);
            pkt[crc_idx] = (uint8_t)(pkt[crc_idx] ^ (uint8_t)(1u + impair_below(ctx, 255u)));
            rc = modbus_decode_rtu(pkt, MODBUS_GOLD_LEN, &slave_id, &fc, &data, &data_len);
            assert_int_equal(rc, -1);
            ctx->stats.bad_crc_events++;
            ctx->stats.flip_events++;
        } else if (kind == 1u) {
            size_t cut = 1u + (size_t)impair_below(ctx, (uint32_t)(MODBUS_GOLD_LEN - 1u));
            memcpy(pkt, k_modbus_gold, cut);
            rc = modbus_decode_rtu(pkt, cut, &slave_id, &fc, &data, &data_len);
            assert_int_equal(rc, 1);
            ctx->stats.truncate_events++;
            impair_note_fragments(ctx, 1u);
        } else if (kind == 2u) {
            uint32_t noise_len = 0;
            size_t total = impair_build_noisy(ctx, pkt, sizeof(pkt), k_modbus_gold,
                                              MODBUS_GOLD_LEN, 0xAAu, false, &noise_len);
            if (noise_len >= 2u) pkt[1] = 0x55u; /* 未知功能码，保证拒绝 */
            rc = modbus_decode_rtu(pkt, total, &slave_id, &fc, &data, &data_len);
            assert_int_equal(rc, -2);
        } else if (kind == 3u) {
            uint32_t delay = impair_sample_delay(ctx);
            assert_true(delay <= IMPAIR_MAX_DELAY_MS);
            assert_true(impair_queue_push(ctx, k_modbus_gold, MODBUS_GOLD_LEN, now_ms, delay));
        } else if (kind == 4u) {
            uint8_t acc[IMPAIR_MAX_FRAME];
            size_t acc_len = 0;
            uint32_t chunks = 0;
            while (acc_len < MODBUS_GOLD_LEN) {
                size_t remaining = MODBUS_GOLD_LEN - acc_len;
                size_t chunk = 1u + (size_t)impair_below(ctx, (uint32_t)remaining);
                if (acc_len == 0u && chunk >= MODBUS_GOLD_LEN) chunk = MODBUS_GOLD_LEN - 1u;
                memcpy(acc + acc_len, k_modbus_gold + acc_len, chunk);
                acc_len += chunk;
                chunks++;
                rc = modbus_decode_rtu(acc, acc_len, &slave_id, &fc, &data, &data_len);
                if (acc_len < MODBUS_GOLD_LEN) {
                    assert_int_equal(rc, 1);
                } else {
                    assert_int_equal(rc, 0);
                }
            }
            assert_true(chunks >= 2u);
            impair_note_fragments(ctx, chunks);
            assert_modbus_gold(acc, acc_len);
        } else {
            /* 任意单字节翻转：CRC/格式/过长必须拒绝或继续 incomplete，绝不 0。 */
            memcpy(pkt, k_modbus_gold, MODBUS_GOLD_LEN);
            uint32_t idx = impair_below(ctx, (uint32_t)MODBUS_GOLD_LEN);
            pkt[idx] = (uint8_t)(pkt[idx] ^ (uint8_t)(1u + impair_below(ctx, 255u)));
            rc = modbus_decode_rtu(pkt, MODBUS_GOLD_LEN, &slave_id, &fc, &data, &data_len);
            assert_int_in_range(rc, -2, 1);
            assert_true(rc != 0);
            ctx->stats.flip_events++;
        }

        now_ms += 10u + impair_below(ctx, 25u);
        uint8_t due[IMPAIR_MAX_FRAME];
        size_t due_len = 0;
        uint32_t due_seq = 0;
        while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
            assert_modbus_gold(due, due_len);
        }
    }

    now_ms += IMPAIR_MAX_DELAY_MS + 1u;
    uint8_t due[IMPAIR_MAX_FRAME];
    size_t due_len = 0;
    uint32_t due_seq = 0;
    while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
        assert_modbus_gold(due, due_len);
    }
    assert_int_equal(impair_queue_pending(ctx), 0u);

    /* 断链重连：链路噪声后会话/帧缓冲复位，金帧再通。 */
    {
        ctx->stats.disconnect_events++;
        uint8_t bad[IMPAIR_MAX_FRAME];
        memcpy(bad, k_modbus_gold, 4u);
        bad[1] = 0x55u;
        uint8_t slave_id = 0;
        uint8_t fc = 0;
        uint8_t* data = NULL;
        size_t data_len = 0;
        int rc = modbus_decode_rtu(bad, 4u, &slave_id, &fc, &data, &data_len);
        assert_int_equal(rc, -2);
        assert_modbus_gold(k_modbus_gold, MODBUS_GOLD_LEN);
        ctx->stats.reconnect_events++;
    }

    assert_impair_stats(ctx);
    assert_true(ctx->stats.bad_crc_events > 0u);
    g_proto_stats[IMPAIR_PROTO_MODBUS] = ctx->stats;
    printf("[impair] modbus injections=%lu drops=%u delayed=%u reorder=%u frag=%u noise_bytes=%u "
           "flips=%u\n",
           g_injections[IMPAIR_PROTO_MODBUS], (unsigned)ctx->stats.drops,
           (unsigned)ctx->stats.delayed_events, (unsigned)ctx->stats.reorder_events,
           (unsigned)ctx->stats.fragment_events, (unsigned)ctx->stats.noise_bytes,
           (unsigned)ctx->stats.flip_events);
}

/* ==========================================================================
 * IEC104 APCI
 * ========================================================================== */

static const uint8_t k_iec_startdt_act[6] = {0x68, 0x04, 0x07, 0x00, 0x00, 0x00};
static const uint8_t k_iec_startdt_con[6] = {0x68, 0x04, 0x0B, 0x00, 0x00, 0x00};
/* I 帧：NS=0x123, NR=0x456, ASDU=6 bytes */
static const uint8_t k_iec_i_frame[12] = {0x68, 0x0A, 0x46, 0x02, 0xAC, 0x08,
                                          0x64, 0x01, 0x06, 0x00, 0x01, 0x00};
#define IEC_I_LEN (sizeof(k_iec_i_frame))
static const uint8_t k_iec_s_frame[6] = {0x68, 0x04, 0x01, 0x00, 0xAC, 0x08};

typedef struct {
    uint64_t now_ns;
} impair_vclock_t;

static uint64_t impair_vclock_ns(void* ctx) {
    return ((impair_vclock_t*)ctx)->now_ns;
}

static void assert_iec_i_gold(const uint8_t* data, size_t len) {
    iec104_apci_frame_t frame;
    int rc = iec104_apci_parse_frame(data, len, &frame);
    assert_int_equal(rc, 0);
    assert_int_equal(frame.format, IEC104_FRAME_I);
    assert_int_equal(frame.ns, 0x123u);
    assert_int_equal(frame.nr, 0x456u);
    assert_int_equal(frame.asdu_len, 6u);
    assert_non_null(frame.asdu);
    assert_memory_equal(frame.asdu, k_iec_i_frame + 6, 6u);
}

static void test_iec104_impairment_survival(void** state) {
    (void)state;
    iec104_apci_frame_t frame;
    assert_int_equal(iec104_apci_parse_frame(k_iec_startdt_act, sizeof(k_iec_startdt_act), &frame),
                     0);
    assert_int_equal(frame.format, IEC104_FRAME_U);
    assert_int_equal(frame.u_type, IEC104_U_STARTDT_ACT);
    assert_iec_i_gold(k_iec_i_frame, IEC_I_LEN);
    assert_int_equal(iec104_apci_parse_frame(k_iec_s_frame, sizeof(k_iec_s_frame), &frame), 0);
    assert_int_equal(frame.format, IEC104_FRAME_S);
    assert_int_equal(frame.nr, 0x456u);

    /* 长度域非法：apci_len=3 且缓冲刚好 5 字节（变异守卫锚点）。 */
    {
        static const uint8_t short_apci[5] = {0x68, 0x03, 0x07, 0x00, 0x00};
        assert_int_equal(iec104_apci_parse_frame(short_apci, sizeof(short_apci), &frame), -1);
        uint8_t long_apci[256];
        memset(long_apci, 0, sizeof(long_apci));
        long_apci[0] = 0x68u;
        long_apci[1] = 0xFEu;
        assert_int_equal(iec104_apci_parse_frame(long_apci, sizeof(long_apci), &frame), -1);
    }

    /* 半包专项：完整前一律 incomplete(1)，补齐后字段正确。 */
    for (size_t prefix = 0; prefix < IEC_I_LEN; prefix++) {
        assert_int_equal(iec104_apci_parse_frame(k_iec_i_frame, prefix, &frame), 1);
    }
    assert_iec_i_gold(k_iec_i_frame, IEC_I_LEN);

    /* 噪声专项：前导噪声/尾随噪声/粘包都不得被当作成功帧。 */
    {
        uint8_t pkt[IMPAIR_MAX_FRAME];
        static const uint8_t noise[3] = {0x00, 0x11, 0x22};
        memcpy(pkt, noise, sizeof(noise));
        memcpy(pkt + sizeof(noise), k_iec_i_frame, IEC_I_LEN);
        assert_int_equal(iec104_apci_parse_frame(pkt, sizeof(noise) + IEC_I_LEN, &frame), -1);

        memcpy(pkt, k_iec_i_frame, IEC_I_LEN);
        pkt[IEC_I_LEN] = 0xAAu;
        assert_int_equal(iec104_apci_parse_frame(pkt, IEC_I_LEN + 1u, &frame), -1);

        memcpy(pkt, k_iec_i_frame, IEC_I_LEN);
        memcpy(pkt + IEC_I_LEN, k_iec_i_frame, IEC_I_LEN);
        assert_int_equal(iec104_apci_parse_frame(pkt, 2u * IEC_I_LEN, &frame), -1);
    }

    /* handle_nr 越界：必须 -1 且 ns/nr 不变（fail-closed）。 */
    iec104_apci_mgr_storage_t hnr_store;
    iec104_apci_mgr_t* hnr_mgr = iec104_apci_mgr_create_in(&hnr_store);
    assert_non_null(hnr_mgr);
    iec104_apci_set_nr(hnr_mgr, 0x1234u);
    {
        uint16_t ns_before = iec104_apci_get_ns(hnr_mgr);
        uint16_t nr_before = iec104_apci_get_nr(hnr_mgr);
        assert_int_equal(iec104_apci_handle_nr(hnr_mgr, 1u), -1);
        assert_int_equal(iec104_apci_get_ns(hnr_mgr), ns_before);
        assert_int_equal(iec104_apci_get_nr(hnr_mgr), nr_before);
        assert_int_equal(iec104_apci_handle_nr(hnr_mgr, 0x8000u), -1);
        assert_int_equal(iec104_apci_get_ns(hnr_mgr), ns_before);
        assert_int_equal(iec104_apci_get_nr(hnr_mgr), nr_before);
    }

    /* 心跳：t3 到期出 SEND_TESTFR，note_activity 刷新后不再出。 */
    iec104_apci_mgr_storage_t hb_store;
    iec104_apci_mgr_t* mgr = iec104_apci_mgr_create_in(&hb_store);
    assert_non_null(mgr);
    impair_vclock_t vclock;
    vclock.now_ns = 1000000000ull;
    edge_clock_port_t clock = {0};
    clock.ctx = &vclock;
    clock.mono_ns = impair_vclock_ns;
    iec104_apci_set_clock(mgr, clock);
    iec104_apci_set_state(mgr, IEC104_STATE_CONNECTED);
    uint64_t t0_ms = vclock.now_ns / IMPAIR_NS_PER_MS;
    assert_int_equal(iec104_apci_tick(mgr, t0_ms + 15000u), IEC104_EVENT_NONE);
    assert_int_equal(iec104_apci_tick(mgr, t0_ms + 21000u), IEC104_EVENT_SEND_TESTFR);
    vclock.now_ns = (t0_ms + 25000u) * IMPAIR_NS_PER_MS;
    iec104_apci_note_activity(mgr);
    assert_int_equal(iec104_apci_tick(mgr, t0_ms + 26000u), IEC104_EVENT_NONE);
    assert_int_equal(iec104_apci_tick(mgr, t0_ms + 47000u), IEC104_EVENT_SEND_TESTFR);

    /* 损伤注入循环 */
    impair_storage_t store;
    impair_cfg_t cfg = impair_default_cfg();
    impair_ctx_t* ctx = impair_create_in(&store, &cfg);
    assert_non_null(ctx);
    uint32_t now_ms = 0;
    for (uint32_t iter = 0; iter < IMPAIR_LOOP_ITERS; iter++) {
        g_injections[IMPAIR_PROTO_IEC104]++;
        if (impair_should_drop(ctx)) continue;
        uint32_t kind = impair_below(ctx, 6u);
        uint8_t pkt[IMPAIR_MAX_FRAME];
        int rc = 0;

        if (kind == 0u) {
            memcpy(pkt, k_iec_i_frame, IEC_I_LEN);
            pkt[0] = (uint8_t)(pkt[0] ^ 0xFFu); /* 起始字符损坏 */
            rc = iec104_apci_parse_frame(pkt, IEC_I_LEN, &frame);
            assert_int_equal(rc, -1);
            ctx->stats.flip_events++;
        } else if (kind == 1u) {
            size_t cut = 1u + (size_t)impair_below(ctx, (uint32_t)(IEC_I_LEN - 1u));
            memcpy(pkt, k_iec_i_frame, cut);
            rc = iec104_apci_parse_frame(pkt, cut, &frame);
            assert_int_equal(rc, 1);
            ctx->stats.truncate_events++;
            impair_note_fragments(ctx, 1u);
        } else if (kind == 2u) {
            uint32_t noise_len = 0;
            size_t total = impair_build_noisy(ctx, pkt, sizeof(pkt), k_iec_i_frame, IEC_I_LEN,
                                              0x01u, false, &noise_len);
            assert_true(noise_len > 0u);
            rc = iec104_apci_parse_frame(pkt, total, &frame);
            assert_int_equal(rc, -1);
        } else if (kind == 3u) {
            uint32_t delay = impair_sample_delay(ctx);
            assert_true(delay <= IMPAIR_MAX_DELAY_MS);
            assert_true(impair_queue_push(ctx, k_iec_i_frame, IEC_I_LEN, now_ms, delay));
        } else if (kind == 4u) {
            uint8_t acc[IMPAIR_MAX_FRAME];
            size_t acc_len = 0;
            uint32_t chunks = 0;
            while (acc_len < IEC_I_LEN) {
                size_t remaining = IEC_I_LEN - acc_len;
                size_t chunk = 1u + (size_t)impair_below(ctx, (uint32_t)remaining);
                if (acc_len == 0u && chunk >= IEC_I_LEN) chunk = IEC_I_LEN - 1u;
                memcpy(acc + acc_len, k_iec_i_frame + acc_len, chunk);
                acc_len += chunk;
                chunks++;
                rc = iec104_apci_parse_frame(acc, acc_len, &frame);
                if (acc_len < IEC_I_LEN) {
                    assert_int_equal(rc, 1);
                } else {
                    assert_int_equal(rc, 0);
                }
            }
            assert_true(chunks >= 2u);
            impair_note_fragments(ctx, chunks);
            assert_iec_i_gold(acc, acc_len);
        } else {
            memcpy(pkt, k_iec_i_frame, IEC_I_LEN);
            pkt[1] = (uint8_t)(pkt[1] ^ (uint8_t)(1u + impair_below(ctx, 255u))); /* 长度域翻转 */
            rc = iec104_apci_parse_frame(pkt, IEC_I_LEN, &frame);
            assert_true(rc == -1 || rc == 1);
            assert_true(rc != 0);
            ctx->stats.flip_events++;
        }

        /* 每轮顺带验证越界 N(R) 不改状态。 */
        uint16_t bad_nr = (uint16_t)(1u + (iter % 0x7FFEu));
        assert_int_equal(iec104_apci_handle_nr(hnr_mgr, bad_nr), -1);
        assert_int_equal(iec104_apci_get_ns(hnr_mgr), 0u);
        assert_int_equal(iec104_apci_get_nr(hnr_mgr), 0x1234u);

        now_ms += 10u + impair_below(ctx, 25u);
        uint8_t due[IMPAIR_MAX_FRAME];
        size_t due_len = 0;
        uint32_t due_seq = 0;
        while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
            assert_iec_i_gold(due, due_len);
        }
    }

    now_ms += IMPAIR_MAX_DELAY_MS + 1u;
    uint8_t due[IMPAIR_MAX_FRAME];
    size_t due_len = 0;
    uint32_t due_seq = 0;
    while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
        assert_iec_i_gold(due, due_len);
    }
    assert_int_equal(impair_queue_pending(ctx), 0u);

    /* 损伤后金帧再通 + 断链重连（release_unacked + init 后 STARTDT 金帧可通）。 */
    assert_iec_i_gold(k_iec_i_frame, IEC_I_LEN);
    assert_int_equal(iec104_apci_parse_frame(k_iec_startdt_con, sizeof(k_iec_startdt_con), &frame),
                     0);
    ctx->stats.disconnect_events++;
    iec104_apci_set_state(hnr_mgr, IEC104_STATE_CONNECTED);
    iec104_apci_release_unacked(hnr_mgr);
    iec104_apci_init(hnr_mgr);
    assert_int_equal(iec104_apci_get_state(hnr_mgr), IEC104_STATE_DISCONNECTED);
    assert_int_equal(iec104_apci_get_ns(hnr_mgr), 0u);
    assert_int_equal(iec104_apci_get_nr(hnr_mgr), 0u);
    assert_int_equal(iec104_apci_parse_frame(k_iec_startdt_act, sizeof(k_iec_startdt_act), &frame),
                     0);
    assert_int_equal(frame.format, IEC104_FRAME_U);
    assert_int_equal(frame.u_type, IEC104_U_STARTDT_ACT);
    ctx->stats.reconnect_events++;

    assert_impair_stats(ctx);
    g_proto_stats[IMPAIR_PROTO_IEC104] = ctx->stats;
    printf("[impair] iec104 injections=%lu drops=%u delayed=%u reorder=%u frag=%u noise_bytes=%u "
           "flips=%u\n",
           g_injections[IMPAIR_PROTO_IEC104], (unsigned)ctx->stats.drops,
           (unsigned)ctx->stats.delayed_events, (unsigned)ctx->stats.reorder_events,
           (unsigned)ctx->stats.fragment_events, (unsigned)ctx->stats.noise_bytes,
           (unsigned)ctx->stats.flip_events);
}

/* ==========================================================================
 * MQTT 裸 JSON 下行
 * ========================================================================== */

static const char k_mqtt_gold[] =
    "{\"p\":\"VOLTAGE_A\",\"v\":231.7,\"id\":\"cmd-001\",\"token\":\"tok-abc\"}";
#define MQTT_GOLD_LEN (sizeof(k_mqtt_gold) - 1u)

static void mqtt_out_sentinel(mqtt_downlink_cmd_t* out) {
    memset(out, 0xA5, sizeof(*out));
}

static bool mqtt_out_is_sentinel(const mqtt_downlink_cmd_t* out) {
    const unsigned char* bytes = (const unsigned char*)out;
    for (size_t i = 0; i < sizeof(*out); i++) {
        if (bytes[i] != 0xA5u) return false;
    }
    return true;
}

static void assert_mqtt_gold(const uint8_t* payload, size_t len) {
    mqtt_downlink_cmd_t out;
    mqtt_out_sentinel(&out);
    int rc = mqtt_json_decode_downlink_cmd(payload, len, &out);
    assert_int_equal(rc, 0);
    assert_string_equal(out.name, "VOLTAGE_A");
    assert_true(out.value > 231.69 && out.value < 231.71);
    assert_string_equal(out.id, "cmd-001");
    assert_string_equal(out.token, "tok-abc");
}

static void assert_mqtt_rejected(const char* payload) {
    mqtt_downlink_cmd_t out;
    mqtt_out_sentinel(&out);
    int rc = mqtt_json_decode_downlink_cmd((const uint8_t*)payload, strlen(payload), &out);
    assert_true(rc < 0);
    assert_true(mqtt_out_is_sentinel(&out));
}

static void test_mqtt_impairment_survival(void** state) {
    (void)state;
    assert_mqtt_gold((const uint8_t*)k_mqtt_gold, MQTT_GOLD_LEN);

    /* 身份字段必填：缺 id/token、空 id/token、类型错都必须 fail-closed。 */
    assert_mqtt_rejected("{\"p\":\"VOLTAGE_A\",\"v\":1}");
    assert_mqtt_rejected("{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":\"cmd\"}");
    assert_mqtt_rejected("{\"p\":\"VOLTAGE_A\",\"v\":1,\"token\":\"tok\"}");
    assert_mqtt_rejected("{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":\"\",\"token\":\"tok\"}");
    assert_mqtt_rejected("{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":\"cmd\",\"token\":\"\"}");
    assert_mqtt_rejected("{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":123,\"token\":\"tok\"}");
    assert_mqtt_rejected("{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":\"cmd\",\"token\":\"tok\"");

    /* 半包专项：任何截断都必须拒绝且不写 out。 */
    for (size_t prefix = 0; prefix < MQTT_GOLD_LEN; prefix++) {
        mqtt_downlink_cmd_t out;
        mqtt_out_sentinel(&out);
        int rc = mqtt_json_decode_downlink_cmd((const uint8_t*)k_mqtt_gold, prefix, &out);
        assert_true(rc < 0);
        assert_true(mqtt_out_is_sentinel(&out));
    }

    /* 噪声专项：前导噪声拒绝；粘包按首帧解析，不把噪声当成功帧。 */
    {
        uint8_t pkt[IMPAIR_MAX_FRAME];
        static const char noise[] = "garbage";
        memcpy(pkt, noise, sizeof(noise) - 1u);
        memcpy(pkt + sizeof(noise) - 1u, k_mqtt_gold, MQTT_GOLD_LEN);
        mqtt_downlink_cmd_t out;
        mqtt_out_sentinel(&out);
        int rc = mqtt_json_decode_downlink_cmd(pkt, sizeof(noise) - 1u + MQTT_GOLD_LEN, &out);
        assert_true(rc < 0);
        assert_true(mqtt_out_is_sentinel(&out));

        memcpy(pkt, k_mqtt_gold, MQTT_GOLD_LEN);
        memcpy(pkt + MQTT_GOLD_LEN, k_mqtt_gold, MQTT_GOLD_LEN);
        mqtt_out_sentinel(&out);
        rc = mqtt_json_decode_downlink_cmd(pkt, 2u * MQTT_GOLD_LEN, &out);
        assert_int_equal(rc, 0);
        assert_string_equal(out.name, "VOLTAGE_A");
        assert_string_equal(out.id, "cmd-001");
    }

    static const char* const invalid_cmds[] = {
        "{\"p\":\"VOLTAGE_A\",\"v\":1}",
        "{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":\"cmd\"}",
        "{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":\"\",\"token\":\"tok\"}",
        "{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":\"cmd\",\"token\":\"\"}",
        "{\"p\":\"VOLTAGE_A\",\"v\":1,\"id\":123,\"token\":\"tok\"}",
    };

    impair_storage_t store;
    impair_cfg_t cfg = impair_default_cfg();
    impair_ctx_t* ctx = impair_create_in(&store, &cfg);
    assert_non_null(ctx);
    uint32_t now_ms = 0;
    for (uint32_t iter = 0; iter < IMPAIR_LOOP_ITERS; iter++) {
        g_injections[IMPAIR_PROTO_MQTT]++;
        if (impair_should_drop(ctx)) continue;
        uint32_t kind = impair_below(ctx, 6u);
        mqtt_downlink_cmd_t out;
        uint8_t pkt[IMPAIR_MAX_FRAME];
        int rc = 0;

        if (kind == 0u) {
            size_t cut = (size_t)impair_below(ctx, (uint32_t)MQTT_GOLD_LEN);
            mqtt_out_sentinel(&out);
            rc = mqtt_json_decode_downlink_cmd((const uint8_t*)k_mqtt_gold, cut, &out);
            assert_true(rc < 0);
            assert_true(mqtt_out_is_sentinel(&out));
            ctx->stats.truncate_events++;
            impair_note_fragments(ctx, 1u);
        } else if (kind == 1u) {
            uint32_t noise_len = 0;
            size_t total = impair_build_noisy(ctx, pkt, sizeof(pkt), (const uint8_t*)k_mqtt_gold,
                                              MQTT_GOLD_LEN, (uint8_t)'x', false, &noise_len);
            assert_true(noise_len > 0u);
            mqtt_out_sentinel(&out);
            rc = mqtt_json_decode_downlink_cmd(pkt, total, &out);
            assert_true(rc < 0);
            assert_true(mqtt_out_is_sentinel(&out));
        } else if (kind == 2u) {
            const char* bad = invalid_cmds[impair_below(
                ctx, (uint32_t)(sizeof(invalid_cmds) / sizeof(invalid_cmds[0])))];
            mqtt_out_sentinel(&out);
            rc = mqtt_json_decode_downlink_cmd((const uint8_t*)bad, strlen(bad), &out);
            assert_true(rc < 0);
            assert_true(mqtt_out_is_sentinel(&out));
            ctx->stats.validation_events++;
        } else if (kind == 3u) {
            uint32_t delay = impair_sample_delay(ctx);
            assert_true(delay <= IMPAIR_MAX_DELAY_MS);
            assert_true(impair_queue_push(ctx, (const uint8_t*)k_mqtt_gold, MQTT_GOLD_LEN, now_ms,
                                          delay));
        } else if (kind == 4u) {
            uint8_t acc[IMPAIR_MAX_FRAME];
            size_t acc_len = 0;
            uint32_t chunks = 0;
            while (acc_len < MQTT_GOLD_LEN) {
                size_t remaining = MQTT_GOLD_LEN - acc_len;
                size_t chunk = 1u + (size_t)impair_below(ctx, (uint32_t)remaining);
                if (acc_len == 0u && chunk >= MQTT_GOLD_LEN) chunk = MQTT_GOLD_LEN - 1u;
                memcpy(acc + acc_len, k_mqtt_gold + acc_len, chunk);
                acc_len += chunk;
                chunks++;
                mqtt_out_sentinel(&out);
                rc = mqtt_json_decode_downlink_cmd(acc, acc_len, &out);
                if (acc_len < MQTT_GOLD_LEN) {
                    assert_true(rc < 0);
                    assert_true(mqtt_out_is_sentinel(&out));
                } else {
                    assert_int_equal(rc, 0);
                    assert_string_equal(out.name, "VOLTAGE_A");
                }
            }
            assert_true(chunks >= 2u);
            impair_note_fragments(ctx, chunks);
        } else {
            uint8_t copy[IMPAIR_MAX_FRAME];
            memcpy(copy, k_mqtt_gold, MQTT_GOLD_LEN);
            uint32_t idx = impair_below(ctx, (uint32_t)MQTT_GOLD_LEN);
            copy[idx] = (uint8_t)(copy[idx] ^ (uint8_t)(1u + impair_below(ctx, 255u)));
            mqtt_out_sentinel(&out);
            rc = mqtt_json_decode_downlink_cmd(copy, MQTT_GOLD_LEN, &out);
            assert_true(rc <= 0);
            if (rc < 0) {
                assert_true(mqtt_out_is_sentinel(&out));
            } else {
                assert_true(out.name[0] != '\0');
                assert_true(out.id[0] != '\0');
                assert_true(out.token[0] != '\0');
            }
            ctx->stats.flip_events++;
        }

        now_ms += 10u + impair_below(ctx, 25u);
        uint8_t due[IMPAIR_MAX_FRAME];
        size_t due_len = 0;
        uint32_t due_seq = 0;
        while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
            assert_mqtt_gold(due, due_len);
        }
    }

    now_ms += IMPAIR_MAX_DELAY_MS + 1u;
    uint8_t due[IMPAIR_MAX_FRAME];
    size_t due_len = 0;
    uint32_t due_seq = 0;
    while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
        assert_mqtt_gold(due, due_len);
    }
    assert_int_equal(impair_queue_pending(ctx), 0u);

    /* 断链重连：会话 out 复位后金帧再通。 */
    {
        ctx->stats.disconnect_events++;
        static const char garbage[] = "not-json";
        mqtt_downlink_cmd_t out;
        mqtt_out_sentinel(&out);
        int rc = mqtt_json_decode_downlink_cmd((const uint8_t*)garbage, strlen(garbage), &out);
        assert_true(rc < 0);
        assert_true(mqtt_out_is_sentinel(&out));
        assert_mqtt_gold((const uint8_t*)k_mqtt_gold, MQTT_GOLD_LEN);
        ctx->stats.reconnect_events++;
    }

    assert_impair_stats(ctx);
    assert_true(ctx->stats.validation_events > 0u);
    assert_mqtt_gold((const uint8_t*)k_mqtt_gold, MQTT_GOLD_LEN);
    g_proto_stats[IMPAIR_PROTO_MQTT] = ctx->stats;
    printf("[impair] mqtt injections=%lu drops=%u delayed=%u reorder=%u frag=%u noise_bytes=%u "
           "flips=%u\n",
           g_injections[IMPAIR_PROTO_MQTT], (unsigned)ctx->stats.drops,
           (unsigned)ctx->stats.delayed_events, (unsigned)ctx->stats.reorder_events,
           (unsigned)ctx->stats.fragment_events, (unsigned)ctx->stats.noise_bytes,
           (unsigned)ctx->stats.flip_events);
}

/* ==========================================================================
 * xbus 流式帧
 * ========================================================================== */

static const uint8_t k_xbus_payload[] = {XBUS_TLV_SAMPLE, 0x03u, 0x02u, 0x01u, 0x2Cu};
#define XBUS_GOLD_LEN (sizeof(k_xbus_payload) + 6u)
#define XBUS_GOLD_ADDR 0x07u
#define XBUS_GOLD_CTRL XBUS_CTRL_MAKE(0u, 0u, XBUS_GROUP_COLLECT, 5u)

static void assert_xbus_frame_equal(const xbus_frame_t* frame) {
    assert_int_equal(frame->addr, XBUS_GOLD_ADDR);
    assert_int_equal(frame->ctrl, XBUS_GOLD_CTRL);
    assert_int_equal(frame->len, sizeof(k_xbus_payload));
    assert_memory_equal(frame->payload, k_xbus_payload, sizeof(k_xbus_payload));
}

static uint32_t xbus_feed_count(xbus_parser_t* parser, const uint8_t* data, size_t len,
                                xbus_frame_t* last_frame) {
    uint32_t count = 0;
    for (size_t i = 0; i < len; i++) {
        xbus_frame_t frame;
        int rc = xbus_parser_feed(parser, data[i], &frame);
        if (rc == 1) {
            count++;
            if (last_frame != NULL) *last_frame = frame;
        }
    }
    return count;
}

static void test_xbus_impairment_survival(void** state) {
    (void)state;
    /* 独立已知向量：CRC16-CCITT-FALSE("123456789") = 0x29B1。 */
    static const uint8_t crc_check[] = "123456789";
    assert_int_equal(xbus_crc16(crc_check, sizeof(crc_check) - 1u), 0x29B1u);

    uint8_t gold[XBUS_FRAME_MAX];
    size_t gold_len = xbus_encode_frame(XBUS_GOLD_ADDR, XBUS_GOLD_CTRL, k_xbus_payload,
                                        sizeof(k_xbus_payload), gold, sizeof(gold));
    assert_int_equal(gold_len, XBUS_GOLD_LEN);
    assert_int_equal(gold[0], XBUS_SOF);
    assert_int_equal(gold[1], XBUS_GOLD_ADDR);
    assert_int_equal(gold[2], XBUS_GOLD_CTRL);
    assert_int_equal(gold[3], sizeof(k_xbus_payload));
    uint16_t crc = xbus_crc16(&gold[1], 3u + sizeof(k_xbus_payload));
    assert_int_equal(gold[4u + sizeof(k_xbus_payload)], (uint8_t)(crc >> 8));
    assert_int_equal(gold[5u + sizeof(k_xbus_payload)], (uint8_t)(crc & 0xFFu));

    /* 金帧逐字节喂入：完整前不得产出帧。 */
    {
        xbus_parser_t parser;
        xbus_parser_init(&parser);
        xbus_frame_t frame;
        for (size_t i = 0; i < gold_len; i++) {
            int rc = xbus_parser_feed(&parser, gold[i], &frame);
            if (i + 1u < gold_len) {
                assert_int_equal(rc, 0);
            } else {
                assert_int_equal(rc, 1);
            }
        }
        assert_int_equal(parser.frames_ok, 1u);
        assert_xbus_frame_equal(&frame);
    }

    /* 坏 CRC：必须丢弃且不产帧。 */
    {
        uint8_t bad[XBUS_FRAME_MAX];
        memcpy(bad, gold, gold_len);
        bad[gold_len - 1u] = (uint8_t)(bad[gold_len - 1u] ^ 0x01u);
        xbus_parser_t parser;
        xbus_parser_init(&parser);
        xbus_frame_t frame;
        int last = 0;
        uint32_t got = 0;
        for (size_t i = 0; i < gold_len; i++) {
            int rc = xbus_parser_feed(&parser, bad[i], &frame);
            if (rc == 1) got++;
            last = rc;
        }
        assert_int_equal(got, 0u);
        assert_int_equal(last, -1);
        assert_int_equal(parser.frames_ok, 0u);
        assert_int_equal(parser.crc_errors, 1u);
    }

    /* 半包 + 长度域非法。 */
    {
        uint8_t bad[XBUS_FRAME_MAX];
        memcpy(bad, gold, gold_len);
        bad[3] = 0x41u; /* > XBUS_MAX_PAYLOAD */
        xbus_parser_t parser;
        xbus_parser_init(&parser);
        xbus_frame_t frame;
        int rc = 0;
        for (size_t i = 0; i < gold_len; i++) {
            rc = xbus_parser_feed(&parser, bad[i], &frame);
            if (i == 3u) assert_int_equal(rc, -1);
        }
        assert_int_equal(parser.frames_ok, 0u);
        assert_true(parser.len_errors >= 1u);
    }

    /* 噪声专项：前导噪声、帧间噪声、粘包两金帧，须恰好重同步出两个金帧。 */
    {
        static const uint8_t noise_a[] = {0x00, 0x11, 0x22, 0xAA, 0x55, 0x12, 0x34};
        static const uint8_t noise_b[] = {0x02, 0x04, 0x08, 0x10, 0x20};
        uint8_t stream[IMPAIR_MAX_FRAME];
        size_t pos = 0;
        memcpy(stream + pos, noise_a, sizeof(noise_a));
        pos += sizeof(noise_a);
        memcpy(stream + pos, gold, gold_len);
        pos += gold_len;
        memcpy(stream + pos, noise_b, sizeof(noise_b));
        pos += sizeof(noise_b);
        memcpy(stream + pos, gold, gold_len);
        pos += gold_len;
        assert_true(pos < sizeof(stream));

        xbus_parser_t parser;
        xbus_parser_init(&parser);
        xbus_frame_t frames[4];
        uint32_t count = 0;
        for (size_t i = 0; i < pos; i++) {
            xbus_frame_t frame;
            int rc = xbus_parser_feed(&parser, stream[i], &frame);
            if (rc == 1) {
                assert_true(count < 4u);
                frames[count++] = frame;
            }
        }
        assert_int_equal(count, 2u);
        assert_int_equal(parser.frames_ok, 2u);
        assert_int_equal(parser.noise_bytes, sizeof(noise_a) + sizeof(noise_b));
        assert_xbus_frame_equal(&frames[0]);
        assert_xbus_frame_equal(&frames[1]);

        /* 坏帧后紧跟金帧：重同步后仍产出金帧。 */
        uint8_t bad[XBUS_FRAME_MAX];
        memcpy(bad, gold, gold_len);
        bad[gold_len - 1u] = (uint8_t)(bad[gold_len - 1u] ^ 0x01u);
        xbus_parser_init(&parser);
        xbus_frame_t frame;
        uint32_t got_bad = xbus_feed_count(&parser, bad, gold_len, &frame);
        assert_int_equal(got_bad, 0u);
        assert_int_equal(parser.crc_errors, 1u);
        uint32_t got_good = xbus_feed_count(&parser, gold, gold_len, &frame);
        assert_int_equal(got_good, 1u);
        assert_xbus_frame_equal(&frame);
        assert_int_equal(parser.frames_ok, 1u);
    }

    impair_storage_t store;
    impair_cfg_t cfg = impair_default_cfg();
    impair_ctx_t* ctx = impair_create_in(&store, &cfg);
    assert_non_null(ctx);
    uint32_t now_ms = 0;
    for (uint32_t iter = 0; iter < IMPAIR_LOOP_ITERS; iter++) {
        g_injections[IMPAIR_PROTO_XBUS]++;
        if (impair_should_drop(ctx)) continue;
        uint32_t kind = impair_below(ctx, 6u);
        uint8_t pkt[IMPAIR_MAX_FRAME];
        xbus_parser_t parser;
        xbus_parser_init(&parser);

        if (kind == 0u) {
            memcpy(pkt, gold, gold_len);
            pkt[gold_len - 1u] =
                (uint8_t)(pkt[gold_len - 1u] ^ (uint8_t)(1u + impair_below(ctx, 255u)));
            xbus_frame_t frame;
            uint32_t got = xbus_feed_count(&parser, pkt, gold_len, &frame);
            assert_int_equal(got, 0u);
            assert_int_equal(parser.frames_ok, 0u);
            assert_int_equal(parser.crc_errors, 1u);
            ctx->stats.bad_crc_events++;
            ctx->stats.flip_events++;
        } else if (kind == 1u) {
            size_t cut = 1u + (size_t)impair_below(ctx, (uint32_t)(gold_len - 1u));
            xbus_frame_t frame;
            uint32_t got = xbus_feed_count(&parser, gold, cut, &frame);
            assert_int_equal(got, 0u);
            assert_int_equal(parser.frames_ok, 0u);
            ctx->stats.truncate_events++;
            impair_note_fragments(ctx, 1u);
        } else if (kind == 2u) {
            uint32_t noise_len = 0;
            size_t total = impair_build_noisy(ctx, pkt, sizeof(pkt), gold, gold_len, 0u, true,
                                              &noise_len);
            xbus_frame_t frame;
            uint32_t got = xbus_feed_count(&parser, pkt, total, &frame);
            assert_int_equal(got, 1u);
            assert_int_equal(parser.frames_ok, 1u);
            assert_int_equal(parser.noise_bytes, noise_len);
            assert_xbus_frame_equal(&frame);
        } else if (kind == 3u) {
            uint32_t delay = impair_sample_delay(ctx);
            assert_true(delay <= IMPAIR_MAX_DELAY_MS);
            assert_true(impair_queue_push(ctx, gold, gold_len, now_ms, delay));
        } else if (kind == 4u) {
            xbus_frame_t frame;
            int last = 0;
            for (size_t i = 0; i < gold_len; i++) {
                int rc = xbus_parser_feed(&parser, gold[i], &frame);
                if (i + 1u < gold_len) {
                    assert_int_equal(rc, 0);
                } else {
                    assert_int_equal(rc, 1);
                }
                last = rc;
            }
            assert_int_equal(last, 1);
            assert_int_equal(parser.frames_ok, 1u);
            assert_xbus_frame_equal(&frame);
            uint32_t pieces =
                2u + impair_below(ctx, ((uint32_t)ctx->cfg.max_fragments - 1u));
            impair_note_fragments(ctx, pieces);
        } else {
            /* 非长度域单字节翻转：不改变帧长，CRC 必拒绝。 */
            memcpy(pkt, gold, gold_len);
            uint32_t pick = impair_below(ctx, 9u);
            uint32_t idx = (pick < 2u) ? (pick + 1u) : (pick + 2u); /* 1,2,4..10 */
            pkt[idx] = (uint8_t)(pkt[idx] ^ (uint8_t)(1u + impair_below(ctx, 255u)));
            xbus_frame_t frame;
            uint32_t got = xbus_feed_count(&parser, pkt, gold_len, &frame);
            assert_int_equal(got, 0u);
            assert_int_equal(parser.frames_ok, 0u);
            ctx->stats.flip_events++;
        }

        now_ms += 10u + impair_below(ctx, 25u);
        uint8_t due[IMPAIR_MAX_FRAME];
        size_t due_len = 0;
        uint32_t due_seq = 0;
        while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
            xbus_parser_t dparser;
            xbus_parser_init(&dparser);
            xbus_frame_t dframe;
            uint32_t got = xbus_feed_count(&dparser, due, due_len, &dframe);
            assert_int_equal(got, 1u);
            assert_xbus_frame_equal(&dframe);
        }
    }

    now_ms += IMPAIR_MAX_DELAY_MS + 1u;
    uint8_t due[IMPAIR_MAX_FRAME];
    size_t due_len = 0;
    uint32_t due_seq = 0;
    while (impair_queue_pop_due(ctx, now_ms, due, sizeof(due), &due_len, &due_seq)) {
        xbus_parser_t dparser;
        xbus_parser_init(&dparser);
        xbus_frame_t dframe;
        uint32_t got = xbus_feed_count(&dparser, due, due_len, &dframe);
        assert_int_equal(got, 1u);
        assert_xbus_frame_equal(&dframe);
    }
    assert_int_equal(impair_queue_pending(ctx), 0u);

    /* 断链重连：解析器复位（丢失半帧）后金帧再通。 */
    {
        xbus_parser_t parser;
        xbus_parser_init(&parser);
        xbus_frame_t frame;
        assert_int_equal(xbus_parser_feed(&parser, gold[0], &frame), 0);
        assert_int_equal(xbus_parser_feed(&parser, gold[1], &frame), 0);
        ctx->stats.disconnect_events++;
        xbus_parser_init(&parser);
        assert_int_equal(xbus_parser_feed(&parser, gold[0], &frame), 0);
        uint32_t got = 0;
        for (size_t i = 1; i < gold_len; i++) {
            int rc = xbus_parser_feed(&parser, gold[i], &frame);
            if (rc == 1) got++;
            if (i + 1u == gold_len) assert_int_equal(rc, 1);
        }
        assert_int_equal(got, 1u);
        assert_xbus_frame_equal(&frame);
        ctx->stats.reconnect_events++;
    }

    assert_impair_stats(ctx);
    assert_true(ctx->stats.bad_crc_events > 0u);
    g_proto_stats[IMPAIR_PROTO_XBUS] = ctx->stats;
    printf("[impair] xbus injections=%lu drops=%u delayed=%u reorder=%u frag=%u noise_bytes=%u "
           "flips=%u\n",
           g_injections[IMPAIR_PROTO_XBUS], (unsigned)ctx->stats.drops,
           (unsigned)ctx->stats.delayed_events, (unsigned)ctx->stats.reorder_events,
           (unsigned)ctx->stats.fragment_events, (unsigned)ctx->stats.noise_bytes,
           (unsigned)ctx->stats.flip_events);
}

/* ==========================================================================
 * 引擎 fail-closed / PRNG 确定性 / 总注入预算
 * ========================================================================== */

static void test_impair_create_in_fail_closed(void** state) {
    (void)state;
    impair_storage_t store;
    impair_cfg_t cfg = impair_default_cfg();
    assert_non_null(impair_create_in(&store, &cfg));
    assert_null(impair_create_in(NULL, &cfg));
    assert_null(impair_create_in(&store, NULL));

    impair_cfg_t bad = cfg;
    bad.seed = 0u;
    assert_null(impair_create_in(&store, &bad));

    bad = cfg;
    bad.drop_permille = 1001u;
    assert_null(impair_create_in(&store, &bad));

    bad = cfg;
    bad.max_delay_ms = 501u;
    assert_null(impair_create_in(&store, &bad));

    bad = cfg;
    bad.base_delay_ms = 400u;
    bad.jitter_ms = 200u;
    assert_null(impair_create_in(&store, &bad));

    bad = cfg;
    bad.max_noise = 0u;
    assert_null(impair_create_in(&store, &bad));

    bad = cfg;
    bad.max_noise = IMPAIR_MAX_NOISE + 1u;
    assert_null(impair_create_in(&store, &bad));

    bad = cfg;
    bad.max_fragments = 0u;
    assert_null(impair_create_in(&store, &bad));

    bad = cfg;
    bad.max_fragments = IMPAIR_MAX_FRAGMENTS + 1u;
    assert_null(impair_create_in(&store, &bad));

    /* 同一固定种子两次构造：随机序列逐值一致。 */
    impair_storage_t sa;
    impair_storage_t sb;
    impair_cfg_t ca = cfg;
    ca.seed = IMPAIR_DEFAULT_SEED;
    impair_cfg_t cb = ca;
    impair_ctx_t* a = impair_create_in(&sa, &ca);
    impair_ctx_t* b = impair_create_in(&sb, &cb);
    assert_non_null(a);
    assert_non_null(b);
    assert_ptr_equal(a, (void*)sa.raw);
    for (int i = 0; i < 16; i++) {
        assert_int_equal(impair_next_u32(a), impair_next_u32(b));
    }
}

static void test_impair_total_budget(void** state) {
    (void)state;
    static const char* const names[IMPAIR_PROTO_COUNT] = {"modbus", "iec104", "mqtt", "xbus"};
    unsigned long total = 0;
    for (int i = 0; i < IMPAIR_PROTO_COUNT; i++) {
        unsigned long count = g_injections[i];
        assert_true(count >= (unsigned long)IMPAIR_LOOP_ITERS);
        total += count;
        printf("[impair] summary %s: injections=%lu drops=%u delayed=%u reorder=%u "
               "fragment_events=%u fragment_count=%u truncate=%u noise_bytes=%u flips=%u\n",
               names[i], count, (unsigned)g_proto_stats[i].drops,
               (unsigned)g_proto_stats[i].delayed_events,
               (unsigned)g_proto_stats[i].reorder_events,
               (unsigned)g_proto_stats[i].fragment_events,
               (unsigned)g_proto_stats[i].fragment_count,
               (unsigned)g_proto_stats[i].truncate_events,
               (unsigned)g_proto_stats[i].noise_bytes,
               (unsigned)g_proto_stats[i].flip_events);
    }
    assert_true(total >= 100000ul);
    printf("[impair] total_injections=%lu (required >= 100000)\n", total);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_impair_create_in_fail_closed),
        cmocka_unit_test(test_modbus_impairment_survival),
        cmocka_unit_test(test_iec104_impairment_survival),
        cmocka_unit_test(test_mqtt_impairment_survival),
        cmocka_unit_test(test_xbus_impairment_survival),
        cmocka_unit_test(test_impair_total_budget),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
