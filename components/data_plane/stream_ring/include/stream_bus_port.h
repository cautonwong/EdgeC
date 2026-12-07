#ifndef STREAM_BUS_PORT_H
#define STREAM_BUS_PORT_H

#include <stddef.h>
#include <stdint.h>

#include "edge_latest_value_port.h"
#include "edge_loop.h"
#include "pipe_msg.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The stream engine's outbound view of the data plane. Latest values go through
 * the injected point_store port; events and asynchronous results go through the
 * POD-only stream ring. The component does not know which concrete bus carries
 * either one.
 */
typedef struct {
    void *ctx;
    int (*publish)(void *ctx, const pipe_msg_t *msg);
    edge_latest_value_port_t latest_value;
    int (*read_ring)(void *ctx, uint64_t *seq, pipe_msg_t *out);
    uint64_t (*ring_seq)(void *ctx);
    int (*add_listener)(void *ctx, edge_async_t *handle);
    int (*remove_listener)(void *ctx, edge_async_t *handle);
} stream_bus_port_t;

static inline int stream_bus_publish(const stream_bus_port_t *bus, const pipe_msg_t *msg) {
    if (msg && (msg->type == PIPEMSG_TYPE_BATCH || msg->type == PIPEMSG_TYPE_REF)) {
        return -1; /* in-process payloads never cross the ring */
    }
    int rc = 0;
    /* Only scalar samples are latest values; events/metrics ride the ring. */
    if (bus && bus->latest_value.write && msg && msg->type == PIPEMSG_TYPE_SCALAR) {
        rc = bus->latest_value.write(bus->latest_value.ctx, msg);
    }
    if (bus && bus->publish) {
        int ring_rc = bus->publish(bus->ctx, msg);
        if (rc == 0) rc = ring_rc;
    } else if (!bus) {
        return -1;
    }
    return rc;
}

static inline int stream_bus_read_latest(const stream_bus_port_t *bus, uint32_t tag_id,
                                         pipe_msg_t *out) {
    if (!bus || !bus->latest_value.read) return -1;
    return bus->latest_value.read(bus->latest_value.ctx, tag_id, out);
}

static inline int stream_bus_read_ring(const stream_bus_port_t *bus, uint64_t *seq,
                                       pipe_msg_t *out) {
    return (bus && bus->read_ring) ? bus->read_ring(bus->ctx, seq, out) : -1;
}

static inline uint64_t stream_bus_ring_seq(const stream_bus_port_t *bus) {
    return (bus && bus->ring_seq) ? bus->ring_seq(bus->ctx) : 0;
}

static inline int stream_bus_add_listener(const stream_bus_port_t *bus, edge_async_t *handle) {
    return (bus && bus->add_listener) ? bus->add_listener(bus->ctx, handle) : -1;
}

static inline int stream_bus_remove_listener(const stream_bus_port_t *bus, edge_async_t *handle) {
    return (bus && bus->remove_listener) ? bus->remove_listener(bus->ctx, handle) : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* STREAM_BUS_PORT_H */
