/*
 * DataHub subscribe-side port adapters: new-data notifications and ring reads.
 * The (fn, user) pair rides in caller-owned state because datahub_subscribe
 * carries a single user_data; no file-scope mutable state is needed.
 */

#include "north_source_datahub_adapter.h"
#include "protocol_bridge_datahub_adapter.h"

#include <uv.h>

#include "datahub.h"

static int _north_read_next(void *ctx, uint64_t *seq, pipe_msg_t *out) {
    north_source_datahub_ctx_t *src = (north_source_datahub_ctx_t *)ctx;
    return datahub_read_ring(src->hub, seq, out);
}

static void _north_on_data(datahub_t *hub, void *user_data) {
    (void)hub;
    north_source_datahub_ctx_t *src = (north_source_datahub_ctx_t *)user_data;
    if (src->on_data) src->on_data(src->user);
}

static int _north_subscribe_notify(void *ctx, void (*on_data)(void *user), void *user) {
    north_source_datahub_ctx_t *src = (north_source_datahub_ctx_t *)ctx;
    if (!src || !src->hub || !on_data) return -1;
    src->on_data = on_data;
    src->user = user;
    datahub_subscribe(src->hub, _north_on_data, src);
    return 0;
}

nb_source_ops_t northbound_source_from_datahub(north_source_datahub_ctx_t *ctx, datahub_t *hub) {
    if (ctx) ctx->hub = hub;
    nb_source_ops_t src = {
        .ctx = ctx,
        .read_next = _north_read_next,
        .subscribe_notify = _north_subscribe_notify,
    };
    return src;
}

static int _proto_read_ring(void *ctx, uint64_t *seq, pipe_msg_t *out) {
    return datahub_read_ring((datahub_t *)ctx, seq, out);
}

/* Decision A3: the opaque edge_async_t is a uv_async_t here, in private code. */
static void _proto_wakeup(void *ctx) {
    uv_async_send((uv_async_t *)ctx);
}

static int _proto_add_listener(void *ctx, edge_async_t *handle) {
    return datahub_add_listener((datahub_t *)ctx, _proto_wakeup, handle);
}

static int _proto_remove_listener(void *ctx, edge_async_t *handle) {
    return datahub_remove_listener((datahub_t *)ctx, _proto_wakeup, handle);
}

protocol_bridge_bus_port_t protocol_bridge_datahub_port(datahub_t *hub) {
    protocol_bridge_bus_port_t port = {
        .ctx = hub,
        .read_ring = _proto_read_ring,
        .add_listener = _proto_add_listener,
        .remove_listener = _proto_remove_listener,
    };
    return port;
}
