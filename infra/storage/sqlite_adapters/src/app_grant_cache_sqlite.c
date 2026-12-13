#include "app_grant_cache_sqlite.h"

#include <errno.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

#include "edge_authz_sqlite.h"
#include "sqlite_service.h"

int app_grant_cache_sqlite_load(sqlite_svc_t *db, app_grant_cache_t *cache) {
    if (!db || !cache) return -1;
    sqlite3 *handle = (sqlite3 *)sqlite_svc_get_db_handle(db);
    if (!handle) return -1;

    uint64_t generation = 0;
    if (edge_authz_sqlite_generation(db, &generation) != 0) return -1;

    app_grant_cache_grant_t grants[APP_GRANT_CACHE_MAX_GRANTS];
    app_grant_cache_point_t points[APP_GRANT_CACHE_MAX_POINTS];
    size_t grant_count = 0;
    size_t point_count = 0;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(handle,
                           "SELECT app_id, capability, scope, granted_at FROM app_grant "
                           "ORDER BY app_id, capability, scope;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && grant_count < APP_GRANT_CACHE_MAX_GRANTS) {
        app_grant_cache_grant_t *row = &grants[grant_count];
        const unsigned char *app = sqlite3_column_text(stmt, 0);
        const unsigned char *cap = sqlite3_column_text(stmt, 1);
        const unsigned char *scope = sqlite3_column_text(stmt, 2);
        memset(row, 0, sizeof(*row));
        snprintf(row->app_id, sizeof(row->app_id), "%s", app ? (const char *)app : "");
        snprintf(row->capability, sizeof(row->capability), "%s", cap ? (const char *)cap : "");
        snprintf(row->scope, sizeof(row->scope), "%s", scope ? (const char *)scope : "");
        row->granted_at = (uint64_t)sqlite3_column_int64(stmt, 3);
        grant_count++;
    }
    sqlite3_finalize(stmt);
    if (rc == SQLITE_ROW) return -ENOSPC; /* more rows than the fixed capacity */
    if (rc != SQLITE_DONE) return -1;

    if (sqlite3_prepare_v2(handle,
                           "SELECT p.app_id, p.name, p.slot, p.contract_version, p.retention "
                           "FROM app_point p "
                           "JOIN app_registry r ON r.id = p.app_id WHERE r.state != 0;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && point_count < APP_GRANT_CACHE_MAX_POINTS) {
        app_grant_cache_point_t *row = &points[point_count];
        const unsigned char *app = sqlite3_column_text(stmt, 0);
        const unsigned char *name = sqlite3_column_text(stmt, 1);
        memset(row, 0, sizeof(*row));
        snprintf(row->app_id, sizeof(row->app_id), "%s", app ? (const char *)app : "");
        snprintf(row->name, sizeof(row->name), "%s", name ? (const char *)name : "");
        row->slot = (uint32_t)sqlite3_column_int(stmt, 2);
        row->contract_version = (uint16_t)sqlite3_column_int(stmt, 3);
        row->retention = (uint8_t)sqlite3_column_int(stmt, 4);
        point_count++;
    }
    sqlite3_finalize(stmt);
    if (rc == SQLITE_ROW) return -ENOSPC; /* more rows than the fixed capacity */
    if (rc != SQLITE_DONE) return -1;

    if (app_grant_cache_set(cache, grants, grant_count, points, point_count, generation) != 0) {
        return -1;
    }
    return 0;
}
