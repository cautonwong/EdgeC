#ifndef APP_STREAM_SQLITE_H
#define APP_STREAM_SQLITE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sqlite_svc_s sqlite_svc_t;

/** One SnF telemetry row exported through the app host stream port. */
typedef struct {
    uint64_t cursor;   /**< SnF wall_ts_us, monotonic per persisted record */
    uint32_t handle;   /**< product tag id (SnF tag_id) */
    uint64_t ts_ms;    /**< wall_ts_us converted to epoch milliseconds */
    double value;
    uint8_t quality;   /**< app_host_quality_t: 0 good, 1 bad, 2 uncertain */
    uint64_t source_ts;
} app_stream_sqlite_row_t;

/**
 * Read SnF telemetry rows after max(after_cursor, durable app cursor).
 * The per-app cursor table is created lazily in the product SQLite database.
 * The app host layer still filters every row through stream.read/tags.read.
 */
int app_stream_sqlite_pull(sqlite_svc_t *db, const char *app_id, uint64_t after_cursor,
                           uint32_t limit, app_stream_sqlite_row_t *out, size_t cap,
                           size_t *count, char *reason, size_t reason_size);

/** Advance the durable per-app cursor monotonically (never moves backwards). */
int app_stream_sqlite_ack(sqlite_svc_t *db, const char *app_id, uint64_t cursor, char *reason,
                          size_t reason_size);

#ifdef __cplusplus
}
#endif

#endif /* APP_STREAM_SQLITE_H */
