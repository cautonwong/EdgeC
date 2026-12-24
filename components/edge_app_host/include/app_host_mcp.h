#ifndef APP_HOST_MCP_H
#define APP_HOST_MCP_H

#include <stddef.h>
#include <stdint.h>

#include "edge_app_host.h"
#include "edgeos/app_manifest.h"

typedef struct mcp_bus_hub_s mcp_bus_hub_t;
typedef struct app_grant_cache app_grant_cache_t;

/**
 * Register an app's contributes.mcp.tools entries into the real edge_mcp_bus.
 * Tools are filtered by the app's mcp.tools grant (tool-name scope or empty
 * scope); only approved tools are registered. Each approved tool dispatches
 * through mcp_bus L0..L3 + five-anti gating and its handler calls
 * app_host_server_send_action_invoke() on srv. Returns 0 on success (including
 * zero granted tools), -1 on invalid arguments or registration failure.
 */
int app_host_mcp_register_from_spec(mcp_bus_hub_t *hub, app_host_server_t *srv,
                                    const char *app_id, const app_grant_cache_t *grants,
                                    const app_spec_t *spec);
int app_host_mcp_register_tools(mcp_bus_hub_t *hub, app_host_server_t *srv, const char *app_id,
                                const app_grant_cache_t *grants,
                                const app_mcp_tool_spec_t *tools, size_t count);
void app_host_mcp_unregister(mcp_bus_hub_t *hub, const char *app_id);

#endif
