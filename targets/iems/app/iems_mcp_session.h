/**
 * @file iems_mcp_session.h
 * @brief Read-only MCP tool port over the product's persisted point store.
 */

#ifndef IEMS_MCP_SESSION_H
#define IEMS_MCP_SESSION_H

#include "edgeos/edge_mcp_tool_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct iems_mcp_session_s iems_mcp_session_t;

/**
 * @brief Open the product store view an out-of-process MCP consumer reads.
 *
 * The daemon's point_store is process-private, so this rebuilds the same IEMS
 * layout and loads the daemon's persisted snapshot/WAL. A missing or rejected
 * file leaves the view empty; reads then report not_found, never a fake value.
 */
iems_mcp_session_t *iems_mcp_session_open(const char *snap_path, const char *wal_path);

/** @brief Release the view. */
void iems_mcp_session_close(iems_mcp_session_t *session);

/**
 * @brief Tool port over the view.
 *
 * read_tag/get_tag_meta are wired; write_tag is NULL because a write to this
 * disposable view would be lost on exit and must not report success.
 */
edge_mcp_tool_port_t iems_mcp_session_tool_port(iems_mcp_session_t *session);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_MCP_SESSION_H */
