#ifndef LATEST_VALUE_BRIDGE_H
#define LATEST_VALUE_BRIDGE_H

#include <stdint.h>

#include "contract_data_types.h"
#include "edge_latest_value_port.h"
#include "edge_mcp_datahub_adapter.h"
#include "point_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Consumer-supplied tag/device -> dense point_store handle mapping. A negative
 * result means "not mapped": the port returns -ENOENT instead of guessing. */
typedef int (*latest_value_map_fn)(void *ctx, uint32_t tag_id, uint32_t device_id);

/* Caller-owned context; it must outlive every port copy. product_cap and
 * app_cap split the store exactly as point_store_init() does. */
typedef struct {
    point_store_t *store;
    latest_value_map_fn map;
    void *map_ctx;
    uint32_t product_cap;
    uint32_t app_cap;
    const edge_tag_meta_t *metadata;
    uint32_t metadata_count;
} latest_value_store_ctx_t;

/**
 * @brief Latest-value port backed by the process-private point_store.
 *
 * Product tags resolve through `map`; a failed mapping is -ENOENT. App tags in
 * [product_cap, product_cap + app_cap) are already dense handles (the resolver
 * returns app_base + slot), so they address the store directly. Only SCALAR
 * payloads are accepted; events and batches travel on the ring, not the store.
 */
edge_latest_value_port_t edge_latest_value_port_from_store(latest_value_store_ctx_t *ctx);

/** Convert between the legacy 64-byte PipeMsg view and a point_store slot. */
int latest_value_msg_to_slot(uint32_t handle, const PipeMsg *msg, point_slot_t *out);
void latest_value_slot_to_msg(uint32_t tag_id, const point_slot_t *slot, PipeMsg *out);

/** MCP tool port over the same store; metadata comes from the injected table. */
edge_mcp_tool_port_t edge_mcp_point_store_tool_port(latest_value_store_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* LATEST_VALUE_BRIDGE_H */
