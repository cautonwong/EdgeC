/**
 * @file iems_mcp_session.c
 * @brief Read-only MCP tool port over the product's persisted point store.
 */

#include "iems_mcp_session.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "iems_driver_adapter.h"
#include "iems_node.h"
#include "latest_value_bridge.h"
#include "point_store.h"

struct iems_mcp_session_s {
    point_store_t store;
    point_slot_t *slots;
    latest_value_store_ctx_t ctx;
};

static int _map_product_tag(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return iems_tag_map_fn(tag_id, device_id);
}

static void _load_persisted(iems_mcp_session_t *session, const char *snap_path,
                            const char *wal_path) {
    int rc;
    if (snap_path && snap_path[0]) {
        rc = point_store_load_snapshot(&session->store, snap_path);
        if (rc != 0 && rc != -ENOENT) {
            fprintf(stderr, "Warning: product snapshot rejected (%d): %s\n", rc, snap_path);
        }
    }
    if (wal_path && wal_path[0]) {
        rc = point_store_wal_replay(&session->store, wal_path);
        if (rc < 0 && rc != -ENOENT) {
            fprintf(stderr, "Warning: product WAL rejected (%d): %s\n", rc, wal_path);
        }
    }
}

iems_mcp_session_t *iems_mcp_session_open(const char *snap_path, const char *wal_path) {
    iems_mcp_session_t *session = calloc(1, sizeof(*session));
    if (!session) return NULL;
    session->slots = aligned_alloc(64, (size_t)IEMS_DATAHUB_CAPACITY * sizeof(point_slot_t));
    if (!session->slots) {
        free(session);
        return NULL;
    }
    if (point_store_init(&session->store, session->slots, IEMS_APP_BASE, IEMS_APP_SLOT_TOTAL, NULL,
                         NULL) != 0) {
        free(session->slots);
        free(session);
        return NULL;
    }
    _load_persisted(session, snap_path, wal_path);

    uint32_t metadata_count = 0;
    const edge_tag_meta_t *metadata = iems_get_tag_metadata(&metadata_count);
    session->ctx = (latest_value_store_ctx_t){
        .store = &session->store,
        .map = _map_product_tag,
        .map_ctx = NULL,
        .product_cap = IEMS_APP_BASE,
        .app_cap = IEMS_APP_SLOT_TOTAL,
        .metadata = metadata,
        .metadata_count = metadata_count,
    };
    return session;
}

void iems_mcp_session_close(iems_mcp_session_t *session) {
    if (!session) return;
    free(session->slots);
    free(session);
}

edge_mcp_tool_port_t iems_mcp_session_tool_port(iems_mcp_session_t *session) {
    edge_mcp_tool_port_t port = {0};
    if (!session) return port;
    port = edge_mcp_point_store_tool_port(&session->ctx);
    /* The view is disposable: a write would be lost on exit, so the dispatcher
     * must reject it instead of telling an operator it landed. */
    port.write_tag = NULL;
    return port;
}
