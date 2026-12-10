#ifndef EDGE_UDS_SECURITY_H
#define EDGE_UDS_SECURITY_H

#include <stdbool.h>
#include <sys/types.h>

/* Public header: libuv types stay private to the adapter, so handles cross this
 * boundary as void pointers (Decision A3). */

/* Bind a libuv pipe to a public UDS path without a global umask race: bind in
 * a private 0700 directory, chmod to `mode` (0600 or 0660), then atomically
 * rename into place. `pipe` is a uv_pipe_t*. */
int edge_uds_bind(void *pipe, const char *path, mode_t mode);

/* SO_PEERCRED helpers for accepted uv_stream_t* clients. */
bool edge_uds_peer_uid(void *client, uid_t *uid);
bool edge_uds_peer_allowed(void *client, uid_t owner, const char *allowed_uids);

#endif /* EDGE_UDS_SECURITY_H */
