#ifndef EDGE_UDS_SECURITY_H
#define EDGE_UDS_SECURITY_H

#include <stdbool.h>
#include <sys/types.h>

#include <uv.h>

/* Bind a libuv pipe to a public UDS path without a global umask race: bind in
 * a private 0700 directory, chmod to `mode` (0600 or 0660), then atomically
 * rename into place. */
int edge_uds_bind(uv_pipe_t *pipe, const char *path, mode_t mode);

/* SO_PEERCRED helpers for accepted clients. */
bool edge_uds_peer_uid(uv_stream_t *client, uid_t *uid);
bool edge_uds_peer_allowed(uv_stream_t *client, uid_t owner, const char *allowed_uids);

#endif /* EDGE_UDS_SECURITY_H */
