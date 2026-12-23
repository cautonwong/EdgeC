#include "app_host_mcp.h"

#include <stdio.h>
#include <string.h>

#include "app_grant_cache.h"
#include "app_host_server_internal.h"
#include "edgeos/edge_mcp_bus.h"

static int tool_name_namespaced(const char *app_id, const char *name) {
    if (!app_id || !app_id[0] || !name || !name[0]) return 0;
    char prefix[MCP_BUS_MAX_NAME_LEN];
    int n = snprintf(prefix, sizeof(prefix), "app.%s.", app_id);
    if (n <= 0 || (size_t)n >= sizeof(prefix)) return 0;
    size_t len = (size_t)n;
    return strncmp(name, prefix, len) == 0 && name[len] != '\0';
}

static int mcp_tool_granted(const app_grant_cache_t *grants, const char *app_id,
                            const char *tool_name) {
    if (!grants || !app_id || !tool_name) return 0;
    uint64_t generation = app_grant_cache_generation(grants);
    if (app_grant_cache_check(grants, app_id, "mcp.tools", tool_name, generation) ==
        APP_GRANT_CACHE_OK) {
        return 1;
    }
    return app_grant_cache_check(grants, app_id, "mcp.tools", "", generation) ==
           APP_GRANT_CACHE_OK;
}

static uint64_t mcp_bridge_now_ms(void *ctx) {
    return app_host_server_now_ms((const app_host_server_t *)ctx);
}

static void mcp_bridge_action_done(void *ctx, const char *req_id, int ok, const char *code,
                                   const char *result_json) {
    mcp_app_action_settle((mcp_app_action_t *)ctx, req_id, ok, code, result_json);
}

static int mcp_bridge_can_block(void *ctx) {
    return ah_server_is_loop_thread((const app_host_server_t *)ctx) ? 0 : 1;
}

static int mcp_bridge_invoke(void *ctx, const char *app_id, const char *action_id,
                             const char *req_id, const char *args_json, uint64_t deadline_ms,
                             mcp_app_action_t *action, char *reason, size_t reason_size) {
    (void)app_id;
    app_host_server_t *srv = (app_host_server_t *)ctx;
    if (!action) {
        if (reason && reason_size) snprintf(reason, reason_size, "missing action handle");
        return -1;
    }
    int rc = app_host_server_send_action_invoke(srv, action_id, req_id, args_json, deadline_ms,
                                                mcp_bridge_action_done, action);
    if (rc == 0) return 0;
    if (reason && reason_size) snprintf(reason, reason_size, "%s", rc == -2 ? "busy" : "invalid");
    return -1;
}

int app_host_mcp_register_tools(mcp_bus_hub_t *hub, app_host_server_t *srv, const char *app_id,
                                const app_grant_cache_t *grants,
                                const app_mcp_tool_spec_t *tools, size_t count) {
    if (!hub || !srv || !app_id || !app_id[0] || !grants || (!tools && count > 0) ||
        count > APP_SPEC_MAX_MCP_TOOLS) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        if (!tool_name_namespaced(app_id, tools[i].name)) return -1;
    }
    mcp_app_tool_t selected[APP_SPEC_MAX_MCP_TOOLS];
    size_t selected_count = 0;
    for (size_t i = 0; i < count; i++) {
        const app_mcp_tool_spec_t *tool = &tools[i];
        if (!tool->name[0] || !mcp_tool_granted(grants, app_id, tool->name)) continue;
        selected[selected_count].name = tool->name;
        selected[selected_count].description = tool->description;
        selected[selected_count].input_schema_json = tool->input_schema;
        selected[selected_count].action_id = tool->action_id[0] ? tool->action_id : tool->name;
        selected[selected_count].security_level = (mcp_security_level_t)tool->security_level;
        selected[selected_count].interlock_rule = (mcp_interlock_rule_t)tool->interlock_rule;
        selected_count++;
    }
    if (selected_count == 0) {
        (void)mcp_bus_unregister_app_tools(hub, app_id);
        return 0;
    }
    mcp_app_action_port_t port = {
        .ctx = srv,
        .now_ms = mcp_bridge_now_ms,
        .can_block = mcp_bridge_can_block,
        .invoke = mcp_bridge_invoke,
    };
    return mcp_bus_register_app_tools(hub, app_id, selected, selected_count, &port) == 0 ? 0 : -1;
}

int app_host_mcp_register_from_spec(mcp_bus_hub_t *hub, app_host_server_t *srv,
                                    const char *app_id, const app_grant_cache_t *grants,
                                    const app_spec_t *spec) {
    if (!hub || !srv || !app_id || !app_id[0] || !grants || !spec) return -1;
    if (!spec->capabilities.mcp_tools || spec->mcp_tools_count == 0) {
        (void)mcp_bus_unregister_app_tools(hub, app_id);
        return 0;
    }
    return app_host_mcp_register_tools(hub, srv, app_id, grants, spec->mcp_tools,
                                       spec->mcp_tools_count);
}

void app_host_mcp_unregister(mcp_bus_hub_t *hub, const char *app_id) {
    if (hub && app_id && app_id[0]) (void)mcp_bus_unregister_app_tools(hub, app_id);
}
