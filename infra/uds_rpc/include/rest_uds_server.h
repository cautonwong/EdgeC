/**
 * @file rest_uds_server.h
 * @brief Local management channel: HTTP/1.1 over AF_UNIX SOCK_STREAM.
 *
 * The C product never binds a network HTTP socket. edge-webd and appctl speak
 * ordinary HTTP/1.1 over this unix socket and receive the canonical JSON
 * envelope:
 *
 *   success  {"data": <payload>, "request_id": "<id>"}
 *   error    {"code": "<UPPER_SNAKE>", "message": "<msg>", "details": null,
 *             "request_id": "<id>"}
 *
 * One request per connection; the response carries `Connection: close`.
 * The socket path is EDGE_UDS_SOCK when the caller passes an empty path, or
 * /run/edgec/<product>.sock otherwise. It is bound under umask(0177), so the
 * inode is mode 0600 for its whole life.
 *
 * Every accepted connection is checked with SO_PEERCRED before any request
 * byte is read. Allowed uids are geteuid() plus the comma-separated
 * EDGE_ALLOWED_PEER_UIDS list. Anything else is closed immediately.
 */
#ifndef REST_UDS_SERVER_H
#define REST_UDS_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "edge_service.h"

typedef struct uv_loop_s uv_loop_t;

/* Consumer-owned port for the privileged UDS operations; the composition root
 * injects the platform implementation so infra/uds_rpc stays independent of
 * infra/platform. Handles are void* to keep libuv out of this public header. */
typedef struct rest_uds_guard_ops_s {
    int (*bind_pipe)(void *pipe, const char *path, mode_t mode);
    bool (*peer_allowed)(void *client, uid_t owner, const char *allowed_uids);
} rest_uds_guard_ops_t;

#define REST_UDS_MAX_HEADER 8192u
#define REST_UDS_MAX_BODY (8u * 1024u * 1024u)
#define REST_UDS_MAX_METHOD 16u
#define REST_UDS_MAX_PATH 512u
#define REST_UDS_MAX_REQUEST_ID 64u
#define REST_UDS_MAX_CLIENTS 64u
#define REST_UDS_IDLE_TIMEOUT_MS 30000u

typedef struct rest_uds_server_s rest_uds_server_t;

/**
 * @brief Create and listen on the management socket.
 *
 * @param path Explicit socket path, or NULL/empty to use EDGE_UDS_SOCK and
 *             then /run/edgec/<product>.sock.
 * @param product Product id used for the default path and /system/info.
 * @param ops Privileged bind/peer-check operations injected by the caller.
 *
 * Returns NULL when the directory is missing or the bind fails.
 */
rest_uds_server_t *rest_uds_server_start(uv_loop_t *loop, service_t *svc, const char *path,
                                         const char *product, const char *allowed_uids,
                                         const rest_uds_guard_ops_t *ops);

/** Close the listener and remove the socket path. Safe on NULL. */
void rest_uds_server_stop(rest_uds_server_t *srv);

/**
 * @brief Enable the legacy raw-wasm upload route for this server only.
 *
 * Defaults to closed. Must be called before the loop runs.
 */
void rest_uds_server_set_legacy_upload(rest_uds_server_t *srv, bool enable);

#endif /* REST_UDS_SERVER_H */
