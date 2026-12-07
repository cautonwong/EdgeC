#ifndef EDGE_GUARD_DPI_PRIV_H
#define EDGE_GUARD_DPI_PRIV_H

#include <pthread.h>
#include <stdint.h>

#include "edge_guard.h"

#define MAX_DPI_TRACKED_TAGS 1024

typedef struct {
    uint32_t tag_id;
    double last_value;
    uint64_t last_ts;
} dpi_state_t;

struct dpi_engine_ctx_s {
    dpi_state_t states[MAX_DPI_TRACKED_TAGS];
    pthread_mutex_t lock;
    edge_guard_meta_lookup_fn meta_lookup;
};
typedef struct dpi_engine_ctx_s dpi_engine_ctx_t;

extern edge_guard_dpi_storage_t g_default_dpi_storage;
extern dpi_engine_ctx_t *g_dpi;

#endif /* EDGE_GUARD_DPI_PRIV_H */
