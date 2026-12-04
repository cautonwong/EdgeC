#ifndef EDGE_API_PRIV_H
#define EDGE_API_PRIV_H

#include <stdint.h>

#include "bus_orchestrator.h"

#define EDGE_API_META_MAX 8

typedef struct {
    char protocol[16];
    const void *meta;
    uint32_t count;
} edge_api_meta_entry_t;

/* Composition-root-owned process state (targets/common/process_state.c). */
extern bus_orchestrator_t *g_orch;
extern edge_api_meta_entry_t g_meta[EDGE_API_META_MAX];
extern uint32_t g_meta_count;
extern uint64_t g_edge_api_last_no_orch;
extern uint64_t g_edge_api_last_no_req;
extern uint64_t g_edge_api_last_submit_err;

#endif /* EDGE_API_PRIV_H */
