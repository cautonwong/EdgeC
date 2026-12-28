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

    printf("=== Test Time-Series Compressor Passed ===\n");
    return 0;
}
