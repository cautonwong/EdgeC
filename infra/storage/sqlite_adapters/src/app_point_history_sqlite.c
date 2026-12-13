/**
 * @file app_point_history_sqlite.c
 * @brief App point history database: batch append, retention/quota, 1m rollup.
 */

#include "app_point_history_sqlite.h"

#include <pthread.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define HISTORY_SCHEMA_VERSION 1
#define HISTORY_MAINTENANCE_MS (3600LL * 1000)
#define HISTORY_MINUTE_MS 60000LL

#define HISTORY_INSERT_SQL                                                                    \
    "INSERT OR IGNORE INTO app_point_history("                                                \
    "app_id, point_name, contract_version, source_ts, seq, value, quality) "                  \
    "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7);"

#define HISTORY_DOWNSAMPLE_SQL                                                                \
    "INSERT OR REPLACE INTO app_point_history_1m("                                            \
    "app_id, point_name, contract_version, bucket_ts, source_ts, seq, value, quality) "       \
    "SELECT h.app_id, h.point_name, h.contract_version, "                                     \
    "(h.source_ts / 60000) * 60000, h.source_ts, h.seq, h.value, h.quality "                  \
    "FROM app_point_history h WHERE h.quality = 0 AND h.source_ts < ?1 "                      \
    "AND NOT EXISTS (SELECT 1 FROM app_point_history h2 "                                     \
    "WHERE h2.app_id = h.app_id AND h2.point_name = h.point_name "                            \
    "AND h2.contract_version = h.contract_version AND h2.quality = 0 "                        \
    "AND h2.source_ts / 60000 = h.source_ts / 60000 "                                         \
    "AND (h2.source_ts > h.source_ts OR "                                                     \
    "(h2.source_ts = h.source_ts AND h2.seq > h.seq)));"

static const char kSchema[] =
    "CREATE TABLE IF NOT EXISTS app_point_history ("
    "app_id TEXT NOT NULL, point_name TEXT NOT NULL, contract_version TEXT NOT NULL, "
    "source_ts INTEGER NOT NULL, seq INTEGER NOT NULL, value REAL NOT NULL, "
    "quality INTEGER NOT NULL, "
    "PRIMARY KEY(app_id, point_name, contract_version, source_ts, seq));"
    "CREATE INDEX IF NOT EXISTS idx_app_point_history_ts ON app_point_history("
    "app_id, contract_version, source_ts, seq);"
    "CREATE INDEX IF NOT EXISTS idx_app_point_history_age ON app_point_history(source_ts);"
    "CREATE TABLE IF NOT EXISTS app_point_history_1m ("
    "app_id TEXT NOT NULL, point_name TEXT NOT NULL, contract_version TEXT NOT NULL, "
    "bucket_ts INTEGER NOT NULL, source_ts INTEGER NOT NULL, seq INTEGER NOT NULL, "
    "value REAL NOT NULL, quality INTEGER NOT NULL, "
    "PRIMARY KEY(app_id, point_name, contract_version, bucket_ts));"
    "CREATE INDEX IF NOT EXISTS idx_app_point_history_1m_age ON app_point_history_1m("
    "bucket_ts);";

typedef struct {
    char app_id[EDGE_HISTORY_APP_ID_SIZE];
    char point_name[EDGE_HISTORY_POINT_SIZE];
    char contract_version[EDGE_HISTORY_CONTRACT_VERSION_SIZE];
    int64_t source_ts;
    uint64_t seq;
    double value;
    uint8_t quality;
} history_row_t;

struct app_point_history_port {
    sqlite3 *db;
    sqlite3 *read_db;
    char *path;
    app_point_history_policy_t policy;
    pthread_t writer;
    int writer_started;
    int stop;
    int crash_before_commit;
    pthread_mutex_t queue_lock;
    pthread_mutex_t io_lock;
    pthread_cond_t queue_cond;
    int queue_lock_ready;
    int io_lock_ready;
    int cond_ready;
    history_row_t *queue;
    size_t queue_head;
    size_t queue_count;
    uint64_t dropped;
    _Atomic uint64_t pruned;
};

static int fail(char *reason, size_t cap, const char *text) {
    if (reason && cap) snprintf(reason, cap, "%s", text);
    return -1;
}

static int exec_sql(sqlite3 *db, const char *sql) {
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

static int64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static int open_db(const char *path, sqlite3 **out) {
    if (sqlite3_open_v2(path, out, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        sqlite3_close(*out);
        *out = NULL;
        return -1;
    }
    sqlite3_busy_timeout(*out, 5000);
    if (exec_sql(*out, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; "
                       "PRAGMA temp_store=MEMORY;") != 0) {
        return -1;
    }
    if (exec_sql(*out, kSchema) != 0) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(*out, "PRAGMA user_version;", -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW &&
            sqlite3_column_int(stmt, 0) > HISTORY_SCHEMA_VERSION) {
            sqlite3_finalize(stmt);
            return -1;
        }
        sqlite3_finalize(stmt);
    }
    char pragma[64];
    snprintf(pragma, sizeof(pragma), "PRAGMA user_version=%d;", HISTORY_SCHEMA_VERSION);
    return exec_sql(*out, pragma);
}

static int queue_push(app_point_history_port_t *port, const char *app_id, const char *point_name,
                      const char *contract_version, int64_t source_ts, uint64_t seq, double value,
                      uint8_t quality) {
    if (!app_id || !point_name || !contract_version || source_ts < 0) return -1;
    if (strlen(app_id) >= sizeof(port->queue[0].app_id) ||
        strlen(point_name) >= sizeof(port->queue[0].point_name) ||
        strlen(contract_version) >= sizeof(port->queue[0].contract_version)) {
        return -1;
    }
    int rc = -1;
    pthread_mutex_lock(&port->queue_lock);
    if (port->queue_count < APP_POINT_HISTORY_QUEUE_MAX) {
        history_row_t *row = &port->queue[(port->queue_head + port->queue_count) %
                                          APP_POINT_HISTORY_QUEUE_MAX];
        memset(row, 0, sizeof(*row));
        snprintf(row->app_id, sizeof(row->app_id), "%s", app_id);
        snprintf(row->point_name, sizeof(row->point_name), "%s", point_name);
        snprintf(row->contract_version, sizeof(row->contract_version), "%s", contract_version);
        row->source_ts = source_ts;
        row->seq = seq;
        row->value = value;
        row->quality = quality;
        port->queue_count++;
        rc = 0;
    } else {
        port->dropped++;
    }
    pthread_mutex_unlock(&port->queue_lock);
    return rc;
}

static int flush_rows(app_point_history_port_t *port, const history_row_t *rows, size_t count) {
    if (count == 0) return 0;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(port->db, HISTORY_INSERT_SQL, -1, &stmt, NULL) != SQLITE_OK) return -1;
    if (exec_sql(port->db, "BEGIN IMMEDIATE;") != 0) {
        sqlite3_finalize(stmt);
        return -1;
    }
    int rc = 0;
    for (size_t i = 0; i < count; i++) {
        const history_row_t *row = &rows[i];
        sqlite3_bind_text(stmt, 1, row->app_id, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 2, row->point_name, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 3, row->contract_version, -1, SQLITE_STATIC);
        sqlite3_bind_int64(stmt, 4, (sqlite3_int64)row->source_ts);
        sqlite3_bind_int64(stmt, 5, (sqlite3_int64)row->seq);
        sqlite3_bind_double(stmt, 6, row->value);
        sqlite3_bind_int(stmt, 7, (int)row->quality);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            rc = -1;
            break;
        }
        sqlite3_reset(stmt);
    }
    sqlite3_finalize(stmt);
    if (rc != 0) {
        (void)exec_sql(port->db, "ROLLBACK;");
        return -1;
    }
    if (port->crash_before_commit) {
        /* Power-loss seam: inserts are in the WAL but COMMIT was never written. */
        _exit(13);
    }
    if (exec_sql(port->db, "COMMIT;") != 0) {
        (void)exec_sql(port->db, "ROLLBACK;");
        return -1;
    }
    return 0;
}

static int exec_cutoff(sqlite3 *db, const char *sql, int64_t cutoff) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)cutoff);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    return rc;
}

static int usage_stats(sqlite3 *db, const char *app_id, sqlite3_int64 *bytes,
                       sqlite3_int64 *rows) {
    const char *sql =
        "SELECT COALESCE(SUM(bytes),0), COUNT(*) FROM ("
        "SELECT LENGTH(app_id)+LENGTH(point_name)+LENGTH(contract_version)+32 AS bytes"
        " FROM app_point_history UNION ALL "
        "SELECT LENGTH(app_id)+LENGTH(point_name)+LENGTH(contract_version)+32"
        " FROM app_point_history_1m);";
    const char *app_sql =
        "SELECT COALESCE(SUM(bytes),0), COUNT(*) FROM ("
        "SELECT LENGTH(app_id)+LENGTH(point_name)+LENGTH(contract_version)+32 AS bytes"
        " FROM app_point_history WHERE app_id = ?1 UNION ALL "
        "SELECT LENGTH(app_id)+LENGTH(point_name)+LENGTH(contract_version)+32"
        " FROM app_point_history_1m WHERE app_id = ?1);";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, app_id ? app_sql : sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    if (app_id) sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int step = sqlite3_step(stmt);
    if (step == SQLITE_ROW) {
        *bytes = sqlite3_column_int64(stmt, 0);
        *rows = sqlite3_column_int64(stmt, 1);
    }
    sqlite3_finalize(stmt);
    return step == SQLITE_ROW ? 0 : -1;
}

static int first_over_quota_app(sqlite3 *db, int64_t limit, char *app_id, size_t cap) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(
            db,
            "SELECT app_id FROM ("
            "SELECT app_id, LENGTH(app_id)+LENGTH(point_name)+LENGTH(contract_version)+32 AS bytes"
            " FROM app_point_history UNION ALL "
            "SELECT app_id, LENGTH(app_id)+LENGTH(point_name)+LENGTH(contract_version)+32"
            " FROM app_point_history_1m) GROUP BY app_id HAVING SUM(bytes) > ?1 LIMIT 1;",
            -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)limit);
    int found = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char *text = sqlite3_column_text(stmt, 0);
        snprintf(app_id, cap, "%s", text ? (const char *)text : "");
        found = 1;
    }
    sqlite3_finalize(stmt);
    return found;
}

static sqlite3_int64 delete_rows(app_point_history_port_t *port, const char *sql,
                                 const char *app_id, int limit) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(port->db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    int limit_index = 1;
    if (app_id) {
        sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
        limit_index = 2;
    }
    sqlite3_bind_int(stmt, limit_index, limit);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return -1;
    sqlite3_int64 changed = sqlite3_changes(port->db);
    if (changed > 0) atomic_fetch_add(&port->pruned, (uint64_t)changed);
    return changed;
}

static sqlite3_int64 delete_oldest_raw(app_point_history_port_t *port, const char *app_id,
                                       int limit) {
    if (app_id) {
        return delete_rows(port,
                           "DELETE FROM app_point_history WHERE rowid IN (SELECT rowid FROM "
                           "app_point_history WHERE app_id = ?1 ORDER BY source_ts ASC, seq ASC "
                           "LIMIT ?2);",
                           app_id, limit);
    }
    return delete_rows(port,
                       "DELETE FROM app_point_history WHERE rowid IN (SELECT rowid FROM "
                       "app_point_history ORDER BY source_ts ASC, seq ASC LIMIT ?1);",
                       NULL, limit);
}

static sqlite3_int64 delete_oldest_minute(app_point_history_port_t *port, const char *app_id,
                                          int limit) {
    if (app_id) {
        return delete_rows(port,
                           "DELETE FROM app_point_history_1m WHERE rowid IN (SELECT rowid FROM "
                           "app_point_history_1m WHERE app_id = ?1 ORDER BY bucket_ts ASC "
                           "LIMIT ?2);",
                           app_id, limit);
    }
    return delete_rows(port,
                       "DELETE FROM app_point_history_1m WHERE rowid IN (SELECT rowid FROM "
                       "app_point_history_1m ORDER BY bucket_ts ASC LIMIT ?1);",
                       NULL, limit);
}

/* Delete only enough oldest rows to get under the limit, capped per batch. */
static int trim_count(sqlite3_int64 over, sqlite3_int64 bytes, sqlite3_int64 rows) {
    if (rows <= 0) return 1;
    sqlite3_int64 average = bytes / rows;
    if (average < 1) average = 1;
    sqlite3_int64 count = (over + average - 1) / average;
    if (count < 1) count = 1;
    if (count > 100) count = 100;
    return (int)count;
}

/* Callers hold io_lock. Raw rows go first, then 1-minute rows, per design 06. */
static int enforce_quota(app_point_history_port_t *port) {
    for (int guard = 0; guard < 100000; guard++) {
        int progress = 0;
        if (port->policy.per_app_bytes > 0) {
            char app_id[EDGE_HISTORY_APP_ID_SIZE];
            int over = first_over_quota_app(port->db, port->policy.per_app_bytes, app_id,
                                            sizeof(app_id));
            if (over < 0) return -1;
            if (over) {
                sqlite3_int64 bytes = 0;
                sqlite3_int64 rows = 0;
                if (usage_stats(port->db, app_id, &bytes, &rows) != 0) return -1;
                int count = trim_count(bytes - port->policy.per_app_bytes, bytes, rows);
                sqlite3_int64 deleted = delete_oldest_raw(port, app_id, count);
                if (deleted < 0) return -1;
                if (deleted == 0) {
                    deleted = delete_oldest_minute(port, app_id, count);
                    if (deleted < 0) return -1;
                }
                if (deleted == 0) return 0;
                progress = 1;
                continue;
            }
        }
        if (port->policy.global_bytes > 0) {
            sqlite3_int64 bytes = 0;
            sqlite3_int64 rows = 0;
            if (usage_stats(port->db, NULL, &bytes, &rows) != 0) return -1;
            if (bytes > port->policy.global_bytes) {
                int count = trim_count(bytes - port->policy.global_bytes, bytes, rows);
                sqlite3_int64 deleted = delete_oldest_raw(port, NULL, count);
                if (deleted < 0) return -1;
                if (deleted == 0) {
                    deleted = delete_oldest_minute(port, NULL, count);
                    if (deleted < 0) return -1;
                }
                if (deleted == 0) return 0;
                progress = 1;
            }
        }
        if (!progress) break;
    }
    return 0;
}

static void *writer_main(void *arg) {
    app_point_history_port_t *port = (app_point_history_port_t *)arg;
    /* Design 06: rollup/retention run on a low-priority product-process thread. */
    (void)setpriority(PRIO_PROCESS, 0, 10);
    int64_t last_maintenance = now_ms();
    for (;;) {
        pthread_mutex_lock(&port->queue_lock);
        if (!port->stop) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 1;
            (void)pthread_cond_timedwait(&port->queue_cond, &port->queue_lock, &until);
        }
        int stop = port->stop;
        size_t pending = port->queue_count;
        pthread_mutex_unlock(&port->queue_lock);

        int flush_rc = pending > 0 ? app_point_history_flush(port) : 0;
        int64_t now = now_ms();
        if (now - last_maintenance >= HISTORY_MAINTENANCE_MS) {
            (void)app_point_history_downsample(port, now);
            (void)app_point_history_retain(port, now);
            last_maintenance = now;
        }
        /* A broken disk keeps the rows queued; stop must still break the loop
         * or destroy would spin at 100% CPU and never join. */
        if (stop && (pending == 0 || flush_rc != 0)) break;
    }
    return NULL;
}

int app_point_history_append(app_point_history_port_t *port, const char *app_id,
                             const char *point_name, const char *contract_version,
                             int64_t source_ts, uint64_t seq, double value, uint8_t quality) {
    if (!port) return -1;
    return queue_push(port, app_id, point_name, contract_version, source_ts, seq, value, quality);
}

int app_point_history_flush(app_point_history_port_t *port) {
    if (!port) return -1;
    int rc = 0;
    pthread_mutex_lock(&port->io_lock);
    for (;;) {
        history_row_t batch[APP_POINT_HISTORY_BATCH_MAX];
        size_t count = 0;
        pthread_mutex_lock(&port->queue_lock);
        while (count < APP_POINT_HISTORY_BATCH_MAX && count < port->queue_count) {
            batch[count] = port->queue[(port->queue_head + count) % APP_POINT_HISTORY_QUEUE_MAX];
            count++;
        }
        pthread_mutex_unlock(&port->queue_lock);
        if (count == 0) break;
        if (flush_rows(port, batch, count) != 0) {
            rc = -1; /* keep the rows queued so the next pass retries them */
            break;
        }
        pthread_mutex_lock(&port->queue_lock);
        port->queue_head = (port->queue_head + count) % APP_POINT_HISTORY_QUEUE_MAX;
        port->queue_count -= count;
        pthread_mutex_unlock(&port->queue_lock);
    }
    pthread_mutex_unlock(&port->io_lock);
    return rc;
}

int app_point_history_downsample(app_point_history_port_t *port, int64_t now_ms_value) {
    if (!port || now_ms_value < 0) return -1;
    int64_t cutoff = now_ms_value - now_ms_value % HISTORY_MINUTE_MS;
    pthread_mutex_lock(&port->io_lock);
    int rc = exec_cutoff(port->db, HISTORY_DOWNSAMPLE_SQL, cutoff);
    pthread_mutex_unlock(&port->io_lock);
    return rc;
}

int app_point_history_retain(app_point_history_port_t *port, int64_t now_ms_value) {
    if (!port || now_ms_value < 0) return -1;
    pthread_mutex_lock(&port->io_lock);
    int rc = 0;
    if (port->policy.raw_retention_ms > 0) {
        if (exec_cutoff(port->db, "DELETE FROM app_point_history WHERE source_ts < ?1;",
                        now_ms_value - port->policy.raw_retention_ms) != 0) {
            rc = -1;
        } else {
            atomic_fetch_add(&port->pruned, (uint64_t)sqlite3_changes(port->db));
        }
    }
    if (rc == 0 && port->policy.minute_retention_ms > 0) {
        if (exec_cutoff(port->db, "DELETE FROM app_point_history_1m WHERE bucket_ts < ?1;",
                        now_ms_value - port->policy.minute_retention_ms) != 0) {
            rc = -1;
        } else {
            atomic_fetch_add(&port->pruned, (uint64_t)sqlite3_changes(port->db));
        }
    }
    if (rc == 0 && enforce_quota(port) != 0) rc = -1;
    pthread_mutex_unlock(&port->io_lock);
    return rc;
}

uint64_t app_point_history_pruned_rows(const app_point_history_port_t *port) {
    return port ? atomic_load(&port->pruned) : 0;
}

static void fill_source_row(edge_history_row_t *out, sqlite3_stmt *stmt,
                            const char *contract_version) {
    const unsigned char *point = sqlite3_column_text(stmt, 0);
    snprintf(out->point, sizeof(out->point), "%s", point ? (const char *)point : "");
    out->source_ts = (int64_t)sqlite3_column_int64(stmt, 1);
    out->seq = (uint64_t)sqlite3_column_int64(stmt, 2);
    out->value = sqlite3_column_double(stmt, 3);
    out->quality = (uint8_t)sqlite3_column_int(stmt, 4);
    snprintf(out->contract_version, sizeof(out->contract_version), "%s", contract_version);
}

static int source_query(void *ctx, const char *app_id, const char *contract_version,
                        const char *point, uint64_t end_ts, size_t limit,
                        edge_history_row_t *out, size_t *count, char *next_cursor,
                        size_t cursor_cap) {
    app_point_history_port_t *port = (app_point_history_port_t *)ctx;
    if (!port || !app_id || !contract_version || !count || (limit > 0 && !out)) return -1;
    *count = 0;
    if (limit == 0) {
        if (next_cursor && cursor_cap) next_cursor[0] = '\0';
        return 0;
    }

    long long parsed_ts = 0;
    unsigned long long parsed_seq = 0;
    int has_cursor = next_cursor && next_cursor[0] &&
                     sscanf(next_cursor, "%lld:%llu", &parsed_ts, &parsed_seq) == 2;
    if (next_cursor && next_cursor[0] && !has_cursor) return -1;
    int64_t key_ts = (int64_t)parsed_ts;
    uint64_t key_seq = (uint64_t)parsed_seq;

    sqlite3 *db = port->read_db;
    int shared = db == port->db;
    if (shared) pthread_mutex_lock(&port->io_lock);
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(
        db,
        "SELECT point_name, source_ts, seq, value, quality FROM app_point_history "
        "WHERE app_id = ?1 AND contract_version = ?2 AND source_ts <= ?3 "
        "AND (?4 = 0 OR point_name = ?5) "
        "AND (?6 = 0 OR source_ts < ?7 OR (source_ts = ?7 AND seq < ?8)) "
        "ORDER BY source_ts DESC, seq DESC LIMIT ?9;",
        -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        if (shared) pthread_mutex_unlock(&port->io_lock);
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, contract_version, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 3, end_ts > (uint64_t)INT64_MAX ? INT64_MAX : (sqlite3_int64)end_ts);
    sqlite3_bind_int(stmt, 4, point ? 1 : 0);
    if (point) {
        sqlite3_bind_text(stmt, 5, point, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(stmt, 5);
    }
    sqlite3_bind_int(stmt, 6, has_cursor ? 1 : 0);
    sqlite3_bind_int64(stmt, 7, (sqlite3_int64)key_ts);
    sqlite3_bind_int64(stmt, 8, (sqlite3_int64)key_seq);
    sqlite3_bind_int(stmt, 9, (int)(limit > 1000000 ? 1000000 : limit + 1));

    size_t found = 0;
    int step;
    while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
        if (found == limit) break;
        fill_source_row(&out[found], stmt, contract_version);
        found++;
    }
    int more = step == SQLITE_ROW;
    if (step != SQLITE_ROW && step != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        if (shared) pthread_mutex_unlock(&port->io_lock);
        return -1;
    }
    sqlite3_finalize(stmt);
    if (shared) pthread_mutex_unlock(&port->io_lock);
    *count = found;
    if (more && found > 0 && next_cursor && cursor_cap) {
        snprintf(next_cursor, cursor_cap, "%lld:%llu", (long long)out[found - 1].source_ts,
                 (unsigned long long)out[found - 1].seq);
    } else if (next_cursor && cursor_cap) {
        next_cursor[0] = '\0';
    }
    return 0;
}

void app_point_history_source(app_point_history_port_t *port, edge_history_source_t *out) {
    if (!out) return;
    out->ctx = port;
    out->query = source_query;
}

void app_point_history_set_crash_before_commit(app_point_history_port_t *port, int enabled) {
    if (!port) return;
    pthread_mutex_lock(&port->io_lock);
    port->crash_before_commit = enabled;
    pthread_mutex_unlock(&port->io_lock);
}

static void destroy_port(app_point_history_port_t *port) {
    if (!port) return;
    if (port->writer_started) {
        pthread_mutex_lock(&port->queue_lock);
        port->stop = 1;
        pthread_cond_broadcast(&port->queue_cond);
        pthread_mutex_unlock(&port->queue_lock);
        pthread_join(port->writer, NULL);
    }
    if (port->read_db && port->read_db != port->db) sqlite3_close(port->read_db);
    if (port->db) sqlite3_close(port->db);
    free(port->queue);
    free(port->path);
    if (port->io_lock_ready) pthread_mutex_destroy(&port->io_lock);
    if (port->queue_lock_ready) pthread_mutex_destroy(&port->queue_lock);
    if (port->cond_ready) pthread_cond_destroy(&port->queue_cond);
    free(port);
}

int app_point_history_sqlite_open(const char *db_path, const app_point_history_policy_t *policy,
                                  app_point_history_port_t **out, char *reason,
                                  size_t reason_size) {
    if (!db_path || !db_path[0] || !out) return fail(reason, reason_size, "bad_args");
    *out = NULL;
    app_point_history_port_t *port = calloc(1, sizeof(*port));
    if (!port) return fail(reason, reason_size, "nomem");
    if (policy) {
        port->policy = *policy;
    } else {
        port->policy = (app_point_history_policy_t){
            .raw_retention_ms = APP_POINT_HISTORY_RAW_RETENTION_MS,
            .minute_retention_ms = APP_POINT_HISTORY_MINUTE_RETENTION_MS,
            .per_app_bytes = APP_POINT_HISTORY_PER_APP_BYTES,
            .global_bytes = APP_POINT_HISTORY_GLOBAL_BYTES,
        };
    }
    if (pthread_mutex_init(&port->queue_lock, NULL) == 0) port->queue_lock_ready = 1;
    if (port->queue_lock_ready && pthread_mutex_init(&port->io_lock, NULL) == 0) {
        port->io_lock_ready = 1;
    }
    if (port->io_lock_ready && pthread_cond_init(&port->queue_cond, NULL) == 0) {
        port->cond_ready = 1;
    }
    if (!port->queue_lock_ready || !port->io_lock_ready || !port->cond_ready) {
        destroy_port(port);
        return fail(reason, reason_size, "nomem");
    }
    port->queue = calloc(APP_POINT_HISTORY_QUEUE_MAX, sizeof(port->queue[0]));
    port->path = strdup(db_path);
    if (!port->queue || !port->path) {
        destroy_port(port);
        return fail(reason, reason_size, "nomem");
    }
    if (open_db(db_path, &port->db) != 0) {
        destroy_port(port);
        return fail(reason, reason_size, "database_error");
    }
    if (strcmp(db_path, ":memory:") == 0) {
        port->read_db = port->db;
    } else if (sqlite3_open_v2(db_path, &port->read_db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        sqlite3_close(port->read_db);
        port->read_db = NULL;
        destroy_port(port);
        return fail(reason, reason_size, "database_error");
    } else {
        sqlite3_busy_timeout(port->read_db, 5000);
    }
    if (pthread_create(&port->writer, NULL, writer_main, port) != 0) {
        destroy_port(port);
        return fail(reason, reason_size, "thread_error");
    }
    port->writer_started = 1;
    *out = port;
    return 0;
}

void app_point_history_sqlite_close(app_point_history_port_t *port) {
    destroy_port(port);
}
