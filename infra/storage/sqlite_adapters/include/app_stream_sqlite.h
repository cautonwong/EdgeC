#ifndef APP_STREAM_SQLITE_H
#define APP_STREAM_SQLITE_H

#include <stddef.h>
#include <stdint.h>

#include "edgeos/point_history.h"

#ifdef __cplusplus
extern "C" {
#endif

struct sqlite3;

typedef enum {
    APP_STREAM_SCHEMA_AUTO = 0,
    APP_STREAM_SCHEMA_SNF,
    APP_STREAM_SCHEMA_DCU,
} app_stream_schema_t;

/** One telemetry row exported through the app host stream port. */
typedef struct {
    uint64_t cursor;   /**< monotonic row sequence over the allowed tag set */
    uint32_t handle;   /**< product tag id (SnF tag_id / DCU OAD) */
    uint64_t ts_ms;    /**< row wall timestamp converted to epoch milliseconds */
    double value;
    uint8_t quality;   /**< app_host_quality_t: 0 good, 1 bad, 2 uncertain */
    uint64_t source_ts;
} app_stream_sqlite_row_t;

/**
 * Read telemetry rows after max(after_cursor, durable acked bookmark), restricted
 * in SQL to allowed_handles (SnF wall_ts_us schema or DCU timestamp schema).
 * Durable app_stream_state/app_stream_cursor tables map cursors to (ts,tie_key)
 * bookmarks so GC/pruning cannot freeze the stream.
 */
int app_stream_sqlite_pull(struct sqlite3 *db, app_stream_schema_t schema,
                           const uint32_t *allowed_handles, size_t allowed_count,
                           const char *app_id, uint64_t after_cursor, uint32_t limit,
                           app_stream_sqlite_row_t *out, size_t cap, size_t *count, char *reason,
                           size_t reason_size);

/** Advance the durable per-app cursor monotonically (never moves backwards). */
int app_stream_sqlite_ack(struct sqlite3 *db, const char *app_id, uint64_t cursor, char *reason,
                          size_t reason_size);

/**
 * Bounded product-telemetry history source implementing edge_history_source_t
 * from point_history.h. Rows for one handle are returned newest first with
 * source_ts <= end_ts; the result order is (source_ts DESC, seq DESC). The
 * caller provides storage whose lifetime covers the source.
 */
typedef struct {
    struct sqlite3 *db;
    app_stream_schema_t schema;
    uint32_t handle;
} app_stream_history_source_t;

void app_stream_sqlite_history_source(app_stream_history_source_t *storage, struct sqlite3 *db,
                                      app_stream_schema_t schema, uint32_t handle,
                                      edge_history_source_t *out);

#ifdef __cplusplus
}
#endif

#endif /* APP_STREAM_SQLITE_H */
