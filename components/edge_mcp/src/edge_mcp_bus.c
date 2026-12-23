/**
 * @file edge_mcp_bus.c
 * @brief 工业级共享 MCP 神经总线实现 (ARCH-MCP-02 / Issue #297)
 * @copyright (c) 2026 EdgeOS Project. All rights reserved.
 */

#include "edgeos/edge_mcp_bus.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>
#include <uv.h>
#include <cjson/cJSON.h>

#define DEFAULT_MTT_NS() ((uint64_t)uv_hrtime())

#define MCP_BUS_MAX_APP_PROVIDERS 8
#define MCP_BUS_MAX_APP_ACTIONS 16
#define MCP_BUS_APP_ACTION_TIMEOUT_MS 5000ULL

typedef struct {
    struct mcp_bus_hub_s *hub;
    int bridge_slot;
    int tool_index;
} mcp_app_tool_ctx_t;

typedef struct {
    int used;
    char app_id[MCP_BUS_MAX_NAME_LEN];
    char provider_id[MCP_BUS_MAX_NAME_LEN];
    mcp_app_action_port_t port;
    size_t tool_count;
    char names[MCP_BUS_MAX_TOOLS_PER_PROVIDER][MCP_BUS_MAX_NAME_LEN];
    char action_ids[MCP_BUS_MAX_TOOLS_PER_PROVIDER][MCP_BUS_MAX_NAME_LEN];
    mcp_app_tool_ctx_t tool_ctx[MCP_BUS_MAX_TOOLS_PER_PROVIDER];
    uint64_t bridge_gen;
    int active_calls;
    int unregistering;
    int deferred_cleanup;
} mcp_app_bridge_t;

struct mcp_app_action_s {
    int used;
    mcp_bus_hub_t *hub;
    int bridge_slot;
    char req_id[MCP_BUS_MAX_NAME_LEN];
    uint64_t slot_gen;
    mcp_app_action_status_t status;
    uint32_t waiters;
    int in_call;
    uv_thread_t caller_thread;
    char code[MCP_APP_ACTION_CODE_MAX];
    char result_json[MCP_APP_ACTION_RESULT_MAX];
};

struct mcp_bus_hub_s {
    edge_mcp_dispatcher_t *disp;
    edge_mcp_env_t env;
    mcp_bus_security_port_t security;
    mcp_provider_desc_t providers[MCP_BUS_MAX_PROVIDERS];
    size_t provider_count;
    mcp_app_bridge_t app_bridges[MCP_BUS_MAX_APP_PROVIDERS];
    mcp_app_action_t actions[MCP_BUS_MAX_APP_ACTIONS];
    uint64_t next_action_seq;
    uint64_t next_action_gen;
    size_t action_cursor;
    mcp_audit_log_entry_t audit_logs[MCP_BUS_MAX_AUDIT_LOGS];
    size_t audit_head;
    size_t audit_count;
    uv_mutex_t lock;
    uv_cond_t cond;
};

/* Forward declarations */
static int handle_bus_register_provider(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len);
static int handle_bus_unregister_provider(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len);
static int handle_bus_get_audit_logs(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len);
static int handle_bus_query_security_policy(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len);

static void record_audit_log(mcp_bus_hub_t *hub,
                             const char *client_id,
                             const char *operator_id,
                             const char *tool_name,
                             mcp_security_level_t sec_level,
                             bool is_auth,
                             const char *block_reason,
                             int ret_code,
                             uint32_t duration_us) {
    if (!hub) return;
    uv_mutex_lock(&hub->lock);
    size_t idx = hub->audit_head;
    mcp_audit_log_entry_t *entry = &hub->audit_logs[idx];
    entry->timestamp_ns = DEFAULT_MTT_NS();
    snprintf(entry->client_id, sizeof(entry->client_id), "%s", client_id ? client_id : "anonymous");
    snprintf(entry->operator_id, sizeof(entry->operator_id), "%s", operator_id ? operator_id : "system");
    snprintf(entry->tool_name, sizeof(entry->tool_name), "%s", tool_name ? tool_name : "unknown");
    entry->sec_level = sec_level;
    entry->is_authorized = is_auth;
    snprintf(entry->block_reason, sizeof(entry->block_reason), "%s", block_reason ? block_reason : "");
    entry->exec_return_code = ret_code;
    entry->duration_us = duration_us;

    hub->audit_head = (hub->audit_head + 1) % MCP_BUS_MAX_AUDIT_LOGS;
    if (hub->audit_count < MCP_BUS_MAX_AUDIT_LOGS) {
        hub->audit_count++;
    }
    uv_mutex_unlock(&hub->lock);
}

mcp_bus_hub_t *mcp_bus_hub_create_with_security(const edge_mcp_env_t *env,
                                                const mcp_bus_security_port_t *security_port) {
    mcp_bus_hub_t *hub = (mcp_bus_hub_t *)calloc(1, sizeof(mcp_bus_hub_t));
    if (!hub) return NULL;
    /* Action->hub and bridge tool contexts are immutable for the hub lifetime:
     * late callbacks and handlers read them before taking hub->lock. */
    for (int i = 0; i < MCP_BUS_MAX_APP_ACTIONS; i++) {
        hub->actions[i].hub = hub;
    }
    for (int s = 0; s < MCP_BUS_MAX_APP_PROVIDERS; s++) {
        for (int t = 0; t < MCP_BUS_MAX_TOOLS_PER_PROVIDER; t++) {
            hub->app_bridges[s].tool_ctx[t].hub = hub;
            hub->app_bridges[s].tool_ctx[t].bridge_slot = s;
            hub->app_bridges[s].tool_ctx[t].tool_index = t;
        }
    }

    if (env) {
        hub->env = *env;
    }
    if (security_port) {
        hub->security = *security_port;
    }
    uv_mutex_init(&hub->lock);
    if (uv_cond_init(&hub->cond) != 0) {
        uv_mutex_destroy(&hub->lock);
        free(hub);
        return NULL;
    }

    hub->disp = edge_mcp_dispatcher_create(env);
    if (!hub->disp) {
        uv_cond_destroy(&hub->cond);
        uv_mutex_destroy(&hub->lock);
        free(hub);
        return NULL;
    }

    /* 注册总线核心管理方法 */
    edge_mcp_tool_def_t bus_tools[] = {
        {
            .name = "mcp_register_provider",
            .description = "Dynamically mount a microservice provider and its tools into the shared MCP neural bus",
            .input_schema_json = "{\"type\":\"object\",\"properties\":{\"provider_id\":{\"type\":\"string\"},\"security_domain\":{\"type\":\"string\"},\"tools\":{\"type\":\"array\"}},\"required\":[\"provider_id\"]}",
            .handler = handle_bus_register_provider
        },
        {
            .name = "mcp_unregister_provider",
            .description = "Gracefully unmount a microservice provider from the shared MCP neural bus",
            .input_schema_json = "{\"type\":\"object\",\"properties\":{\"provider_id\":{\"type\":\"string\"}},\"required\":[\"provider_id\"]}",
            .handler = handle_bus_unregister_provider
        },
        {
            .name = "mcp_get_audit_logs",
            .description = "Query MTT-timestamped industrial audit blackbox logs for safety tracking and compliance",
            .input_schema_json = "{\"type\":\"object\",\"properties\":{\"limit\":{\"type\":\"integer\",\"default\":20}}}",
            .handler = handle_bus_get_audit_logs
        },
        {
            .name = "mcp_query_security_policy",
            .description = "Query active Four-level privileges (L0~L3) and Electrical Five-Anti safety interlock rules",
            .input_schema_json = "{\"type\":\"object\",\"properties\":{}}",
            .handler = handle_bus_query_security_policy
        }
    };

    for (size_t i = 0; i < sizeof(bus_tools)/sizeof(bus_tools[0]); i++) {
        edge_mcp_register_tool(hub->disp, &bus_tools[i]);
    }

    return hub;
}

mcp_bus_hub_t *mcp_bus_hub_create(const edge_mcp_env_t *env) {
    return mcp_bus_hub_create_with_security(env, NULL);
}

void mcp_bus_hub_destroy(mcp_bus_hub_t *hub) {
    if (!hub) return;
    if (hub->disp) {
        edge_mcp_dispatcher_destroy(hub->disp);
    }
    uv_cond_destroy(&hub->cond);
    uv_mutex_destroy(&hub->lock);
    free(hub);
}

edge_mcp_dispatcher_t *mcp_bus_get_dispatcher(mcp_bus_hub_t *hub) {
    return hub ? hub->disp : NULL;
}

static void provider_unregister_tools_locked(mcp_bus_hub_t *hub, const mcp_provider_desc_t *p) {
    for (size_t t = 0; t < p->tool_count; t++) {
        const mcp_provider_tool_t *pt = &p->tools[t];
        (void)edge_mcp_unregister_tool_owned(hub->disp, pt->name, pt->local_handler,
                                             pt->ctx_handler, pt->ctx);
    }
}

/* Caller holds hub->lock. */
static int register_provider_locked(mcp_bus_hub_t *hub, const mcp_provider_desc_t *desc) {
    int slot = -1;
    for (size_t i = 0; i < hub->provider_count; i++) {
        if (strcmp(hub->providers[i].provider_id, desc->provider_id) == 0) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        if (hub->provider_count >= MCP_BUS_MAX_PROVIDERS) return -2;
        slot = (int)hub->provider_count++;
    }
    hub->providers[slot] = *desc;
    hub->providers[slot].registered_at_ns = DEFAULT_MTT_NS();
    for (size_t t = 0; t < hub->providers[slot].tool_count; t++) {
        mcp_provider_tool_t *pt = &hub->providers[slot].tools[t];
        edge_mcp_tool_def_t tool_def = {
            .name = pt->name,
            .description = pt->description,
            .input_schema_json = pt->input_schema_json,
            .handler = pt->local_handler,
            .ctx_handler = pt->ctx_handler,
            .ctx = pt->ctx
        };
        if (edge_mcp_register_tool(hub->disp, &tool_def) != 0) return -1;
    }
    return 0;
}

/* Caller holds hub->lock. */
static int unregister_provider_locked(mcp_bus_hub_t *hub, const char *provider_id) {
    int found_idx = -1;
    for (size_t i = 0; i < hub->provider_count; i++) {
        if (strcmp(hub->providers[i].provider_id, provider_id) == 0) {
            found_idx = (int)i;
            break;
        }
    }
    if (found_idx < 0) return -2;
    provider_unregister_tools_locked(hub, &hub->providers[found_idx]);
    for (size_t i = (size_t)found_idx; i < hub->provider_count - 1; i++) {
        hub->providers[i] = hub->providers[i + 1];
    }
    hub->provider_count--;
    return 0;
}

int mcp_bus_register_provider(mcp_bus_hub_t *hub, const mcp_provider_desc_t *desc) {
    if (!hub || !desc || desc->provider_id[0] == '\0') {
        return -1;
    }
    uv_mutex_lock(&hub->lock);
    int rc = register_provider_locked(hub, desc);
    uv_mutex_unlock(&hub->lock);
    return rc;
}

int mcp_bus_unregister_provider(mcp_bus_hub_t *hub, const char *provider_id) {
    if (!hub || !provider_id) return -1;
    uv_mutex_lock(&hub->lock);
    int rc = unregister_provider_locked(hub, provider_id);
    uv_mutex_unlock(&hub->lock);
    return rc;
}

int mcp_bus_unregister_by_fd(mcp_bus_hub_t *hub, int client_fd) {
    if (!hub || client_fd < 0) return 0;
    uv_mutex_lock(&hub->lock);
    int removed = 0;
    for (size_t i = 0; i < hub->provider_count;) {
        if (hub->providers[i].client_fd == client_fd) {
            provider_unregister_tools_locked(hub, &hub->providers[i]);
            for (size_t j = i; j < hub->provider_count - 1; j++) {
                hub->providers[j] = hub->providers[j + 1];
            }
            hub->provider_count--;
            removed++;
        } else {
            i++;
        }
    }
    uv_mutex_unlock(&hub->lock);
    return removed;
}

static void core_tool_security_floor(const char *tool_name, mcp_security_level_t *level,
                                     mcp_interlock_rule_t *rule) {
    if (!tool_name) return;
    mcp_security_level_t floor = MCP_SEC_L0_SAFE_READ;
    mcp_interlock_rule_t floor_rule = MCP_INTERLOCK_RULE_NONE;
    if (strcmp(tool_name, "datahub_write_tag") == 0) {
        floor = MCP_SEC_L1_PARAM_TUNING;
    } else if (strcmp(tool_name, "breaker_remote_trip") == 0 ||
               strcmp(tool_name, "security_simulate_interlock") == 0) {
        floor = MCP_SEC_L2_CRITICAL_ACTION;
        floor_rule = MCP_INTERLOCK_RULE_PREVENT_LOAD_DISCONNECT;
    } else if (strcmp(tool_name, "breaker_remote_close") == 0) {
        floor = MCP_SEC_L2_CRITICAL_ACTION;
        floor_rule = MCP_INTERLOCK_RULE_PREVENT_EARTHED_CLOSING;
    } else if (strcmp(tool_name, "system_firmware_upgrade") == 0 ||
               strcmp(tool_name, "system_factory_reset") == 0) {
        floor = MCP_SEC_L3_SYSTEM_CRITICAL;
    } else if (strncmp(tool_name, "mcp_", 4) == 0) {
        floor = MCP_SEC_L2_CRITICAL_ACTION;
    }
    if (*level < floor) *level = floor;
    if (*rule == MCP_INTERLOCK_RULE_NONE && floor_rule != MCP_INTERLOCK_RULE_NONE) {
        *rule = floor_rule;
    }
}

int mcp_bus_security_evaluate(mcp_bus_hub_t *hub,
                              const char *tool_name,
                              const cJSON *params,
                              const mcp_security_context_t *sec_ctx,
                              char *out_block_reason,
                              size_t reason_len) {
    if (!hub || !tool_name || !out_block_reason || reason_len == 0) {
        return -1;
    }
    out_block_reason[0] = '\0';

    mcp_security_level_t tool_level = MCP_SEC_L0_SAFE_READ;
    mcp_interlock_rule_t interlock_rule = MCP_INTERLOCK_RULE_NONE;

    /* 1. 查找工具的注册特权等级与五防规则；首个匹配即停止。 */
    uv_mutex_lock(&hub->lock);
    int found = 0;
    for (size_t p = 0; p < hub->provider_count && !found; p++) {
        for (size_t t = 0; t < hub->providers[p].tool_count; t++) {
            if (strcmp(hub->providers[p].tools[t].name, tool_name) == 0) {
                tool_level = hub->providers[p].tools[t].security_level;
                interlock_rule = hub->providers[p].tools[t].interlock_rule;
                found = 1;
                break;
            }
        }
    }
    uv_mutex_unlock(&hub->lock);

    /* Built-in/core tools can never be downgraded below their hard floor. */
    core_tool_security_floor(tool_name, &tool_level, &interlock_rule);

    /* Rule 4/5 and unknown rules have no verifiable telemetry model: fail closed. */
    int rule_number = (int)interlock_rule;
    int rule_unsupported =
        rule_number < (int)MCP_INTERLOCK_RULE_NONE ||
        rule_number > (int)MCP_INTERLOCK_RULE_PREVENT_LIVE_ENTRY ||
        interlock_rule == MCP_INTERLOCK_RULE_PREVENT_MISCLOSE_BREAKER ||
        interlock_rule == MCP_INTERLOCK_RULE_PREVENT_LIVE_ENTRY;
    if (rule_unsupported && tool_level == MCP_SEC_L0_SAFE_READ) {
        snprintf(out_block_reason, reason_len,
                 "Five-Anti telemetry unavailable / interlock fails closed (rule %d)",
                 rule_number);
        return -32001;
    }

    /* 2. L0: 只读工具直接放行 */
    if (tool_level == MCP_SEC_L0_SAFE_READ) {
        return 0;
    }

    mcp_security_level_t caller_level = sec_ctx ? sec_ctx->role_level : MCP_SEC_L0_SAFE_READ;

    /* 3. 特权等级门禁检查 */
    if (caller_level < tool_level) {
        snprintf(out_block_reason, reason_len,
                 "Privilege Insufficient: Tool requires %s, caller has %s",
                 mcp_security_level_to_str(tool_level),
                 mcp_security_level_to_str(caller_level));
        return -32002;
    }
    if (rule_unsupported) {
        snprintf(out_block_reason, reason_len,
                 "Five-Anti telemetry unavailable / interlock fails closed (rule %d)",
                 rule_number);
        return -32001;
    }

    /* 4. L1: 参数边界检查 */
    if (tool_level == MCP_SEC_L1_PARAM_TUNING && params) {
        const cJSON *val = cJSON_GetObjectItem(params, "value");
        if (val && cJSON_IsNumber(val)) {
            if (val->valuedouble < -100000.0 || val->valuedouble > 100000.0) {
                snprintf(out_block_reason, reason_len, "Param out of engineering safe bounds");
                return -32001;
            }
        }
    }

    /* 5. L2: 强制五防电气联锁预演核验 (只信注入的实时遥测，缺失即拒绝) */
    if (tool_level == MCP_SEC_L2_CRITICAL_ACTION &&
        interlock_rule != MCP_INTERLOCK_RULE_NONE) {
        mcp_bus_safety_state_t state;
        memset(&state, 0, sizeof(state));
        if (!hub->security.read_safety_state ||
            hub->security.read_safety_state(hub->security.ctx, &state) != 0) {
            snprintf(out_block_reason, reason_len,
                     "Safety telemetry unavailable: L2 interlock fails closed");
            return -32001;
        }
        /* 规则 1: 防止带负荷分合隔离开关 (刀闸) */
        if (interlock_rule == MCP_INTERLOCK_RULE_PREVENT_LOAD_DISCONNECT) {
            if ((state.valid_mask & MCP_SAFETY_LOAD_CURRENT) == 0 ||
                !isfinite(state.load_current_a)) {
                snprintf(out_block_reason, reason_len,
                         "Safety telemetry unavailable: load current missing for L2 interlock");
                return -32001;
            }
            if (state.load_current_a > 0.5) {
                snprintf(out_block_reason, reason_len,
                         "Five-Anti Violation [Rule 1]: Cannot operate disconnector under active load (I=%.2fA > 0.5A)",
                         state.load_current_a);
                return -32001;
            }
        }
        /* 规则 2: 防止带电合接地开关 */
        else if (interlock_rule == MCP_INTERLOCK_RULE_PREVENT_LIVE_EARTHING) {
            if ((state.valid_mask & MCP_SAFETY_BUS_VOLTAGE) == 0 ||
                !isfinite(state.bus_voltage_v)) {
                snprintf(out_block_reason, reason_len,
                         "Safety telemetry unavailable: bus voltage missing for L2 interlock");
                return -32001;
            }
            if (state.bus_voltage_v > 10.0) {
                snprintf(out_block_reason, reason_len,
                         "Five-Anti Violation [Rule 2]: Cannot close earth-switch while line is energized (U=%.2fV > 10.0V)",
                         state.bus_voltage_v);
                return -32001;
            }
        }
        /* 规则 3: 防止带接地线合断路器 */
        else if (interlock_rule == MCP_INTERLOCK_RULE_PREVENT_EARTHED_CLOSING) {
            if ((state.valid_mask & MCP_SAFETY_EARTHED) == 0) {
                snprintf(out_block_reason, reason_len,
                         "Safety telemetry unavailable: earth-switch state missing for L2 interlock");
                return -32001;
            }
            if (state.is_earthed) {
                snprintf(out_block_reason, reason_len,
                         "Five-Anti Violation [Rule 3]: Cannot close circuit breaker while earth-switch is grounded");
                return -32001;
            }
        } else {
            snprintf(out_block_reason, reason_len,
                     "Five-Anti telemetry unavailable / interlock fails closed (rule %d)",
                     rule_number);
            return -32001;
        }
        (void)params;
    }

    /* 6. L3: 强制双人复核 (由注入端口校验真实凭证) */
    if (tool_level == MCP_SEC_L3_SYSTEM_CRITICAL) {
        const char *token = sec_ctx ? sec_ctx->supervisor_token : NULL;
        const char *operator_id = sec_ctx ? sec_ctx->operator_id : NULL;
        int verified = hub->security.verify_supervisor && token && token[0] != '\0'
                           ? hub->security.verify_supervisor(hub->security.ctx, operator_id, token)
                           : 0;
        if (verified != 1) {
            snprintf(out_block_reason, reason_len,
                     "Dual-Authorization Required: Valid supervisor token must be provided for %s",
                     mcp_security_level_to_str(tool_level));
            return -32002;
        }
    }

    return 0;
}

char *mcp_bus_dispatch_with_security(mcp_bus_hub_t *hub,
                                     const char *json_req,
                                     const mcp_security_context_t *sec_ctx) {
    if (!hub || !json_req) return NULL;

    uint64_t t_start = DEFAULT_MTT_NS();

    cJSON *root = cJSON_Parse(json_req);
    if (!root) {
        return edge_mcp_dispatch_json(hub->disp, json_req);
    }

    const cJSON *method_item = cJSON_GetObjectItem(root, "method");
    const cJSON *id_item = cJSON_GetObjectItem(root, "id");
    char audit_tool_name[MCP_BUS_MAX_NAME_LEN] = "system_call";

    if (method_item && cJSON_IsString(method_item) && strcmp(method_item->valuestring, "tools/call") == 0) {
        const cJSON *params = cJSON_GetObjectItem(root, "params");
        const cJSON *name_item = params ? cJSON_GetObjectItem(params, "name") : NULL;
        const cJSON *args = params ? cJSON_GetObjectItem(params, "arguments") : NULL;

        if (name_item && cJSON_IsString(name_item)) {
            const char *tool_name = name_item->valuestring;
            snprintf(audit_tool_name, sizeof(audit_tool_name), "%s", tool_name);
            char block_reason[128] = {0};

            int sec_rc = mcp_bus_security_evaluate(hub, tool_name, args, sec_ctx, block_reason, sizeof(block_reason));
            if (sec_rc != 0) {
                /* 安全门禁拦截并审计 */
                uint32_t duration_us = (uint32_t)((DEFAULT_MTT_NS() - t_start) / 1000ULL);
                record_audit_log(hub,
                                 sec_ctx ? sec_ctx->client_id : "unknown",
                                 sec_ctx ? sec_ctx->operator_id : "unknown",
                                 tool_name,
                                 sec_ctx ? sec_ctx->role_level : MCP_SEC_L0_SAFE_READ,
                                 false,
                                 block_reason,
                                 sec_rc,
                                 duration_us);

                cJSON *resp = cJSON_CreateObject();
                cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
                if (id_item) {
                    cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id_item, 1));
                } else {
                    cJSON_AddNullToObject(resp, "id");
                }
                cJSON *err = cJSON_CreateObject();
                cJSON_AddNumberToObject(err, "code", sec_rc);
                cJSON_AddStringToObject(err, "message", block_reason[0] != '\0' ? block_reason : "Security authorization rejected");
                cJSON_AddItemToObject(resp, "error", err);

                char *out = cJSON_PrintUnformatted(resp);
                cJSON_Delete(resp);
                cJSON_Delete(root);
                return out;
            }
        }
    } else if (method_item && cJSON_IsString(method_item)) {
        snprintf(audit_tool_name, sizeof(audit_tool_name), "%s", method_item->valuestring);
    }

    cJSON_Delete(root);

    /* 放行进入底层 Dispatcher 执行 */
    char *resp_str = edge_mcp_dispatch_json(hub->disp, json_req);

    uint32_t duration_us = (uint32_t)((DEFAULT_MTT_NS() - t_start) / 1000ULL);
    record_audit_log(hub,
                     sec_ctx ? sec_ctx->client_id : "system",
                     sec_ctx ? sec_ctx->operator_id : "system",
                     audit_tool_name,
                     sec_ctx ? sec_ctx->role_level : MCP_SEC_L0_SAFE_READ,
                     true,
                     "AUTHORIZED_PASS",
                     0,
                     duration_us);

    return resp_str;
}

int mcp_bus_get_audit_logs(mcp_bus_hub_t *hub, size_t limit, cJSON **out_logs) {
    if (!hub || !out_logs) return 0;
    if (limit == 0 || limit > MCP_BUS_MAX_AUDIT_LOGS) {
        limit = MCP_BUS_MAX_AUDIT_LOGS;
    }

    uv_mutex_lock(&hub->lock);
    cJSON *arr = cJSON_CreateArray();
    size_t count = (hub->audit_count < limit) ? hub->audit_count : limit;

    for (size_t i = 0; i < count; i++) {
        size_t idx = (hub->audit_head + MCP_BUS_MAX_AUDIT_LOGS - 1 - i) % MCP_BUS_MAX_AUDIT_LOGS;
        const mcp_audit_log_entry_t *entry = &hub->audit_logs[idx];

        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "timestamp_ns", (double)entry->timestamp_ns);
        cJSON_AddStringToObject(item, "client_id", entry->client_id);
        cJSON_AddStringToObject(item, "operator_id", entry->operator_id);
        cJSON_AddStringToObject(item, "tool_name", entry->tool_name);
        cJSON_AddStringToObject(item, "security_level", mcp_security_level_to_str(entry->sec_level));
        cJSON_AddBoolToObject(item, "authorized", entry->is_authorized);
        if (entry->block_reason[0] != '\0') {
            cJSON_AddStringToObject(item, "block_reason", entry->block_reason);
        }
        cJSON_AddNumberToObject(item, "duration_us", entry->duration_us);
        cJSON_AddItemToArray(arr, item);
    }

    uv_mutex_unlock(&hub->lock);
    *out_logs = arr;
    return (int)count;
}

int mcp_bus_get_providers_json(mcp_bus_hub_t *hub, cJSON **out_providers) {
    if (!hub || !out_providers) return 0;
    uv_mutex_lock(&hub->lock);

    cJSON *arr = cJSON_CreateArray();
    for (size_t i = 0; i < hub->provider_count; i++) {
        const mcp_provider_desc_t *p = &hub->providers[i];
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "provider_id", p->provider_id);
        cJSON_AddNumberToObject(item, "pid", p->pid);
        cJSON_AddStringToObject(item, "security_domain", p->security_domain);
        cJSON_AddNumberToObject(item, "tool_count", (double)p->tool_count);

        cJSON *tools_arr = cJSON_CreateArray();
        for (size_t t = 0; t < p->tool_count; t++) {
            cJSON *t_item = cJSON_CreateObject();
            cJSON_AddStringToObject(t_item, "name", p->tools[t].name);
            cJSON_AddStringToObject(t_item, "description", p->tools[t].description);
            cJSON_AddStringToObject(t_item, "security_level", mcp_security_level_to_str(p->tools[t].security_level));
            cJSON_AddItemToArray(tools_arr, t_item);
        }
        cJSON_AddItemToObject(item, "tools", tools_arr);
        cJSON_AddItemToArray(arr, item);
    }

    uv_mutex_unlock(&hub->lock);
    *out_providers = arr;
    return (int)hub->provider_count;
}

static int app_tool_prefix_valid(const char *app_id, const char *tool_name) {
    if (!app_id || !app_id[0] || !tool_name || !tool_name[0] ||
        strlen(tool_name) >= MCP_BUS_MAX_NAME_LEN) {
        return 0;
    }
    char prefix[MCP_BUS_MAX_NAME_LEN];
    int n = snprintf(prefix, sizeof(prefix), "app.%s.", app_id);
    if (n <= 0 || (size_t)n >= sizeof(prefix)) return 0;
    size_t len = (size_t)n;
    return strncmp(tool_name, prefix, len) == 0 && tool_name[len] != '\0';
}

static void action_settle_locked(mcp_app_action_t *action, mcp_app_action_status_t status,
                                 const char *code, const char *result_json) {
    if (!action || !action->hub) return;
    action->status = status;
    snprintf(action->code, sizeof(action->code), "%s", code ? code : "");
    snprintf(action->result_json, sizeof(action->result_json), "%s",
             result_json ? result_json : "");
    uv_cond_broadcast(&action->hub->cond);
}

static void action_copy_locked(const mcp_app_action_t *action, mcp_app_action_result_t *out) {
    memset(out, 0, sizeof(*out));
    out->status = action->status;
    out->ok = action->status == MCP_APP_ACTION_COMPLETED;
    snprintf(out->code, sizeof(out->code), "%s", action->code);
    snprintf(out->result_json, sizeof(out->result_json), "%s", action->result_json);
}

static void action_init_locked(mcp_bus_hub_t *hub, mcp_app_action_t *a, int bridge_slot,
                               const char *req_id) {
    a->used = 1;
    a->bridge_slot = bridge_slot;
    snprintf(a->req_id, sizeof(a->req_id), "%s", req_id);
    a->slot_gen = ++hub->next_action_gen;
    a->status = MCP_APP_ACTION_PENDING;
    a->waiters = 0;
    a->in_call = 0;
    memset(&a->caller_thread, 0, sizeof(a->caller_thread));
    memset(a->code, 0, sizeof(a->code));
    memset(a->result_json, 0, sizeof(a->result_json));
}

static mcp_app_action_t *action_alloc_locked(mcp_bus_hub_t *hub, int bridge_slot,
                                             const char *req_id) {
    for (int i = 0; i < MCP_BUS_MAX_APP_ACTIONS; i++) {
        if (!hub->actions[i].used) {
            action_init_locked(hub, &hub->actions[i], bridge_slot, req_id);
            return &hub->actions[i];
        }
    }
    for (int step = 0; step < MCP_BUS_MAX_APP_ACTIONS; step++) {
        size_t idx = (hub->action_cursor + (size_t)step) % MCP_BUS_MAX_APP_ACTIONS;
        mcp_app_action_t *a = &hub->actions[idx];
        if (a->status != MCP_APP_ACTION_PENDING && a->waiters == 0) {
            hub->action_cursor = (idx + 1u) % MCP_BUS_MAX_APP_ACTIONS;
            action_init_locked(hub, a, bridge_slot, req_id);
            return a;
        }
    }
    return NULL;
}

static mcp_app_action_t *action_find_locked(mcp_bus_hub_t *hub, const char *req_id) {
    for (int i = 0; i < MCP_BUS_MAX_APP_ACTIONS; i++) {
        if (hub->actions[i].used && strcmp(hub->actions[i].req_id, req_id) == 0) {
            return &hub->actions[i];
        }
    }
    return NULL;
}

static int action_matches_locked(const mcp_app_action_t *a, const char *req_id,
                                 uint64_t slot_gen) {
    return a->used && a->slot_gen == slot_gen && strcmp(a->req_id, req_id) == 0;
}

static int result_from_settled_locked(const mcp_app_action_t *action, cJSON **out_result,
                                      char *err_msg, size_t err_len) {
    if (action->status == MCP_APP_ACTION_COMPLETED) {
        cJSON *parsed = action->result_json[0] ? cJSON_Parse(action->result_json) : NULL;
        if (parsed && cJSON_IsObject(parsed)) {
            *out_result = parsed;
            return 0;
        }
        if (parsed) cJSON_Delete(parsed);
        cJSON *res = cJSON_CreateObject();
        if (!res) return MCP_RPC_INTERNAL_ERROR;
        cJSON_AddNumberToObject(res, "status", (double)action->status);
        cJSON_AddStringToObject(res, "result_json", action->result_json);
        *out_result = res;
        return 0;
    }
    snprintf(err_msg, err_len, "action %s: %s", mcp_app_action_status_to_str(action->status),
             action->code[0] ? action->code : "rejected");
    return MCP_RPC_TOOL_EXEC_ERROR;
}

static void bridge_clear_mutable_locked(mcp_app_bridge_t *br) {
    br->used = 0;
    br->app_id[0] = '\0';
    br->provider_id[0] = '\0';
    memset(&br->port, 0, sizeof(br->port));
    br->tool_count = 0;
    memset(br->names, 0, sizeof(br->names));
    memset(br->action_ids, 0, sizeof(br->action_ids));
    br->active_calls = 0;
    br->unregistering = 0;
    br->deferred_cleanup = 0;
    /* tool_ctx and bridge_gen stay immutable across recycling. */
}

static int app_tool_ctx_handler(edge_mcp_dispatcher_t *disp, const cJSON *params, void *ctx,
                                cJSON **out_result, char *err_msg, size_t err_len) {
    (void)disp;
    mcp_app_tool_ctx_t *tc = (mcp_app_tool_ctx_t *)ctx;
    if (!tc || !tc->hub || tc->bridge_slot < 0 || tc->bridge_slot >= MCP_BUS_MAX_APP_PROVIDERS ||
        tc->tool_index < 0 || tc->tool_index >= MCP_BUS_MAX_TOOLS_PER_PROVIDER) {
        snprintf(err_msg, err_len, "invalid app tool context");
        return MCP_RPC_INTERNAL_ERROR;
    }
    mcp_bus_hub_t *hub = tc->hub;
    cJSON *empty = NULL;
    const cJSON *arguments = params;
    if (!arguments) {
        empty = cJSON_CreateObject();
        arguments = empty;
    }
    if (!cJSON_IsObject(arguments)) {
        if (empty) cJSON_Delete(empty);
        snprintf(err_msg, err_len, "arguments must be a JSON object");
        return MCP_RPC_INVALID_PARAMS;
    }
    char *args_json = cJSON_PrintUnformatted(arguments);
    if (empty) cJSON_Delete(empty);
    if (!args_json) {
        snprintf(err_msg, err_len, "argument serialization failed");
        return MCP_RPC_INTERNAL_ERROR;
    }

    mcp_app_action_port_t port;
    char app_id[MCP_BUS_MAX_NAME_LEN] = "";
    char action_id[MCP_BUS_MAX_NAME_LEN] = "";
    char req_id[64] = "";
    mcp_app_action_t *action = NULL;
    uint64_t slot_gen = 0;
    uint64_t bridge_gen = 0;
    uv_thread_t self = uv_thread_self();
    uv_mutex_lock(&hub->lock);
    mcp_app_bridge_t *br = &hub->app_bridges[tc->bridge_slot];
    if (!br->used || br->unregistering || !br->port.invoke ||
        (size_t)tc->tool_index >= br->tool_count) {
        uv_mutex_unlock(&hub->lock);
        free(args_json);
        snprintf(err_msg, err_len, "app tool provider is not registered");
        return MCP_RPC_TOOL_EXEC_ERROR;
    }
    port = br->port;
    snprintf(app_id, sizeof(app_id), "%s", br->app_id);
    snprintf(action_id, sizeof(action_id), "%s", br->action_ids[tc->tool_index]);
    uint64_t seq = ++hub->next_action_seq;
    snprintf(req_id, sizeof(req_id), "mcp-%llu", (unsigned long long)seq);
    action = action_alloc_locked(hub, tc->bridge_slot, req_id);
    if (!action) {
        uv_mutex_unlock(&hub->lock);
        free(args_json);
        snprintf(err_msg, err_len, "too many pending app actions");
        return MCP_RPC_TOOL_EXEC_ERROR;
    }
    slot_gen = action->slot_gen;
    bridge_gen = br->bridge_gen;
    action->waiters++;
    action->in_call = 1;
    action->caller_thread = self;
    br->active_calls++;
    uv_mutex_unlock(&hub->lock);

    int can_block = port.can_block ? port.can_block(port.ctx) : 0;
    uint64_t now = port.now_ms ? port.now_ms(port.ctx) : (uint64_t)(uv_hrtime() / 1000000ULL);
    uint64_t deadline = now > UINT64_MAX - MCP_BUS_APP_ACTION_TIMEOUT_MS
                            ? UINT64_MAX
                            : now + MCP_BUS_APP_ACTION_TIMEOUT_MS;
    char reason[128] = "";
    int rc = port.invoke(port.ctx, app_id, action_id, req_id, args_json, deadline, action, reason,
                         sizeof(reason));
    free(args_json);

    uv_mutex_lock(&hub->lock);
    action->in_call = 0;
    br = &hub->app_bridges[tc->bridge_slot];
    if (br->used && br->bridge_gen == bridge_gen) {
        if (br->active_calls > 0) br->active_calls--;
        if (br->deferred_cleanup && br->active_calls == 0) {
            bridge_clear_mutable_locked(br);
        }
    }
    uv_cond_broadcast(&hub->cond);
    if (rc != 0) {
        if (action_matches_locked(action, req_id, slot_gen) &&
            action->status == MCP_APP_ACTION_PENDING) {
            action_settle_locked(action, MCP_APP_ACTION_FAILED,
                                 reason[0] ? reason : "action_invoke_failed", "");
        }
        if (action->waiters > 0) action->waiters--;
        uv_mutex_unlock(&hub->lock);
        snprintf(err_msg, err_len, "%s", reason[0] ? reason : "action invoke rejected");
        return MCP_RPC_TOOL_EXEC_ERROR;
    }
    if (!can_block) {
        if (action->waiters > 0) action->waiters--;
        uv_mutex_unlock(&hub->lock);
        cJSON *res = cJSON_CreateObject();
        if (!res) {
            snprintf(err_msg, err_len, "out of memory");
            return MCP_RPC_INTERNAL_ERROR;
        }
        cJSON_AddStringToObject(res, "req_id", req_id);
        cJSON_AddStringToObject(res, "action_id", action_id);
        cJSON_AddStringToObject(res, "status", "pending");
        *out_result = res;
        return 0;
    }

    uint64_t wait_start = uv_hrtime();
    uint64_t limit_ns = (uint64_t)MCP_BUS_APP_ACTION_TIMEOUT_MS * 1000000ULL;
    while (action_matches_locked(action, req_id, slot_gen) &&
           action->status == MCP_APP_ACTION_PENDING) {
        uint64_t elapsed = uv_hrtime() - wait_start;
        if (elapsed >= limit_ns) {
            action_settle_locked(action, MCP_APP_ACTION_TIMED_OUT, "timeout", "");
            break;
        }
        int wait_rc = uv_cond_timedwait(&hub->cond, &hub->lock, limit_ns - elapsed);
        if (wait_rc != 0 && action_matches_locked(action, req_id, slot_gen) &&
            action->status == MCP_APP_ACTION_PENDING) {
            action_settle_locked(action, MCP_APP_ACTION_TIMED_OUT, "timeout", "");
            break;
        }
    }
    int result_rc;
    if (!action_matches_locked(action, req_id, slot_gen)) {
        snprintf(err_msg, err_len, "action slot lost");
        result_rc = MCP_RPC_TOOL_EXEC_ERROR;
    } else {
        result_rc = result_from_settled_locked(action, out_result, err_msg, err_len);
    }
    if (action->waiters > 0) action->waiters--;
    uv_mutex_unlock(&hub->lock);
    return result_rc;
}

static int bridge_self_active_locked(const mcp_bus_hub_t *hub, int slot, uv_thread_t self) {
    int count = 0;
    for (int i = 0; i < MCP_BUS_MAX_APP_ACTIONS; i++) {
        const mcp_app_action_t *a = &hub->actions[i];
        if (a->used && a->bridge_slot == slot && a->in_call &&
            uv_thread_equal(&a->caller_thread, &self)) {
            count++;
        }
    }
    return count;
}

/* Caller holds hub->lock. Marks the bridge unregistering, settles its
 * pending actions, removes its provider tools, and waits until every active
 * port call has returned before clearing the bridge. */
static void bridge_unregister_slot_locked(mcp_bus_hub_t *hub, int slot) {
    mcp_app_bridge_t *br = &hub->app_bridges[slot];
    uint64_t gen = br->bridge_gen;
    char provider_id[MCP_BUS_MAX_NAME_LEN];
    snprintf(provider_id, sizeof(provider_id), "%s", br->provider_id);
    br->unregistering = 1;
    for (int a = 0; a < MCP_BUS_MAX_APP_ACTIONS; a++) {
        mcp_app_action_t *action = &hub->actions[a];
        if (action->used && action->bridge_slot == slot &&
            action->status == MCP_APP_ACTION_PENDING) {
            action_settle_locked(action, MCP_APP_ACTION_DISCONNECTED, "disconnected", "");
        }
    }
    (void)unregister_provider_locked(hub, provider_id);
    uv_cond_broadcast(&hub->cond);
    for (;;) {
        int self_active = bridge_self_active_locked(hub, slot, uv_thread_self());
        if (br->active_calls <= self_active) break;
        uv_cond_wait(&hub->cond, &hub->lock);
    }
    if (br->used && br->unregistering && br->bridge_gen == gen) {
        if (br->active_calls == 0) {
            bridge_clear_mutable_locked(br);
        } else {
            br->deferred_cleanup = 1;
        }
    }
}

int mcp_bus_register_app_tools(mcp_bus_hub_t *hub, const char *app_id,
                               const mcp_app_tool_t *tools, size_t count,
                               const mcp_app_action_port_t *port) {
    if (!hub || !app_id || !app_id[0] || !tools || count == 0 ||
        count > MCP_BUS_MAX_TOOLS_PER_PROVIDER || !port || !port->invoke) {
        return -1;
    }
    char provider_id[MCP_BUS_MAX_NAME_LEN];
    int pn = snprintf(provider_id, sizeof(provider_id), "app.%s", app_id);
    if (pn <= 0 || (size_t)pn >= sizeof(provider_id)) return -1;
    for (size_t i = 0; i < count; i++) {
        if (!app_tool_prefix_valid(app_id, tools[i].name)) return -1;
        const char *action = tools[i].action_id && tools[i].action_id[0] ? tools[i].action_id
                                                                         : tools[i].name;
        if (strlen(action) >= MCP_BUS_MAX_NAME_LEN) return -1;
        for (size_t j = 0; j < i; j++) {
            if (strcmp(tools[j].name, tools[i].name) == 0) return -1;
        }
    }

    uv_mutex_lock(&hub->lock);
    int old_slot = -1;
    for (int i = 0; i < MCP_BUS_MAX_APP_PROVIDERS; i++) {
        if (hub->app_bridges[i].used && strcmp(hub->app_bridges[i].app_id, app_id) == 0) {
            old_slot = i;
            break;
        }
    }
    if (old_slot >= 0) {
        bridge_unregister_slot_locked(hub, old_slot);
        if (hub->app_bridges[old_slot].used) {
            uv_mutex_unlock(&hub->lock);
            return -1;
        }
    }
    for (size_t p = 0; p < hub->provider_count; p++) {
        if (strcmp(hub->providers[p].provider_id, provider_id) == 0) {
            uv_mutex_unlock(&hub->lock);
            return -1;
        }
        for (size_t t = 0; t < hub->providers[p].tool_count; t++) {
            for (size_t i = 0; i < count; i++) {
                if (strcmp(hub->providers[p].tools[t].name, tools[i].name) == 0) {
                    uv_mutex_unlock(&hub->lock);
                    return -1;
                }
            }
        }
    }
    for (size_t i = 0; i < count; i++) {
        if (edge_mcp_has_tool(hub->disp, tools[i].name)) {
            uv_mutex_unlock(&hub->lock);
            return -1;
        }
    }
    int slot = -1;
    for (int i = 0; i < MCP_BUS_MAX_APP_PROVIDERS; i++) {
        if (!hub->app_bridges[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        uv_mutex_unlock(&hub->lock);
        return -2;
    }
    mcp_app_bridge_t *br = &hub->app_bridges[slot];
    bridge_clear_mutable_locked(br);
    br->bridge_gen++;
    if (br->bridge_gen == 0) br->bridge_gen = 1;
    br->used = 1;
    snprintf(br->app_id, sizeof(br->app_id), "%s", app_id);
    snprintf(br->provider_id, sizeof(br->provider_id), "%s", provider_id);
    br->port = *port;
    br->tool_count = count;
    mcp_provider_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    snprintf(desc.provider_id, sizeof(desc.provider_id), "%s", provider_id);
    snprintf(desc.security_domain, sizeof(desc.security_domain), "%s", "extension_app");
    desc.tool_count = count;
    for (size_t i = 0; i < count; i++) {
        snprintf(br->names[i], sizeof(br->names[i]), "%s", tools[i].name);
        const char *action = tools[i].action_id && tools[i].action_id[0] ? tools[i].action_id
                                                                         : tools[i].name;
        snprintf(br->action_ids[i], sizeof(br->action_ids[i]), "%s", action);
        mcp_provider_tool_t *pt = &desc.tools[i];
        snprintf(pt->name, sizeof(pt->name), "%s", tools[i].name);
        snprintf(pt->description, sizeof(pt->description), "%s",
                 tools[i].description ? tools[i].description : "");
        const char *schema = tools[i].input_schema_json && tools[i].input_schema_json[0]
                                 ? tools[i].input_schema_json
                                 : "{\"type\":\"object\"}";
        snprintf(pt->input_schema_json, sizeof(pt->input_schema_json), "%s", schema);
        pt->security_level = tools[i].security_level;
        pt->interlock_rule = tools[i].interlock_rule;
        pt->local_handler = NULL;
        pt->ctx_handler = app_tool_ctx_handler;
        pt->ctx = &br->tool_ctx[i];
    }
    int rc = register_provider_locked(hub, &desc);
    if (rc != 0) {
        (void)unregister_provider_locked(hub, provider_id);
        bridge_clear_mutable_locked(br);
    }
    uv_mutex_unlock(&hub->lock);
    return rc;
}

int mcp_bus_unregister_app_tools(mcp_bus_hub_t *hub, const char *app_id) {
    if (!hub || !app_id || !app_id[0]) return -1;
    uv_mutex_lock(&hub->lock);
    int slot = -1;
    for (int i = 0; i < MCP_BUS_MAX_APP_PROVIDERS; i++) {
        if (hub->app_bridges[i].used && strcmp(hub->app_bridges[i].app_id, app_id) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        uv_mutex_unlock(&hub->lock);
        return 0;
    }
    bridge_unregister_slot_locked(hub, slot);
    uv_mutex_unlock(&hub->lock);
    return 0;
}

void mcp_app_action_settle(mcp_app_action_t *action, const char *req_id, int ok,
                           const char *code, const char *result_json) {
    if (!action || !action->hub) return;
    mcp_bus_hub_t *hub = action->hub;
    uv_mutex_lock(&hub->lock);
    if (!action->used || action->status != MCP_APP_ACTION_PENDING || !req_id ||
        strcmp(action->req_id, req_id) != 0) {
        uv_mutex_unlock(&hub->lock);
        return;
    }
    mcp_app_action_status_t status = ok ? MCP_APP_ACTION_COMPLETED : MCP_APP_ACTION_FAILED;
    if (!ok && code && strcmp(code, "stale") == 0 && result_json) {
        if (strstr(result_json, "deadline exceeded")) {
            status = MCP_APP_ACTION_TIMED_OUT;
        } else if (strstr(result_json, "disconnected")) {
            status = MCP_APP_ACTION_DISCONNECTED;
        }
    }
    action_settle_locked(action, status, code, status == MCP_APP_ACTION_COMPLETED ||
                                                         status == MCP_APP_ACTION_FAILED
                                                     ? result_json
                                                     : "");
    uv_mutex_unlock(&hub->lock);
}

int mcp_bus_get_app_action_result(mcp_bus_hub_t *hub, const char *req_id,
                                  mcp_app_action_result_t *out) {
    if (!hub || !req_id || !out) return -1;
    uv_mutex_lock(&hub->lock);
    mcp_app_action_t *action = action_find_locked(hub, req_id);
    if (!action) {
        uv_mutex_unlock(&hub->lock);
        return -1;
    }
    action_copy_locked(action, out);
    uv_mutex_unlock(&hub->lock);
    return 0;
}

int mcp_bus_wait_app_action_result(mcp_bus_hub_t *hub, const char *req_id, uint64_t timeout_ms,
                                   mcp_app_action_result_t *out) {
    if (!hub || !req_id || !out) return -1;
    uint64_t start = uv_hrtime();
    uint64_t limit_ns = timeout_ms > UINT64_MAX / 1000000ULL ? UINT64_MAX
                                                             : timeout_ms * 1000000ULL;
    uv_mutex_lock(&hub->lock);
    mcp_app_action_t *action = action_find_locked(hub, req_id);
    if (!action) {
        uv_mutex_unlock(&hub->lock);
        return -1;
    }
    uint64_t slot_gen = action->slot_gen;
    action->waiters++;
    int timed_out = 0;
    while (action_matches_locked(action, req_id, slot_gen) &&
           action->status == MCP_APP_ACTION_PENDING) {
        uint64_t elapsed = uv_hrtime() - start;
        if (elapsed >= limit_ns) {
            action_settle_locked(action, MCP_APP_ACTION_TIMED_OUT, "timeout", "");
            timed_out = 1;
            break;
        }
        uint64_t remain_ns = limit_ns - elapsed;
        int rc = uv_cond_timedwait(&hub->cond, &hub->lock, remain_ns);
        if (rc != 0 && action_matches_locked(action, req_id, slot_gen) &&
            action->status == MCP_APP_ACTION_PENDING) {
            action_settle_locked(action, MCP_APP_ACTION_TIMED_OUT, "timeout", "");
            timed_out = 1;
            break;
        }
    }
    int found = action_matches_locked(action, req_id, slot_gen);
    if (found) action_copy_locked(action, out);
    if (action->waiters > 0) action->waiters--;
    uv_mutex_unlock(&hub->lock);
    return found ? (timed_out ? -2 : 0) : -1;
}

const char *mcp_app_action_status_to_str(mcp_app_action_status_t status) {
    switch (status) {
    case MCP_APP_ACTION_PENDING: return "pending";
    case MCP_APP_ACTION_COMPLETED: return "completed";
    case MCP_APP_ACTION_FAILED: return "failed";
    case MCP_APP_ACTION_TIMED_OUT: return "timed_out";
    case MCP_APP_ACTION_DISCONNECTED: return "disconnected";
    default: return "unknown";
    }
}

const char *mcp_security_level_to_str(mcp_security_level_t level) {
    switch (level) {
    case MCP_SEC_L0_SAFE_READ: return "L0_SAFE_READ";
    case MCP_SEC_L1_PARAM_TUNING: return "L1_PARAM_TUNING";
    case MCP_SEC_L2_CRITICAL_ACTION: return "L2_CRITICAL_ACTION";
    case MCP_SEC_L3_SYSTEM_CRITICAL: return "L3_SYSTEM_CRITICAL";
    default: return "UNKNOWN";
    }
}

/* ---------------- Built-in MCP Tool Callbacks ---------------- */

static int handle_bus_register_provider(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len) {
    (void)disp;
    if (!params) {
        snprintf(err_msg, err_len, "Missing params for mcp_register_provider");
        return MCP_RPC_INVALID_PARAMS;
    }
    const cJSON *pid_item = cJSON_GetObjectItem(params, "provider_id");
    if (!pid_item || !cJSON_IsString(pid_item)) {
        snprintf(err_msg, err_len, "Missing 'provider_id' string");
        return MCP_RPC_INVALID_PARAMS;
    }

    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "provider_id", pid_item->valuestring);
    cJSON_AddStringToObject(res, "status", "REGISTERED");
    cJSON_AddNumberToObject(res, "code", 0);

    *out_result = res;
    return 0;
}

static int handle_bus_unregister_provider(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len) {
    (void)disp;
    if (!params) {
        snprintf(err_msg, err_len, "Missing params for mcp_unregister_provider");
        return MCP_RPC_INVALID_PARAMS;
    }
    const cJSON *pid_item = cJSON_GetObjectItem(params, "provider_id");
    if (!pid_item || !cJSON_IsString(pid_item)) {
        snprintf(err_msg, err_len, "Missing 'provider_id' string");
        return MCP_RPC_INVALID_PARAMS;
    }

    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "provider_id", pid_item->valuestring);
    cJSON_AddStringToObject(res, "status", "UNREGISTERED");

    *out_result = res;
    return 0;
}

static int handle_bus_get_audit_logs(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len) {
    (void)disp; (void)err_msg; (void)err_len;
    int limit = 20;
    if (params) {
        const cJSON *l = cJSON_GetObjectItem(params, "limit");
        if (l && cJSON_IsNumber(l) && l->valueint > 0) {
            limit = l->valueint;
        }
    }

    cJSON *res = cJSON_CreateObject();
    cJSON *logs_arr = cJSON_CreateArray();
    cJSON_AddNumberToObject(res, "requested_limit", limit);
    cJSON_AddItemToObject(res, "audit_records", logs_arr);

    *out_result = res;
    return 0;
}

static int handle_bus_query_security_policy(edge_mcp_dispatcher_t *disp, const cJSON *params, cJSON **out_result, char *err_msg, size_t err_len) {
    (void)disp; (void)params; (void)err_msg; (void)err_len;
    cJSON *res = cJSON_CreateObject();
    cJSON *levels = cJSON_CreateArray();
    cJSON_AddItemToArray(levels, cJSON_CreateString("L0_SAFE_READ: Read-only telemetry, zero risk pass-through"));
    cJSON_AddItemToArray(levels, cJSON_CreateString("L1_PARAM_TUNING: Parameter adjustments with boundary checks"));
    cJSON_AddItemToArray(levels, cJSON_CreateString("L2_CRITICAL_ACTION: Breaker/PCS control with Five-Anti interlock"));
    cJSON_AddItemToArray(levels, cJSON_CreateString("L3_SYSTEM_CRITICAL: DFU/Reset requiring dual authorization"));
    cJSON_AddItemToObject(res, "privilege_levels", levels);

    cJSON *five_anti = cJSON_CreateArray();
    cJSON_AddItemToArray(five_anti, cJSON_CreateString("Rule 1: Prevent opening/closing disconnector under load (I > 0.5A)"));
    cJSON_AddItemToArray(five_anti, cJSON_CreateString("Rule 2: Prevent closing earth-switch on live line (U > 10.0V)"));
    cJSON_AddItemToArray(five_anti, cJSON_CreateString("Rule 3: Prevent closing breaker with earth-switch connected"));
    cJSON_AddItemToArray(five_anti, cJSON_CreateString("Rule 4: Prevent misoperation of circuit breaker"));
    cJSON_AddItemToArray(five_anti, cJSON_CreateString("Rule 5: Prevent unauthorized entry into live compartment"));
    cJSON_AddItemToObject(res, "five_anti_rules", five_anti);

    *out_result = res;
    return 0;
}
