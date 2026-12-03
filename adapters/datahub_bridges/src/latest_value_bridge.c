#include "latest_value_bridge.h"

static int _read(void *ctx, uint32_t tag_id, PipeMsg *out) {
    return datahub_read_shadow((datahub_t *)ctx, tag_id, out);
}

static int _read_device(void *ctx, uint32_t tag_id, uint32_t device_id, PipeMsg *out) {
    return datahub_read_shadow_device((datahub_t *)ctx, tag_id, device_id, out);
}

static int _write(void *ctx, const PipeMsg *msg) {
    return datahub_write_shadow((datahub_t *)ctx, msg);
}

static int _write_idx(void *ctx, int idx, const PipeMsg *msg) {
    return datahub_write_shadow_idx((datahub_t *)ctx, idx, msg);
}

edge_latest_value_port_t edge_latest_value_port(datahub_t *hub) {
    edge_latest_value_port_t port = {
        .ctx = hub,
        .read = _read,
        .read_device = _read_device,
        .write = _write,
        .write_idx = _write_idx,
    };
    return port;
}
