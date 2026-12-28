/**
 * @file telemetry_chunks.c
 * @brief ADR-0026 列式 BLOB 批写：telemetry_chunks 的写入/读回/过期清理。
 */
#include "telemetry_chunks.h"

#include <sqlite3.h>
#include <stdlib.h>

#include "edge_log.h"
#include "sqlite_service_internal.h"

int sqlite_svc_write_telemetry_chunk(sqlite_svc_t *svc, uint32_t tag_id,
                                     const ts_sample_t *samples, size_t count) {
    if (!svc || !svc->db || !samples || count == 0 ||
        count > EDGE_TELEMETRY_CHUNK_MAX_POINTS)
        return -1;
    for (size_t i = 1; i < count; i++) {
        if (samples[i].timestamp_ms < samples[i - 1].timestamp_ms) return -1;
    }

    /* v2 最坏情况：每点 DoD varint(≤10) + FFOR 占位(≤8) + 异常侧表(≤9)
     * ≈27B/pt（混合可缩放点时三者叠加）；按 32B/pt 预留留余量。 */
    size_t cap = 64 + count * 32;
    uint8_t *payload = malloc(cap);
    if (!payload) return -1;
    size_t payload_len = 0;
    int rc = ts_compress_batch(samples, count, payload, cap, &payload_len);
    if (rc != 0) {
        free(payload);
        return rc;
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "INSERT OR REPLACE INTO telemetry_chunks"
        "(tag_id, start_ts_ms, end_ts_ms, count, codec, payload) VALUES (?, ?, ?, ?, ?, ?);";
    if (sqlite3_prepare_v2(svc->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: telemetry_chunks prepare failed: %s",
                  sqlite3_errmsg(svc->db));
        free(payload);
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)tag_id);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)samples[0].timestamp_ms);
    sqlite3_bind_int64(stmt, 3, (sqlite3_int64)samples[count - 1].timestamp_ms);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)count);
    sqlite3_bind_int(stmt, 5, EDGE_TELEMETRY_CHUNK_CODEC_V2);
    sqlite3_bind_blob(stmt, 6, payload, (int)payload_len, SQLITE_TRANSIENT);
    rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    if (rc != 0)
        LOG_ERROR(LOG_CAT_CORE, "DB: telemetry_chunks write failed: %s", sqlite3_errmsg(svc->db));
    sqlite3_finalize(stmt);
    free(payload);
    return rc;
}

int sqlite_svc_read_telemetry_chunk(sqlite_svc_t *svc, uint32_t tag_id, uint64_t start_ts_ms,
                                    ts_sample_t *out, size_t cap, size_t *out_count) {
    if (!svc || !svc->db || !out || !out_count) return -1;
    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "SELECT payload FROM telemetry_chunks WHERE tag_id = ? AND start_ts_ms = ?;";
    if (sqlite3_prepare_v2(svc->db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)tag_id);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)start_ts_ms);
    int rc;
    int step = sqlite3_step(stmt);
    if (step == SQLITE_ROW) {
        const void *blob = sqlite3_column_blob(stmt, 0);
        int blob_len = sqlite3_column_bytes(stmt, 0);
        rc = (blob && blob_len > 0)
                 ? ts_decompress_batch((const uint8_t *)blob, (size_t)blob_len, out, cap,
                                       out_count)
                 : -1;
    } else if (step == SQLITE_DONE) {
        rc = 1;
    } else {
        rc = -1;
    }
    sqlite3_finalize(stmt);
    return rc;
}

int sqlite_svc_gc_telemetry_chunks(sqlite_svc_t *svc, uint64_t cutoff_ts_ms) {
    if (!svc || !svc->db) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(svc->db, "DELETE FROM telemetry_chunks WHERE end_ts_ms < ?;", -1,
                           &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)cutoff_ts_ms);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? sqlite3_changes(svc->db) : -1;
    sqlite3_finalize(stmt);
    return rc;
}
