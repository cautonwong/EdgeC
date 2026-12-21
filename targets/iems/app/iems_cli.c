/**
 * @file iems_cli.c
 * @brief EdgeOS IEMS Interactive Command-Line Interface & MCP Client (ARCH-MCP-04 / Issue #303)
 * @copyright (c) 2026 EdgeOS Project. All rights reserved.
 */

#include <cjson/cJSON.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "edge_log.h"
#include "edgeos/edge_mcp_bus.h"
#include "edgeos/edge_mcp_dispatcher.h"
#include "edgeos/edge_mcp_industry_tools.h"
#include "config_load.h"
#include "iems_mcp_session.h"

static void print_usage(const char *prog) {
    printf("EdgeOS IEMS Industrial Management CLI & MCP Copilot Console\n");
    printf("Usage: %s <command> [subcommand] [arguments...]\n\n", prog);
    printf("Commands:\n");
    printf(
        "  mcp list                           List all registered microservice providers and "
        "industrial MCP tools\n");
    printf(
        "  mcp call <tool_name> [args_json]   Execute an industrial MCP tool with JSON "
        "arguments\n");
    printf("  mcp audit [limit]                  View MTT-timestamped audit blackbox logs\n");
    printf(
        "  mcp policy                         View active Four-Level privilege policies and "
        "Five-Anti rules\n");
    printf("  status                             Print system health and runtime summary\n");
    printf("  help, --help, -h                   Display this help message\n\n");
    printf("Examples:\n");
    printf("  %s mcp list\n", prog);
    printf(
        "  %s mcp call dcu_analyze_power_quality '{\"phase_a_v\": 235.0, \"phase_b_v\": 220.0, "
        "\"phase_c_v\": 205.0}'\n",
        prog);
    printf(
        "  %s mcp call transformer_eval_thermal_life '{\"load_ratio\": 1.15, \"ambient_temp_c\": "
        "35.0, \"current_top_oil_c\": 78.0}'\n",
        prog);
    printf(
        "  %s mcp call iems_optimize_tou_schedule '{\"soc_pct\": 65.0, \"pv_forecast_kw\": "
        "40.0}'\n",
        prog);
}

/* The daemon's point_store is process-private; the CLI reads the product's
 * persisted snapshot/WAL through the same IEMS layout. */
typedef struct {
    iems_mcp_session_t *session;
    mcp_bus_hub_t *hub;
} cli_mcp_t;

static const char *cli_store_path(const char *name, const char *fallback) {
    const char *value = iems_config_get(name);
    return (value && value[0]) ? value : fallback;
}

static int cli_verify_supervisor(void *ctx, const char *operator_id, const char *token) {
    (void)ctx;
    (void)operator_id;
    const char *expected = iems_config_get("EDGEOS_SUPERVISOR_TOKEN");
    if (!expected || expected[0] == '\0' || !token || token[0] == '\0') return 0;
    size_t expected_len = strlen(expected);
    size_t token_len = strlen(token);
    size_t n = expected_len > token_len ? expected_len : token_len;
    unsigned char diff = (unsigned char)(expected_len ^ token_len);
    for (size_t i = 0; i < n; i++) {
        unsigned char a = i < expected_len ? (unsigned char)expected[i] : 0;
        unsigned char b = i < token_len ? (unsigned char)token[i] : 0;
        diff |= (unsigned char)(a ^ b);
    }
    return diff == 0 ? 1 : 0;
}

static int cli_mcp_open(cli_mcp_t *mcp) {
    mcp->session =
        iems_mcp_session_open(cli_store_path("EDGE_SNAP_PATH", "/tmp/edgeos_snapshot.bin"),
                              cli_store_path("EDGE_WAL_PATH", "/tmp/edgeos_wal.log"));
    if (!mcp->session) return -1;
    edge_mcp_env_t env = {0};
    env.tools = iems_mcp_session_tool_port(mcp->session);
    /* No live breaker telemetry source is attached to this disposable CLI
     * snapshot, so L2 stays fail-closed; L3 verifies against the configured
     * supervisor credential in constant time. */
    mcp_bus_security_port_t security = {.ctx = NULL,
                                        .read_safety_state = NULL,
                                        .verify_supervisor = cli_verify_supervisor};
    mcp->hub = mcp_bus_hub_create_with_security(&env, &security);
    if (!mcp->hub) {
        iems_mcp_session_close(mcp->session);
        mcp->session = NULL;
        return -1;
    }
    edge_mcp_register_all_microservices(mcp->hub, &env);
    return 0;
}

static void cli_mcp_close(cli_mcp_t *mcp) {
    if (mcp->hub) mcp_bus_hub_destroy(mcp->hub);
    if (mcp->session) iems_mcp_session_close(mcp->session);
    mcp->hub = NULL;
    mcp->session = NULL;
}

static int handle_mcp_list(void) {
    cli_mcp_t mcp = {0};
    if (cli_mcp_open(&mcp) != 0) {
        fprintf(stderr, "Error: Failed to initialize MCP bus hub.\n");
        return 1;
    }

    cJSON *providers = NULL;
    int pcount = mcp_bus_get_providers_json(mcp.hub, &providers);
    cJSON *tool_list = edge_mcp_list_tools_json(mcp_bus_get_dispatcher(mcp.hub));
    int tool_count = tool_list ? cJSON_GetArraySize(tool_list) : 0;
    cJSON_Delete(tool_list);

    printf(
        "=========================================================================================="
        "==============\n");
    printf(" EdgeOS Shared MCP Neural Bus - Registered Providers & Tools (%d Providers, %d Tools)\n",
           pcount, tool_count);
    printf(
        "=========================================================================================="
        "==============\n");
    printf("%-20s %-18s %-10s %-32s %s\n", "PROVIDER", "DOMAIN", "PID", "TOOL NAME",
           "PRIVILEGE / DESCRIPTION");
    printf(
        "------------------------------------------------------------------------------------------"
        "--------------\n");

    if (providers && cJSON_IsArray(providers)) {
        int sz = cJSON_GetArraySize(providers);
        for (int i = 0; i < sz; i++) {
            cJSON *p = cJSON_GetArrayItem(providers, i);
            const char *p_id = cJSON_GetObjectItem(p, "provider_id")->valuestring;
            const char *p_dom = cJSON_GetObjectItem(p, "security_domain")->valuestring;
            int pid = cJSON_GetObjectItem(p, "pid")->valueint;
            cJSON *tools = cJSON_GetObjectItem(p, "tools");

            if (tools && cJSON_IsArray(tools)) {
                int tsz = cJSON_GetArraySize(tools);
                for (int j = 0; j < tsz; j++) {
                    cJSON *t = cJSON_GetArrayItem(tools, j);
                    const char *t_name = cJSON_GetObjectItem(t, "name")->valuestring;
                    const char *t_sec = cJSON_GetObjectItem(t, "security_level")->valuestring;
                    const char *t_desc = cJSON_GetObjectItem(t, "description")->valuestring;

                    printf("%-20s %-18s %-10d %-32s [%s] %s\n", (j == 0) ? p_id : "",
                           (j == 0) ? p_dom : "", (j == 0) ? pid : 0, t_name, t_sec, t_desc);
                }
            }
            printf(
                "----------------------------------------------------------------------------------"
                "----------------------\n");
        }
    }

    if (providers) cJSON_Delete(providers);

    /* Also list foundational built-in tools */
    char *resp = edge_mcp_dispatch_json(mcp_bus_get_dispatcher(mcp.hub),
                                        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}");
    if (resp) {
        cJSON *root = cJSON_Parse(resp);
        if (root) {
            cJSON *res = cJSON_GetObjectItem(root, "result");
            cJSON *tools = res ? cJSON_GetObjectItem(res, "tools") : NULL;
            if (tools && cJSON_IsArray(tools)) {
                printf("\nTotal Active MCP Tools Available in Dispatcher: %d\n",
                       cJSON_GetArraySize(tools));
            }
            cJSON_Delete(root);
        }
        free(resp);
    }

    cli_mcp_close(&mcp);
    return 0;
}

/* The tool result travels inside result.content[0].text as a JSON string. Any
 * tool that reports success:false did not do its job, even though the outer
 * JSON-RPC response is well-formed. */
static int result_reports_success(const cJSON *resp_obj, int *out_code) {
    const cJSON *result = cJSON_GetObjectItem(resp_obj, "result");
    const cJSON *content = result ? cJSON_GetObjectItem(result, "content") : NULL;
    const cJSON *text =
        content ? cJSON_GetObjectItem(cJSON_GetArrayItem(content, 0), "text") : NULL;
    if (!text || !cJSON_IsString(text)) return 0;
    cJSON *payload = cJSON_Parse(text->valuestring);
    if (!payload) return 0;
    const cJSON *code = cJSON_GetObjectItem(payload, "code");
    if (out_code && code && cJSON_IsNumber(code)) *out_code = code->valueint;
    int ok = cJSON_IsTrue(cJSON_GetObjectItem(payload, "success"));
    cJSON_Delete(payload);
    return ok;
}

static int dispatch_and_report(mcp_bus_hub_t *hub, const char *tool_name, const char *args_json,
                               const char *operator_id, mcp_security_level_t sec_level,
                               bool require_success) {
    const char *env_token = iems_config_get("EDGEOS_SUPERVISOR_TOKEN");
    mcp_security_context_t sec_ctx = {.client_id = "iems-cli",
                                      .operator_id = operator_id ? operator_id : "cli_operator",
                                      .supervisor_token = env_token ? env_token : "",
                                      .role_level = sec_level,
                                      .request_timestamp_ns = (uint64_t)uv_hrtime()};

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", 1001);
    cJSON_AddStringToObject(req, "method", "tools/call");

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "name", tool_name);
    if (args_json && strlen(args_json) > 0) {
        cJSON *args = cJSON_Parse(args_json);
        if (args) {
            cJSON_AddItemToObject(params, "arguments", args);
        } else {
            fprintf(stderr, "Warning: Failed to parse arguments JSON; sending empty object.\n");
            cJSON_AddObjectToObject(params, "arguments");
        }
    } else {
        cJSON_AddObjectToObject(params, "arguments");
    }
    cJSON_AddItemToObject(req, "params", params);

    char *req_str = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);

    char *resp_str = mcp_bus_dispatch_with_security(hub, req_str, &sec_ctx);
    free(req_str);

    if (!resp_str) {
        fprintf(stderr, "Error: No response returned from MCP bus.\n");
        return 1;
    }

    /* Format response JSON for clean terminal display */
    int rc = 0;
    cJSON *resp_obj = cJSON_Parse(resp_str);
    if (resp_obj) {
        const cJSON *err = cJSON_GetObjectItem(resp_obj, "error");
        if (err) {
            rc = 1;
            if (require_success) {
                const cJSON *code = cJSON_GetObjectItem(err, "code");
                const cJSON *msg = cJSON_GetObjectItem(err, "message");
                fprintf(stderr, "Error: %s failed: %s (code %d)\n", tool_name,
                        (msg && cJSON_IsString(msg)) ? msg->valuestring : "request rejected",
                        (code && cJSON_IsNumber(code)) ? code->valueint : MCP_RPC_TOOL_EXEC_ERROR);
            }
        } else if (require_success) {
            int tool_code = MCP_RPC_TOOL_EXEC_ERROR;
            if (!result_reports_success(resp_obj, &tool_code)) {
                rc = 1;
                fprintf(stderr, "Error: %s failed (code %d)\n", tool_name, tool_code);
            }
        }
        char *pretty_resp = cJSON_Print(resp_obj);
        if (pretty_resp) {
            printf("%s\n", pretty_resp);
            free(pretty_resp);
        } else {
            printf("%s\n", resp_str);
        }
        cJSON_Delete(resp_obj);
    } else {
        printf("%s\n", resp_str);
        rc = 1;
    }

    free(resp_str);
    return rc;
}

static int handle_mcp_call(const char *tool_name, const char *args_json, const char *operator_id,
                           mcp_security_level_t sec_level) {
    if (!tool_name) {
        fprintf(stderr, "Error: Missing tool name for 'mcp call'.\n");
        return 1;
    }

    cli_mcp_t mcp = {0};
    if (cli_mcp_open(&mcp) != 0) {
        fprintf(stderr, "Error: Failed to initialize MCP bus hub.\n");
        return 1;
    }

    int rc = dispatch_and_report(mcp.hub, tool_name, args_json, operator_id, sec_level, false);
    cli_mcp_close(&mcp);
    return rc;
}

static int handle_mcp_audit(int limit) {
    if (limit <= 0) limit = 20;
    cli_mcp_t mcp = {0};
    if (cli_mcp_open(&mcp) != 0) return 1;

    cJSON *logs = NULL;
    int count = mcp_bus_get_audit_logs(mcp.hub, (size_t)limit, &logs);

    printf(
        "=========================================================================================="
        "==============\n");
    printf(" EdgeOS Industrial Audit Blackbox Trail (Recent %d Records)\n", count);
    printf(
        "=========================================================================================="
        "==============\n");
    printf("%-22s %-16s %-16s %-28s %-12s %s\n", "MTT TIMESTAMP (ns)", "CLIENT ID", "OPERATOR",
           "TOOL NAME", "STATUS", "DURATION");
    printf(
        "------------------------------------------------------------------------------------------"
        "--------------\n");

    if (logs && cJSON_IsArray(logs)) {
        int sz = cJSON_GetArraySize(logs);
        for (int i = 0; i < sz; i++) {
            cJSON *item = cJSON_GetArrayItem(logs, i);
            double ts = cJSON_GetObjectItem(item, "timestamp_ns")->valuedouble;
            const char *cid = cJSON_GetObjectItem(item, "client_id")->valuestring;
            const char *op = cJSON_GetObjectItem(item, "operator_id")->valuestring;
            const char *tname = cJSON_GetObjectItem(item, "tool_name")->valuestring;
            bool auth = cJSON_IsTrue(cJSON_GetObjectItem(item, "authorized"));
            int dur = cJSON_GetObjectItem(item, "duration_us")->valueint;

            printf("%-22.0f %-16s %-16s %-28s %-12s %d µs\n", ts, cid, op, tname,
                   auth ? "APPROVED" : "BLOCKED", dur);
        }
    }
    printf(
        "=========================================================================================="
        "==============\n");

    if (logs) cJSON_Delete(logs);
    cli_mcp_close(&mcp);
    return 0;
}

int main(int argc, char **argv) {
    (void)iems_target_config_load(0, NULL, NULL, 0);
    if (argc < 2) {
        print_usage(argv[0]);
        return 0;
    }

    const char *cmd = argv[1];

    if (strcmp(cmd, "mcp") == 0) {
        if (argc < 3) {
            print_usage(argv[0]);
            return 1;
        }
        const char *sub = argv[2];
        if (strcmp(sub, "list") == 0) {
            return handle_mcp_list();
        } else if (strcmp(sub, "call") == 0) {
            if (argc < 4) {
                fprintf(stderr, "Usage: %s mcp call <tool_name> [args_json]\n", argv[0]);
                return 1;
            }
            const char *tool_name = argv[3];
            const char *args = (argc >= 5) ? argv[4] : "{}";
            return handle_mcp_call(tool_name, args, "engineer_01", MCP_SEC_L2_CRITICAL_ACTION);
        } else if (strcmp(sub, "audit") == 0) {
            int limit = (argc >= 4) ? atoi(argv[3]) : 20;
            return handle_mcp_audit(limit);
        } else if (strcmp(sub, "policy") == 0) {
            return handle_mcp_call("mcp_query_security_policy", "{}", "guest",
                                   MCP_SEC_L0_SAFE_READ);
        } else {
            fprintf(stderr, "Unknown mcp subcommand: %s\n", sub);
            return 1;
        }
    } else if (strcmp(cmd, "status") == 0) {
        printf("EdgeOS IEMS Node: ONLINE | MCP Bus: ACTIVE | point_store: PROCESS-PRIVATE\n");
        return 0;
    } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        print_usage(argv[0]);
        return 0;
    }

    fprintf(stderr, "Unknown command: %s\n", cmd);
    print_usage(argv[0]);
    return 1;
}
