/**
 * @file sqlite_service_maint.c
 * @brief Schema migrations and auxiliary APIs for sqlite_service (split from sqlite_service.c).
 */

#include "sqlite_service.h"
#include <uv.h>

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>

#include "edge_log.h"

#include "sqlite_service_internal.h"

// --- 2. 模式迁移 (Migration) ---
//
// 迁移只增不改：已发布的迁移 SQL 不可再编辑，否则 schema_migration 中的 checksum 会对不上。
// 需要变更结构时追加新版本，不要改写旧版本。

typedef struct {
    int version;
    const char *name;
    const char *sql;
} db_migration_t;

static const db_migration_t k_migrations[] = {
    {1, "telemetry_inventory",
     "CREATE TABLE IF NOT EXISTS telemetry (ts INT, tag_id INT, val REAL, q INT, synced INT "
     "DEFAULT 0, PRIMARY KEY(ts, tag_id)) WITHOUT ROWID;"
     "CREATE TABLE IF NOT EXISTS inventory (id TEXT PRIMARY KEY, type TEXT, addr INT, protocol "
     "TEXT, enabled INT DEFAULT 1);"},
    {2, "edge_settings",
     "CREATE TABLE IF NOT EXISTS edge_settings (product TEXT, tag_id INT, val BLOB, PRIMARY "
     "KEY(product, tag_id));"},
    {3, "telemetry_tag_index",
     "CREATE INDEX IF NOT EXISTS idx_telemetry_tag ON telemetry(tag_id);"},
    // v3 原实现 DROP 了 edge_settings，会丢数据；v1/v2 建的表本来就有 BLOB 亲和性，这里只做幂等补建。
    {4, "edge_settings_blob_shape",
     "CREATE TABLE IF NOT EXISTS edge_settings (product TEXT, tag_id INT, val BLOB, PRIMARY "
     "KEY(product, tag_id));"},
    {5, "app_registry",
     "CREATE TABLE IF NOT EXISTS app_registry ("
     "id TEXT PRIMARY KEY, name TEXT, version TEXT, author TEXT, wasm_path TEXT, trigger_tag INT, "
     "entry_func TEXT, fault_policy INT, heap_limit_kb INT, timeout_ms INT, state INT, "
     "restart_count INT, created_at INT);"},
    {6, "app_grant_authz",
     "CREATE TABLE IF NOT EXISTS app_grant ("
     "app_id TEXT NOT NULL, capability TEXT NOT NULL, scope_json TEXT, state INTEGER, purpose TEXT, "
     "expires_at INTEGER, sensitivity_max INTEGER, granted_by TEXT, granted_at INTEGER, "
     "revoked_at INTEGER, PRIMARY KEY(app_id, capability));"
     "CREATE TABLE IF NOT EXISTS publisher_trust ("
     "publisher_id TEXT PRIMARY KEY, trust_level INTEGER, verified INTEGER);"
     "CREATE TABLE IF NOT EXISTS point_profile (scope TEXT PRIMARY KEY, sensitivity INTEGER);"},
    {7, "app_pressure_fields",
     "ALTER TABLE app_registry ADD COLUMN priority INTEGER NOT NULL DEFAULT 0;"
     "ALTER TABLE app_registry ADD COLUMN keep_alive INTEGER NOT NULL DEFAULT 0;"
     "ALTER TABLE app_registry ADD COLUMN desired_state INTEGER NOT NULL DEFAULT 1;"
     "ALTER TABLE app_registry ADD COLUMN last_active_ms INTEGER NOT NULL DEFAULT 0;"},
    {8, "app_secret",
     "CREATE TABLE IF NOT EXISTS app_secret ("
     "app_id TEXT NOT NULL, name TEXT NOT NULL, value BLOB NOT NULL, PRIMARY KEY(app_id, name));"},
    {9, "app_task",
     "CREATE TABLE IF NOT EXISTS app_task ("
     "id TEXT PRIMARY KEY, kind INTEGER NOT NULL, idempotency_key TEXT NOT NULL UNIQUE, "
     "state INTEGER NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL, "
     "result_json TEXT);"},
    {10, "app_registry_prev_version",
     "ALTER TABLE app_registry ADD COLUMN prev_version TEXT NOT NULL DEFAULT '';"
     "ALTER TABLE app_registry ADD COLUMN prev_manifest_json TEXT NOT NULL DEFAULT '';"
     "ALTER TABLE app_registry ADD COLUMN prev_wasm_path TEXT NOT NULL DEFAULT '';"},
    {11, "registry_generation",
     "CREATE TABLE IF NOT EXISTS registry_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
     "INSERT OR IGNORE INTO registry_meta (key, value) VALUES ('generation', '0');"
     "CREATE TRIGGER IF NOT EXISTS app_registry_gen_insert AFTER INSERT ON app_registry BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_registry_gen_update AFTER UPDATE ON app_registry BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_registry_gen_delete AFTER DELETE ON app_registry BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_grant_gen_insert AFTER INSERT ON app_grant BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_grant_gen_update AFTER UPDATE ON app_grant BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_grant_gen_delete AFTER DELETE ON app_grant BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"},
    {12, "app_point_slots",
     "CREATE TABLE IF NOT EXISTS app_point ("
     "app_id TEXT NOT NULL, name TEXT NOT NULL, slot INTEGER NOT NULL, type INTEGER NOT NULL, "
     "unit TEXT, contract_version INTEGER NOT NULL, retention INTEGER NOT NULL, "
     "stale_after_ms INTEGER NOT NULL, stability INTEGER NOT NULL, source INTEGER NOT NULL, "
     "PRIMARY KEY(app_id, name));"
     "CREATE UNIQUE INDEX IF NOT EXISTS idx_app_point_slot ON app_point(slot);"
     "CREATE TABLE IF NOT EXISTS app_slot_alloc (app_id TEXT PRIMARY KEY, "
     "base_slot INTEGER NOT NULL UNIQUE, slot_count INTEGER NOT NULL);"
     "CREATE TRIGGER IF NOT EXISTS app_point_gen_insert AFTER INSERT ON app_point BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_point_gen_update AFTER UPDATE ON app_point BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_point_gen_delete AFTER DELETE ON app_point BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"},
    {13, "app_fault_window",
     "ALTER TABLE app_registry ADD COLUMN last_fault_ms INTEGER NOT NULL DEFAULT 0;"},
    {14, "system_time_trust",
     "CREATE TABLE IF NOT EXISTS system_time (key TEXT PRIMARY KEY, value INTEGER NOT NULL);"},
    {15, "app_limits",
     "CREATE TABLE IF NOT EXISTS app_limits ("
     "app_id TEXT PRIMARY KEY, heap_kb INTEGER NOT NULL DEFAULT 0, "
     "storage_kb INTEGER NOT NULL DEFAULT 0, cpu_ms_per_sec INTEGER NOT NULL DEFAULT 0, "
     "calls_per_sec INTEGER NOT NULL DEFAULT 0, publish_per_sec INTEGER NOT NULL DEFAULT 0, "
     "pids_max INTEGER NOT NULL DEFAULT 0);"},
    {16, "app_tick_ms",
     "ALTER TABLE app_registry ADD COLUMN tick_ms INTEGER NOT NULL DEFAULT 0;"},
    {17, "app_settings",
     "CREATE TABLE IF NOT EXISTS app_setting_schema ("
     "app_id TEXT PRIMARY KEY, schema_json TEXT NOT NULL);"
     "CREATE TABLE IF NOT EXISTS app_settings ("
     "app_id TEXT NOT NULL, key TEXT NOT NULL, value_json TEXT NOT NULL, "
     "PRIMARY KEY(app_id, key));"},
    /* telemetry 主键改为墙钟 (wall_ts_us, tag_id)。ts 仅保留单调时间用于排障与
     * 旧查询。旧库没有 shipped 数据，迁移直接重建表（打开后为空表）。 */
    {18, "telemetry_wall_key",
     "DROP TABLE IF EXISTS telemetry;"
     "CREATE TABLE telemetry ("
     "wall_ts_us INTEGER NOT NULL, tag_id INT NOT NULL, ts INT, val REAL, q INT, "
     "synced INT DEFAULT 0, PRIMARY KEY(wall_ts_us, tag_id)) WITHOUT ROWID;"
     "CREATE INDEX IF NOT EXISTS idx_telemetry_tag ON telemetry(tag_id);"
     "CREATE INDEX IF NOT EXISTS idx_telemetry_ts ON telemetry(ts);"
     "CREATE INDEX IF NOT EXISTS idx_telemetry_synced ON telemetry(synced) WHERE synced = 0;"},
    /* app_secret 只存密文：旧 value 列是明文，重建表（未发布的密钥需重新写入）。 */
    {19, "app_secret_ciphertext",
     "DROP TABLE IF EXISTS app_secret;"
     "CREATE TABLE app_secret ("
     "app_id TEXT NOT NULL, name TEXT NOT NULL, ciphertext BLOB NOT NULL, nonce BLOB NOT NULL, "
     "PRIMARY KEY(app_id, name));"},
    /* D-60: grants are exact (app_id, capability, scope) rows; revoking deletes
     * rows and bumps app_meta.grant_generation. The old state/scope_json table
     * cannot express "one row per scope" and is replaced (pre-release schema). */
    {20, "app_grant_scope_rows",
     "DROP TABLE IF EXISTS app_grant;"
     "CREATE TABLE app_grant ("
     "app_id TEXT NOT NULL, capability TEXT NOT NULL, scope TEXT NOT NULL, "
     "granted_at INTEGER NOT NULL, PRIMARY KEY(app_id, capability, scope));"
     "CREATE TABLE IF NOT EXISTS app_meta ("
     "key TEXT PRIMARY KEY, val INTEGER NOT NULL);"
     "INSERT OR IGNORE INTO app_meta (key, val) VALUES ('grant_generation', 0);"
     "CREATE TABLE IF NOT EXISTS app_kv ("
     "app_id TEXT NOT NULL, key TEXT NOT NULL, value BLOB NOT NULL, "
     "updated_at INTEGER NOT NULL, PRIMARY KEY(app_id, key));"},
    {21, "app_execution_profile",
     "ALTER TABLE app_registry ADD COLUMN execution_profile TEXT NOT NULL DEFAULT 'wasm';"},
    /* v20 rebuild dropped app_grant and its v11 triggers; restore generation bumps. */
    {22, "app_grant_registry_triggers",
     "CREATE TRIGGER IF NOT EXISTS app_grant_gen_insert AFTER INSERT ON app_grant BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_grant_gen_update AFTER UPDATE ON app_grant BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"
     "CREATE TRIGGER IF NOT EXISTS app_grant_gen_delete AFTER DELETE ON app_grant BEGIN "
     "UPDATE registry_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) "
     "WHERE key = 'generation'; END;"},
    /* ADR-0026: 列式 BLOB 批写。按 tag 聚合 100-1000 点压缩成 1 个 BLOB，
     * 过期按 end_ts_ms 整行删除，不再逐行删 telemetry。 */
    {23, "telemetry_chunks",
     "CREATE TABLE IF NOT EXISTS telemetry_chunks ("
     "tag_id INT NOT NULL, start_ts_ms INT NOT NULL, end_ts_ms INT NOT NULL, "
     "count INT NOT NULL, codec INT NOT NULL, payload BLOB NOT NULL, "
     "PRIMARY KEY(tag_id, start_ts_ms)) WITHOUT ROWID;"
     "CREATE INDEX IF NOT EXISTS idx_telemetry_chunks_end ON telemetry_chunks(end_ts_ms);"},
    /* ADR-0025: SnF 毒丸死信隔离。telemetry.fail_count 持久化单条连续
     * 失败次数（跨重启判定毒丸）；snf_quarantine 存被隔离记录。 */
    {24, "snf_quarantine",
     "ALTER TABLE telemetry ADD COLUMN fail_count INT NOT NULL DEFAULT 0;"
     "CREATE TABLE IF NOT EXISTS snf_quarantine ("
     "wall_ts_us INTEGER NOT NULL, tag_id INT NOT NULL, ts INT, val REAL, q INT, "
     "fail_count INT NOT NULL DEFAULT 0, err_code INT NOT NULL DEFAULT 0, "
     "err_detail TEXT, quarantined_at_ms INT NOT NULL DEFAULT 0, "
     "PRIMARY KEY(wall_ts_us, tag_id)) WITHOUT ROWID;"},
};

int sqlite_service_schema_version(void) {
    return EDGE_DB_SCHEMA_VERSION;
}

#define DB_MIGRATION_COUNT (sizeof(k_migrations) / sizeof(k_migrations[0]))

_Static_assert(sizeof(k_migrations) / sizeof(k_migrations[0]) == EDGE_DB_SCHEMA_VERSION,
               "k_migrations must cover every schema version");

static const char *k_migration_table_sql =
    "CREATE TABLE IF NOT EXISTS schema_migration (version INTEGER PRIMARY KEY, name TEXT NOT "
    "NULL, checksum TEXT NOT NULL, applied_at INTEGER NOT NULL);";

// FNV-1a 64: 固定迁移内容指纹，防止已发布的迁移被改写。
static void _migration_checksum(const db_migration_t *m, char out[17]) {
    uint64_t h = 14695981039346656037ULL;
    for (const char *p = m->name; *p; p++) {
        h ^= (uint8_t)*p;
        h *= 1099511628211ULL;
    }
    for (const char *p = m->sql; *p; p++) {
        h ^= (uint8_t)*p;
        h *= 1099511628211ULL;
    }
    snprintf(out, 17, "%016llx", (unsigned long long)h);
}

static int _record_migration(sqlite_svc_t *svc, const db_migration_t *m, int applied_at) {
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(svc->db,
                           "INSERT OR IGNORE INTO schema_migration (version, name, checksum, "
                           "applied_at) VALUES (?, ?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    char checksum[17];
    _migration_checksum(m, checksum);
    sqlite3_bind_int(stmt, 1, m->version);
    sqlite3_bind_text(stmt, 2, m->name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, checksum, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)applied_at);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? 0 : -1;
}

static int _verify_migration_records(sqlite_svc_t *svc) {
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(svc->db, "SELECT version, checksum FROM schema_migration;", -1, &stmt,
                           NULL) != SQLITE_OK)
        return -1;
    int rc = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int version = sqlite3_column_int(stmt, 0);
        const char *recorded = (const char *)sqlite3_column_text(stmt, 1);
        for (size_t i = 0; i < DB_MIGRATION_COUNT; i++) {
            if (k_migrations[i].version != version) continue;
            char expected[17];
            _migration_checksum(&k_migrations[i], expected);
            if (!recorded || strcmp(recorded, expected) != 0) {
                LOG_ERROR(LOG_CAT_CORE,
                          "DB: Migration v%d (%s) checksum mismatch (recorded %s, expected %s), "
                          "refusing to open",
                          version, k_migrations[i].name, recorded ? recorded : "(null)", expected);
                rc = -1;
            }
            break;
        }
        if (rc != 0) break;
    }
    sqlite3_finalize(stmt);
    return rc;
}

// 旧库（schema_migration 表出现之前）没有记录，按 user_version 补齐；INSERT OR IGNORE 不会覆盖已有记录。
static int _backfill_migration_records(sqlite_svc_t *svc, int current_ver) {
    for (size_t i = 0; i < DB_MIGRATION_COUNT; i++) {
        if (k_migrations[i].version > current_ver) continue;
        if (_record_migration(svc, &k_migrations[i], (int)time(NULL)) != 0) return -1;
    }
    return 0;
}

static int _read_user_version(sqlite_svc_t *svc) {
    sqlite3_stmt *stmt = NULL;
    int version = 0;
    if (sqlite3_prepare_v2(svc->db, "PRAGMA user_version;", -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) version = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
    }
    return version;
}

static bool _migration_recorded(sqlite_svc_t *svc, int version) {
    sqlite3_stmt *stmt = NULL;
    bool recorded = false;
    if (sqlite3_prepare_v2(svc->db, "SELECT 1 FROM schema_migration WHERE version = ?;", -1, &stmt,
                           NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, version);
        recorded = (sqlite3_step(stmt) == SQLITE_ROW);
        sqlite3_finalize(stmt);
    }
    return recorded;
}

#define TELEMETRY_CREATE_SQL                                                                    \
    "CREATE TABLE %s (wall_ts_us INTEGER NOT NULL, tag_id INT NOT NULL, ts INT, val REAL, q INT, " \
    "synced INT DEFAULT 0, fail_count INT NOT NULL DEFAULT 0, " \
    "PRIMARY KEY(wall_ts_us, tag_id)) WITHOUT ROWID;"

static int _rebuild_one_telemetry(sqlite3 *db, const char *name, bool base) {
    char *quoted = sqlite3_mprintf("\"%w\"", name);
    if (!quoted) return -1;
    char *drop = sqlite3_mprintf("DROP TABLE %s;", quoted);
    char *create = sqlite3_mprintf(TELEMETRY_CREATE_SQL, quoted);
    int rc = -1;
    if (drop && create && sqlite3_exec(db, drop, NULL, NULL, NULL) == SQLITE_OK &&
        sqlite3_exec(db, create, NULL, NULL, NULL) == SQLITE_OK) {
        rc = 0;
        if (base) {
            sqlite3_exec(db,
                         "CREATE INDEX IF NOT EXISTS idx_telemetry_tag ON telemetry(tag_id);",
                         NULL, NULL, NULL);
            sqlite3_exec(db, "CREATE INDEX IF NOT EXISTS idx_telemetry_ts ON telemetry(ts);",
                         NULL, NULL, NULL);
            sqlite3_exec(db,
                         "CREATE INDEX IF NOT EXISTS idx_telemetry_synced ON telemetry(synced) "
                         "WHERE synced = 0;",
                         NULL, NULL, NULL);
        }
    }
    sqlite3_free(drop);
    sqlite3_free(create);
    sqlite3_free(quoted);
    return rc;
}

/* v18 的 DROP/CREATE 只覆盖基表；旧分表升级后仍可能是 ts 主键。这里幂等扫描
 * telemetry_YYYYMM，缺 wall_ts_us 就按同样策略 DROP 重建（无 shipped 数据）。 */
static int _rebuild_stale_telemetry(sqlite_svc_t *svc) {
    char names[64][64];
    int n = 0;
    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "SELECT name FROM sqlite_master WHERE type='table' AND "
        "(name='telemetry' OR name GLOB 'telemetry_[0-9][0-9][0-9][0-9][0-9][0-9]') "
        "ORDER BY name;";
    if (sqlite3_prepare_v2(svc->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: cannot scan telemetry shards: %s", sqlite3_errmsg(svc->db));
        return -1;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char *name = (const char *)sqlite3_column_text(stmt, 0);
        if (!name) continue;
        if (n >= (int)(sizeof(names) / sizeof(names[0]))) {
            LOG_ERROR(LOG_CAT_CORE, "DB: too many telemetry shard tables (max %zu)",
                      sizeof(names) / sizeof(names[0]));
            sqlite3_finalize(stmt);
            return -1;
        }
        snprintf(names[n], sizeof(names[n]), "%s", name);
        n++;
    }
    sqlite3_finalize(stmt);

    for (int i = 0; i < n; i++) {
        if (edge_sqlite_table_has_wall_us(svc->db, names[i])) continue;
        LOG_WARN(LOG_CAT_CORE,
                 "DB: rebuilding stale telemetry table %s (no wall_ts_us; no shipped data)",
                 names[i]);
        if (_rebuild_one_telemetry(svc->db, names[i], strcmp(names[i], "telemetry") == 0) != 0) {
            LOG_ERROR(LOG_CAT_CORE, "DB: cannot rebuild stale telemetry table %s", names[i]);
            return -1;
        }
    }
    return 0;
}

/**
 * 迁移在 BEGIN IMMEDIATE 之后重读 user_version 与 schema_migration，再决定应用哪些版本。
 * 事务外读到的版本可能已经过期：并发的另一个 opener 提交 v18 后，旧快照仍会执行
 * DROP/CREATE，把已提交的新数据删掉。锁内重读把迁移变成幂等操作。
 */
static int _db_run_migration(sqlite_svc_t *svc) {
    char *err = NULL;
    if (sqlite3_exec(svc->db, "BEGIN IMMEDIATE;", NULL, NULL, &err) != SQLITE_OK) {
        int code = sqlite3_extended_errcode(svc->db);
        if (code == SQLITE_BUSY || code == SQLITE_LOCKED) {
            LOG_ERROR(LOG_CAT_CORE,
                      "DB: another migration is in progress (database is locked); retry later");
        } else {
            LOG_ERROR(LOG_CAT_CORE, "DB: Cannot begin migration: %s", err ? err : "Unknown");
        }
        sqlite3_free(err);
        return -1;
    }

    int db_ver = _read_user_version(svc);
    if (db_ver > EDGE_DB_SCHEMA_VERSION) {
        LOG_ERROR(LOG_CAT_CORE,
                  "DB: Schema version %d is newer than supported %d, refusing to open", db_ver,
                  EDGE_DB_SCHEMA_VERSION);
        sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
        return SQLITE_SVC_ERR_SCHEMA_TOO_NEW;
    }
    LOG_INFO(LOG_CAT_CORE, "DB: Current version %d, migrating to %d", db_ver,
             EDGE_DB_SCHEMA_VERSION);

    if (sqlite3_exec(svc->db, k_migration_table_sql, NULL, NULL, &err) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: Cannot create schema_migration: %s", err ? err : "Unknown");
        sqlite3_free(err);
        sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
        return -1;
    }
    if (_verify_migration_records(svc) != 0) {
        sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
        return -1;
    }
    if (_backfill_migration_records(svc, db_ver) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "DB: Cannot backfill schema_migration");
        sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
        return -1;
    }

    for (size_t i = 0; i < DB_MIGRATION_COUNT; i++) {
        const db_migration_t *m = &k_migrations[i];
        if (m->version <= db_ver) continue;
        if (_migration_recorded(svc, m->version)) continue;
        if (sqlite3_exec(svc->db, m->sql, NULL, NULL, &err) != SQLITE_OK) {
            LOG_ERROR(LOG_CAT_CORE, "DB Migration v%d (%s) failed: %s", m->version, m->name,
                      err ? err : "Unknown");
            sqlite3_free(err);
            sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
            return -1;
        }
        if (_record_migration(svc, m, (int)time(NULL)) != 0) {
            LOG_ERROR(LOG_CAT_CORE, "DB: Cannot record migration v%d (%s)", m->version, m->name);
            sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
            return -1;
        }
        LOG_INFO(LOG_CAT_CORE, "DB: Applied migration v%d (%s)", m->version, m->name);
    }

    /* 已记录 v18 但库里还留着旧形状分表时，也要在这次事务里重建。 */
    if (_rebuild_stale_telemetry(svc) != 0) {
        sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
        return -1;
    }

    char sql[64];
    snprintf(sql, sizeof(sql), "PRAGMA user_version=%d;", EDGE_DB_SCHEMA_VERSION);
    if (sqlite3_exec(svc->db, sql, NULL, NULL, &err) != SQLITE_OK ||
        sqlite3_exec(svc->db, "COMMIT;", NULL, NULL, &err) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: Cannot commit migration: %s", err ? err : "Unknown");
        sqlite3_free(err);
        sqlite3_exec(svc->db, "ROLLBACK;", NULL, NULL, NULL);
        return -1;
    }
    return 0;
}

int edge_sqlite_migrate_schema(sqlite_svc_t *svc) {
    // 先于任何写入拒绝过新的库，避免旧程序改写新库。
    int current_ver = _read_user_version(svc);
    if (current_ver > EDGE_DB_SCHEMA_VERSION) {
        LOG_ERROR(LOG_CAT_CORE, "DB: Schema version %d is newer than supported %d, refusing to open",
                  current_ver, EDGE_DB_SCHEMA_VERSION);
        return SQLITE_SVC_ERR_SCHEMA_TOO_NEW;
    }
    return _db_run_migration(svc);
}

int sqlite_svc_begin_trans(sqlite_svc_t *svc) {
    if (!svc || !svc->db) return -1;
    return sqlite3_exec(svc->db, "BEGIN EXCLUSIVE TRANSACTION;", NULL, NULL, NULL) == SQLITE_OK
               ? 0
               : -1;
}

int sqlite_svc_commit_trans(sqlite_svc_t *svc) {
    if (!svc || !svc->db) return -1;
    return sqlite3_exec(svc->db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

int sqlite_svc_init_from_contract(sqlite_svc_t *svc, const edge_contract_t *contract) {
    if (!svc || !contract) return -1;

    LOG_INFO(LOG_CAT_CORE, "DB: Initializing Schema and Seed data from Contract '%s'...",
             contract->name);

    // 1. 确保基础表结构存在 (利用已有的迁移逻辑)
    if (edge_sqlite_migrate_schema(svc) != 0) return -1;

    // 2. 注入元数据标记
    sqlite3_exec(svc->db, "CREATE TABLE IF NOT EXISTS matrix_meta (key TEXT PRIMARY KEY, val TEXT);",
                 NULL, NULL, NULL);

    sqlite_svc_begin_trans(svc);

    // 清理旧的任务和设备（契约是唯一真理）
    sqlite3_exec(svc->db, "DELETE FROM inventory;", NULL, NULL, NULL);
    sqlite3_exec(svc->db, "DELETE FROM poll_tasks;", NULL, NULL, NULL);

    // 注入仿真标记，允许 main.c 里的 load_tasks 逻辑启动
    sqlite3_exec(svc->db, "DELETE FROM matrix_meta WHERE key='is_ready';", NULL, NULL, NULL);
    sqlite3_exec(svc->db, "INSERT INTO matrix_meta (key, val) VALUES ('is_ready', '1');", NULL,
                 NULL, NULL);

    // 3. 从契约的 Tags 中推导 Poll Tasks (如果 Tags 具有 poll_interval 属性)
    sqlite3_stmt *stmt;
    const char *sql = "INSERT INTO poll_tasks (bus_id, device_id, tag_id) VALUES (?, ?, ?);";
    if (sqlite3_prepare_v2(svc->db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        // [深挖建议] 这里可以遍历 contract->instances 来填充 inventory 表
        // 此处先打通链路
        sqlite3_finalize(stmt);
    }

    sqlite_svc_commit_trans(svc);
    LOG_INFO(LOG_CAT_CORE, "DB: Contract-Native Initialization Complete.");

    return 0;
}

typedef struct {
    sqlite_svc_t *svc;
    char *sql;
    sqlite_exec_cb cb;
    void *user_data;
    int status;
    char *errmsg;
} exec_task_t;
static void _exec_work_cb(uv_work_t *req) {
    exec_task_t *t = (exec_task_t *)req->data;
    t->status = sqlite3_exec(t->svc->db, t->sql, NULL, NULL, &t->errmsg);
}
static void _exec_after_cb(uv_work_t *req, int status) {
    (void)status;
    exec_task_t *t = (exec_task_t *)req->data;
    if (t->cb) t->cb(t->user_data, t->status, t->errmsg ? &t->errmsg : NULL);
    if (t->errmsg) sqlite3_free(t->errmsg);
    /* Decrement last: destroy waits on this count before freeing svc/db,
     * and the user callback above may still touch them. */
    atomic_fetch_sub(&t->svc->exec_in_flight, 1);
    free(t->sql);
    free(t);
    free(req);
}
int sqlite_svc_exec(sqlite_svc_t *svc, const char *sql, sqlite_exec_cb cb, void *user_data) {
    if (!svc || !sql || atomic_load(&svc->destroying)) return -1;
    uv_work_t *req = malloc(sizeof(uv_work_t));
    exec_task_t *task = calloc(1, sizeof(exec_task_t));
    char *sql_copy = strdup(sql);
    if (!req || !task || !sql_copy) {
        free(req);
        free(task);
        free(sql_copy);
        return -1;
    }
    task->svc = svc;
    task->sql = sql_copy;
    task->cb = cb;
    task->user_data = user_data;
    req->data = task;
    atomic_fetch_add(&svc->exec_in_flight, 1);
    int rc = uv_queue_work(svc->loop, req, _exec_work_cb, _exec_after_cb);
    if (rc != 0) {
        atomic_fetch_sub(&svc->exec_in_flight, 1);
        free(sql_copy);
        free(task);
        free(req);
    }
    return rc;
}
void *sqlite_svc_get_db_handle(sqlite_svc_t *svc) {
    return svc ? svc->db : NULL;
}
const char *sqlite_svc_db_path(const sqlite_svc_t *svc) {
    return svc ? svc->config.db_path : NULL;
}
void sqlite_svc_set_crash_before_commit(sqlite_svc_t *svc, bool enabled) {
    if (svc) svc->crash_before_commit = enabled;
}
bool sqlite_svc_crash_before_commit(const sqlite_svc_t *svc) {
    return svc ? svc->crash_before_commit : false;
}


