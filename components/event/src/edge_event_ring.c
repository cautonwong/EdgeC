#include "edge_event_ring.h"

#include <string.h>

struct edge_event_ring_s {
    edge_event_ring_config_t cfg;
    edge_soe_event_t records[EDGE_EVENT_RING_MAX];
    uint32_t head; /* next pop */
    uint32_t count;
    uint64_t overflow_count;
    uint64_t last_seq;
    bool has_seq;
};

size_t edge_event_ring_storage_size(void) {
    return sizeof(edge_event_ring_t);
}

edge_event_ring_t *edge_event_ring_init_in(void *storage, size_t storage_size,
                                           const edge_event_ring_config_t *cfg) {
    if (!storage || storage_size < sizeof(edge_event_ring_t) || !cfg) return NULL;
    if (cfg->capacity == 0u || cfg->capacity > EDGE_EVENT_RING_MAX) return NULL;
    edge_event_ring_t *ring = (edge_event_ring_t *)storage;
    memset(ring, 0, sizeof(*ring));
    ring->cfg = *cfg;
    return ring;
}

int edge_event_ring_push(edge_event_ring_t *ring, const edge_soe_event_t *event) {
    if (!ring || !event) return -1;
    if (ring->has_seq && event->seq <= ring->last_seq) return -1;
    if (ring->count == ring->cfg.capacity) {
        ring->head = (ring->head + 1u) % ring->cfg.capacity;
        ring->count--;
        ring->overflow_count++;
    }
    uint32_t tail = (ring->head + ring->count) % ring->cfg.capacity;
    ring->records[tail] = *event;
    ring->count++;
    ring->last_seq = event->seq;
    ring->has_seq = true;
    if (ring->cfg.store.store) {
        (void)ring->cfg.store.store(ring->cfg.store.ctx, event);
    }
    return 0;
}

int edge_event_ring_pop(edge_event_ring_t *ring, edge_soe_event_t *out) {
    if (!ring || !out) return -1;
    if (ring->count == 0u) return 1;
    *out = ring->records[ring->head];
    ring->head = (ring->head + 1u) % ring->cfg.capacity;
    ring->count--;
    return 0;
}

uint64_t edge_event_ring_overflow_count(const edge_event_ring_t *ring) {
    return ring ? ring->overflow_count : 0u;
}

uint32_t edge_event_ring_size(const edge_event_ring_t *ring) {
    return ring ? ring->count : 0u;
}
