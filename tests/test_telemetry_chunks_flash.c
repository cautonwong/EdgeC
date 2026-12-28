/**
 * @file test_telemetry_chunks_flash.c
 * @brief ADR-0026: telemetry_chunks 列式 BLOB 批写闭环 + eMMC 磨损遥测解析。
 */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uv.h>

#include "edge_flash_health.h"
#include "sqlite_service.h"
#include "telemetry_chunks.h"

static void remove_db_files(const char *path) {
    unlink(path);
    char sidecar[256];
    snprintf(sidecar, sizeof(sidecar), "%s-wal", path);
    unlink(sidecar);
    snprintf(sidecar, sizeof(sidecar), "%s-shm", path);
    unlink(sidecar);
}

static void test_chunks(void) {
    const char *path = "/tmp/test_telemetry_chunks.db";
    remove_db_files(path);
    uv_loop_t loop;
    uv_loop_init(&loop);
    sqlite_config_t cfg = {
        .strategy = STRATEGY_LITE, .db_path = path, .batch_size = 0, .flush_interval_ms = 0};
    sqlite_svc_t *svc = sqlite_svc_create(&loop, &cfg);
    assert(svc != NULL);
    assert(sqlite_service_schema_version() >= 23);

    /* 500 点 1 Hz 2 位小数 chunk 写入/读回逐点一致 */
    static ts_sample_t in[500];
    static ts_sample_t out[500];
    srand(7);
    double v = 380.00;
    for (int i = 0; i < 500; i++) {
        in[i].timestamp_ms = 1700000000000ULL + (uint64_t)i * 1000;
        v += (rand() % 11 - 5) / 100.0;
        in[i].value = round(v * 100.0) / 100.0;
    }
    assert(sqlite_svc_write_telemetry_chunk(svc, 42, in, 500) == 0);
    size_t oc = 0;
    assert(sqlite_svc_read_telemetry_chunk(svc, 42, in[0].timestamp_ms, out, 500, &oc) == 0);
    assert(oc == 500);
    for (int i = 0; i < 500; i++) {
        assert(out[i].timestamp_ms == in[i].timestamp_ms);
        assert(out[i].value == in[i].value);
    }

    /* 不存在返回 1；乱序/超限拒绝 */
    assert(sqlite_svc_read_telemetry_chunk(svc, 42, 123, out, 500, &oc) == 1);
    ts_sample_t bad[2] = {{2000, 1.0}, {1000, 2.0}};
    assert(sqlite_svc_write_telemetry_chunk(svc, 42, bad, 2) != 0);
    assert(sqlite_svc_write_telemetry_chunk(svc, 42, in, 1001) != 0);

    /* 过期 GC 按 end_ts_ms 整行删 */
    assert(sqlite_svc_gc_telemetry_chunks(svc, in[499].timestamp_ms) == 0);
    assert(sqlite_svc_gc_telemetry_chunks(svc, in[499].timestamp_ms + 1) == 1);
    assert(sqlite_svc_read_telemetry_chunk(svc, 42, in[0].timestamp_ms, out, 500, &oc) == 1);

    sqlite_svc_destroy(svc);
    uv_loop_close(&loop);
    remove_db_files(path);
    printf("telemetry_chunks ok\n");
}

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(text, f);
    fclose(f);
}

static void test_flash_health(void) {
    uint8_t a = 0, b = 0, eol = 0;
    assert(edge_flash_parse_life_time("0x01 0x02\n", &a, &b) == 0 && a == 1 && b == 2);
    assert(edge_flash_parse_life_time("garbage", &a, &b) != 0);
    assert(edge_flash_parse_pre_eol("0x02\n", &eol) == 0 && eol == 2);
    assert(edge_flash_parse_pre_eol("", &eol) != 0);
    uint64_t wb = 0;
    assert(edge_flash_parse_write_bytes("rchar: 1\nwrite_bytes: 4096\n", &wb) == 0 && wb == 4096);
    assert(edge_flash_parse_write_bytes("rchar: 1\n", &wb) != 0);

    /* fixture 目录注入 */
    char dir[] = "/tmp/test_flash_health_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char path[512];
    snprintf(path, sizeof(path), "%s/life_time", dir);
    write_text(path, "0x03 0x04\n");
    snprintf(path, sizeof(path), "%s/pre_eol_info", dir);
    write_text(path, "0x02\n");
    snprintf(path, sizeof(path), "%s/io", dir);
    write_text(path, "write_bytes: 1048576\n");

    edge_flash_health_t h;
    assert(edge_flash_health_read_at(dir, path, &h) == 0);
    assert(h.present && h.life_time_a == 3 && h.life_time_b == 4);
    assert(h.pre_eol_info == 2);
    assert(h.write_bytes_valid && h.write_bytes == 1048576);

    /* 无 eMMC 目录：present=false 不是错误 */
    assert(edge_flash_health_read_at("/tmp/does-not-exist-xyz", NULL, &h) == 0);
    assert(!h.present);
    assert(edge_flash_health_read(NULL) != 0);

    /* 本机扫描不崩（开发机大概率无 eMMC，只断言返回 0） */
    assert(edge_flash_health_read(&h) == 0);
    printf("flash_health ok (host present=%d write_bytes_valid=%d)\n", h.present,
           h.write_bytes_valid);
}

int main(void) {
    printf("=== Test Telemetry Chunks + Flash Health (ADR-0026) ===\n");
    test_chunks();
    test_flash_health();
    printf("=== Passed ===\n");
    return 0;
}
