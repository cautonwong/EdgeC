#include "app_grant_cache.h"

#include <errno.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Double-buffered snapshot: readers never take a lock. A reader pins the
 * active buffer with a per-buffer count; the writer refills only a buffer
 * whose count has drained, then publishes it by flipping active. */
typedef struct {
    uint64_t generation;
    size_t grant_count;
    size_t point_count;
    app_grant_cache_grant_t grants[APP_GRANT_CACHE_MAX_GRANTS];
    app_grant_cache_point_t points[APP_GRANT_CACHE_MAX_POINTS];
} grant_snapshot_t;

struct app_grant_cache {
    atomic_uint active;
    atomic_uint readers[2];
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
    atomic_init(&cache->active, 0u);
    atomic_init(&cache->readers[0], 0u);
    atomic_init(&cache->readers[1], 0u);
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
    unsigned current = atomic_load_explicit(&cache->active, memory_order_relaxed) & 1u;
    unsigned next_idx = current ^ 1u;
    /* Never refill a buffer a reader may still be reading. Once active flips
     * away from a buffer, its readers drain and the writer may reuse it. */
    while (atomic_load_explicit(&cache->readers[next_idx], memory_order_acquire) != 0u) {
        sched_yield();
    }
    grant_snapshot_t *next = &cache->snapshots[next_idx];
    next->grant_count = grant_count;
    next->point_count = point_count;
    next->generation = generation;
    if (grant_count > 0) memcpy(next->grants, grants, grant_count * sizeof(next->grants[0]));
    if (point_count > 0) memcpy(next->points, points, point_count * sizeof(next->points[0]));
    atomic_store_explicit(&cache->active, next_idx, memory_order_release);
    writer_unlock(cache);
    return 0;
}

/* Pin the active snapshot: count the reader, then re-check that the buffer is
 * still the active one. The writer only refills a buffer after its count hits
 * zero, so a pinned buffer cannot be mutated under the reader. */
static unsigned snapshot_acquire(const app_grant_cache_t *cache) {
    app_grant_cache_t *mutable_cache = (app_grant_cache_t *)cache;
    for (;;) {
        unsigned idx = atomic_load_explicit(&mutable_cache->active, memory_order_acquire) & 1u;
        atomic_fetch_add_explicit(&mutable_cache->readers[idx], 1u, memory_order_acq_rel);
        if ((atomic_load_explicit(&mutable_cache->active, memory_order_acquire) & 1u) == idx) {
            return idx;
        }
        atomic_fetch_sub_explicit(&mutable_cache->readers[idx], 1u, memory_order_release);
    }
}

static void snapshot_release(const app_grant_cache_t *cache, unsigned idx) {
    app_grant_cache_t *mutable_cache = (app_grant_cache_t *)cache;
    atomic_fetch_sub_explicit(&mutable_cache->readers[idx], 1u, memory_order_release);
}

uint64_t app_grant_cache_generation(const app_grant_cache_t *cache) {
    if (!cache) return 0;
    unsigned idx = snapshot_acquire(cache);
    uint64_t generation = cache->snapshots[idx].generation;
    snapshot_release(cache, idx);
    return generation;
}

app_grant_cache_result_t app_grant_cache_check(const app_grant_cache_t *cache,
                                               const char *app_id, const char *capability,
                                               const char *scope, uint64_t request_generation) {
    if (!cache || !app_id || !capability || !scope) return APP_GRANT_CACHE_NOT_GRANTED;
    unsigned idx = snapshot_acquire(cache);
    const grant_snapshot_t *snap = &cache->snapshots[idx];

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
    snapshot_release(cache, idx);
    return result;
}

int app_grant_cache_has_capability(const app_grant_cache_t *cache, const char *app_id,
                                   const char *capability) {
    if (!cache || !app_id || !capability) return 0;
    unsigned idx = snapshot_acquire(cache);
    const grant_snapshot_t *snap = &cache->snapshots[idx];
    int found = 0;
    for (size_t i = 0; i < snap->grant_count; i++) {
        const app_grant_cache_grant_t *grant = &snap->grants[i];
        if (strcmp(grant->app_id, app_id) == 0 && strcmp(grant->capability, capability) == 0) {
            found = 1;
            break;
        }
    }
    snapshot_release(cache, idx);
    return found;
}

int app_grant_cache_for_each_scope(const app_grant_cache_t *cache, const char *app_id,
                                   const char *capability, app_grant_cache_scope_fn visit,
                                   void *ctx) {
    if (!cache || !app_id || !capability || !visit) return -EINVAL;
    unsigned idx = snapshot_acquire(cache);
    const grant_snapshot_t *snap = &cache->snapshots[idx];
    int rc = 0;
    for (size_t i = 0; i < snap->grant_count; i++) {
        const app_grant_cache_grant_t *grant = &snap->grants[i];
        if (strcmp(grant->app_id, app_id) != 0 || strcmp(grant->capability, capability) != 0) {
            continue;
        }
        rc = visit(ctx, grant->scope);
        if (rc != 0) break;
    }
    snapshot_release(cache, idx);
    return rc;
}

int app_grant_cache_point_slot(const app_grant_cache_t *cache, uint32_t slot, char *app_id,
                               size_t app_id_size, char *name, size_t name_size) {
    if (!cache) return 0;
    unsigned idx = snapshot_acquire(cache);
    const grant_snapshot_t *snap = &cache->snapshots[idx];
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
    snapshot_release(cache, idx);
    return found;
}

int app_grant_cache_point_meta(const app_grant_cache_t *cache, uint32_t slot,
                               uint16_t *contract_version, uint8_t *retention) {
    if (!cache) return 0;
    unsigned idx = snapshot_acquire(cache);
    const grant_snapshot_t *snap = &cache->snapshots[idx];
    int found = 0;
    for (size_t i = 0; i < snap->point_count; i++) {
        if (snap->points[i].slot != slot) continue;
        if (contract_version) *contract_version = snap->points[i].contract_version;
        if (retention) *retention = snap->points[i].retention;
        found = 1;
        break;
    }
    snapshot_release(cache, idx);
    return found;
}

int app_grant_cache_find_point(const app_grant_cache_t *cache, const char *app_id,
                               const char *name, uint32_t *slot) {
    if (!cache || !app_id || !name || !slot) return 0;
    unsigned idx = snapshot_acquire(cache);
    const grant_snapshot_t *snap = &cache->snapshots[idx];
    int found = 0;
    for (size_t i = 0; i < snap->point_count; i++) {
        if (strcmp(snap->points[i].app_id, app_id) != 0) continue;
        if (strcmp(snap->points[i].name, name) != 0) continue;
        *slot = snap->points[i].slot;
        found = 1;
        break;
    }
    snapshot_release(cache, idx);
    return found;
}
