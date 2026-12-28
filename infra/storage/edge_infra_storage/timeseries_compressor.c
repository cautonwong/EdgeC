#include "timeseries_compressor.h"

#include <math.h>
#include <string.h>

/*
 * ADR-0026: TSDB v2 真压缩，保留 v1 解码兼容。
 *
 * v1 (magic 0x54534442): header(magic,count) + 每点 16B 原始 dod/xor（负压缩，
 * 仅解码，不再写入）。
 *
 * v2 (magic 0x54534443) 布局（小端/变长均为无符号 LEB128，带符号走 ZigZag）：
 *   u32 magic, u32 count
 *   varint first_ts_ms
 *   zigzag-varint first_delta_ms          (count > 1)
 *   zigzag-varint dod[i]                  (i >= 2，Delta-of-Delta)
 *   i8  alp_exponent e                    (scaled = round(v * 10^e))
 *   u8  value_mode                        (0=FFOR 位打包, 1=RLE)
 *   zigzag-varint frame_min               (可缩放值的最小 scaled)
 *   u8  bit_width                         (FFOR; RLE 时为 0)
 *   值区: FFOR 每点 bit_width 位的 (scaled-frame_min)，异常点占位 0；
 *         RLE 每段 (zigzag-varint offset, varint run_len)，异常点 offset=0
 *         且自成一段（由侧表覆盖）。
 *   varint exception_count
 *   异常侧表: 每项 (varint index_delta, u64 raw_bits)
 *
 * 无损性: 可缩放判据是 scaled/10^e 在 double 下与原值逐位相等；不满足
 * （含 NaN/Inf/-0.0/超 int64 范围）一律进异常侧表存原始位模式。
 */
#define TSDB_MAGIC_V1 0x54534442u
#define TSDB_MAGIC_V2 0x54534443u

#define TS_VALUE_MODE_FFOR 0u
#define TS_VALUE_MODE_RLE 1u

/* ALP 指数搜索范围：覆盖 2 位小数仪表到大电量累计值。 */
#define TS_ALP_EXP_MIN (-6)
#define TS_ALP_EXP_MAX 9

static double _pow10i(int e) {
    static const double k_pow10[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9};
    if (e >= 0) return k_pow10[e];
    return 1.0 / k_pow10[-e];
}

/* v 能否以指数 e 精确缩放；能则写出 scaled。 */
static bool _try_scale(double v, int e, int64_t *out_scaled) {
    if (!isfinite(v)) return false;
    if (v == 0.0 && signbit(v)) return false; /* -0.0 逐位保真走侧表 */
    double scaled_d = v * _pow10i(e);
    if (!isfinite(scaled_d)) return false;
    /* 留出 FFOR offset 的 uint64 空间并避开 int64 边界 UB。 */
    if (scaled_d > 4.0e18 || scaled_d < -4.0e18) return false;
    int64_t scaled = (int64_t)llround(scaled_d);
    if ((double)scaled != scaled_d) return false;
    if ((double)scaled / _pow10i(e) != v) return false;
    *out_scaled = scaled;
    return true;
}

/* ---- 变长编码小工具（带容量检查，失败返回 false） ---- */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
} ts_writer_t;

static bool _w_u8(ts_writer_t *w, uint8_t v) {
    if (w->len >= w->cap) return false;
    w->buf[w->len++] = v;
    return true;
}

static bool _w_bytes(ts_writer_t *w, const void *p, size_t n) {
    if (w->cap - w->len < n) return false;
    memcpy(w->buf + w->len, p, n);
    w->len += n;
    return true;
}

static bool _w_varint(ts_writer_t *w, uint64_t v) {
    do {
        uint8_t b = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v) b |= 0x80u;
        if (!_w_u8(w, b)) return false;
    } while (v);
    return true;
}

static uint64_t _zigzag_encode(int64_t v) {
    return ((uint64_t)v << 1) ^ (uint64_t)(v >> 63);
}

static int64_t _zigzag_decode(uint64_t v) {
    return (int64_t)((v >> 1) ^ (uint64_t)(-(int64_t)(v & 1u)));
}

static bool _w_zigzag(ts_writer_t *w, int64_t v) {
    return _w_varint(w, _zigzag_encode(v));
}

static size_t _varint_len(uint64_t v) {
    size_t n = 1;
    while (v >>= 7) n++;
    return n;
}

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
} ts_reader_t;

static bool _r_u8(ts_reader_t *r, uint8_t *out) {
    if (r->pos >= r->len) return false;
    *out = r->buf[r->pos++];
    return true;
}

static bool _r_varint(ts_reader_t *r, uint64_t *out) {
    uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        uint8_t b;
        if (!_r_u8(r, &b)) return false;
        if (shift == 63 && (b & 0x7Eu)) return false; /* 溢出位 */
        v |= (uint64_t)(b & 0x7Fu) << shift;
        if (!(b & 0x80u)) {
            *out = v;
            return true;
        }
    }
    return false;
}

static bool _r_zigzag(ts_reader_t *r, int64_t *out) {
    uint64_t v;
    if (!_r_varint(r, &v)) return false;
    *out = _zigzag_decode(v);
    return true;
}

/* ---- ALP 方案评估 ---- */

typedef struct {
    int exponent;
    int64_t frame_min;
    uint64_t frame_span; /* max-min，FFOR offset 上界 */
    uint8_t bit_width;
    size_t exception_count;
    size_t value_bytes; /* 值区 + 侧表估算字节（择优用） */
    uint8_t mode;
} ts_plan_t;

static uint8_t _bit_width_for(uint64_t span) {
    uint8_t w = 0;
    while (span) {
        w++;
        span >>= 1;
    }
    return w;
}

static void _evaluate_plan(const ts_sample_t *samples, size_t count, int e, ts_plan_t *plan) {
    plan->exponent = e;
    plan->exception_count = 0;
    int64_t mn = INT64_MAX, mx = INT64_MIN;
    for (size_t i = 0; i < count; i++) {
        int64_t scaled;
        if (!_try_scale(samples[i].value, e, &scaled)) {
            plan->exception_count++;
            continue;
        }
        if (scaled < mn) mn = scaled;
        if (scaled > mx) mx = scaled;
    }
    if (plan->exception_count == count) {
        mn = 0;
        mx = 0;
    }
    plan->frame_min = mn;
    plan->frame_span = (uint64_t)(mx - mn);
    plan->bit_width = _bit_width_for(plan->frame_span);

    size_t exc_bytes = _varint_len(plan->exception_count) +
                       plan->exception_count * (1 + sizeof(uint64_t));
    size_t ffor_bytes = ((size_t)plan->bit_width * count + 7) / 8;

    /* RLE 估算：连续相同 offset 合并一段；异常点自成一段。 */
    size_t rle_bytes = 0;
    size_t i = 0;
    while (i < count) {
        int64_t scaled;
        bool ok = _try_scale(samples[i].value, e, &scaled);
        uint64_t offset = ok ? (uint64_t)(scaled - mn) : 0;
        size_t run = 1;
        if (ok) {
            while (i + run < count) {
                int64_t s2;
                if (!_try_scale(samples[i + run].value, e, &s2)) break;
                if ((uint64_t)(s2 - mn) != offset) break;
                run++;
            }
        }
        rle_bytes += _varint_len(_zigzag_encode((int64_t)offset)) + _varint_len(run);
        i += run;
    }

    if (rle_bytes < ffor_bytes) {
        plan->mode = TS_VALUE_MODE_RLE;
        plan->value_bytes = rle_bytes + exc_bytes;
    } else {
        plan->mode = TS_VALUE_MODE_FFOR;
        plan->value_bytes = ffor_bytes + exc_bytes;
    }
}

int ts_compress_batch(const ts_sample_t *samples, size_t count, uint8_t *out_buf,
                      size_t buf_capacity, size_t *out_compressed_len) {
    if (!samples || !out_buf || !out_compressed_len || count == 0) return -1;
    if (count > UINT32_MAX) return -1;

    ts_plan_t best = {0};
    bool have_best = false;
    for (int e = TS_ALP_EXP_MIN; e <= TS_ALP_EXP_MAX; e++) {
        ts_plan_t plan;
        _evaluate_plan(samples, count, e, &plan);
        if (!have_best || plan.value_bytes < best.value_bytes) {
            best = plan;
            have_best = true;
        }
    }

    ts_writer_t w = {.buf = out_buf, .cap = buf_capacity, .len = 0};
    uint32_t magic = TSDB_MAGIC_V2;
    uint32_t n32 = (uint32_t)count;
    if (!_w_bytes(&w, &magic, sizeof(magic)) || !_w_bytes(&w, &n32, sizeof(n32)))
        return -2;

    /* 时间戳：首值 + 首 delta + DoD ZigZag Varint。 */
    if (!_w_varint(&w, samples[0].timestamp_ms)) return -3;
    if (count > 1) {
        int64_t prev_delta = (int64_t)(samples[1].timestamp_ms - samples[0].timestamp_ms);
        if (!_w_zigzag(&w, prev_delta)) return -3;
        for (size_t i = 2; i < count; i++) {
            int64_t delta = (int64_t)(samples[i].timestamp_ms - samples[i - 1].timestamp_ms);
            if (!_w_zigzag(&w, delta - prev_delta)) return -3;
            prev_delta = delta;
        }
    }

    if (!_w_u8(&w, (uint8_t)(int8_t)best.exponent) || !_w_u8(&w, best.mode) ||
        !_w_zigzag(&w, best.frame_min) ||
        !_w_u8(&w, best.mode == TS_VALUE_MODE_FFOR ? best.bit_width : 0))
        return -3;

    if (best.mode == TS_VALUE_MODE_FFOR) {
        unsigned __int128 acc = 0;
        int acc_bits = 0;
        for (size_t i = 0; i < count; i++) {
            int64_t scaled;
            uint64_t offset =
                _try_scale(samples[i].value, best.exponent, &scaled)
                    ? (uint64_t)(scaled - best.frame_min)
                    : 0;
            acc |= (unsigned __int128)offset << acc_bits;
            acc_bits += best.bit_width;
            while (acc_bits >= 8) {
                if (!_w_u8(&w, (uint8_t)(acc & 0xFFu))) return -3;
                acc >>= 8;
                acc_bits -= 8;
            }
        }
        if (acc_bits > 0 && !_w_u8(&w, (uint8_t)(acc & 0xFFu))) return -3;
    } else {
        size_t i = 0;
        while (i < count) {
            int64_t scaled;
            bool ok = _try_scale(samples[i].value, best.exponent, &scaled);
            uint64_t offset = ok ? (uint64_t)(scaled - best.frame_min) : 0;
            size_t run = 1;
            if (ok) {
                while (i + run < count) {
                    int64_t s2;
                    if (!_try_scale(samples[i + run].value, best.exponent, &s2)) break;
                    if ((uint64_t)(s2 - best.frame_min) != offset) break;
                    run++;
                }
            }
            if (!_w_zigzag(&w, (int64_t)offset) || !_w_varint(&w, run)) return -3;
            i += run;
        }
    }

    /* 异常侧表。 */
    if (!_w_varint(&w, best.exception_count)) return -3;
    size_t prev_exc = 0;
    for (size_t i = 0; i < count; i++) {
        int64_t scaled;
        if (_try_scale(samples[i].value, best.exponent, &scaled)) continue;
        uint64_t bits;
        memcpy(&bits, &samples[i].value, sizeof(bits));
        if (!_w_varint(&w, i - prev_exc) || !_w_bytes(&w, &bits, sizeof(bits)))
            return -3;
        prev_exc = i;
    }

    *out_compressed_len = w.len;
    return 0;
}

/* ---- 解码器溢出检查（BLOB 不可信，畸形输入拒绝而非有符号溢出 UB） ---- */

static bool _checked_add_i64(int64_t a, int64_t b, int64_t *out) {
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) return false;
    *out = a + b;
    return true;
}

/* ts + delta 须落在 [0, UINT64_MAX]，越界（溢出/负时间戳）拒绝。 */
static bool _checked_add_ts(uint64_t ts, int64_t delta, uint64_t *out) {
    if (delta >= 0) {
        if (ts > UINT64_MAX - (uint64_t)delta) return false;
        *out = ts + (uint64_t)delta;
    } else {
        uint64_t mag = (uint64_t)(-(delta + 1)) + 1u; /* |delta|，含 INT64_MIN */
        if (ts < mag) return false;
        *out = ts - mag;
    }
    return true;
}

/* frame_min + offset（FFOR 无符号 offset）须落在 int64 范围内。 */
static bool _checked_frame_add_u64(int64_t frame_min, uint64_t offset, int64_t *out) {
    /* 无符号减法回绕恰好给出 INT64_MAX - frame_min 的数学值（frame_min<0 时
     * 结果为 INT64_MAX + |frame_min| ≤ UINT64_MAX，不回绕丢位）。 */
    uint64_t limit = (uint64_t)INT64_MAX - (uint64_t)frame_min;
    if (offset > limit) return false;
    *out = (int64_t)((uint64_t)frame_min + offset);
    return true;
}

static int _decompress_v1(const uint8_t *in_buf, size_t compressed_len, uint32_t count,
                          ts_sample_t *out_samples, size_t max_count, size_t *out_count) {
    size_t n = count < max_count ? count : max_count;
    /* v1 每点固定 16B；截断输入拒绝，不越界读（旧解码器无此检查）。 */
    if (compressed_len < 8 + (size_t)count * 16) return -2;
    const uint8_t *ptr = in_buf + 8;
    uint64_t prev_ts = 0;
    int64_t prev_delta = 0;
    uint64_t prev_bits = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t a, b;
        memcpy(&a, ptr + i * 16, sizeof(a));
        memcpy(&b, ptr + i * 16 + 8, sizeof(b));
        uint64_t ts, bits;
        if (i == 0) {
            ts = a;
            bits = b;
        } else if (i == 1) {
            prev_delta = (int64_t)a;
            if (!_checked_add_ts(prev_ts, prev_delta, &ts)) return -3;
            bits = prev_bits ^ b;
        } else {
            int64_t delta;
            if (!_checked_add_i64(prev_delta, (int64_t)a, &delta)) return -3;
            if (!_checked_add_ts(prev_ts, delta, &ts)) return -3;
            bits = prev_bits ^ b;
            prev_delta = delta;
        }
        double val;
        memcpy(&val, &bits, sizeof(val));
        out_samples[i].timestamp_ms = ts;
        out_samples[i].value = val;
        prev_ts = ts;
        prev_bits = bits;
    }
    *out_count = n;
    return 0;
}

static int _decompress_v2(const uint8_t *in_buf, size_t compressed_len, uint32_t count,
                          ts_sample_t *out_samples, size_t max_count, size_t *out_count) {
    if (count > max_count) return -4; /* v2 需整批解码后才能截断，拒绝半批 */
    ts_reader_t r = {.buf = in_buf, .len = compressed_len, .pos = 8};

    uint64_t ts;
    if (!_r_varint(&r, &ts)) return -2;
    int64_t prev_delta = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (i == 1) {
            if (!_r_zigzag(&r, &prev_delta)) return -2;
            if (!_checked_add_ts(ts, prev_delta, &ts)) return -3;
        } else if (i > 1) {
            int64_t dod;
            if (!_r_zigzag(&r, &dod)) return -2;
            if (!_checked_add_i64(prev_delta, dod, &prev_delta)) return -3;
            if (!_checked_add_ts(ts, prev_delta, &ts)) return -3;
        }
        out_samples[i].timestamp_ms = ts;
    }

    uint8_t exp_byte, mode, bit_width;
    int64_t frame_min;
    if (!_r_u8(&r, &exp_byte) || !_r_u8(&r, &mode) || !_r_zigzag(&r, &frame_min) ||
        !_r_u8(&r, &bit_width))
        return -2;
    int exponent = (int)(int8_t)exp_byte;
    if (exponent < TS_ALP_EXP_MIN || exponent > TS_ALP_EXP_MAX) return -3;
    if (mode != TS_VALUE_MODE_FFOR && mode != TS_VALUE_MODE_RLE) return -3;
    if (bit_width > 64) return -3;

    if (mode == TS_VALUE_MODE_FFOR) {
        unsigned __int128 acc = 0;
        int acc_bits = 0;
        uint64_t mask = bit_width == 64 ? UINT64_MAX : ((1ULL << bit_width) - 1ULL);
        for (uint32_t i = 0; i < count; i++) {
            while (acc_bits < bit_width) {
                uint8_t b;
                if (!_r_u8(&r, &b)) return -2;
                acc |= (unsigned __int128)b << acc_bits;
                acc_bits += 8;
            }
            uint64_t offset = (uint64_t)(acc & mask);
            acc >>= bit_width;
            acc_bits -= bit_width;
            int64_t scaled;
            if (!_checked_frame_add_u64(frame_min, offset, &scaled)) return -3;
            out_samples[i].value = (double)scaled / _pow10i(exponent);
        }
    } else {
        uint32_t filled = 0;
        while (filled < count) {
            int64_t offset;
            uint64_t run;
            if (!_r_zigzag(&r, &offset) || !_r_varint(&r, &run)) return -2;
            if (run == 0 || run > count - filled) return -3;
            int64_t scaled;
            if (!_checked_add_i64(frame_min, offset, &scaled)) return -3;
            double v = (double)scaled / _pow10i(exponent);
            for (uint64_t k = 0; k < run; k++) out_samples[filled++].value = v;
        }
    }

    uint64_t exc_count;
    if (!_r_varint(&r, &exc_count)) return -2;
    if (exc_count > count) return -3;
    size_t idx = 0;
    for (uint64_t k = 0; k < exc_count; k++) {
        uint64_t delta;
        if (!_r_varint(&r, &delta)) return -2;
        /* 先判界再相加：delta 近 SIZE_MAX 时 idx+delta 会回绕落回 [0,count)。
         * 不变式 idx < count（首项 idx=0 且 count>0 时 exc_count>0 才进循环），
         * 故 count-idx 不下溢；合法编码的 delta 恒 < count-idx。 */
        if (delta >= (uint64_t)(count - idx)) return -3;
        idx += (size_t)delta;
        if (r.len - r.pos < sizeof(uint64_t)) return -2;
        uint64_t bits;
        memcpy(&bits, r.buf + r.pos, sizeof(bits));
        r.pos += sizeof(bits);
        memcpy(&out_samples[idx].value, &bits, sizeof(bits));
    }

    *out_count = count;
    return 0;
}

int ts_decompress_batch(const uint8_t *in_buf, size_t compressed_len, ts_sample_t *out_samples,
                        size_t max_count, size_t *out_count) {
    if (!in_buf || !out_samples || !out_count) return -1;
    if (compressed_len < 8) return -2;
    uint32_t magic, count;
    memcpy(&magic, in_buf, sizeof(magic));
    memcpy(&count, in_buf + 4, sizeof(count));
    if (magic == TSDB_MAGIC_V1)
        return _decompress_v1(in_buf, compressed_len, count, out_samples, max_count, out_count);
    if (magic == TSDB_MAGIC_V2)
        return _decompress_v2(in_buf, compressed_len, count, out_samples, max_count, out_count);
    return -3;
}
