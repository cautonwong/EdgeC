/**
 * @file app_grant_cache_sqlite.h
 * @brief Reload the domain grant/point snapshot from the control database.
 *
 * Called after every committed registry/grant/point transaction; the hot-path
 * Host ABI then does zero SQLite work.
 */
#ifndef APP_GRANT_CACHE_SQLITE_H
#define APP_GRANT_CACHE_SQLITE_H

#include "app_grant_cache.h"

struct sqlite_svc_s;
typedef struct sqlite_svc_s sqlite_svc_t;

int app_grant_cache_sqlite_load(sqlite_svc_t *db, app_grant_cache_t *cache);

#endif /* APP_GRANT_CACHE_SQLITE_H */
