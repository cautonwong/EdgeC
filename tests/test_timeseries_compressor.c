/* Release 构建带 -DNDEBUG，assert() 会被抹成空语句 → 测试变空壳 */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "timeseries_compressor.h"

/* ADR-0026: TSDB v2 真压缩（ALP+FFOR/RLE+异常侧表）、v1 解码兼容、
 * 压缩率门禁 ≤3.0 B/pt（工业仪表典型负载）。 */

static ts_sample_t g_in[2000];
static ts_sample_t g_out[2000];
static uint8_t g_buf[65536];

/* 手构 v2 BLOB 的小工具（畸形输入负例用，与编码器格式对齐）。 */
typedef struct {
    uint8_t buf[256];
    size_t len;
} blob_t;

static void blob_u8(blob_t *b, uint8_t v) { b->buf[b->len++] = v; }
static void blob_u64(blob_t *b, uint64_t v) {
    memcpy(b->buf + b->len, &v, sizeof(v));
    b->len += sizeof(v);
}
static void blob_varint(blob_t *b, uint64_t v) {
    do {
        uint8_t byte = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v) byte |= 0x80u;
        blob_u8(b, byte);
    } while (v);
}
static void blob_zigzag(blob_t *b, int64_t v) {
    blob_varint(b, ((uint64_t)v << 1) ^ (uint64_t)(v >> 63));
}
static void blob_header(blob_t *b, uint32_t count) {
    uint32_t magic = 0x54534443u; /* TSDB v2 */
    memcpy(b->buf, &magic, 4);
    memcpy(b->buf + 4, &count, 4);
    b->len = 8;
}
/* count 点等距时间戳（first=1000, delta=1000, dod=0）+ 值区头。 */
static void blob_ts_and_value_header(blob_t *b, uint32_t count, int8_t exponent, uint8_t mode,
                                     int64_t frame_min, uint8_t bit_width) {
    blob_varint(b, 1000);
    if (count > 1) blob_zigzag(b, 1000);
    for (uint32_t i = 2; i < count; i++) blob_zigzag(b, 0);
    blob_u8(b, (uint8_t)exponent);
    blob_u8(b, mode);
    blob_zigzag(b, frame_min);
    blob_u8(b, bit_width);
}

static size_t roundtrip(size_t n) {
    size_t cl = 0, oc = 0;
    assert(ts_compress_batch(g_in, n, g_buf, sizeof(g_buf), &cl) == 0);
    assert(cl > 0);
    assert(ts_decompress_batch(g_buf, cl, g_out, 2000, &oc) == 0);
    assert(oc == n);
    for (size_t i = 0; i < n; i++) {
        assert(g_out[i].timestamp_ms == g_in[i].timestamp_ms);
        uint64_t a, b;
        memcpy(&a, &g_in[i].value, sizeof(a));
        memcpy(&b, &g_out[i].value, sizeof(b));
        assert(a == b); /* 逐位无损，含 NaN/-0.0 */
    }
    return cl;
}

int main(void) {
    printf("=== Test Time-Series Compressor (ADR-0026 v2) Start ===\n");

    /* 原有小批往返 */
    ts_sample_t original[5] = {{.timestamp_ms = 1700000000000ULL, .value = 22.5},
                               {.timestamp_ms = 1700000001000ULL, .value = 22.6},
                               {.timestamp_ms = 1700000002000ULL, .value = 22.6},
                               {.timestamp_ms = 1700000003000ULL, .value = 22.8},
                               {.timestamp_ms = 1700000004000ULL, .value = 23.0}};
    memcpy(g_in, original, sizeof(original));
    roundtrip(5);
    roundtrip(1);
    roundtrip(2);

    /* 压缩率门禁：1 Hz、2 位小数随机游走 1000 点 ≤ 3.0 B/pt */
    srand(42);
    double v = 220.00;
    for (int i = 0; i < 1000; i++) {
        g_in[i].timestamp_ms = 1700000000000ULL + (uint64_t)i * 1000;
        v += (rand() % 21 - 10) / 100.0;
        g_in[i].value = round(v * 100.0) / 100.0;
    }
    size_t cl = roundtrip(1000);
    printf("random-walk 2dp: %zu bytes, %.3f B/pt (gate <= 3.0)\n", cl, (double)cl / 1000.0);
    assert((double)cl / 1000.0 <= 3.0);

    /* 常值走 RLE，应远低于门禁 */
    for (int i = 0; i < 1000; i++) {
        g_in[i].timestamp_ms = 1700000000000ULL + (uint64_t)i * 1000;
        g_in[i].value = 22.5;
    }
    cl = roundtrip(1000);
    printf("constant: %zu bytes, %.3f B/pt\n", cl, (double)cl / 1000.0);
    assert((double)cl / 1000.0 <= 1.5);

    /* 异常侧表：NaN/Inf/-0.0/无理数/极大极小逐位保真 */
    double vals[] = {0.0, -0.0, NAN, INFINITY, -INFINITY, 3.141592653589793,
                     1e300, 1e-300, -12345.678, 1000000.0, 0.1, 22.5};
    for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        g_in[i].timestamp_ms = 1000 + i * 7;
        g_in[i].value = vals[i];
    }
    roundtrip(sizeof(vals) / sizeof(vals[0]));

    /* 不规则/倒退时间戳 */
    for (int i = 0; i < 100; i++) {
        g_in[i].timestamp_ms = 5000000ULL - (uint64_t)i * 333;
        g_in[i].value = i * 0.01;
    }
    roundtrip(100);

    /* v1 存量 BLOB 解码兼容（手构 v1 格式） */
    uint8_t v1[8 + 16 * 3];
    uint32_t magic = 0x54534442u, count = 3;
    memcpy(v1, &magic, 4);
    memcpy(v1 + 4, &count, 4);
    uint64_t ts = 1700000000000ULL;
    double d1 = 22.5, d2 = 22.6, d3 = 22.8;
    uint64_t b1, b2, b3;
    memcpy(&b1, &d1, 8);
    memcpy(&b2, &d2, 8);
    memcpy(&b3, &d3, 8);
    int64_t delta = 1000, dod = 0;
    uint64_t x2 = b2 ^ b1, x3 = b3 ^ b2;
    memcpy(v1 + 8, &ts, 8);
    memcpy(v1 + 16, &b1, 8);
    memcpy(v1 + 24, &delta, 8);
    memcpy(v1 + 32, &x2, 8);
    memcpy(v1 + 40, &dod, 8);
    memcpy(v1 + 48, &x3, 8);
    size_t oc = 0;
    assert(ts_decompress_batch(v1, sizeof(v1), g_out, 2000, &oc) == 0 && oc == 3);
    assert(g_out[0].timestamp_ms == ts && g_out[0].value == 22.5);
    assert(g_out[2].timestamp_ms == ts + 2000 && g_out[2].value == 22.8);

    /* 截断/坏魔数拒绝，不越界 */
    assert(ts_decompress_batch(v1, 20, g_out, 2000, &oc) != 0);
    v1[0] = 0;
    assert(ts_decompress_batch(v1, sizeof(v1), g_out, 2000, &oc) != 0);
    assert(ts_compress_batch(g_in, 0, g_buf, sizeof(g_buf), &cl) != 0);
    assert(ts_compress_batch(g_in, 100, g_buf, 4, &cl) != 0);

    /* 畸形 v2 BLOB 负例（PR #654 复审 #5）：溢出/回绕一律拒绝，不 UB 不静默损坏 */
    blob_t bl;

    /* 异常表 delta 近 SIZE_MAX：idx=1 后 delta=UINT64_MAX，旧 idx+=delta 回绕到 0
     * 会绕过越界检查覆盖样本 0；新判界 delta >= count-idx 必须拒绝。 */
    blob_header(&bl, 4);
    blob_ts_and_value_header(&bl, 4, 2, 0, 0, 0); /* FFOR, bit_width=0 无值字节 */
    blob_varint(&bl, 2);                          /* exception_count */
    blob_varint(&bl, 1);                          /* 首异常 idx=1 */
    blob_u64(&bl, 0x7FF8000000000000ULL);         /* NaN raw bits */
    blob_varint(&bl, UINT64_MAX);                 /* 回绕 delta */
    blob_u64(&bl, 0x3FF0000000000000ULL);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);

    /* 异常表 delta 恰达边界 count-idx（idx=3,count=4,delta=1）同样拒绝；
     * 合法上界 delta=count-1-idx 应通过（正例对照）。 */
    blob_header(&bl, 4);
    blob_ts_and_value_header(&bl, 4, 2, 0, 0, 0);
    blob_varint(&bl, 2);
    blob_varint(&bl, 3);
    blob_u64(&bl, 0x3FF0000000000000ULL);
    blob_varint(&bl, 1);
    blob_u64(&bl, 0x4000000000000000ULL);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);
    blob_header(&bl, 4);
    blob_ts_and_value_header(&bl, 4, 2, 0, 0, 0);
    blob_varint(&bl, 1);
    blob_varint(&bl, 3); /* idx=3=count-1 合法 */
    blob_u64(&bl, 0x3FF0000000000000ULL);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) == 0 && oc == 4);
    assert(g_out[3].value == 1.0);

    /* 时间戳溢出：first_ts 近 UINT64_MAX + 正 delta；负 delta 使 ts<0；
     * DoD 使 prev_delta 超 INT64_MAX。 */
    blob_header(&bl, 2);
    blob_varint(&bl, UINT64_MAX - 10);
    blob_zigzag(&bl, 100);
    blob_u8(&bl, 0);
    blob_u8(&bl, 0);
    blob_zigzag(&bl, 0);
    blob_u8(&bl, 0);
    blob_varint(&bl, 0);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);
    blob_header(&bl, 2);
    blob_varint(&bl, 10);
    blob_zigzag(&bl, -100);
    blob_u8(&bl, 0);
    blob_u8(&bl, 0);
    blob_zigzag(&bl, 0);
    blob_u8(&bl, 0);
    blob_varint(&bl, 0);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);
    blob_header(&bl, 3);
    blob_varint(&bl, 0);
    blob_zigzag(&bl, INT64_MAX);
    blob_zigzag(&bl, 1); /* prev_delta += dod 溢出 */
    blob_u8(&bl, 0);
    blob_u8(&bl, 0);
    blob_zigzag(&bl, 0);
    blob_u8(&bl, 0);
    blob_varint(&bl, 0);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);

    /* frame 溢出 FFOR：frame_min=INT64_MAX-1, offset=0xFF；
     * RLE：frame_min=INT64_MAX, offset=+1 与 frame_min=-1, offset=INT64_MIN。 */
    blob_header(&bl, 2);
    blob_ts_and_value_header(&bl, 2, 0, 0, INT64_MAX - 1, 8);
    blob_u8(&bl, 0xFF);
    blob_u8(&bl, 0x00);
    blob_varint(&bl, 0);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);
    blob_header(&bl, 2);
    blob_ts_and_value_header(&bl, 2, 0, 1, INT64_MAX, 0); /* RLE */
    blob_zigzag(&bl, 1);
    blob_varint(&bl, 2);
    blob_varint(&bl, 0);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);
    blob_header(&bl, 2);
    blob_ts_and_value_header(&bl, 2, 0, 1, -1, 0);
    blob_zigzag(&bl, INT64_MIN);
    blob_varint(&bl, 2);
    blob_varint(&bl, 0);
    assert(ts_decompress_batch(bl.buf, bl.len, g_out, 2000, &oc) != 0);

    /* v1 同类溢出：ts 近 UINT64_MAX + delta=100 拒绝 */
    uint8_t v1ovf[8 + 16 * 2];
    uint32_t magic1 = 0x54534442u, count1 = 2;
    memcpy(v1ovf, &magic1, 4);
    memcpy(v1ovf + 4, &count1, 4);
    uint64_t ts_max = UINT64_MAX - 10;
    int64_t delta100 = 100;
    uint64_t zero64 = 0;
    memcpy(v1ovf + 8, &ts_max, 8);
    memcpy(v1ovf + 16, &zero64, 8);
    memcpy(v1ovf + 24, &delta100, 8);
    memcpy(v1ovf + 32, &zero64, 8);
    assert(ts_decompress_batch(v1ovf, sizeof(v1ovf), g_out, 2000, &oc) != 0);

    printf("=== Test Time-Series Compressor Passed ===\n");
    return 0;
}
