#ifndef APP_GRANT_CACHE_H
#define APP_GRANT_CACHE_H

/**
 * @file app_grant_cache.h
 * @brief In-memory grant + app-point snapshot for the zero-SQLite hot path.
 *
 * The control database is the only durable source of truth. After every
 * committed registry/grant/point transaction the composition root reloads this
 * cache; Host ABI point_read/point_publish/allow then consult only the cache.
 * A handle carries the grant generation it was resolved at, so a revoked grant
 * makes stale handles fail with APP_GRANT_CACHE_REVOKED immediately.
 *
 * Callers allocate the cache with app_grant_cache_storage_size(); the module
 * owns no heap and no OS resources. Two snapshot buffers plus per-buffer
 * atomic reader counts let reader threads (Host ABI server loop and publisher
 * callbacks) read concurrently with a single writer: a reader pins the active
 * buffer, and the writer refills only a buffer whose readers have drained.
 */

#include <stddef.h>
#include <stdint.h>

#define APP_GRANT_CACHE_MAX_GRANTS 256
#define APP_GRANT_CACHE_MAX_POINTS 1024
#define APP_GRANT_CACHE_APP_ID_SIZE 64
#define APP_GRANT_CACHE_CAPABILITY_SIZE 32
#define APP_GRANT_CACHE_SCOPE_SIZE 128
#define APP_GRANT_CACHE_POINT_NAME_SIZE 64

typedef struct {
    char app_id[APP_GRANT_CACHE_APP_ID_SIZE];
    char capability[APP_GRANT_CACHE_CAPABILITY_SIZE];
    char scope[APP_GRANT_CACHE_SCOPE_SIZE];
    uint64_t granted_at;
} app_grant_cache_grant_t;

typedef struct {
    char app_id[APP_GRANT_CACHE_APP_ID_SIZE];
    char name[APP_GRANT_CACHE_POINT_NAME_SIZE];
    uint32_t slot;
    uint16_t contract_version;
    uint8_t retention; /**< edge app point retention: 0 latest, 1 latest+history */
} app_grant_cache_point_t;

typedef enum {
    APP_GRANT_CACHE_OK = 0,
    APP_GRANT_CACHE_NOT_GRANTED,
    APP_GRANT_CACHE_DENIED_SCOPE,
    APP_GRANT_CACHE_REVOKED,
} app_grant_cache_result_t;

typedef struct app_grant_cache app_grant_cache_t;

size_t app_grant_cache_storage_size(void);

/** Placement constructor; returns NULL when storage is too small. */
app_grant_cache_t *app_grant_cache_init_in(void *storage, size_t storage_size);

/**
 * Replace the whole snapshot (writer side, runs after commit). The snapshot is
 * double-buffered: readers copy from the active buffer without taking a lock,
 * while the writer fills the inactive one. Returns -EINVAL on NULL cache or
 * NULL row arrays with a non-zero count, and -ENOSPC when a count exceeds the
 * fixed capacity; on any error the previous snapshot stays intact.
 */
int app_grant_cache_set(app_grant_cache_t *cache, const app_grant_cache_grant_t *grants,
                        size_t grant_count, const app_grant_cache_point_t *points,
                        size_t point_count, uint64_t generation);

uint64_t app_grant_cache_generation(const app_grant_cache_t *cache);

/**
 * Check one capability/scope at the generation the handle was resolved at.
 * - matching grant row: OK
 * - capability exists but scope absent: DENIED_SCOPE
 * - no row and request_generation == current: NOT_GRANTED
 * - no row and request_generation != current: REVOKED (stale handle)
 */
app_grant_cache_result_t app_grant_cache_check(const app_grant_cache_t *cache,
                                               const char *app_id, const char *capability,
                                               const char *scope, uint64_t request_generation);

/** Returns 1 when any grant row grants capability to app_id (scope-less ACL). */
int app_grant_cache_has_capability(const app_grant_cache_t *cache, const char *app_id,
                                   const char *capability);

/**
 * Visit every granted scope for app_id+capability from one pinned snapshot.
 * The callback must not mutate the cache; return non-zero to stop early.
 * Returns the callback's non-zero result, 0 when iteration completes, or
 * -EINVAL for bad arguments.
 */
typedef int (*app_grant_cache_scope_fn)(void *ctx, const char *scope);
int app_grant_cache_for_each_scope(const app_grant_cache_t *cache, const char *app_id,
                                   const char *capability, app_grant_cache_scope_fn visit,
                                   void *ctx);

/** Returns 1 and fills owner/name when the slot belongs to a registered app point. */
int app_grant_cache_point_slot(const app_grant_cache_t *cache, uint32_t slot, char *app_id,
                               size_t app_id_size, char *name, size_t name_size);

/**
 * Returns 1 and fills the point's contract version and retention policy when
 * the slot belongs to a registered app point.
 */
int app_grant_cache_point_meta(const app_grant_cache_t *cache, uint32_t slot,
                               uint16_t *contract_version, uint8_t *retention);

/** Returns 1 and fills slot when the app owns the named point. */
int app_grant_cache_find_point(const app_grant_cache_t *cache, const char *app_id,
                               const char *name, uint32_t *slot);

#endif /* APP_GRANT_CACHE_H */
