#ifndef TESTS_SUPPORT_NODE_CREATE_TEST_H
#define TESTS_SUPPORT_NODE_CREATE_TEST_H

/* Test-only placement-constructor wrappers.
 *
 * Product nodes no longer allocate their point_store backing inside
 * *_create_in (the caller-allocated guard forbids it). The product composition
 * roots pass the backing from main/app assembly; tests use these wrappers so
 * the call site stays one line. Ownership transfers to the node on success. */

#include <stdlib.h>

#include "point_store.h"

#if defined(__has_include)
#if __has_include("iems_node.h")
#include "iems_node.h"
#endif
#if __has_include("dcu_node.h")
#include "dcu_node.h"
#endif
#endif

#ifdef IEMS_NODE_H
static inline iems_node_t *iems_node_create_in_test(iems_node_storage_t *storage, uv_loop_t *loop,
                                                    iems_node_config_t *cfg) {
    if (!cfg->point_store) {
        cfg->point_store = calloc(1, sizeof(point_store_t));
        cfg->point_slots = aligned_alloc(64, (size_t)IEMS_DATAHUB_CAPACITY * sizeof(point_slot_t));
        if (!cfg->point_store || !cfg->point_slots) {
            free(cfg->point_slots);
            free(cfg->point_store);
            cfg->point_slots = NULL;
            cfg->point_store = NULL;
            return NULL;
        }
    }
    return iems_node_create_in(storage, loop, cfg);
}
#endif

#ifdef DCU_NODE_H
static inline dcu_node_t *dcu_node_create_in_test(void *storage, size_t storage_size,
                                                  uv_loop_t *loop, dcu_node_config_t *cfg) {
    if (!cfg->point_store) {
        cfg->point_store = calloc(1, sizeof(point_store_t));
        cfg->point_slots = aligned_alloc(64, (size_t)DCU_SHADOW_CAPACITY * sizeof(point_slot_t));
        if (!cfg->point_store || !cfg->point_slots) {
            free(cfg->point_slots);
            free(cfg->point_store);
            cfg->point_slots = NULL;
            cfg->point_store = NULL;
            return NULL;
        }
    }
    return dcu_node_create_in(storage, storage_size, loop, cfg);
}
#endif

#endif /* TESTS_SUPPORT_NODE_CREATE_TEST_H */
