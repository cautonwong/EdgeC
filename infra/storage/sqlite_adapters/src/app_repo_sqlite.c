/**
 * @file app_repo_sqlite.c
 * @brief SQLite adapter for the edge_mgmt app repository port.
 */

#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

#include "app_repo_sqlite.h"
#include "sqlite_service.h"

#define APP_REGISTRY_COLUMNS                                                                 \
    "id, name, version, author, wasm_path, trigger_tag, entry_func, fault_policy, "          \
    "heap_limit_kb, timeout_ms, state, restart_count, created_at, priority, keep_alive, "    \
    "desired_state, last_active_ms, prev_version, prev_manifest_json, prev_wasm_path, "     \
    "last_fault_ms, tick_ms, execution_profile"

static void _read_row(sqlite3_stmt *stmt, app_manifest_t *m) {
    memset(m, 0, sizeof(*m));
    snprintf(m->id, sizeof(m->id), "%s", (const char *)sqlite3_column_text(stmt, 0));
    snprintf(m->name, sizeof(m->name), "%s", (const char *)sqlite3_column_text(stmt, 1));
    snprintf(m->version, sizeof(m->version), "%s", (const char *)sqlite3_column_text(stmt, 2));
    snprintf(m->author, sizeof(m->author), "%s", (const char *)sqlite3_column_text(stmt, 3));
    snprintf(m->wasm_path, sizeof(m->wasm_path), "%s", (const char *)sqlite3_column_text(stmt, 4));
    m->trigger_tag = (uint32_t)sqlite3_column_int(stmt, 5);
    snprintf(m->entry_func, sizeof(m->entry_func), "%s",
             (const char *)sqlite3_column_text(stmt, 6));
    m->fault_policy = (fault_policy_t)sqlite3_column_int(stmt, 7);
    m->heap_limit_kb = (uint32_t)sqlite3_column_int(stmt, 8);
    m->timeout_ms = (uint32_t)sqlite3_column_int(stmt, 9);
    m->state = (app_state_t)sqlite3_column_int(stmt, 10);
    m->restart_count = (uint32_t)sqlite3_column_int(stmt, 11);
    m->created_at = (uint64_t)sqlite3_column_int64(stmt, 12);
    m->priority = (uint32_t)sqlite3_column_int(stmt, 13);
    m->keep_alive = sqlite3_column_int(stmt, 14) != 0;
    m->desired_state = sqlite3_column_int(stmt, 15) != 0;
    m->last_active_ms = (uint64_t)sqlite3_column_int64(stmt, 16);
    const unsigned char *text = sqlite3_column_text(stmt, 17);
    snprintf(m->prev_version, sizeof(m->prev_version), "%s", text ? (const char *)text : "");
    text = sqlite3_column_text(stmt, 18);
    snprintf(m->prev_manifest_json, sizeof(m->prev_manifest_json), "%s",
             text ? (const char *)text : "");
    text = sqlite3_column_text(stmt, 19);
    snprintf(m->prev_wasm_path, sizeof(m->prev_wasm_path), "%s", text ? (const char *)text : "");
    m->last_fault_ms = (uint64_t)sqlite3_column_int64(stmt, 20);
    m->tick_ms = (uint32_t)sqlite3_column_int(stmt, 21);
    text = sqlite3_column_text(stmt, 22);
    snprintf(m->execution_profile, sizeof(m->execution_profile), "%s",
             text ? (const char *)text : "wasm");
}

static int _repo_save(void *ctx, const app_manifest_t *m) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    if (!svc || !m) return -1;
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    if (!db) return -1;

    const char *sql =
        "INSERT OR REPLACE INTO app_registry (" APP_REGISTRY_COLUMNS ") "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;

    sqlite3_bind_text(stmt, 1, m->id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, m->name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, m->version, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 4, m->author, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, m->wasm_path, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 6, (int)m->trigger_tag);
    sqlite3_bind_text(stmt, 7, m->entry_func, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 8, (int)m->fault_policy);
    sqlite3_bind_int(stmt, 9, (int)m->heap_limit_kb);
    sqlite3_bind_int(stmt, 10, (int)m->timeout_ms);
    sqlite3_bind_int(stmt, 11, (int)m->state);
    sqlite3_bind_int(stmt, 12, (int)m->restart_count);
    sqlite3_bind_int64(stmt, 13, (sqlite3_int64)m->created_at);
    sqlite3_bind_int(stmt, 14, (int)m->priority);
    sqlite3_bind_int(stmt, 15, m->keep_alive ? 1 : 0);
    sqlite3_bind_int(stmt, 16, m->desired_state ? 1 : 0);
    sqlite3_bind_int64(stmt, 17, (sqlite3_int64)m->last_active_ms);
    sqlite3_bind_text(stmt, 18, m->prev_version, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 19, m->prev_manifest_json, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 20, m->prev_wasm_path, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 21, (sqlite3_int64)m->last_fault_ms);
    sqlite3_bind_int(stmt, 22, (int)m->tick_ms);
    sqlite3_bind_text(stmt, 23, m->execution_profile[0] ? m->execution_profile : "wasm", -1,
                      SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? 0 : -1;
}

static int _repo_get(void *ctx, const char *app_id, app_manifest_t *out_manifest) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    if (!svc || !app_id || !out_manifest) return -1;
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    if (!db) return -1;

    const char *sql = "SELECT " APP_REGISTRY_COLUMNS " FROM app_registry WHERE id = ?;";
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) _read_row(stmt, out_manifest);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_ROW) ? 0 : -1;
}

static int _repo_delete(void *ctx, const char *app_id) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    if (!svc || !app_id) return -1;
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    if (!db) return -1;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "DELETE FROM app_registry WHERE id = ?;", -1, &stmt, NULL) !=
        SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? 0 : -1;
}

static int _repo_list(void *ctx, app_manifest_t *out_apps, int max_count) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    if (!svc || !out_apps || max_count <= 0) return 0;
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    if (!db) return 0;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "SELECT " APP_REGISTRY_COLUMNS " FROM app_registry;", -1, &stmt,
                           NULL) != SQLITE_OK)
        return 0;

    int count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && count < max_count) {
        _read_row(stmt, &out_apps[count]);
        count++;
    }
    sqlite3_finalize(stmt);
    return count;
}

static int _repo_save_limits(void *ctx, const char *app_id, const app_limits_t *limits) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    if (!svc || !app_id || !limits) return -1;
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    if (!db) return -1;
    const char *sql =
        "INSERT OR REPLACE INTO app_limits "
        "(app_id, heap_kb, storage_kb, cpu_ms_per_sec, calls_per_sec, publish_per_sec, pids_max) "
        "VALUES (?, ?, ?, ?, ?, ?, ?);";
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)limits->heap_kb);
    sqlite3_bind_int64(stmt, 3, (sqlite3_int64)limits->storage_kb);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)limits->cpu_ms_per_sec);
    sqlite3_bind_int64(stmt, 5, (sqlite3_int64)limits->calls_per_sec);
    sqlite3_bind_int64(stmt, 6, (sqlite3_int64)limits->publish_per_sec);
    sqlite3_bind_int64(stmt, 7, (sqlite3_int64)limits->pids_max);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int _repo_get_limits(void *ctx, const char *app_id, app_limits_t *out_limits) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    if (!svc || !app_id || !out_limits) return -1;
    memset(out_limits, 0, sizeof(*out_limits));
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    if (!db) return -1;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "SELECT heap_kb, storage_kb, cpu_ms_per_sec, calls_per_sec, "
                           "publish_per_sec, pids_max FROM app_limits WHERE app_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        out_limits->heap_kb = (uint32_t)sqlite3_column_int64(stmt, 0);
        out_limits->storage_kb = (uint32_t)sqlite3_column_int64(stmt, 1);
        out_limits->cpu_ms_per_sec = (uint32_t)sqlite3_column_int64(stmt, 2);
        out_limits->calls_per_sec = (uint32_t)sqlite3_column_int64(stmt, 3);
        out_limits->publish_per_sec = (uint32_t)sqlite3_column_int64(stmt, 4);
        out_limits->pids_max = (uint32_t)sqlite3_column_int64(stmt, 5);
    }
    sqlite3_finalize(stmt);
    return (rc == SQLITE_ROW || rc == SQLITE_DONE) ? 0 : -1;
}

static int _repo_delete_limits(void *ctx, const char *app_id) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    if (!svc || !app_id) return -1;
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    if (!db) return -1;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "DELETE FROM app_limits WHERE app_id = ?;", -1, &stmt, NULL) !=
        SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

edge_app_repo_t app_repo_sqlite(sqlite_svc_t *db) {
    edge_app_repo_t repo = {
        .ctx = db,
        .save_app = _repo_save,
        .get_app = _repo_get,
        .delete_app = _repo_delete,
        .list_apps = _repo_list,
        .save_limits = _repo_save_limits,
        .get_limits = _repo_get_limits,
        .delete_limits = _repo_delete_limits,
    };
    return repo;
}
