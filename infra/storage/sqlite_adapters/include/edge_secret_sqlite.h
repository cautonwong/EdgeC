/**
 * @file edge_secret_sqlite.h
 * @brief SQLite adapter for the edge_mgmt secret store port.
 *
 * edge_mgmt owns the edge_secret_store_t contract. This adapter lives on the
 * composition-root side so the component never includes sqlite_service.h.
 */

#ifndef EDGE_SECRET_SQLITE_H
#define EDGE_SECRET_SQLITE_H

#include "edgeos/app_secret.h"

struct sqlite_svc_s;
typedef struct sqlite_svc_s sqlite_svc_t;

typedef const char *(*edge_secret_key_path_fn)(void *ctx);

typedef struct {
    sqlite_svc_t *db;
    edge_secret_key_path_fn get_device_key_path;
    void *device_key_path_ctx;
} edge_secret_sqlite_storage_t;

/* The device-key path is resolved per operation through the consumer-provided
 * accessor; the infra adapter never reads the environment itself. */
edge_secret_store_t edge_secret_sqlite(sqlite_svc_t *db,
                                       edge_secret_key_path_fn get_device_key_path,
                                       void *device_key_path_ctx,
                                       edge_secret_sqlite_storage_t *storage);

#endif /* EDGE_SECRET_SQLITE_H */
