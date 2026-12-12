/**
 * @file opcua_history_sqlite.h
 * @brief Persistent open62541 history backend backed by SQLite.
 *
 * The OPC UA server engine accepts one backend for all historized points.
 * This adapter owns one SQLite connection and implements the open62541
 * `UA_HistoryDataBackend` low-level API, so HistoryRead_raw survives a
 * process restart. Retention is a per-node cap on the newest rows.
 *
 * Values are the engine's Double points; other data types are rejected with
 * BadTypeMismatch instead of being stored lossily.
 *
 * The caller opens the store, passes its backend to the OPC UA engine and
 * keeps it alive until the engine has stopped, then closes it. A corrupt or
 * unopenable database fails open with a reason; it never degrades to memory.
 */
#ifndef OPCUA_HISTORY_SQLITE_H
#define OPCUA_HISTORY_SQLITE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct UA_HistoryDataBackend;

typedef struct opcua_history_sqlite_s opcua_history_sqlite_t;

/** Rows kept per point when the config does not say otherwise. */
#define OPCUA_HISTORY_DEFAULT_MAX_ROWS 10000u

typedef struct {
    const char *db_path;
    /** Keep at most this many newest values per node; 0 = unlimited. */
    uint32_t max_rows_per_node;
} opcua_history_sqlite_config_t;

/**
 * Open or create db_path and validate the schema. On failure *out is NULL and
 * reason carries the SQLite cause.
 */
int opcua_history_sqlite_open(const opcua_history_sqlite_config_t *config,
                              opcua_history_sqlite_t **out, char *reason,
                              size_t reason_size);

/** Close the database. The backend must not be used after this call. */
void opcua_history_sqlite_close(opcua_history_sqlite_t *store);

/** Backend value to pass to opcua_server_options_t.history_backend. */
const struct UA_HistoryDataBackend *opcua_history_sqlite_backend(
    opcua_history_sqlite_t *store);

#ifdef __cplusplus
}
#endif

#endif /* OPCUA_HISTORY_SQLITE_H */
