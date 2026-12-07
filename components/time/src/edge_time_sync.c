#include "edge_time_sync.h"

#include <string.h>

struct edge_time_sync_s {
    edge_time_sync_config_t cfg;
    edge_time_source_t source;
    uint64_t last_valid_ms;
    bool has_valid;
};

size_t edge_time_sync_storage_size(void) {
    return sizeof(edge_time_sync_t);
}

edge_time_sync_t *edge_time_sync_init_in(void *storage, size_t storage_size,
                                         const edge_time_sync_config_t *cfg) {
    if (!storage || storage_size < sizeof(edge_time_sync_t) || !cfg) return NULL;
    edge_time_sync_t *ts = (edge_time_sync_t *)storage;
    memset(ts, 0, sizeof(*ts));
    ts->cfg = *cfg;
    ts->source = EDGE_TIME_SRC_NONE;
    return ts;
}

int edge_time_sync_report(edge_time_sync_t *ts, edge_time_source_t source, bool valid,
                          uint64_t now_ms) {
    if (!ts || source > EDGE_TIME_SRC_PTP) return -1;
    if (!valid) {
        ts->has_valid = false;
        ts->source = EDGE_TIME_SRC_NONE;
        return 0;
    }
    if (ts->has_valid && (int)source < (int)ts->source) {
        return 0; /* lower-priority source never overrides a fresher higher one */
    }
    ts->source = source;
    ts->last_valid_ms = now_ms;
    ts->has_valid = true;
    return 0;
}

uint32_t edge_time_sync_quality(edge_time_sync_t *ts, uint64_t now_ms) {
    if (!ts || !ts->has_valid) return TIME_Q_INVALID;
    if (ts->cfg.holdover_ms == 0u) return TIME_Q_SYNCED;
    if (now_ms - ts->last_valid_ms <= ts->cfg.holdover_ms) return TIME_Q_SYNCED;
    return TIME_Q_HOLDOVER;
}

edge_time_source_t edge_time_sync_source(const edge_time_sync_t *ts) {
    return ts ? ts->source : EDGE_TIME_SRC_NONE;
}
