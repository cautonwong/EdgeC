#include "app_grant_cache.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

struct app_grant_cache {
    atomic_flag lock;
    uint64_t generation;
    size_t grant_count;
    size_t point_count;
    app_grant_cache_grant_t grants[APP_GRANT_CACHE_MAX_GRANTS];
    app_grant_cache_point_t points[APP_GRANT_CACHE_MAX_POINTS];
};

size_t app_grant_cache_storage_size(void) {
    return sizeof(struct app_grant_cache);
}

static void cache_lock(app_grant_cache_t *cache) {
    while (atomic_flag_test_and_set_explicit(&cache->lock, memory_order_acquire)) {
        /* Snapshot writes are rare and bounded; spinning beats a syscall. */
    }
}

static void cache_unlock(app_grant_cache_t *cache) {
    atomic_flag_clear_explicit(&cache->lock, memory_order_release);
}

app_grant_cache_t *app_grant_cache_init_in(void *storage, size_t storage_size) {
    if (!storage || storage_size < sizeof(struct app_grant_cache)) return NULL;
    app_grant_cache_t *cache = (app_grant_cache_t *)storage;
    memset(cache, 0, sizeof(*cache));
    atomic_flag_clear(&cache->lock);
    return cache;
}

void app_grant_cache_set(app_grant_cache_t *cache, const app_grant_cache_grant_t *grants,
                         size_t grant_count, const app_grant_cache_point_t *points,
                         size_t point_count, uint64_t generation) {
    if (!cache) return;
    cache_lock(cache);
    cache->grant_count = grant_count < APP_GRANT_CACHE_MAX_GRANTS ? grant_count
                                                                  : APP_GRANT_CACHE_MAX_GRANTS;
    cache->point_count = point_count < APP_GRANT_CACHE_MAX_POINTS ? point_count
                                                                  : APP_GRANT_CACHE_MAX_POINTS;
    if (cache->grant_count > 0) {
        memcpy(cache->grants, grants, cache->grant_count * sizeof(cache->grants[0]));
    }
    if (cache->point_count > 0) {
        memcpy(cache->points, points, cache->point_count * sizeof(cache->points[0]));
    }
    cache->generation = generation;
    cache_unlock(cache);
}

uint64_t app_grant_cache_generation(const app_grant_cache_t *cache) {
    if (!cache) return 0;
    app_grant_cache_t *mutable_cache = (app_grant_cache_t *)cache;
    cache_lock(mutable_cache);
    uint64_t generation = mutable_cache->generation;
    cache_unlock(mutable_cache);
    return generation;
}

app_grant_cache_result_t app_grant_cache_check(const app_grant_cache_t *cache,
                                               const char *app_id, const char *capability,
                                               const char *scope, uint64_t request_generation) {
    if (!cache || !app_id || !capability || !scope) return APP_GRANT_CACHE_NOT_GRANTED;
    app_grant_cache_t *mutable_cache = (app_grant_cache_t *)cache;
    cache_lock(mutable_cache);
    int capability_present = 0;
    app_grant_cache_result_t result = APP_GRANT_CACHE_NOT_GRANTED;
    for (size_t i = 0; i < mutable_cache->grant_count; i++) {
        const app_grant_cache_grant_t *grant = &mutable_cache->grants[i];
        if (strcmp(grant->app_id, app_id) != 0 || strcmp(grant->capability, capability) != 0) {
            continue;
        }
        capability_present = 1;
        if (strcmp(grant->scope, scope) == 0) {
            result = APP_GRANT_CACHE_OK;
            break;
        }
        result = APP_GRANT_CACHE_DENIED_SCOPE;
    }
    /* A handle resolved at an older generation is stale: if its scope is no
     * longer granted it must report the revocation, not a plain scope miss. */
    if (result != APP_GRANT_CACHE_OK && request_generation != mutable_cache->generation) {
        result = APP_GRANT_CACHE_REVOKED;
    }
    cache_unlock(mutable_cache);
    return result;
}

int app_grant_cache_point_slot(const app_grant_cache_t *cache, uint32_t slot, char *app_id,
                               size_t app_id_size, char *name, size_t name_size) {
    if (!cache) return 0;
    app_grant_cache_t *mutable_cache = (app_grant_cache_t *)cache;
    int found = 0;
    cache_lock(mutable_cache);
    for (size_t i = 0; i < mutable_cache->point_count; i++) {
        if (mutable_cache->points[i].slot != slot) continue;
        if (app_id && app_id_size) {
            snprintf(app_id, app_id_size, "%s", mutable_cache->points[i].app_id);
        }
        if (name && name_size) {
            snprintf(name, name_size, "%s", mutable_cache->points[i].name);
        }
        found = 1;
        break;
    }
    cache_unlock(mutable_cache);
    return found;
}

int app_grant_cache_find_point(const app_grant_cache_t *cache, const char *app_id,
                               const char *name, uint32_t *slot) {
    if (!cache || !app_id || !name || !slot) return 0;
    app_grant_cache_t *mutable_cache = (app_grant_cache_t *)cache;
    int found = 0;
    cache_lock(mutable_cache);
    for (size_t i = 0; i < mutable_cache->point_count; i++) {
        if (strcmp(mutable_cache->points[i].app_id, app_id) == 0 &&
            strcmp(mutable_cache->points[i].name, name) == 0) {
            *slot = mutable_cache->points[i].slot;
            found = 1;
            break;
        }
    }
    cache_unlock(mutable_cache);
    return found;
}
