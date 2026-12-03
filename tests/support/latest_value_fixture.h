#ifndef TESTS_SUPPORT_LATEST_VALUE_FIXTURE_H
#define TESTS_SUPPORT_LATEST_VALUE_FIXTURE_H

/* Test-only point_store fixture: gives a test the same latest-value port the
 * products inject, without the DataHub shadow that W1-02c deleted. Tests that
 * need a tag -> handle mapping provide one (the product's map_fn is the usual
 * choice); an unmapped tag returns -ENOENT and is never guessed. */

#include <stdlib.h>
#include <string.h>

#include "latest_value_bridge.h"
#include "point_store.h"

typedef struct {
    point_store_t *store;
    point_slot_t *slots;
    latest_value_store_ctx_t ctx;
    edge_latest_value_port_t port;
    uint32_t product_cap;
    uint32_t app_cap;
} latest_value_fixture_t;

static inline int latest_value_fixture_init(latest_value_fixture_t *f, uint32_t product_cap,
                                            uint32_t app_cap, latest_value_map_fn map,
                                            void *map_ctx) {
    if (!f) return -1;
    memset(f, 0, sizeof(*f));
    f->store = calloc(1, sizeof(point_store_t));
    /* point_slot_t is 64-byte aligned; calloc only guarantees malloc alignment. */
    f->slots = aligned_alloc(64, ((size_t)product_cap + app_cap) * sizeof(point_slot_t));
    if (!f->store || !f->slots) {
        free(f->slots);
        free(f->store);
        f->slots = NULL;
        f->store = NULL;
        return -1;
    }
    if (point_store_init(f->store, f->slots, product_cap, app_cap, NULL, NULL) != 0) {
        free(f->slots);
        free(f->store);
        f->slots = NULL;
        f->store = NULL;
        return -1;
    }
    f->product_cap = product_cap;
    f->app_cap = app_cap;
    f->ctx = (latest_value_store_ctx_t){
        .store = f->store,
        .map = map,
        .map_ctx = map_ctx,
        .product_cap = product_cap,
        .app_cap = app_cap,
    };
    f->port = edge_latest_value_port_from_store(&f->ctx);
    return 0;
}

static inline void latest_value_fixture_destroy(latest_value_fixture_t *f) {
    if (!f) return;
    free(f->slots);
    free(f->store);
    f->slots = NULL;
    f->store = NULL;
}

static inline int latest_value_fixture_write(latest_value_fixture_t *f, const pipe_msg_t *msg) {
    return f && f->port.write ? f->port.write(f->port.ctx, msg) : -1;
}

static inline int latest_value_fixture_read(latest_value_fixture_t *f, uint32_t tag_id,
                                            pipe_msg_t *out) {
    return f && f->port.read ? f->port.read(f->port.ctx, tag_id, out) : -1;
}

static inline int latest_value_fixture_read_device(latest_value_fixture_t *f, uint32_t tag_id,
                                                   uint32_t device_id, pipe_msg_t *out) {
    return f && f->port.read_device ? f->port.read_device(f->port.ctx, tag_id, device_id, out)
                                    : -1;
}

static inline int latest_value_fixture_write_idx(latest_value_fixture_t *f, int idx,
                                                 const pipe_msg_t *msg) {
    return f && f->port.write_idx ? f->port.write_idx(f->port.ctx, idx, msg) : -1;
}

static inline int latest_value_fixture_read_idx(latest_value_fixture_t *f, uint32_t idx,
                                                pipe_msg_t *out) {
    return f && f->port.read_idx ? f->port.read_idx(f->port.ctx, idx, out) : -1;
}

/* Mode-0 identity mapping for tests whose old shadow used idx == tag. */
static inline int latest_value_identity_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    latest_value_fixture_t *f = (latest_value_fixture_t *)ctx;
    if (!f || device_id != 0 || tag_id >= f->product_cap) return -1;
    return (int)tag_id;
}

#endif /* TESTS_SUPPORT_LATEST_VALUE_FIXTURE_H */
