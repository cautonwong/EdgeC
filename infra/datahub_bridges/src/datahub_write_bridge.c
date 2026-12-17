/*
 * DataHub bus adapters: event/ring transport plus the injected latest-value
 * point_store port. Stateless by construction: the hub or port pointer is ctx.
 */

#include "adc_datahub_adapter.h"
#include "bus_datahub_adapter.h"
#include "datahub_write_adapter.h"
#include "js_arbiter_service_adapter.h"
#include "stream_bus_datahub_adapter.h"

#include <uv.h>

#include "datahub.h"
#include "edge_service.h"

static int _adc_publish(void *ctx, const pipe_msg_t *msg) {
    return datahub_publish((datahub_t *)ctx, msg);
}

static int _adc_register_ref(void *ctx, uint32_t tag_id, int fd, size_t len) {
    return datahub_register_ref((datahub_t *)ctx, tag_id, fd, len);
}

adc_bus_port_t adc_datahub_port(datahub_t *hub) {
    adc_bus_port_t port = {.ctx = hub, .publish = _adc_publish, .register_ref = _adc_register_ref};
    return port;
}

static int _write_port_write_shadow(void *ctx, const PipeMsg *msg) {
    const edge_latest_value_port_t *latest_value = (const edge_latest_value_port_t *)ctx;
    if (!latest_value || !latest_value->write) return -1;
    return latest_value->write(latest_value->ctx, msg);
}

edge_datahub_write_port_t edge_datahub_write_port(const edge_latest_value_port_t *latest_value) {
    edge_datahub_write_port_t port = {
        .ctx = (void *)latest_value,
        .write_shadow = _write_port_write_shadow,
    };
    return port;
}

static edge_loop_t *_bus_get_loop(void *ctx) {
    return (edge_loop_t *)datahub_get_loop((datahub_t *)ctx);
}

static int _bus_publish(void *ctx, const PipeMsg *msg) {
    return datahub_publish((datahub_t *)ctx, msg);
}

edge_bus_datahub_port_t edge_bus_datahub_port(datahub_t *hub) {
    edge_bus_datahub_port_t port = {
        .ctx = hub,
        .get_loop = _bus_get_loop,
        .publish = _bus_publish,
    };
    return port;
}

bus_orchestrator_t *bus_orchestrator_create_hub(bus_orchestrator_storage_t *storage, datahub_t *hub,
                                                arbiter_t *arb,
                                                const edge_driver_session_port_t *driver_port,
                                                int max_buses, uint32_t pool_size, uint32_t buf_size) {
    edge_bus_datahub_port_t port = edge_bus_datahub_port(hub);
    return bus_orchestrator_create_in(storage, &port, arb, driver_port, max_buses, pool_size, buf_size);
}

bus_orchestrator_t *bus_orchestrator_create_hub_default(bus_orchestrator_storage_t *storage,
                                                        datahub_t *hub, arbiter_t *arb,
                                                        const edge_driver_session_port_t *driver_port,
                                                        int max_buses, uint32_t pool_size,
                                                        uint32_t buf_size) {
    edge_bus_datahub_port_t port = edge_bus_datahub_port(hub);
    return bus_orchestrator_create_in(storage, &port, arb, driver_port, max_buses, pool_size,
                                      buf_size);
}

static int _stream_publish(void *ctx, const pipe_msg_t *msg) {
    return datahub_publish((datahub_t *)ctx, msg);
}

static int _stream_read_ring(void *ctx, uint64_t *seq, pipe_msg_t *out) {
    return datahub_read_ring((datahub_t *)ctx, seq, out);
}

static uint64_t _stream_ring_seq(void *ctx) {
    return datahub_get_ring_seq((datahub_t *)ctx);
}

/* Decision A3: the opaque edge_async_t is a uv_async_t here, in private code. */
static void _stream_wakeup(void *ctx) {
    uv_async_send((uv_async_t *)ctx);
}

static int _stream_add_listener(void *ctx, edge_async_t *handle) {
    return datahub_add_listener((datahub_t *)ctx, _stream_wakeup, handle);
}

static int _stream_remove_listener(void *ctx, edge_async_t *handle) {
    return datahub_remove_listener((datahub_t *)ctx, _stream_wakeup, handle);
}

static stream_bus_port_t _stream_bus_port(datahub_t *hub,
                                          const edge_latest_value_port_t *latest_value) {
    stream_bus_port_t port = {
        .ctx = hub,
        .publish = _stream_publish,
        .read_ring = _stream_read_ring,
        .ring_seq = _stream_ring_seq,
        .add_listener = _stream_add_listener,
        .remove_listener = _stream_remove_listener,
    };
    if (latest_value) port.latest_value = *latest_value;
    return port;
}

stream_bus_port_t stream_bus_datahub_port(datahub_t *hub) {
    return _stream_bus_port(hub, NULL);
}

stream_bus_port_t stream_bus_datahub_port_ex(datahub_t *hub,
                                             const edge_latest_value_port_t *latest_value) {
    return _stream_bus_port(hub, latest_value);
}

stream_engine_t *stream_engine_create_datahub(stream_engine_storage_t *storage, datahub_t *hub,
                                              uv_loop_t *loop, void *orch,
                                              const edge_stage_factory_entry_t *registry) {
    stream_bus_port_t bus = _stream_bus_port(hub, NULL);
    return stream_engine_create_in(storage, &bus, (edge_loop_t *)loop, orch, registry);
}

stream_engine_t *stream_engine_create_datahub_ex(stream_engine_storage_t *storage,
                                                 datahub_t *hub,
                                                 const edge_latest_value_port_t *latest_value,
                                                 uv_loop_t *loop, void *orch,
                                                 const edge_stage_factory_entry_t *registry) {
    stream_bus_port_t bus = _stream_bus_port(hub, latest_value);
    return stream_engine_create_in(storage, &bus, (edge_loop_t *)loop, orch, registry);
}

stream_engine_t *stream_engine_create_in_datahub(stream_engine_storage_t *storage, datahub_t *hub,
                                                 uv_loop_t *loop, void *orch,
                                                 const edge_stage_factory_entry_t *registry) {
    stream_bus_port_t bus = _stream_bus_port(hub, NULL);
    return stream_engine_create_in(storage, &bus, (edge_loop_t *)loop, orch, registry);
}

static int _js_get_statuses(void *ctx, arbiter_bus_status_t *out, int max_count) {
    arbiter_t *arb = service_get_arbiter((service_t *)ctx);
    return arb ? arbiter_get_statuses(arb, out, max_count) : 0;
}

static int _js_submit(void *ctx, int bus_id, cmd_msg_t *cmd) {
    arbiter_t *arb = service_get_arbiter((service_t *)ctx);
    return arb ? arbiter_submit_cmd(arb, bus_id, cmd) : -1;
}

js_arbiter_port_t js_arbiter_port_from_service(service_t *svc) {
    js_arbiter_port_t port = {
        .ctx = svc,
        .get_statuses = _js_get_statuses,
        .submit = _js_submit,
    };
    return port;
}
