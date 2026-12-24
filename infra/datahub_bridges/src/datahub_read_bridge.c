/*
 * Latest-value and MCP ports over the process-private point_store.
 * Stateless by construction: the caller-owned context is the port ctx.
 */

#include "latest_value_bridge.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "pipe_msg.h"

static uint64_t _now_monotonic_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* PipeMsg: 0 good, 1 bad, 2 uncertain. point_store: 0 good, 1 uncertain, 2 bad. */
static uint8_t _quality_msg_to_slot(uint8_t quality) {
    if (quality == 0) return (uint8_t)EDGE_QUAL_GOOD;
    if (quality == 1) return (uint8_t)EDGE_QUAL_BAD;
    if (quality == 2) return (uint8_t)EDGE_QUAL_UNCERTAIN;
    return (uint8_t)EDGE_QUAL_UNCERTAIN;
}

static uint8_t _quality_slot_to_msg(uint8_t quality) {
    if (quality == (uint8_t)EDGE_QUAL_GOOD) return 0;
    if (quality == (uint8_t)EDGE_QUAL_BAD) return 1;
    return 2;
}

int latest_value_msg_to_slot(uint32_t handle, const PipeMsg *msg, point_slot_t *out) {
    if (!msg || !out) return -EINVAL;
    /* The latest-value store holds one scalar sample per handle. Any other
     * payload has no slot representation and must not be coerced into one. */
    if (msg->type != PIPEMSG_TYPE_SCALAR) return -EINVAL;
    memset(out, 0, sizeof(*out));
    out->handle = handle;
    out->source_ts_ns = msg->ts;
    out->server_ts_ns = _now_monotonic_ns();
    out->value_type = (uint8_t)EDGE_VAL_F64;
    out->quality = _quality_msg_to_slot(msg->quality);
    out->flags = EDGE_POINT_FLAG_VALID;
    out->val.f64 = msg->payload.val.f;
    return 0;
}

void latest_value_slot_to_msg(uint32_t tag_id, const point_slot_t *slot, PipeMsg *out) {
    if (!slot || !out) return;
    memset(out, 0, sizeof(*out));
    out->tag_id = tag_id;
    out->ts = slot->source_ts_ns;
    out->type = PIPEMSG_TYPE_SCALAR;
    out->quality = _quality_slot_to_msg(slot->quality);
    switch (slot->value_type) {
        case EDGE_VAL_I64: out->payload.val.f = (double)slot->val.i64; break;
        case EDGE_VAL_U64: out->payload.val.f = (double)slot->val.u64; break;
        case EDGE_VAL_BOOL: out->payload.val.f = slot->val.u64 != 0 ? 1.0 : 0.0; break;
        default: out->payload.val.f = slot->val.f64; break;
    }
}

static int _is_app_handle(const latest_value_store_ctx_t *ctx, uint32_t tag_id) {
    return tag_id >= ctx->product_cap && tag_id < ctx->product_cap + ctx->app_cap;
}

static int _resolve(const latest_value_store_ctx_t *ctx, uint32_t tag_id, uint32_t device_id,
                    uint32_t *handle) {
    if (_is_app_handle(ctx, tag_id)) {
        /* The resolver already returned app_base + slot; that is the handle. */
        *handle = tag_id;
        return 0;
    }
    int mapped = ctx->map ? ctx->map(ctx->map_ctx, tag_id, device_id) : -1;
    /* The product map owns only the product region; an app slot is addressed by
     * its resolved handle, never by a map result. */
    if (mapped < 0 || (uint32_t)mapped >= ctx->product_cap) return -ENOENT;
    *handle = (uint32_t)mapped;
    return 0;
}

static int _latest_read(void *vctx, uint32_t tag_id, PipeMsg *out) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !ctx->store || !out) return -EINVAL;
    uint32_t handle = 0;
    int rc = _resolve(ctx, tag_id, 0, &handle);
    if (rc != 0) return rc;
    point_slot_t slot;
    bool stale = false;
    rc = point_store_read(ctx->store, handle, &slot, &stale);
    if (rc != 0) return rc;
    latest_value_slot_to_msg(tag_id, &slot, out);
    if (stale) out->quality = 2; /* uncertainty, not a fabricated good sample */
    return 0;
}

static int _latest_read_device(void *vctx, uint32_t tag_id, uint32_t device_id, PipeMsg *out) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !ctx->store || !out) return -EINVAL;
    if (_is_app_handle(ctx, tag_id)) return -ENOENT; /* app points have no device dim */
    uint32_t handle = 0;
    int rc = _resolve(ctx, tag_id, device_id, &handle);
    if (rc != 0) return rc;
    point_slot_t slot;
    bool stale = false;
    rc = point_store_read(ctx->store, handle, &slot, &stale);
    if (rc != 0) return rc;
    latest_value_slot_to_msg(tag_id, &slot, out);
    out->device_id = device_id;
    if (stale) out->quality = 2;
    return 0;
}

static int _latest_read_idx(void *vctx, uint32_t idx, PipeMsg *out) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !ctx->store || !out) return -EINVAL;
    point_slot_t slot;
    bool stale = false;
    int rc = point_store_read(ctx->store, idx, &slot, &stale);
    if (rc != 0) return rc;
    latest_value_slot_to_msg(slot.handle, &slot, out);
    if (stale) out->quality = 2;
    return 0;
}

static int _latest_write(void *vctx, const PipeMsg *msg) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !ctx->store || !msg) return -EINVAL;
    uint32_t handle = 0;
    int rc = _resolve(ctx, msg->tag_id, msg->device_id, &handle);
    if (rc != 0) return rc;
    point_slot_t slot;
    rc = latest_value_msg_to_slot(handle, msg, &slot);
    if (rc != 0) return rc;
    return point_store_write(ctx->store, handle, &slot);
}

static int _latest_write_idx(void *vctx, int idx, const PipeMsg *msg) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !ctx->store || !msg || idx < 0) return -EINVAL;
    if ((uint32_t)idx >= ctx->store->total_cap) return -ERANGE;
    point_slot_t slot;
    int rc = latest_value_msg_to_slot((uint32_t)idx, msg, &slot);
    if (rc != 0) return rc;
    return point_store_write(ctx->store, (uint32_t)idx, &slot);
}

edge_latest_value_port_t edge_latest_value_port_from_store(latest_value_store_ctx_t *ctx) {
    edge_latest_value_port_t port = {
        .ctx = ctx,
        .read = _latest_read,
        .read_device = _latest_read_device,
        .read_idx = _latest_read_idx,
        .write = _latest_write,
        .write_idx = _latest_write_idx,
    };
    return port;
}

static int _mcp_read_tag(void *vctx, uint32_t tag_id, edge_mcp_tag_value_t *out) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !out) return -EINVAL;
    PipeMsg msg;
    int rc = _latest_read(ctx, tag_id, &msg);
    if (rc != 0) return rc;
    out->tag_id = msg.tag_id;
    out->value = msg.payload.val.f;
    out->quality = msg.quality;
    out->type = msg.type;
    out->timestamp_ms = msg.ts / 1000000ULL;
    return 0;
}

static int _mcp_write_tag(void *vctx, const edge_mcp_tag_value_t *value) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !value) return -EINVAL;
    PipeMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.tag_id = value->tag_id;
    msg.payload.val.f = value->value;
    msg.quality = value->quality;
    msg.type = value->type;
    msg.ts = value->timestamp_ms * 1000000ULL;
    return _latest_write(ctx, &msg);
}

static int _mcp_get_tag_meta(void *vctx, uint32_t tag_id, edge_mcp_tag_meta_t *out) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !out) return -EINVAL;
    for (uint32_t i = 0; i < ctx->metadata_count; i++) {
        const edge_tag_meta_t *meta = &ctx->metadata[i];
        if (meta->id != tag_id) continue;
        memset(out, 0, sizeof(*out));
        out->tag_id = meta->id;
        if (meta->name) snprintf(out->name, sizeof(out->name), "%s", meta->name);
        if (meta->unit) snprintf(out->unit, sizeof(out->unit), "%s", meta->unit);
        if (meta->category) snprintf(out->category, sizeof(out->category), "%s", meta->category);
        out->min_value = meta->min;
        out->max_value = meta->max;
        return 0;
    }
    return -1;
}

static int _mcp_for_each_tag(void *vctx, edge_mcp_tag_iter_fn cb, void *cb_ctx) {
    latest_value_store_ctx_t *ctx = (latest_value_store_ctx_t *)vctx;
    if (!ctx || !cb) return -EINVAL;
    for (uint32_t i = 0; i < ctx->metadata_count; i++) {
        int rc = cb(cb_ctx, ctx->metadata[i].id);
        if (rc != 0) return rc;
    }
    if (!ctx->store) return 0;
    uint32_t end = ctx->product_cap + ctx->app_cap;
    if (end > ctx->store->total_cap) end = ctx->store->total_cap;
    for (uint32_t handle = ctx->product_cap; handle < end; handle++) {
        point_slot_t slot;
        bool stale = false;
        if (point_store_read(ctx->store, handle, &slot, &stale) != 0) continue;
        int rc = cb(cb_ctx, handle);
        if (rc != 0) return rc;
    }
    return 0;
}

edge_mcp_tool_port_t edge_mcp_point_store_tool_port(latest_value_store_ctx_t *ctx) {
    edge_mcp_tool_port_t port = {
        .ctx = ctx,
        .read_tag = _mcp_read_tag,
        .write_tag = _mcp_write_tag,
        .get_tag_meta = _mcp_get_tag_meta,
        .for_each_tag = _mcp_for_each_tag,
    };
    return port;
}
