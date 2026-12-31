/**
 * @file edge_event_ring.h
 * @brief Bounded monotonic-sequence SOE ring with caller-owned persistence.
 *
 * Push rejects replayed or out-of-order sequences. When the ring is full the
 * oldest record is dropped and overflow_count increments, so a drop is always
 * observable (never silent). The optional store port is called once per
 * accepted record before the in-memory ring commits; a non-zero store result
 * is propagated to the caller, counted in store_error_count, and leaves the
 * ring unchanged so the caller can retry the same sequence.
 */
#ifndef EDGE_EVENT_RING_H
#define EDGE_EVENT_RING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_EVENT_RING_MAX 256u

typedef struct {
    uint64_t seq;
    uint64_t hw_ts_ns;
    uint32_t point_id;
    uint8_t new_val;
    uint8_t quality;
    uint16_t flags;
} edge_soe_event_t;

/** Consumer-owned persistence port; one call per accepted record. */
typedef struct {
    int (*store)(void *ctx, const edge_soe_event_t *event);
    void *ctx;
} event_store_port_t;

typedef struct {
    uint32_t capacity; /**< 1..EDGE_EVENT_RING_MAX */
    event_store_port_t store;
} edge_event_ring_config_t;

typedef struct edge_event_ring_s edge_event_ring_t;

size_t edge_event_ring_storage_size(void);
edge_event_ring_t *edge_event_ring_init_in(void *storage, size_t storage_size,
                                           const edge_event_ring_config_t *cfg);

/** @brief Push one record; -1 for non-monotonic seq or bad args. */
int edge_event_ring_push(edge_event_ring_t *ring, const edge_soe_event_t *event);

/** @brief Pop the oldest record; 0 on success, 1 when empty. */
int edge_event_ring_pop(edge_event_ring_t *ring, edge_soe_event_t *out);

/** @brief Records dropped because the ring was full. */
uint64_t edge_event_ring_overflow_count(const edge_event_ring_t *ring);

/** @brief Store-port failures (pushes rejected without mutating the ring). */
uint64_t edge_event_ring_store_error_count(const edge_event_ring_t *ring);

/** @brief Records currently queued. */
uint32_t edge_event_ring_size(const edge_event_ring_t *ring);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_EVENT_RING_H */
