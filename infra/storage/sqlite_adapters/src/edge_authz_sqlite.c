/**
 * @file edge_authz_sqlite.c
 * @brief SQLite adapter for the edge_mgmt authorization store (D-60 schema).
 *
 * app_grant holds one row per exact (app_id, capability, scope) grant. Pending
 * approvals are not rows: an install without approved capabilities simply has
 * no row. Revoking deletes the rows and bumps app_meta.grant_generation inside
 * the same transaction, so handles resolved at an older generation fail with
 * DENIED_REVOKED on their next Host call.
 */

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_authz_sqlite.h"
#include "edgeos/app_manifest.h"
#include "sqlite_service.h"

static sqlite3 *_db(void *ctx) {
    sqlite_svc_t *svc = (sqlite_svc_t *)ctx;
    return svc ? (sqlite3 *)sqlite_svc_get_db_handle(svc) : NULL;
}

static int _begin_if_needed(sqlite3 *db, int *owned) {
    *owned = 0;
    if (sqlite3_get_autocommit(db) != 0) {
        if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK) return -1;
        *owned = 1;
    }
    return 0;
}

static int _finish(sqlite3 *db, int owned, int ok) {
    if (!owned) return ok ? 0 : -1;
    if (!ok) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
        return -1;
    }
    return sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

/* Monotonic grant generation lives in app_meta; every grant mutation bumps it
 * inside the caller's transaction. */
static int _bump_generation(sqlite3 *db) {
    if (sqlite3_exec(db,
                     "INSERT INTO app_meta(key, val) VALUES('grant_generation', 1) "
                     "ON CONFLICT(key) DO UPDATE SET val = val + 1;",
                     NULL, NULL, NULL) != SQLITE_OK) {
        return -1;
    }
    return 0;
}

/* Append one JSON string; scopes are fixed alphabet [[:alnum:]_.:@-]* so a
 * quote/backslash never appears, but escape anyway to stay valid JSON. */
static int _json_append_scope(char *out, size_t cap, size_t *used, const char *scope,
                              int first) {
    size_t need = strlen(scope) * 2 + (first ? 4 : 6);
    if (*used + need > cap) return -1;
    if (!first) {
        out[(*used)++] = ',';
    }
    out[(*used)++] = '"';
    for (const char *p = scope; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            if (*used + 3 > cap) return -1;
            out[(*used)++] = '\\';
        }
        out[(*used)++] = (char)c;
    }
    out[(*used)++] = '"';
    out[*used] = '\0';
    return 0;
}

static int _get_grant(void *ctx, const char *app_id, const char *capability,
                      edge_app_grant_t *out) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !capability || !out) return -1;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "SELECT scope, granted_at FROM app_grant "
                           "WHERE app_id = ?1 AND capability = ?2 ORDER BY scope;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, capability, -1, SQLITE_STATIC);

    int found = 0;
    size_t used = 0;
    memset(out, 0, sizeof(*out));
    snprintf(out->app_id, sizeof(out->app_id), "%s", app_id);
    snprintf(out->capability, sizeof(out->capability), "%s", capability);
    out->scope_json[used++] = '[';
    out->scope_json[used] = '\0';
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        const unsigned char *scope = sqlite3_column_text(stmt, 0);
        if (!scope) continue;
        if (_json_append_scope(out->scope_json, sizeof(out->scope_json), &used,
                               (const char *)scope, found == 0) != 0) {
            continue; /* truncate visibly at the fixed capacity */
        }
        out->granted_at = (uint64_t)sqlite3_column_int64(stmt, 1);
        found = 1;
    }
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) return -1;
    if (!found) return 0;
    out->scope_json[used++] = ']';
    out->scope_json[used] = '\0';
    out->state = EDGE_GRANT_GRANTED;
    /* D-60 grants carry no sensitivity column; the exact scope is the control,
     * so the engine's point-sensitivity ceiling is not narrowed here. */
    out->sensitivity_max = UINT8_MAX;
    snprintf(out->purpose, sizeof(out->purpose), "%s", "granted");
    return 1;
}

/* Minimal JSON array-of-strings parser for scope lists written by our own
 * admin path. Any malformed value fails the whole write closed. */
static int _parse_scopes(const char *json, char scopes[][EDGE_AUTHZ_SCOPE_SIZE], size_t max,
                         size_t *count) {
    *count = 0;
    if (!json) return -1;
    const char *p = json;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p++ != '[') return -1;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (*p == ']') return 0;
        if (*p != '"') return -1;
        p++;
        size_t used = 0;
        while (*p && *p != '"') {
            if (*p == '\\') {
                p++;
                if (!*p) return -1;
            }
            if (used + 1 >= EDGE_AUTHZ_SCOPE_SIZE) return -1;
            if (*count < max) scopes[*count][used] = *p;
            used++;
            p++;
        }
        if (*p != '"' || used == 0) return -1;
        p++;
        if (*count < max) {
            scopes[*count][used] = '\0';
            (*count)++;
        }
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == ']') return 0;
        return -1;
    }
}

static int _delete_rows(sqlite3 *db, const char *app_id, const char *capability) {
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "DELETE FROM app_grant WHERE app_id = ?1 AND capability = ?2;", -1,
                           &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, capability, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int _insert_scope(sqlite3 *db, const char *app_id, const char *capability,
                         const char *scope, uint64_t granted_at) {
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "INSERT OR REPLACE INTO app_grant(app_id, capability, scope, "
                           "granted_at) VALUES(?1, ?2, ?3, ?4);",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, capability, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, scope, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)granted_at);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int _save_grant(void *ctx, const edge_app_grant_t *grant) {
    sqlite3 *db = _db(ctx);
    if (!db || !grant) return -1;

    /* Revoked row: delete live grants and invalidate stale handles. */
    if (grant->revoked_at != 0) {
        int owned = 0;
        if (_begin_if_needed(db, &owned) != 0) return -1;
        int ok = _delete_rows(db, grant->app_id, grant->capability) == 0 &&
                 _bump_generation(db) == 0;
        return _finish(db, owned, ok);
    }

    /* Pending/denied requests are not persisted; existing approved rows stay. */
    if (grant->state != EDGE_GRANT_GRANTED) return 0;

    char scopes[APP_SPEC_MAX_SCOPES][EDGE_AUTHZ_SCOPE_SIZE];
    size_t count = 0;
    if (_parse_scopes(grant->scope_json, scopes, APP_SPEC_MAX_SCOPES, &count) != 0) return -1;

    int owned = 0;
    if (_begin_if_needed(db, &owned) != 0) return -1;
    int ok = _delete_rows(db, grant->app_id, grant->capability) == 0;
    for (size_t i = 0; ok && i < count; i++) {
        ok = _insert_scope(db, grant->app_id, grant->capability, scopes[i],
                           grant->granted_at) == 0;
    }
    if (ok) ok = _bump_generation(db) == 0;
    return _finish(db, owned, ok);
}

static int _list_grants(void *ctx, const char *app_id, edge_app_grant_t *out, size_t max,
                        size_t *count) {
    sqlite3 *db = _db(ctx);
    if (!db || !out || !count) return -1;
    *count = 0;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "SELECT app_id, capability, scope, granted_at FROM app_grant "
                           "WHERE (?1 = '' OR app_id = ?1) ORDER BY app_id, capability, scope;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id ? app_id : "", -1, SQLITE_STATIC);

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && *count < max) {
        const unsigned char *row_app = sqlite3_column_text(stmt, 0);
        const unsigned char *cap = sqlite3_column_text(stmt, 1);
        const unsigned char *scope = sqlite3_column_text(stmt, 2);
        if (!row_app || !cap || !scope) continue;
        edge_app_grant_t *slot = NULL;
        for (size_t i = 0; i < *count; i++) {
            if (strcmp(out[i].app_id, (const char *)row_app) == 0 &&
                strcmp(out[i].capability, (const char *)cap) == 0) {
                slot = &out[i];
                break;
            }
        }
        if (!slot) {
            slot = &out[*count];
            memset(slot, 0, sizeof(*slot));
            snprintf(slot->app_id, sizeof(slot->app_id), "%s", (const char *)row_app);
            snprintf(slot->capability, sizeof(slot->capability), "%s", (const char *)cap);
            slot->state = EDGE_GRANT_GRANTED;
            slot->scope_json[0] = '[';
            slot->scope_json[1] = '\0';
            (*count)++;
        }
        size_t used = strlen(slot->scope_json);
        int first = used == 1;
        if (!first && used > 1) {
            /* Drop the closing bracket written after the previous row. */
            used--;
            slot->scope_json[used] = '\0';
        }
        if (used + 1 < sizeof(slot->scope_json)) {
            if (_json_append_scope(slot->scope_json, sizeof(slot->scope_json), &used,
                                   (const char *)scope, first) == 0) {
                slot->scope_json[used++] = ']';
                slot->scope_json[used] = '\0';
                slot->granted_at = (uint64_t)sqlite3_column_int64(stmt, 3);
            }
        }
    }
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE || rc == SQLITE_ROW ? 0 : -1;
}

static int _delete_grant(void *ctx, const char *app_id, const char *capability) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !capability) return -1;
    int owned = 0;
    if (_begin_if_needed(db, &owned) != 0) return -1;
    int ok = _delete_rows(db, app_id, capability) == 0 && _bump_generation(db) == 0;
    return _finish(db, owned, ok);
}

static int _set_publisher_trust(void *ctx, const char *app_id, uint8_t trust_level,
                                bool verified) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id) return -1;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "INSERT OR REPLACE INTO publisher_trust "
                           "(publisher_id, trust_level, verified) VALUES (?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 2, (int)trust_level);
    sqlite3_bind_int(stmt, 3, verified ? 1 : 0);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int _get_point_profile_default(void *ctx, const char *scope,
                                      edge_point_profile_t *out) {
    sqlite3 *db = _db(ctx);
    if (!db || !scope || !out) return -1;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "SELECT sensitivity FROM point_profile WHERE scope = ? LIMIT 1;", -1,
                           &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, scope, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int found = 0;
    if (rc == SQLITE_ROW) {
        memset(out, 0, sizeof(*out));
        snprintf(out->scope, sizeof(out->scope), "%s", scope);
        out->sensitivity = (uint8_t)sqlite3_column_int(stmt, 0);
        found = 1;
    } else if (rc != SQLITE_DONE) {
        found = -1;
    }
    sqlite3_finalize(stmt);
    return found;
}

static int _get_publisher_trust_default(void *ctx, const char *app_id,
                                        edge_publisher_trust_t *out) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !out) return -1;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(
            db, "SELECT trust_level, verified FROM publisher_trust WHERE publisher_id = ? LIMIT 1;",
            -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int found = 0;
    if (rc == SQLITE_ROW) {
        memset(out, 0, sizeof(*out));
        snprintf(out->app_id, sizeof(out->app_id), "%s", app_id);
        out->trust_level = (uint8_t)sqlite3_column_int(stmt, 0);
        out->verified = sqlite3_column_int(stmt, 1) != 0;
        found = 1;
    } else if (rc != SQLITE_DONE) {
        found = -1;
    }
    sqlite3_finalize(stmt);
    return found;
}

edge_authz_repo_t edge_authz_sqlite(sqlite_svc_t *db) {
    edge_authz_repo_t repo = {
        .ctx = db,
        .get_grant = _get_grant,
        .get_point_profile = _get_point_profile_default,
        .get_publisher_trust = _get_publisher_trust_default,
    };
    return repo;
}

edge_authz_store_t edge_authz_sqlite_store(sqlite_svc_t *db) {
    edge_authz_store_t store = {
        .ctx = db,
        .get_grant = _get_grant,
        .save_grant = _save_grant,
        .delete_grant = _delete_grant,
        .list_grants = _list_grants,
        .set_publisher_trust = _set_publisher_trust,
    };
    return store;
}

int edge_authz_sqlite_delete_all_grants(sqlite_svc_t *db, const char *app_id) {
    sqlite3 *handle = _db(db);
    if (!handle || !app_id) return -1;
    int owned = 0;
    if (_begin_if_needed(handle, &owned) != 0) return -1;
    sqlite3_stmt *stmt;
    int ok = sqlite3_prepare_v2(handle, "DELETE FROM app_grant WHERE app_id = ?1;", -1, &stmt,
                                NULL) == SQLITE_OK;
    if (ok) {
        sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }
    if (ok) ok = _bump_generation(handle) == 0;
    return _finish(handle, owned, ok);
}

int edge_authz_sqlite_generation(sqlite_svc_t *db, uint64_t *out) {
    sqlite3 *handle = _db(db);
    if (!handle || !out) return -1;
    *out = 0;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(handle, "SELECT val FROM app_meta WHERE key = 'grant_generation';", -1,
                           &stmt, NULL) != SQLITE_OK)
        return -1;
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) *out = (uint64_t)sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return rc == SQLITE_ROW || rc == SQLITE_DONE ? 0 : -1;
}
