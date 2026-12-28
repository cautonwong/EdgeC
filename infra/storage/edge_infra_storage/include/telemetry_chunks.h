#ifndef TELEMETRY_CHUNKS_H
#define TELEMETRY_CHUNKS_H

#include <stddef.h>
#include <stdint.h>

#include "sqlite_service.h"
#include "timeseries_compressor.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * ADR-0026 列式 BLOB 批写：按 tag_id 聚合 100–1,000 点，经 TSDB v2 压缩
 * 打包成 1 个 BLOB 写入 telemetry_chunks（schema v23），替代逐行插
 * telemetry。codec 列记录压缩格式版本（当前 2）。
 */
#define EDGE_TELEMETRY_CHUNK_CODEC_V2 2
#define EDGE_TELEMETRY_CHUNK_MIN_POINTS 100u
#define EDGE_TELEMETRY_CHUNK_MAX_POINTS 1000u

/**
 * 写入一个 chunk。samples 须按 timestamp_ms 升序，count 在
 * [1, EDGE_TELEMETRY_CHUNK_MAX_POINTS]（聚合下限由调用方调度保证，
 * 尾批允许小于 MIN）。同 (tag_id, start_ts_ms) 重写覆盖。
 * 返回 0 成功，负值失败。
 */
int sqlite_svc_write_telemetry_chunk(sqlite_svc_t *svc, uint32_t tag_id,
                                     const ts_sample_t *samples, size_t count);

/**
 * 读回 (tag_id, start_ts_ms) 的 chunk 并解压到 out（容量 cap）。
 * 返回 0 成功并写 *out_count；不存在返回 1；其余负值失败。
 */
int sqlite_svc_read_telemetry_chunk(sqlite_svc_t *svc, uint32_t tag_id, uint64_t start_ts_ms,
                                    ts_sample_t *out, size_t cap, size_t *out_count);

/** 删除 end_ts_ms < cutoff_ts_ms 的过期 chunk，返回删除行数，负值失败。 */
int sqlite_svc_gc_telemetry_chunks(sqlite_svc_t *svc, uint64_t cutoff_ts_ms);

#ifdef __cplusplus
}
#endif

#endif /* TELEMETRY_CHUNKS_H */
