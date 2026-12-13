/**
 * @file app_point_history_sqlite.h
 * @brief App point history database: batch append, retention/quota, 1m rollup.
 *
 * Design 06 keeps app point history out of the control database. This adapter
 * owns a separate database file and a dedicated SQLite connection; the host
 * only enqueues published samples, so point_publish never runs SQL (D-11).
 * The writer thread commits every second or every 200 rows, whichever first,
 * and runs retention/quota plus the 1-minute rollup hourly.
 */
#ifndef APP_POINT_HISTORY_SQLITE_H
#define APP_POINT_HISTORY_SQLITE_H

#include <stddef.h>
#include <stdint.h>

#include "edgeos/point_history.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Design 06 defaults; a product profile may only tighten them. */
#define APP_POINT_HISTORY_RAW_RETENTION_MS (7LL * 24 * 3600 * 1000)
#define APP_POINT_HISTORY_MINUTE_RETENTION_MS (90LL * 24 * 3600 * 1000)
#define APP_POINT_HISTORY_PER_APP_BYTES (128LL * 1024 * 1024)
#define APP_POINT_HISTORY_GLOBAL_BYTES (1024LL * 1024 * 1024)

/** Rows per commit; the writer also commits after one second of quiet. */
#define APP_POINT_HISTORY_BATCH_MAX 200u
/** Upper bound for rows waiting for the writer; overflow is counted and dropped. */
#define APP_POINT_HISTORY_QUEUE_MAX 4096u

typedef struct {
    /** 0 keeps raw forever. */
    int64_t raw_retention_ms;
    /** 0 keeps 1-minute rows forever. */
    int64_t minute_retention_ms;
    /** 0 disables the per-app quota. */
    int64_t per_app_bytes;
    /** 0 disables the global quota. */
    int64_t global_bytes;
} app_point_history_policy_t;

typedef struct app_point_history_port app_point_history_port_t;

/**
 * Open or create db_path, create the schema on a fresh file, and start the
 * batch writer. policy NULL uses the design 06 defaults. On failure *out is
 * NULL and reason carries the cause.
 */
int app_point_history_sqlite_open(const char *db_path, const app_point_history_policy_t *policy,
                                  app_point_history_port_t **out, char *reason,
                                  size_t reason_size);

/** Flush queued rows, join the writer and close both connections. */
void app_point_history_sqlite_close(app_point_history_port_t *port);

/**
 * Queue one published sample for the writer. The dedup key is
 * (app_id, point_name, contract_version, source_ts, seq); re-appending the
 * same key never creates a second row. Returns 0, or -1 on a full queue.
 */
int app_point_history_append(app_point_history_port_t *port, const char *app_id,
                             const char *point_name, const char *contract_version,
                             int64_t source_ts, uint64_t seq, double value, uint8_t quality);

/** Commit queued rows now (tests and shutdown). */
int app_point_history_flush(app_point_history_port_t *port);

/**
 * Roll complete minutes into app_point_history_1m. Each bucket keeps the last
 * sample whose quality is good (quality 0); a bucket without a good sample
 * produces no 1-minute row. Idempotent.
 */
int app_point_history_downsample(app_point_history_port_t *port, int64_t now_ms);

/**
 * Delete history past the policy retention, then trim the oldest raw rows and
 * then the oldest 1-minute rows until both quotas hold.
 */
int app_point_history_retain(app_point_history_port_t *port, int64_t now_ms);

/** Rows deleted by retention/quota since open. */
uint64_t app_point_history_pruned_rows(const app_point_history_port_t *port);

/** Fill a history source port that queries this database, newest first. */
void app_point_history_source(app_point_history_port_t *port, edge_history_source_t *out);

/**
 * Test seam: exit(13) after a batch's inserts and before COMMIT, emulating a
 * power loss. The transaction is rolled back by SQLite on the next open.
 */
void app_point_history_set_crash_before_commit(app_point_history_port_t *port, int enabled);

#ifdef __cplusplus
}
#endif

#endif /* APP_POINT_HISTORY_SQLITE_H */
