/**
 * @file opcua_history_sqlite.c
 * @brief SQLite persistence for the OPC UA server history backend.
 *
 * One connection, one table keyed by (node id, timestamp). The low-level
 * open62541 backend API is positional, so reads count matches in SQL and load
 * rows by (timestamp, insert id) order. Retention is enforced when a row is
 * written: rows beyond max_rows_per_node are deleted oldest-first.
 */

#include "opcua_history_sqlite.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sqlite3.h>

#include <open62541/config.h>

#ifdef UA_ENABLE_HISTORIZING

#include <open62541/plugin/historydata/history_data_backend.h>

#define HISTORY_SCHEMA_VERSION 1

static const char k_schema[] =
    "CREATE TABLE IF NOT EXISTS opcua_history ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "node_id TEXT NOT NULL,"
    "ts INTEGER NOT NULL,"
    "value REAL,"
    "has_value INTEGER NOT NULL,"
    "status INTEGER NOT NULL,"
    "has_status INTEGER NOT NULL,"
    "source_ts INTEGER,"
    "server_ts INTEGER);"
    "CREATE INDEX IF NOT EXISTS opcua_history_node_ts ON opcua_history(node_id, ts, id);";

static const char k_count_all[] =
    "SELECT COUNT(*) FROM opcua_history WHERE node_id = ?1";
static const char k_count_less[] =
    "SELECT COUNT(*) FROM opcua_history WHERE node_id = ?1 AND ts < ?2";
static const char k_count_equal[] =
    "SELECT COUNT(*) FROM opcua_history WHERE node_id = ?1 AND ts = ?2";
static const char k_count_between[] =
    "SELECT COUNT(*) FROM opcua_history WHERE node_id = ?1 AND ts >= ?2 AND ts <= ?3";
static const char k_insert[] =
    "INSERT INTO opcua_history"
    "(node_id, ts, value, has_value, status, has_status, source_ts, server_ts) "
    "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)";
static const char k_prune[] =
    "DELETE FROM opcua_history WHERE node_id = ?1 AND id NOT IN ("
    "SELECT id FROM opcua_history WHERE node_id = ?1 ORDER BY ts DESC, id DESC LIMIT ?2)";
static const char k_find_exact[] =
    "SELECT id FROM opcua_history WHERE node_id = ?1 AND ts = ?2 ORDER BY id LIMIT 1";
static const char k_update[] =
    "UPDATE opcua_history SET value = ?1, has_value = ?2, status = ?3, has_status = ?4, "
    "source_ts = ?5, server_ts = ?6 WHERE id = ?7";
static const char k_delete_exact[] =
    "DELETE FROM opcua_history WHERE node_id = ?1 AND ts = ?2";
static const char k_delete_between[] =
    "DELETE FROM opcua_history WHERE node_id = ?1 AND ts >= ?2 AND ts <= ?3";
static const char k_load_index[] =
    "SELECT value, has_value, status, has_status, source_ts, server_ts "
    "FROM opcua_history WHERE node_id = ?1 ORDER BY ts ASC, id ASC LIMIT 1 OFFSET ?2";

struct opcua_history_sqlite_s {
    sqlite3 *db;
    uint32_t max_rows;
    UA_DataValue scratch; /* getDataValue() return storage, valid until next call */
    UA_HistoryDataBackend backend;
};

static int _fail(sqlite3 *db, char *reason, size_t cap, const char *what) {
    if (reason && cap > 0) {
        (void)snprintf(reason, cap, "%s: %s", what,
                       db ? sqlite3_errmsg(db) : "unavailable");
    }
    return -1;
}

static UA_StatusCode _node_key(const UA_NodeId *node, char *buf, size_t cap) {
    if (!node) return UA_STATUSCODE_BADNODEIDINVALID;
    int n = -1;
    switch (node->identifierType) {
    case UA_NODEIDTYPE_NUMERIC:
        n = snprintf(buf, cap, "ns=%u;i=%u", (unsigned)node->namespaceIndex,
                     (unsigned)node->identifier.numeric);
        break;
    case UA_NODEIDTYPE_STRING: {
        const char *text = (const char *)node->identifier.string.data;
        n = snprintf(buf, cap, "ns=%u;s=%.*s", (unsigned)node->namespaceIndex,
                     (int)node->identifier.string.length, text ? text : "");
        break;
    }
    default:
        /* The engine's Points are ns=2 string ids; other types have no key. */
        return UA_STATUSCODE_BADNOTSUPPORTED;
    }
    return (n > 0 && (size_t)n < cap) ? UA_STATUSCODE_GOOD
                                      : UA_STATUSCODE_BADOUTOFMEMORY;
}

static UA_DateTime _value_timestamp(const UA_DataValue *value) {
    if (value->hasSourceTimestamp) return value->sourceTimestamp;
    if (value->hasServerTimestamp) return value->serverTimestamp;
    return UA_DateTime_now();
}

static UA_StatusCode _bind_key(sqlite3_stmt *st, int index, const char *key) {
    return sqlite3_bind_text(st, index, key, -1, SQLITE_STATIC) == SQLITE_OK
               ? UA_STATUSCODE_GOOD
               : UA_STATUSCODE_BADINTERNALERROR;
}

static UA_StatusCode _bind_ts(sqlite3_stmt *st, int index, UA_DateTime ts) {
    return sqlite3_bind_int64(st, index, (sqlite3_int64)ts) == SQLITE_OK
               ? UA_STATUSCODE_GOOD
               : UA_STATUSCODE_BADINTERNALERROR;
}

static UA_StatusCode _count_query(opcua_history_sqlite_t *store, const char *sql,
                                  const char *key, const UA_DateTime *ts,
                                  const UA_DateTime *ts_end, size_t *count) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK)
        return UA_STATUSCODE_BADINTERNALERROR;
    UA_StatusCode sc = _bind_key(st, 1, key);
    if (sc == UA_STATUSCODE_GOOD && ts) sc = _bind_ts(st, 2, *ts);
    if (sc == UA_STATUSCODE_GOOD && ts_end) sc = _bind_ts(st, 3, *ts_end);
    if (sc == UA_STATUSCODE_GOOD) {
        if (sqlite3_step(st) == SQLITE_ROW)
            *count = (size_t)sqlite3_column_int64(st, 0);
        else
            sc = UA_STATUSCODE_BADINTERNALERROR;
    }
    sqlite3_finalize(st);
    return sc;
}

static UA_StatusCode _bind_datavalue(sqlite3_stmt *st, int first,
                                     const UA_DataValue *value,
                                     UA_DateTime server_fallback) {
    UA_StatusCode sc = UA_STATUSCODE_GOOD;
    if (value->hasValue) {
        if (sqlite3_bind_double(st, first, *(const UA_Double *)value->value.data) !=
            SQLITE_OK)
            sc = UA_STATUSCODE_BADINTERNALERROR;
    } else if (sqlite3_bind_null(st, first) != SQLITE_OK) {
        sc = UA_STATUSCODE_BADINTERNALERROR;
    }
    if (sc == UA_STATUSCODE_GOOD &&
        sqlite3_bind_int(st, first + 1, value->hasValue ? 1 : 0) != SQLITE_OK)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    if (sc == UA_STATUSCODE_GOOD &&
        sqlite3_bind_int64(st, first + 2, (sqlite3_int64)value->status) != SQLITE_OK)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    if (sc == UA_STATUSCODE_GOOD &&
        sqlite3_bind_int(st, first + 3, value->hasStatus ? 1 : 0) != SQLITE_OK)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    if (sc == UA_STATUSCODE_GOOD) {
        if (value->hasSourceTimestamp) {
            if (sqlite3_bind_int64(st, first + 4,
                                   (sqlite3_int64)value->sourceTimestamp) != SQLITE_OK)
                sc = UA_STATUSCODE_BADINTERNALERROR;
        } else if (sqlite3_bind_null(st, first + 4) != SQLITE_OK) {
            sc = UA_STATUSCODE_BADINTERNALERROR;
        }
    }
    if (sc == UA_STATUSCODE_GOOD) {
        UA_DateTime server_ts = value->hasServerTimestamp ? value->serverTimestamp
                                                          : server_fallback;
        if (sqlite3_bind_int64(st, first + 5, (sqlite3_int64)server_ts) != SQLITE_OK)
            sc = UA_STATUSCODE_BADINTERNALERROR;
    }
    return sc;
}

static UA_StatusCode _insert_row(opcua_history_sqlite_t *store, const char *key,
                                 const UA_DataValue *value, UA_DateTime ts) {
    if (value->hasValue &&
        !UA_Variant_hasScalarType(&value->value, &UA_TYPES[UA_TYPES_DOUBLE]))
        return UA_STATUSCODE_BADTYPEMISMATCH;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, k_insert, -1, &st, NULL) != SQLITE_OK)
        return UA_STATUSCODE_BADINTERNALERROR;
    UA_StatusCode sc = _bind_key(st, 1, key);
    if (sc == UA_STATUSCODE_GOOD) sc = _bind_ts(st, 2, ts);
    if (sc == UA_STATUSCODE_GOOD) sc = _bind_datavalue(st, 3, value, ts);
    if (sc == UA_STATUSCODE_GOOD && sqlite3_step(st) != SQLITE_DONE)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    sqlite3_finalize(st);
    return sc;
}

static void _prune_node(opcua_history_sqlite_t *store, const char *key) {
    if (store->max_rows == 0) return;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, k_prune, -1, &st, NULL) != SQLITE_OK) return;
    if (sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC) == SQLITE_OK &&
        sqlite3_bind_int64(st, 2, (sqlite3_int64)store->max_rows) == SQLITE_OK)
        (void)sqlite3_step(st);
    sqlite3_finalize(st);
}

static UA_StatusCode _find_exact(opcua_history_sqlite_t *store, const char *key,
                                 UA_DateTime ts, sqlite3_int64 *id_out) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, k_find_exact, -1, &st, NULL) != SQLITE_OK)
        return UA_STATUSCODE_BADINTERNALERROR;
    UA_StatusCode sc = _bind_key(st, 1, key);
    if (sc == UA_STATUSCODE_GOOD) sc = _bind_ts(st, 2, ts);
    if (sc == UA_STATUSCODE_GOOD) {
        int rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            *id_out = sqlite3_column_int64(st, 0);
        } else if (rc == SQLITE_DONE) {
            sc = UA_STATUSCODE_BADNOENTRYEXISTS;
        } else {
            sc = UA_STATUSCODE_BADINTERNALERROR;
        }
    }
    sqlite3_finalize(st);
    return sc;
}

/* Load one positional row. The caller owns *out and must clear it. */
static UA_StatusCode _load_index(opcua_history_sqlite_t *store, const char *key,
                                 size_t index, UA_DataValue *out) {
    UA_DataValue_init(out);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, k_load_index, -1, &st, NULL) != SQLITE_OK)
        return UA_STATUSCODE_BADINTERNALERROR;
    UA_StatusCode sc = _bind_key(st, 1, key);
    if (sc == UA_STATUSCODE_GOOD &&
        sqlite3_bind_int64(st, 2, (sqlite3_int64)index) != SQLITE_OK)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    int rc = sc == UA_STATUSCODE_GOOD ? sqlite3_step(st) : SQLITE_ERROR;
    if (sc == UA_STATUSCODE_GOOD) {
        if (rc == SQLITE_DONE) {
            sc = UA_STATUSCODE_BADNODATA;
        } else if (rc != SQLITE_ROW) {
            sc = UA_STATUSCODE_BADINTERNALERROR;
        }
    }
    if (sc == UA_STATUSCODE_GOOD) {
        if (sqlite3_column_int(st, 1) != 0) {
            UA_Double value = sqlite3_column_double(st, 0);
            if (UA_Variant_setScalarCopy(&out->value, &value,
                                         &UA_TYPES[UA_TYPES_DOUBLE]) !=
                UA_STATUSCODE_GOOD)
                sc = UA_STATUSCODE_BADOUTOFMEMORY;
            else
                out->hasValue = true;
        }
        if (sc == UA_STATUSCODE_GOOD && sqlite3_column_int(st, 3) != 0) {
            out->hasStatus = true;
            out->status = (UA_StatusCode)sqlite3_column_int64(st, 2);
        }
        if (sc == UA_STATUSCODE_GOOD && sqlite3_column_type(st, 4) != SQLITE_NULL) {
            out->hasSourceTimestamp = true;
            out->sourceTimestamp = (UA_DateTime)sqlite3_column_int64(st, 4);
        }
        if (sc == UA_STATUSCODE_GOOD) {
            out->hasServerTimestamp = true;
            out->serverTimestamp = (UA_DateTime)sqlite3_column_int64(st, 5);
        }
        if (sc != UA_STATUSCODE_GOOD) UA_DataValue_clear(out);
    }
    sqlite3_finalize(st);
    return sc;
}

static UA_StatusCode _server_set(UA_Server *server, void *hdbContext,
                                 const UA_NodeId *sessionId, void *sessionContext,
                                 const UA_NodeId *nodeId, UA_Boolean historizing,
                                 const UA_DataValue *value) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    (void)historizing;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId || !value) return UA_STATUSCODE_BADINTERNALERROR;
    char key[128];
    UA_StatusCode sc = _node_key(nodeId, key, sizeof(key));
    if (sc != UA_STATUSCODE_GOOD) return sc;
    sc = _insert_row(store, key, value, _value_timestamp(value));
    if (sc == UA_STATUSCODE_GOOD) _prune_node(store, key);
    return sc;
}

static UA_StatusCode _insert_value(UA_Server *server, void *hdbContext,
                                   const UA_NodeId *sessionId, void *sessionContext,
                                   const UA_NodeId *nodeId,
                                   const UA_DataValue *value) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId || !value) return UA_STATUSCODE_BADINTERNALERROR;
    if (!value->hasSourceTimestamp && !value->hasServerTimestamp)
        return UA_STATUSCODE_BADINVALIDTIMESTAMP;
    UA_DateTime ts = _value_timestamp(value);
    char key[128];
    UA_StatusCode sc = _node_key(nodeId, key, sizeof(key));
    if (sc != UA_STATUSCODE_GOOD) return sc;
    size_t existing = 0;
    sc = _count_query(store, k_count_equal, key, &ts, NULL, &existing);
    if (sc != UA_STATUSCODE_GOOD) return sc;
    if (existing > 0) return UA_STATUSCODE_BADENTRYEXISTS;
    sc = _insert_row(store, key, value, ts);
    if (sc == UA_STATUSCODE_GOOD) _prune_node(store, key);
    return sc;
}

static UA_StatusCode _replace_value(UA_Server *server, void *hdbContext,
                                    const UA_NodeId *sessionId, void *sessionContext,
                                    const UA_NodeId *nodeId,
                                    const UA_DataValue *value) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId || !value) return UA_STATUSCODE_BADINTERNALERROR;
    if (!value->hasSourceTimestamp && !value->hasServerTimestamp)
        return UA_STATUSCODE_BADINVALIDTIMESTAMP;
    if (value->hasValue &&
        !UA_Variant_hasScalarType(&value->value, &UA_TYPES[UA_TYPES_DOUBLE]))
        return UA_STATUSCODE_BADTYPEMISMATCH;
    UA_DateTime ts = _value_timestamp(value);
    char key[128];
    UA_StatusCode sc = _node_key(nodeId, key, sizeof(key));
    if (sc != UA_STATUSCODE_GOOD) return sc;
    sqlite3_int64 id = 0;
    sc = _find_exact(store, key, ts, &id);
    if (sc != UA_STATUSCODE_GOOD) return sc;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, k_update, -1, &st, NULL) != SQLITE_OK)
        return UA_STATUSCODE_BADINTERNALERROR;
    sc = _bind_datavalue(st, 1, value, ts);
    if (sc == UA_STATUSCODE_GOOD &&
        sqlite3_bind_int64(st, 7, id) != SQLITE_OK)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    if (sc == UA_STATUSCODE_GOOD && sqlite3_step(st) != SQLITE_DONE)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    sqlite3_finalize(st);
    return sc;
}

static UA_StatusCode _update_value(UA_Server *server, void *hdbContext,
                                   const UA_NodeId *sessionId, void *sessionContext,
                                   const UA_NodeId *nodeId,
                                   const UA_DataValue *value) {
    UA_StatusCode sc = _replace_value(server, hdbContext, sessionId, sessionContext,
                                      nodeId, value);
    if (sc == UA_STATUSCODE_GOOD) return UA_STATUSCODE_GOODENTRYREPLACED;
    if (sc != UA_STATUSCODE_BADNOENTRYEXISTS) return sc;
    sc = _insert_value(server, hdbContext, sessionId, sessionContext, nodeId, value);
    return sc == UA_STATUSCODE_GOOD ? UA_STATUSCODE_GOODENTRYINSERTED : sc;
}

static UA_StatusCode _remove_value(UA_Server *server, void *hdbContext,
                                   const UA_NodeId *sessionId, void *sessionContext,
                                   const UA_NodeId *nodeId, UA_DateTime startTimestamp,
                                   UA_DateTime endTimestamp) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId) return UA_STATUSCODE_BADINTERNALERROR;
    if (startTimestamp > endTimestamp) return UA_STATUSCODE_BADTIMESTAMPNOTSUPPORTED;
    char key[128];
    UA_StatusCode sc = _node_key(nodeId, key, sizeof(key));
    if (sc != UA_STATUSCODE_GOOD) return sc;
    size_t matches = 0;
    if (startTimestamp == endTimestamp) {
        sc = _count_query(store, k_count_equal, key, &startTimestamp, NULL, &matches);
    } else {
        sc = _count_query(store, k_count_between, key, &startTimestamp, &endTimestamp,
                          &matches);
    }
    if (sc != UA_STATUSCODE_GOOD) return sc;
    if (matches == 0) return UA_STATUSCODE_BADNODATA;
    sqlite3_stmt *st = NULL;
    const char *sql = startTimestamp == endTimestamp ? k_delete_exact
                                                     : k_delete_between;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK)
        return UA_STATUSCODE_BADINTERNALERROR;
    sc = _bind_key(st, 1, key);
    if (sc == UA_STATUSCODE_GOOD) sc = _bind_ts(st, 2, startTimestamp);
    if (sc == UA_STATUSCODE_GOOD && startTimestamp != endTimestamp)
        sc = _bind_ts(st, 3, endTimestamp);
    if (sc == UA_STATUSCODE_GOOD && sqlite3_step(st) != SQLITE_DONE)
        sc = UA_STATUSCODE_BADINTERNALERROR;
    sqlite3_finalize(st);
    return sc;
}

static size_t _get_end(UA_Server *server, void *hdbContext, const UA_NodeId *sessionId,
                       void *sessionContext, const UA_NodeId *nodeId) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId) return 0;
    char key[128];
    if (_node_key(nodeId, key, sizeof(key)) != UA_STATUSCODE_GOOD) return 0;
    size_t count = 0;
    if (_count_query(store, k_count_all, key, NULL, NULL, &count) != UA_STATUSCODE_GOOD)
        return 0;
    return count;
}

static size_t _last_index(UA_Server *server, void *hdbContext,
                          const UA_NodeId *sessionId, void *sessionContext,
                          const UA_NodeId *nodeId) {
    size_t count = _get_end(server, hdbContext, sessionId, sessionContext, nodeId);
    return count > 0 ? count - 1 : 0;
}

static size_t _first_index(UA_Server *server, void *hdbContext,
                           const UA_NodeId *sessionId, void *sessionContext,
                           const UA_NodeId *nodeId) {
    (void)server;
    (void)hdbContext;
    (void)sessionId;
    (void)sessionContext;
    (void)nodeId;
    return 0;
}

static size_t _result_size(UA_Server *server, void *hdbContext,
                           const UA_NodeId *sessionId, void *sessionContext,
                           const UA_NodeId *nodeId, size_t startIndex,
                           size_t endIndex) {
    size_t count = _get_end(server, hdbContext, sessionId, sessionContext, nodeId);
    if (count == 0 || startIndex >= count || endIndex >= count || endIndex < startIndex)
        return 0;
    return endIndex - startIndex + 1;
}

static size_t _date_time_match(UA_Server *server, void *hdbContext,
                               const UA_NodeId *sessionId, void *sessionContext,
                               const UA_NodeId *nodeId, const UA_DateTime timestamp,
                               const MatchStrategy strategy) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId) return 0;
    char key[128];
    if (_node_key(nodeId, key, sizeof(key)) != UA_STATUSCODE_GOOD) return 0;
    size_t count = 0;
    size_t less = 0;
    size_t equal = 0;
    if (_count_query(store, k_count_all, key, NULL, NULL, &count) !=
            UA_STATUSCODE_GOOD ||
        _count_query(store, k_count_less, key, &timestamp, NULL, &less) !=
            UA_STATUSCODE_GOOD ||
        _count_query(store, k_count_equal, key, &timestamp, NULL, &equal) !=
            UA_STATUSCODE_GOOD)
        return count;
    size_t insert_at = less + equal;
    switch (strategy) {
    case MATCH_EQUAL:
        return equal > 0 ? less : count;
    case MATCH_AFTER:
        return equal > 0 ? less + 1 : insert_at;
    case MATCH_EQUAL_OR_AFTER:
        return equal > 0 ? less : insert_at;
    case MATCH_BEFORE:
        if (equal > 0) return less > 0 ? less - 1 : count;
        return insert_at > 0 ? insert_at - 1 : count;
    case MATCH_EQUAL_OR_BEFORE:
        if (equal > 0) return less;
        return insert_at > 0 ? insert_at - 1 : count;
    default:
        return count;
    }
}

static UA_StatusCode _copy_range_value(const UA_DataValue *src, UA_DataValue *dst,
                                       const UA_NumericRange range) {
    memcpy(dst, src, sizeof(UA_DataValue));
    UA_Variant_init(&dst->value);
    if (!src->hasValue) return UA_STATUSCODE_BADDATAUNAVAILABLE;
    UA_StatusCode sc = UA_Variant_copyRange(&src->value, &dst->value, range);
    if (sc != UA_STATUSCODE_GOOD) UA_Variant_clear(&dst->value);
    return sc;
}

static UA_StatusCode _copy_values(UA_Server *server, void *hdbContext,
                                  const UA_NodeId *sessionId, void *sessionContext,
                                  const UA_NodeId *nodeId, size_t startIndex,
                                  size_t endIndex, UA_Boolean reverse, size_t maxValues,
                                  UA_NumericRange range,
                                  UA_Boolean releaseContinuationPoints,
                                  const UA_ByteString *continuationPoint,
                                  UA_ByteString *outContinuationPoint,
                                  size_t *providedValues, UA_DataValue *values) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    (void)releaseContinuationPoints;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId || !outContinuationPoint || !providedValues || !values)
        return UA_STATUSCODE_BADINTERNALERROR;
    char key[128];
    UA_StatusCode sc = _node_key(nodeId, key, sizeof(key));
    if (sc != UA_STATUSCODE_GOOD) return sc;
    size_t skip = 0;
    if (continuationPoint && continuationPoint->length > 0) {
        if (continuationPoint->length != sizeof(size_t))
            return UA_STATUSCODE_BADCONTINUATIONPOINTINVALID;
        memcpy(&skip, continuationPoint->data, sizeof(skip));
    }
    size_t total = 0;
    if (reverse) {
        if (startIndex >= endIndex) total = startIndex - endIndex + 1;
    } else if (endIndex >= startIndex) {
        total = endIndex - startIndex + 1;
    }
    if (skip > total) return UA_STATUSCODE_BADCONTINUATIONPOINTINVALID;

    size_t counter = 0;
    size_t visited = 0;
    size_t index = startIndex;
    for (;;) {
        if (counter >= maxValues) break;
        bool in_range = reverse ? index >= endIndex : index <= endIndex;
        if (!in_range) break;
        if (visited++ >= skip) {
            UA_DataValue row;
            UA_StatusCode row_sc = _load_index(store, key, index, &row);
            if (row_sc == UA_STATUSCODE_BADNODATA) break;
            if (row_sc != UA_STATUSCODE_GOOD) {
                sc = row_sc;
                break;
            }
            if (range.dimensionsSize > 0)
                row_sc = _copy_range_value(&row, &values[counter], range);
            else
                row_sc = UA_DataValue_copy(&row, &values[counter]);
            UA_DataValue_clear(&row);
            if (row_sc != UA_STATUSCODE_GOOD) {
                sc = row_sc;
                break;
            }
            ++counter;
        }
        if (reverse) {
            if (index == 0) break;
            --index;
        } else {
            ++index;
        }
    }
    *providedValues = counter;
    if (sc != UA_STATUSCODE_GOOD) return sc;
    if (skip + counter < total) {
        outContinuationPoint->data = (UA_Byte *)UA_malloc(sizeof(size_t));
        if (!outContinuationPoint->data) return UA_STATUSCODE_BADOUTOFMEMORY;
        outContinuationPoint->length = sizeof(size_t);
        size_t next = skip + counter;
        memcpy(outContinuationPoint->data, &next, sizeof(next));
    }
    return UA_STATUSCODE_GOOD;
}

static const UA_DataValue *_get_data_value(UA_Server *server, void *hdbContext,
                                           const UA_NodeId *sessionId,
                                           void *sessionContext,
                                           const UA_NodeId *nodeId, size_t index) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store) return NULL;
    UA_DataValue_clear(&store->scratch);
    char key[128];
    if (!nodeId || _node_key(nodeId, key, sizeof(key)) != UA_STATUSCODE_GOOD ||
        _load_index(store, key, index, &store->scratch) != UA_STATUSCODE_GOOD)
        UA_DataValue_init(&store->scratch);
    return &store->scratch;
}

static UA_Boolean _bound_supported(UA_Server *server, void *hdbContext,
                                   const UA_NodeId *sessionId, void *sessionContext,
                                   const UA_NodeId *nodeId) {
    (void)server;
    (void)hdbContext;
    (void)sessionId;
    (void)sessionContext;
    (void)nodeId;
    return true;
}

static UA_Boolean _timestamps_supported(UA_Server *server, void *hdbContext,
                                        const UA_NodeId *sessionId,
                                        void *sessionContext, const UA_NodeId *nodeId,
                                        const UA_TimestampsToReturn timestamps) {
    (void)server;
    (void)sessionId;
    (void)sessionContext;
    opcua_history_sqlite_t *store = (opcua_history_sqlite_t *)hdbContext;
    if (!store || !nodeId) return false;
    char key[128];
    if (_node_key(nodeId, key, sizeof(key)) != UA_STATUSCODE_GOOD) return false;
    UA_DataValue first;
    UA_StatusCode sc = _load_index(store, key, 0, &first);
    if (sc == UA_STATUSCODE_BADNODATA) return true; /* no rows: any timestamps */
    if (sc != UA_STATUSCODE_GOOD) return false;
    bool ok = false;
    switch (timestamps) {
    case UA_TIMESTAMPSTORETURN_SERVER:
        ok = first.hasServerTimestamp;
        break;
    case UA_TIMESTAMPSTORETURN_SOURCE:
        ok = first.hasSourceTimestamp;
        break;
    case UA_TIMESTAMPSTORETURN_BOTH:
        ok = first.hasServerTimestamp && first.hasSourceTimestamp;
        break;
    default:
        ok = false;
        break;
    }
    UA_DataValue_clear(&first);
    return ok;
}

static int _open_schema(opcua_history_sqlite_t *store, char *reason,
                        size_t reason_size) {
    sqlite3_stmt *st = NULL;
    int version = 0;
    if (sqlite3_prepare_v2(store->db, "PRAGMA user_version", -1, &st, NULL) !=
        SQLITE_OK)
        return _fail(store->db, reason, reason_size, "history database unreadable");
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        version = sqlite3_column_int(st, 0);
    else if (rc != SQLITE_DONE) {
        sqlite3_finalize(st);
        return _fail(store->db, reason, reason_size, "history database unreadable");
    }
    sqlite3_finalize(st);
    if (version == HISTORY_SCHEMA_VERSION) return 0;
    if (version != 0)
        return _fail(store->db, reason, reason_size,
                     "unsupported history schema version");
    char *err = NULL;
    if (sqlite3_exec(store->db, k_schema, NULL, NULL, &err) != SQLITE_OK) {
        if (reason && reason_size)
            (void)snprintf(reason, reason_size, "history schema create: %s",
                           err ? err : "unknown");
        sqlite3_free(err);
        return -1;
    }
    if (sqlite3_exec(store->db, "PRAGMA user_version=1", NULL, NULL, &err) !=
        SQLITE_OK) {
        if (reason && reason_size)
            (void)snprintf(reason, reason_size, "history schema version write: %s",
                           err ? err : "unknown");
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

int opcua_history_sqlite_open(const opcua_history_sqlite_config_t *config,
                              opcua_history_sqlite_t **out, char *reason,
                              size_t reason_size) {
    if (reason && reason_size > 0) reason[0] = '\0';
    if (!out) return -1;
    *out = NULL;
    if (!config || !config->db_path || !config->db_path[0]) {
        if (reason && reason_size > 0)
            (void)snprintf(reason, reason_size, "history database path is empty");
        return -1;
    }
    opcua_history_sqlite_t *store =
        (opcua_history_sqlite_t *)calloc(1, sizeof(*store));
    if (!store) return _fail(NULL, reason, reason_size, "history store allocation");
    store->max_rows = config->max_rows_per_node;
    UA_DataValue_init(&store->scratch);
    if (sqlite3_open_v2(config->db_path, &store->db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_FULLMUTEX,
                        NULL) != SQLITE_OK) {
        int rc = _fail(store->db, reason, reason_size, "history database open");
        sqlite3_close(store->db);
        free(store);
        return rc;
    }
    (void)sqlite3_busy_timeout(store->db, 2000);
    if (_open_schema(store, reason, reason_size) != 0) {
        sqlite3_close(store->db);
        free(store);
        return -1;
    }
    store->backend.context = store;
    store->backend.serverSetHistoryData = &_server_set;
    store->backend.getDateTimeMatch = &_date_time_match;
    store->backend.getEnd = &_get_end;
    store->backend.lastIndex = &_last_index;
    store->backend.firstIndex = &_first_index;
    store->backend.resultSize = &_result_size;
    store->backend.copyDataValues = &_copy_values;
    store->backend.getDataValue = &_get_data_value;
    store->backend.boundSupported = &_bound_supported;
    store->backend.timestampsToReturnSupported = &_timestamps_supported;
    store->backend.insertDataValue = &_insert_value;
    store->backend.replaceDataValue = &_replace_value;
    store->backend.updateDataValue = &_update_value;
    store->backend.removeDataValue = &_remove_value;
    store->backend.deleteMembers = NULL; /* the caller owns the store */
    store->backend.getHistoryData = NULL;
    *out = store;
    return 0;
}

void opcua_history_sqlite_close(opcua_history_sqlite_t *store) {
    if (!store) return;
    UA_DataValue_clear(&store->scratch);
    if (store->db) (void)sqlite3_close(store->db);
    free(store);
}

const struct UA_HistoryDataBackend *opcua_history_sqlite_backend(
    opcua_history_sqlite_t *store) {
    return store ? &store->backend : NULL;
}

#else /* !UA_ENABLE_HISTORIZING */

int opcua_history_sqlite_open(const opcua_history_sqlite_config_t *config,
                              opcua_history_sqlite_t **out, char *reason,
                              size_t reason_size) {
    (void)config;
    if (reason && reason_size > 0)
        (void)snprintf(reason, reason_size,
                       "open62541 was built without UA_ENABLE_HISTORIZING");
    if (out) *out = NULL;
    return -1;
}

void opcua_history_sqlite_close(opcua_history_sqlite_t *store) {
    (void)store;
}

const struct UA_HistoryDataBackend *opcua_history_sqlite_backend(
    opcua_history_sqlite_t *store) {
    (void)store;
    return NULL;
}

#endif /* UA_ENABLE_HISTORIZING */
