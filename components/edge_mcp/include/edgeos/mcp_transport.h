/**
 * @file mcp_transport.h
 * @brief Industrial Model Context Protocol (MCP) Transports (stdio & UDS)
 * @copyright (c) 2026 EdgeOS Project. All rights reserved.
 */

#ifndef MCP_TRANSPORT_H
#define MCP_TRANSPORT_H

#include <stdint.h>
#include <stdbool.h>
#include <sys/types.h>
typedef struct uv_loop_s uv_loop_t;
#include "edgeos/edge_mcp_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mcp_transport_s mcp_transport_t;

/* Consumer-owned port for the two privileged UDS operations the MCP bus needs.
 * The composition root injects platform implementations; edge_mcp itself has
 * no dependency on infra/platform. */
typedef struct mcp_uds_guard_ops_s {
    int (*bind_pipe)(void *pipe, const char *path, mode_t mode);
    bool (*peer_allowed)(void *client, uid_t owner, const char *allowed_uids);
} mcp_uds_guard_ops_t;

/* Optional per-peer authorization policy for UDS clients. Every connection
 * is identified from SO_PEERCRED and must pass ops->peer_allowed. Without an
 * authorize_peer callback, authorized peers get the L0 safe-read-only context;
 * authorize_peer may return true to grant a higher role (validated 0..3) or
 * false to reject the connection. */
typedef struct mcp_uds_security_config_s {
    const char *allowed_uids; /**< passed to ops->peer_allowed; NULL = owner only */
    bool (*authorize_peer)(void *ctx, uid_t peer_uid, mcp_security_context_t *out);
    void *ctx;
} mcp_uds_security_config_t;

struct mcp_transport_s {
    mcp_bus_hub_t *hub;
    uv_loop_t *loop;
    void *priv;
    int (*start)(mcp_transport_t *trans);
    void (*stop)(mcp_transport_t *trans);
    void (*destroy)(mcp_transport_t *trans);
};

/**
 * @brief Create stdio transport for local CLI / Claude Desktop / SSH process piping
 *
 * All requests go through mcp_bus_dispatch_with_security(). sec_ctx is bound
 * at creation; NULL gives the explicit minimum L0 read-only context, so write
 * tools stay denied until the caller supplies an authorized context.
 *
 * @param loop libuv event loop
 * @param hub MCP bus hub (security gate owner)
 * @param sec_ctx Explicit security context (NULL = L0)
 * @return Allocated transport handle or NULL
 */
mcp_transport_t *mcp_transport_stdio_create(uv_loop_t *loop, mcp_bus_hub_t *hub,
                                            const mcp_security_context_t *sec_ctx);

/**
 * @brief Create Unix Domain Socket (UDS) IPC transport for local multi-client MCP bus
 *
 * Each accepted connection derives its identity from SO_PEERCRED and calls
 * mcp_bus_dispatch_with_security() with the connection's bound security
 * context. Peers failing ops->peer_allowed are closed; authorized peers
 * default to L0 read-only unless security->authorize_peer grants more.
 *
 * @param loop libuv event loop
 * @param hub MCP bus hub (security gate owner)
 * @param socket_path Path to unix domain socket (e.g. "/tmp/edge_mcp.sock")
 * @param ops Privileged bind/peer-check operations, injected by the caller
 * @param security Optional peer policy (NULL = same-owner peers, L0 read-only)
 * @return Allocated transport handle or NULL
 */
mcp_transport_t *mcp_transport_uds_create(uv_loop_t *loop,
                                         mcp_bus_hub_t *hub,
                                         const char *socket_path,
                                         const mcp_uds_guard_ops_t *ops,
                                         const mcp_uds_security_config_t *security);

#ifdef __cplusplus
}
#endif

#endif /* MCP_TRANSPORT_H */
