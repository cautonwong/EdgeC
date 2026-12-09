#include "app_grant_cache.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Double-buffered snapshot: readers never take a lock. A writer fills the
 * inactive buffer, publishes it with active, then closes the seqlock. */
typedef struct {
    uint64_t generation;
    size_t grant_count;
    size_t point_count;
    app_grant_cache_grant_t grants[APP_GRANT_CACHE_MAX_GRANTS];
    app_grant_cache_point_t points[APP_GRANT_CACHE_MAX_POINTS];
} grant_snapshot_t;

struct app_grant_cache {
    atomic_uint seq;
    atomic_uint active;
    atomic_flag writer_lock;
    grant_snapshot_t snapshots[2];
};

size_t app_grant_cache_storage_size(void) {
    return sizeof(struct app_grant_cache);
}

static void writer_lock(app_grant_cache_t *cache) {
    while (atomic_flag_test_and_set_explicit(&cache->writer_lock, memory_order_acquire)) {
        /* Only the composition-root writer takes this lock; it is held for one
         * bounded snapshot copy, never across a reader check. */
    }
}

static void writer_unlock(app_grant_cache_t *cache) {
    atomic_flag_clear_explicit(&cache->writer_lock, memory_order_release);
}

app_grant_cache_t *app_grant_cache_init_in(void *storage, size_t storage_size) {
    if (!storage || storage_size < sizeof(struct app_grant_cache)) return NULL;
    app_grant_cache_t *cache = (app_grant_cache_t *)storage;
    memset(cache, 0, sizeof(*cache));
    atomic_flag_clear(&cache->writer_lock);
    return cache;
}

int app_grant_cache_set(app_grant_cache_t *cache, const app_grant_cache_grant_t *grants,
                        size_t grant_count, const app_grant_cache_point_t *points,
                        size_t point_count, uint64_t generation) {
    if (!cache) return -EINVAL;
    if ((grant_count > 0 && !grants) || (point_count > 0 && !points)) return -EINVAL;
    if (grant_count > APP_GRANT_CACHE_MAX_GRANTS || point_count > APP_GRANT_CACHE_MAX_POINTS) {
        /* Reject instead of truncating: the previous snapshot stays intact. */
        return -ENOSPC;
    }

    writer_lock(cache);
    unsigned seq = atomic_load_explicit(&cache->seq, memory_order_relaxed);
    atomic_store_explicit(&cache->seq, seq + 1u, memory_order_release);
    unsigned current = atomic_load_explicit(&cache->active, memory_order_relaxed);
    grant_snapshot_t *next = &cache->snapshots[current ^ 1u];
    next->grant_count = grant_count;
    next->point_count = point_count;
    next->generation = generation;
    if (grant_count > 0) memcpy(next->grants, grants, grant_count * sizeof(next->grants[0]));
    if (point_count > 0) memcpy(next->points, points, point_count * sizeof(next->points[0]));
    atomic_store_explicit(&cache->active, current ^ 1u, memory_order_release);
    atomic_store_explicit(&cache->seq, seq + 2u, memory_order_release);
    writer_unlock(cache);
    return 0;
}

/* Bounded seqlock read: copy the pointer to the active snapshot, then verify
 * no write happened while the caller used it. */
static const grant_snapshot_t *snapshot_acquire(const app_grant_cache_t *cache,
                                                unsigned *seq_out) {
    for (unsigned attempt = 0; attempt < 4; attempt++) {
        unsigned seq = atomic_load_explicit(&cache->seq, memory_order_acquire);
        if ((seq & 1u) != 0u) continue;
        unsigned active = atomic_load_explicit(&cache->active, memory_order_acquire) & 1u;
        *seq_out = seq;
        return &cache->snapshots[active];
    }
    return NULL;
}

static bool snapshot_still_valid(const app_grant_cache_t *cache, unsigned seq) {
    atomic_thread_fence(memory_order_acquire);
    return atomic_load_explicit(&cache->seq, memory_order_acquire) == seq;
}

uint64_t app_grant_cache_generation(const app_grant_cache_t *cache) {
    if (!cache) return 0;
    unsigned seq = 0;
    const grant_snapshot_t *snap = snapshot_acquire(cache, &seq);
    if (!snap) return 0;
    uint64_t generation = snap->generation;
    return snapshot_still_valid(cache, seq) ? generation : 0;
}

app_grant_cache_result_t app_grant_cache_check(const app_grant_cache_t *cache,
                                               const char *app_id, const char *capability,
                                               const char *scope, uint64_t request_generation) {
    if (!cache || !app_id || !capability || !scope) return APP_GRANT_CACHE_NOT_GRANTED;
    unsigned seq = 0;
    const grant_snapshot_t *snap = snapshot_acquire(cache, &seq);
    if (!snap) return APP_GRANT_CACHE_NOT_GRANTED;

    app_grant_cache_result_t result = APP_GRANT_CACHE_NOT_GRANTED;
    for (size_t i = 0; i < snap->grant_count; i++) {
        const app_grant_cache_grant_t *grant = &snap->grants[i];
        if (strcmp(grant->app_id, app_id) != 0 || strcmp(grant->capability, capability) != 0) {
            continue;
        }
        if (strcmp(grant->scope, scope) == 0) {
            result = APP_GRANT_CACHE_OK;
            break;
        }
        result = APP_GRANT_CACHE_DENIED_SCOPE;
    }
    /* A handle resolved at an older generation is stale: if its scope is no
     * longer granted it must report the revocation, not a plain scope miss. */
    if (result != APP_GRANT_CACHE_OK && request_generation != snap->generation) {
        result = APP_GRANT_CACHE_REVOKED;
    }
    return snapshot_still_valid(cache, seq) ? result : APP_GRANT_CACHE_NOT_GRANTED;
}

int app_grant_cache_point_slot(const app_grant_cache_t *cache, uint32_t slot, char *app_id,
                               size_t app_id_size, char *name, size_t name_size) {
    if (!cache) return 0;
    unsigned seq = 0;
    const grant_snapshot_t *snap = snapshot_acquire(cache, &seq);
    if (!snap) return 0;
    int found = 0;
    for (size_t i = 0; i < snap->point_count; i++) {
        if (snap->points[i].slot != slot) continue;
        if (app_id && app_id_size) {
            snprintf(app_id, app_id_size, "%s", snap->points[i].app_id);
        }
        if (name && name_size) {
            snprintf(name, name_size, "%s", snap->points[i].name);
        }
        found = 1;
        break;
    }
    return snapshot_still_valid(cache, seq) ? found : 0;
}

int app_grant_cache_find_point(const app_grant_cache_t *cache, const char *app_id,
                               const char *name, uint32_t *slot) {
    if (!cache || !app_id || !name || !slot) return 0;
    unsigned seq = 0;
    const grant_snapshot_t *snap = snapshot_acquire(cache, &seq);
    if (!snap) return 0;
    int found = 0;
    for (size_t i = 0; i < snap->point_count; i++) {
        if (strcmp(snap->points[i].app_id, app_id) != 0) continue;
        if (strcmp(snap->points[i].name, name) != 0) continue;
        *slot = snap->points[i].slot;
        found = 1;
        break;
    }
    return snapshot_still_valid(cache, seq) ? found : 0;
}
