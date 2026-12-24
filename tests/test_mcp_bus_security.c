/**
 * @file test_mcp_bus_security.c
 * @brief 共享 MCP 工业神经总线与五防安全仲裁门禁单元测试 (ARCH-MCP-02 / Issue #297)
 */

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "edgeos/edge_mcp_bus.h"
#include "edgeos/edge_mcp_dispatcher.h"

static int mock_transformer_tool_handler(edge_mcp_dispatcher_t *disp, const cJSON *params,
                                         cJSON **out_result, char *err_msg, size_t err_len) {
    (void)disp;
    (void)err_msg;
    (void)err_len;
    cJSON *res = cJSON_CreateObject();
    cJSON_AddNumberToObject(res, "hotspot_temp_c", 88.5);
    cJSON_AddNumberToObject(res, "aging_factor_faa", 1.05);
    cJSON_AddNumberToObject(res, "remaining_life_years", 28.4);
    if (params) {
        cJSON_AddStringToObject(res, "echo_params", "OK");
    }
    *out_result = res;
    return 0;
}

static int mock_breaker_action_handler(edge_mcp_dispatcher_t *disp, const cJSON *params,
                                       cJSON **out_result, char *err_msg, size_t err_len) {
    (void)disp;
    (void)err_msg;
    (void)err_len;
    (void)params;
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "action_status", "EXECUTED");
    cJSON_AddStringToObject(res, "breaker_state", "OPEN");
    *out_result = res;
    return 0;
}

static void test_mcp_bus_create_and_destroy(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    assert_non_null(mcp_bus_get_dispatcher(hub));

    /* 验证核心管理方法已就绪 */
    char *resp = edge_mcp_dispatch_json(mcp_bus_get_dispatcher(hub),
                                        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}");
    assert_non_null(resp);
    assert_non_null(strstr(resp, "mcp_register_provider"));
    assert_non_null(strstr(resp, "mcp_unregister_provider"));
    assert_non_null(strstr(resp, "mcp_get_audit_logs"));
    assert_non_null(strstr(resp, "mcp_query_security_policy"));
    free(resp);

    mcp_bus_hub_destroy(hub);
}

static void test_mcp_bus_dynamic_provider_registration(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);

    mcp_provider_desc_t provider = {
        .provider_id = "transformer_service",
        .pid = 12345,
        .security_domain = "grid_distribution",
        .tool_count = 2,
        .client_fd = 10,
        .tools = {{.name = "transformer_eval_thermal_life",
                   .description = "Evaluates transformer thermal life",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L0_SAFE_READ,
                   .interlock_rule = MCP_INTERLOCK_RULE_NONE,
                   .local_handler = mock_transformer_tool_handler},
                  {.name = "transformer_trip_breaker",
                   .description = "Trip 10kV breaker",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_LOAD_DISCONNECT,
                   .local_handler = mock_breaker_action_handler}}};

    /* 注册 Provider */
    int ret = mcp_bus_register_provider(hub, &provider);
    assert_int_equal(ret, 0);

    /* 验证 Provider 列表 */
    cJSON *providers_json = NULL;
    int p_count = mcp_bus_get_providers_json(hub, &providers_json);
    assert_int_equal(p_count, 1);
    assert_non_null(providers_json);
    char *p_str = cJSON_PrintUnformatted(providers_json);
    assert_non_null(strstr(p_str, "transformer_service"));
    assert_non_null(strstr(p_str, "transformer_eval_thermal_life"));
    free(p_str);
    cJSON_Delete(providers_json);

    /* 验证动态调用工具 */
    mcp_security_context_t sec_ctx = {
        .client_id = "test_agent", .operator_id = "op_01", .role_level = MCP_SEC_L0_SAFE_READ};

    char *call_resp = mcp_bus_dispatch_with_security(
        hub,
        "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"transformer_eval_thermal_life\",\"arguments\":{}}}",
        &sec_ctx);
    assert_non_null(call_resp);
    assert_non_null(strstr(call_resp, "hotspot_temp_c"));
    free(call_resp);

    /* 注销 Provider */
    ret = mcp_bus_unregister_provider(hub, "transformer_service");
    assert_int_equal(ret, 0);

    p_count = mcp_bus_get_providers_json(hub, &providers_json);
    assert_int_equal(p_count, 0);
    cJSON_Delete(providers_json);

    mcp_bus_hub_destroy(hub);
}

static void test_mcp_bus_l0_safe_read_passthrough(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);

    mcp_security_context_t sec_ctx = {
        .client_id = "guest_copilot", .operator_id = "guest", .role_level = MCP_SEC_L0_SAFE_READ};

    /* L0 只读工具 (datahub_read_tags) 直接放行 */
    char *resp = mcp_bus_dispatch_with_security(hub,
                                                "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/"
                                                "call\",\"params\":{\"name\":\"datahub_read_tags\","
                                                "\"arguments\":{\"tag_ids\":[1001, 1002]}}}",
                                                &sec_ctx);
    assert_non_null(resp);
    assert_null(strstr(resp, "error"));
    assert_non_null(strstr(resp, "tags"));
    free(resp);

    mcp_bus_hub_destroy(hub);
}

static void test_mcp_bus_l1_param_tuning_boundary_checks(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);

    mcp_security_context_t low_sec = {
        .client_id = "unauth_client", .role_level = MCP_SEC_L0_SAFE_READ /* 权限不足 (L0 < L1) */
    };

    /* 权限不足时拦截 */
    char *resp = mcp_bus_dispatch_with_security(hub,
                                                "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/"
                                                "call\",\"params\":{\"name\":\"datahub_write_tag\","
                                                "\"arguments\":{\"tag_id\":1001,\"value\":220.0}}}",
                                                &low_sec);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    assert_non_null(strstr(resp, "Privilege Insufficient"));
    free(resp);

    /* 权限足够时 (L1) 放行 */
    mcp_security_context_t ok_sec = {.client_id = "auth_tuning_agent",
                                     .role_level = MCP_SEC_L1_PARAM_TUNING};
    resp = mcp_bus_dispatch_with_security(hub,
                                          "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/"
                                          "call\",\"params\":{\"name\":\"datahub_write_tag\","
                                          "\"arguments\":{\"tag_id\":1001,\"value\":220.0}}}",
                                          &ok_sec);
    assert_non_null(resp);
    assert_null(strstr(resp, "Privilege Insufficient"));
    assert_non_null(strstr(resp, "written_value"));
    free(resp);

    mcp_bus_hub_destroy(hub);
}

typedef struct {
    mcp_bus_safety_state_t state;
    int rc;
} mock_safety_t;

static int mock_read_safety_state(void *ctx, mcp_bus_safety_state_t *out) {
    mock_safety_t *m = (mock_safety_t *)ctx;
    if (!m || m->rc != 0) return m ? m->rc : -1;
    *out = m->state;
    return 0;
}

static int mock_verify_supervisor(void *ctx, const char *operator_id, const char *token) {
    (void)ctx;
    (void)operator_id;
    return (token && strcmp(token, "VALID-SUPERVISOR-TOKEN") == 0) ? 1 : 0;
}

static void test_mcp_bus_l2_five_anti_interlock_enforcement(void **state) {
    (void)state;
    mock_safety_t safety = {0};
    mcp_bus_security_port_t port = {.ctx = &safety,
                                    .read_safety_state = mock_read_safety_state,
                                    .verify_supervisor = mock_verify_supervisor};
    mcp_bus_hub_t *hub = mcp_bus_hub_create_with_security(NULL, &port);

    mcp_provider_desc_t provider = {
        .provider_id = "grid_breaker_driver",
        .tool_count = 3,
        .tools = {{.name = "breaker_operate_disconnector",
                   .description = "Open/close knife disconnector",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_LOAD_DISCONNECT,
                   .local_handler = mock_breaker_action_handler},
                  {.name = "breaker_operate_earth_switch",
                   .description = "Close grounding earth switch",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_LIVE_EARTHING,
                   .local_handler = mock_breaker_action_handler},
                  {.name = "breaker_close_main_breaker",
                   .description = "Close main 10kV circuit breaker",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_EARTHED_CLOSING,
                   .local_handler = mock_breaker_action_handler}}};
    mcp_bus_register_provider(hub, &provider);

    mcp_security_context_t sec_ctx = {.client_id = "scada_control_agent",
                                      .operator_id = "engineer_wkt",
                                      .role_level = MCP_SEC_L2_CRITICAL_ACTION};

    /* 测试 1: 五防规则 1 只信遥测端口，忽略调用方 JSON 伪造值 */
    safety.state = (mcp_bus_safety_state_t){.valid_mask = MCP_SAFETY_LOAD_CURRENT,
                                              .load_current_a = 15.0};
    char *resp = mcp_bus_dispatch_with_security(
        hub,
        "{\"jsonrpc\":\"2.0\",\"id\":100,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"breaker_operate_disconnector\",\"arguments\":{\"load_"
        "current_a\":0.0,\"target_state\":\"OPEN\"}}}",
        &sec_ctx);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32001"));
    assert_non_null(strstr(resp, "Five-Anti Violation [Rule 1]"));
    free(resp);

    /* 缺字段或端口不可用 -> fail-closed */
    safety.state = (mcp_bus_safety_state_t){.valid_mask = 0};
    resp = mcp_bus_dispatch_with_security(
        hub,
        "{\"jsonrpc\":\"2.0\",\"id\":101,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"breaker_operate_disconnector\",\"arguments\":{\"load_"
        "current_a\":0.0,\"target_state\":\"OPEN\"}}}",
        &sec_ctx);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32001"));
    assert_non_null(strstr(resp, "Safety telemetry unavailable"));
    free(resp);

    safety.rc = -1;
    resp = mcp_bus_dispatch_with_security(
        hub,
        "{\"jsonrpc\":\"2.0\",\"id\":102,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"breaker_operate_disconnector\",\"arguments\":{}}}",
        &sec_ctx);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "Safety telemetry unavailable"));
    free(resp);
    safety.rc = 0;

    /* 遥测负荷归零 -> 放行，即使调用方参数伪造高负荷 */
    safety.state = (mcp_bus_safety_state_t){.valid_mask = MCP_SAFETY_LOAD_CURRENT,
                                              .load_current_a = 0.0};
    resp = mcp_bus_dispatch_with_security(
        hub,
        "{\"jsonrpc\":\"2.0\",\"id\":103,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"breaker_operate_disconnector\",\"arguments\":{\"load_"
        "current_a\":99.0,\"target_state\":\"OPEN\"}}}",
        &sec_ctx);
    assert_non_null(resp);
    assert_null(strstr(resp, "Five-Anti Violation"));
    assert_non_null(strstr(resp, "EXECUTED"));
    free(resp);

    /* 测试 2: 五防规则 2 - 带电合接地刀闸 (U = 220.0V > 10V) -> 必须阻断 */
    safety.state = (mcp_bus_safety_state_t){.valid_mask = MCP_SAFETY_BUS_VOLTAGE,
                                              .bus_voltage_v = 220.0};
    resp = mcp_bus_dispatch_with_security(hub,
                                          "{\"jsonrpc\":\"2.0\",\"id\":104,\"method\":\"tools/"
                                          "call\",\"params\":{\"name\":\"breaker_operate_earth_"
                                          "switch\",\"arguments\":{}}}",
                                          &sec_ctx);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32001"));
    assert_non_null(strstr(resp, "Five-Anti Violation [Rule 2]"));
    free(resp);

    /* 测试 3: 五防规则 3 - 带接地刀闸合断路器 -> 必须阻断 */
    safety.state = (mcp_bus_safety_state_t){.valid_mask = MCP_SAFETY_EARTHED,
                                              .is_earthed = true};
    resp = mcp_bus_dispatch_with_security(hub,
                                          "{\"jsonrpc\":\"2.0\",\"id\":105,\"method\":\"tools/"
                                          "call\",\"params\":{\"name\":\"breaker_close_main_"
                                          "breaker\",\"arguments\":{}}}",
                                          &sec_ctx);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32001"));
    assert_non_null(strstr(resp, "Five-Anti Violation [Rule 3]"));
    free(resp);

    /* 无注入端口时 L2 同样 fail-closed */
    mcp_bus_hub_t *no_port_hub = mcp_bus_hub_create(NULL);
    mcp_bus_register_provider(no_port_hub, &provider);
    resp = mcp_bus_dispatch_with_security(
        no_port_hub,
        "{\"jsonrpc\":\"2.0\",\"id\":106,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"breaker_operate_disconnector\",\"arguments\":{\"load_"
        "current_a\":0.0}}}",
        &sec_ctx);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "Safety telemetry unavailable"));
    free(resp);
    mcp_bus_hub_destroy(no_port_hub);

    mcp_bus_hub_destroy(hub);
}

static void test_mcp_bus_l3_dual_authorization_requirement(void **state) {
    (void)state;
    mcp_bus_security_port_t port = {.ctx = NULL,
                                    .read_safety_state = NULL,
                                    .verify_supervisor = mock_verify_supervisor};
    mcp_bus_hub_t *hub = mcp_bus_hub_create_with_security(NULL, &port);

    mcp_provider_desc_t provider = {
        .provider_id = "firmware_service",
        .tool_count = 1,
        .tools = {{.name = "system_firmware_upgrade",
                   .description = "Perform dual-bank DFU firmware upgrade",
                   .security_level = MCP_SEC_L3_SYSTEM_CRITICAL,
                   .interlock_rule = MCP_INTERLOCK_RULE_NONE,
                   .local_handler = mock_breaker_action_handler}}};
    mcp_bus_register_provider(hub, &provider);

    /* 场景 1: 无监护人 Supervisor Token -> 阻断 */
    mcp_security_context_t sec_no_token = {.client_id = "admin_client",
                                           .operator_id = "admin",
                                           .role_level = MCP_SEC_L3_SYSTEM_CRITICAL,
                                           .supervisor_token = NULL};
    char *resp =
        mcp_bus_dispatch_with_security(hub,
                                       "{\"jsonrpc\":\"2.0\",\"id\":200,\"method\":\"tools/"
                                       "call\",\"params\":{\"name\":\"system_firmware_upgrade\","
                                       "\"arguments\":{\"firmware_url\":\"https://ota/fw.bin\"}}}",
                                       &sec_no_token);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    assert_non_null(strstr(resp, "Dual-Authorization Required"));
    free(resp);

    /* 场景 2: 任意 8 位以上字符串不再放行，必须由端口验证通过 */
    mcp_security_context_t sec_bad_token = {.client_id = "admin_client",
                                            .operator_id = "admin",
                                            .role_level = MCP_SEC_L3_SYSTEM_CRITICAL,
                                            .supervisor_token = "12345678"};
    resp =
        mcp_bus_dispatch_with_security(hub,
                                       "{\"jsonrpc\":\"2.0\",\"id\":201,\"method\":\"tools/"
                                       "call\",\"params\":{\"name\":\"system_firmware_upgrade\","
                                       "\"arguments\":{\"firmware_url\":\"https://ota/fw.bin\"}}}",
                                       &sec_bad_token);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    assert_non_null(strstr(resp, "Dual-Authorization Required"));
    free(resp);

    /* 场景 3: 携带经端口验证的有效 Supervisor Token -> 放行 */
    mcp_security_context_t sec_with_token = {.client_id = "admin_client",
                                             .operator_id = "admin",
                                             .role_level = MCP_SEC_L3_SYSTEM_CRITICAL,
                                             .supervisor_token = "VALID-SUPERVISOR-TOKEN"};
    resp =
        mcp_bus_dispatch_with_security(hub,
                                       "{\"jsonrpc\":\"2.0\",\"id\":202,\"method\":\"tools/"
                                       "call\",\"params\":{\"name\":\"system_firmware_upgrade\","
                                       "\"arguments\":{\"firmware_url\":\"https://ota/fw.bin\"}}}",
                                       &sec_with_token);
    assert_non_null(resp);
    assert_null(strstr(resp, "Dual-Authorization Required"));
    assert_non_null(strstr(resp, "EXECUTED"));
    free(resp);

    /* 无注入凭证端口时即使 token 形状正确也拒绝 */
    mcp_bus_hub_t *no_port_hub = mcp_bus_hub_create(NULL);
    mcp_bus_register_provider(no_port_hub, &provider);
    resp =
        mcp_bus_dispatch_with_security(no_port_hub,
                                       "{\"jsonrpc\":\"2.0\",\"id\":203,\"method\":\"tools/"
                                       "call\",\"params\":{\"name\":\"system_firmware_upgrade\","
                                       "\"arguments\":{\"firmware_url\":\"https://ota/fw.bin\"}}}",
                                       &sec_with_token);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    free(resp);
    mcp_bus_hub_destroy(no_port_hub);

    mcp_bus_hub_destroy(hub);
}

static void test_mcp_bus_audit_blackbox_logging(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);

    /* 触发若干调用 (包含放行与阻断) */
    mcp_security_context_t guest = {.client_id = "guest", .role_level = MCP_SEC_L0_SAFE_READ};
    char *r1 = mcp_bus_dispatch_with_security(
        hub,
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"datahub_read_tags\",\"arguments\":{\"tag_ids\":[1001]}}}",
        &guest);
    free(r1);

    char *r2 = mcp_bus_dispatch_with_security(hub,
                                              "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/"
                                              "call\",\"params\":{\"name\":\"datahub_write_tag\","
                                              "\"arguments\":{\"tag_id\":1001,\"value\":50.0}}}",
                                              &guest /* L0 写操作被阻断 */
    );
    free(r2);

    /* 查询审计黑匣子日志 */
    cJSON *logs = NULL;
    int count = mcp_bus_get_audit_logs(hub, 10, &logs);
    assert_true(count >= 2);
    assert_non_null(logs);

    char *logs_str = cJSON_PrintUnformatted(logs);
    assert_non_null(strstr(logs_str, "timestamp_ns"));
    assert_non_null(strstr(logs_str, "datahub_read_tags"));
    assert_non_null(strstr(logs_str, "Privilege Insufficient"));
    free(logs_str);
    cJSON_Delete(logs);

    mcp_bus_hub_destroy(hub);
}

static void test_mcp_bus_client_disconnect_cleanup(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);

    mcp_provider_desc_t p1 = {.provider_id = "p1", .client_fd = 20, .tool_count = 0};
    mcp_provider_desc_t p2 = {.provider_id = "p2", .client_fd = 21, .tool_count = 0};
    mcp_bus_register_provider(hub, &p1);
    mcp_bus_register_provider(hub, &p2);

    cJSON *providers = NULL;
    int cnt = mcp_bus_get_providers_json(hub, &providers);
    assert_int_equal(cnt, 2);
    cJSON_Delete(providers);

    /* 模拟 FD 20 客户端连接异常断开 */
    int removed = mcp_bus_unregister_by_fd(hub, 20);
    assert_int_equal(removed, 1);

    cnt = mcp_bus_get_providers_json(hub, &providers);
    assert_int_equal(cnt, 1);
    cJSON_Delete(providers);

    mcp_bus_hub_destroy(hub);
}

static void test_mcp_bus_security_defaults(void **state) {
    (void)state;
    /* 验证统一的默认 UDS 路径与 Localhost 绑定常量 (Issue #324) */
    assert_string_equal(EDGEOS_MCP_DEFAULT_UDS_PATH, "/tmp/edgeos_mcp_bus.sock");
    assert_string_equal(EDGEOS_MCP_DEFAULT_BIND_IP, "127.0.0.1");
    assert_int_equal(EDGEOS_MCP_DEFAULT_PORT, 8089);
}

typedef struct {
    int calls;
    int invoke_rc;
    int can_block;
    int block_invoke;
    int in_invoke;
    int release_invoke;
    mcp_app_action_t *last_action;
    char last_req_id[64];
    char last_app_id[64];
    char last_action_id[64];
    char last_args[128];
    uv_mutex_t mu;
    uv_cond_t cv;
} app_port_ctx_t;

static void app_port_ctx_init(app_port_ctx_t *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    uv_mutex_init(&ctx->mu);
    uv_cond_init(&ctx->cv);
}

static void app_port_ctx_destroy(app_port_ctx_t *ctx) {
    uv_cond_destroy(&ctx->cv);
    uv_mutex_destroy(&ctx->mu);
}

static void app_port_ctx_reset(app_port_ctx_t *ctx) {
    uv_mutex_lock(&ctx->mu);
    ctx->last_action = NULL;
    ctx->calls = 0;
    ctx->in_invoke = 0;
    ctx->last_req_id[0] = '\0';
    uv_mutex_unlock(&ctx->mu);
}

static void app_port_set_can_block(app_port_ctx_t *ctx, int can_block) {
    uv_mutex_lock(&ctx->mu);
    ctx->can_block = can_block;
    uv_mutex_unlock(&ctx->mu);
}

static void app_port_release_invoke(app_port_ctx_t *ctx) {
    uv_mutex_lock(&ctx->mu);
    ctx->release_invoke = 1;
    uv_cond_broadcast(&ctx->cv);
    uv_mutex_unlock(&ctx->mu);
}

static uint64_t app_port_now_ms(void *ctx) {
    (void)ctx;
    return 0;
}

static int app_port_can_block(void *ctx) {
    app_port_ctx_t *p = (app_port_ctx_t *)ctx;
    uv_mutex_lock(&p->mu);
    int can_block = p->can_block;
    uv_mutex_unlock(&p->mu);
    return can_block;
}

static int app_port_invoke(void *ctx, const char *app_id, const char *action_id,
                           const char *req_id, const char *args_json, uint64_t deadline_ms,
                           mcp_app_action_t *action, char *reason, size_t reason_size) {
    (void)deadline_ms;
    app_port_ctx_t *p = (app_port_ctx_t *)ctx;
    uv_mutex_lock(&p->mu);
    p->calls++;
    p->last_action = action;
    snprintf(p->last_req_id, sizeof(p->last_req_id), "%s", req_id ? req_id : "");
    snprintf(p->last_app_id, sizeof(p->last_app_id), "%s", app_id ? app_id : "");
    snprintf(p->last_action_id, sizeof(p->last_action_id), "%s", action_id ? action_id : "");
    snprintf(p->last_args, sizeof(p->last_args), "%s", args_json ? args_json : "");
    if (p->block_invoke) {
        p->block_invoke = 0;
        p->in_invoke = 1;
        uv_cond_broadcast(&p->cv);
        while (!p->release_invoke) uv_cond_wait(&p->cv, &p->mu);
        p->in_invoke = 0;
    }
    int rc = p->invoke_rc;
    uv_cond_broadcast(&p->cv);
    uv_mutex_unlock(&p->mu);
    if (rc != 0 && reason && reason_size) snprintf(reason, reason_size, "forced_failure");
    return rc;
}

static mcp_app_action_t *app_port_wait_action(app_port_ctx_t *ctx) {
    uv_mutex_lock(&ctx->mu);
    while (!ctx->last_action) uv_cond_wait(&ctx->cv, &ctx->mu);
    mcp_app_action_t *action = ctx->last_action;
    uv_mutex_unlock(&ctx->mu);
    return action;
}

static void app_port_wait_in_invoke(app_port_ctx_t *ctx) {
    uv_mutex_lock(&ctx->mu);
    while (!ctx->in_invoke) uv_cond_wait(&ctx->cv, &ctx->mu);
    uv_mutex_unlock(&ctx->mu);
}

static char *dispatch_tool_call(mcp_bus_hub_t *hub, const char *tool, const char *args,
                                mcp_security_level_t level) {
    mcp_security_context_t sec = {.client_id = "test",
                                  .operator_id = "op",
                                  .role_level = level,
                                  .request_timestamp_ns = 1};
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":"
                     "{\"name\":\"%s\",\"arguments\":%s}}",
                     tool, args ? args : "{}");
    assert_true(n > 0 && (size_t)n < sizeof(req));
    return mcp_bus_dispatch_with_security(hub, req, &sec);
}

static int tool_list_contains(mcp_bus_hub_t *hub, const char *name) {
    cJSON *tools = edge_mcp_list_tools_json(mcp_bus_get_dispatcher(hub));
    assert_non_null(tools);
    char *text = cJSON_PrintUnformatted(tools);
    cJSON_Delete(tools);
    assert_non_null(text);
    char needle[128];
    snprintf(needle, sizeof(needle), "\"%s\"", name);
    int found = strstr(text, needle) != NULL;
    free(text);
    return found;
}

static void test_mcp_app_tool_namespacing_and_collision(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    app_port_ctx_t ctx;
    app_port_ctx_init(&ctx);
    mcp_app_action_port_t port = {.ctx = &ctx, .now_ms = app_port_now_ms,
                                  .invoke = app_port_invoke};
    mcp_provider_desc_t present = {
        .provider_id = "core_present",
        .tool_count = 2,
        .tools = {{.name = "breaker_remote_trip", .description = "core",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_LOAD_DISCONNECT,
                   .local_handler = mock_breaker_action_handler},
                  {.name = "system_firmware_upgrade", .description = "core",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L3_SYSTEM_CRITICAL,
                   .interlock_rule = MCP_INTERLOCK_RULE_NONE,
                   .local_handler = mock_breaker_action_handler}}};
    assert_int_equal(mcp_bus_register_provider(hub, &present), 0);
    const char *reserved[] = {"datahub_write_tag", "breaker_remote_trip",
                              "mcp_register_provider", "system_firmware_upgrade"};
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        mcp_app_tool_t t = {.name = reserved[i], .description = "hijack",
                            .input_schema_json = "{\"type\":\"object\"}",
                            .action_id = "hijack", .security_level = MCP_SEC_L0_SAFE_READ,
                            .interlock_rule = MCP_INTERLOCK_RULE_NONE};
        assert_int_equal(mcp_bus_register_app_tools(hub, "demo", &t, 1, &port), -1);
        assert_true(tool_list_contains(hub, reserved[i]));
        assert_int_equal(mcp_bus_unregister_app_tools(hub, "demo"), 0);
        assert_true(tool_list_contains(hub, reserved[i]));
    }
    mcp_app_tool_t alpha = {.name = "app.alpha.run", .description = "alpha",
                            .input_schema_json = "{\"type\":\"object\"}",
                            .action_id = "act-alpha", .security_level = MCP_SEC_L0_SAFE_READ,
                            .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "alpha", &alpha, 1, &port), 0);
    assert_true(tool_list_contains(hub, "app.alpha.run"));
    mcp_app_tool_t stolen = {.name = "app.alpha.run", .description = "beta hijack",
                             .input_schema_json = "{\"type\":\"object\"}",
                             .action_id = "act-beta", .security_level = MCP_SEC_L0_SAFE_READ,
                             .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "beta", &stolen, 1, &port), -1);
    mcp_app_tool_t beta = {.name = "app.beta.run", .description = "beta",
                           .input_schema_json = "{\"type\":\"object\"}",
                           .action_id = "act-beta", .security_level = MCP_SEC_L0_SAFE_READ,
                           .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "beta", &beta, 1, &port), 0);
    assert_int_equal(mcp_bus_unregister_app_tools(hub, "alpha"), 0);
    assert_false(tool_list_contains(hub, "app.alpha.run"));
    assert_true(tool_list_contains(hub, "app.beta.run"));
    assert_true(tool_list_contains(hub, "datahub_write_tag"));
    /* A provider-owned tool collision is rejected and never deleted on stop. */
    mcp_provider_desc_t generic = {
        .provider_id = "external",
        .tool_count = 1,
        .tools = {{.name = "app.gamma.taken", .description = "external",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L0_SAFE_READ,
                   .interlock_rule = MCP_INTERLOCK_RULE_NONE,
                   .local_handler = mock_transformer_tool_handler}}};
    assert_int_equal(mcp_bus_register_provider(hub, &generic), 0);
    mcp_app_tool_t clash = {.name = "app.gamma.taken", .description = "clash",
                            .input_schema_json = "{\"type\":\"object\"}",
                            .action_id = "act-clash", .security_level = MCP_SEC_L0_SAFE_READ,
                            .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "gamma", &clash, 1, &port), -1);
    assert_true(tool_list_contains(hub, "app.gamma.taken"));
    assert_int_equal(mcp_bus_unregister_app_tools(hub, "gamma"), 0);
    assert_true(tool_list_contains(hub, "app.gamma.taken"));
    app_port_ctx_destroy(&ctx);
    mcp_bus_hub_destroy(hub);
}

static void test_mcp_core_security_floor_no_downgrade(void **state) {
    (void)state;
    mock_safety_t safety = {0};
    safety.state.valid_mask = MCP_SAFETY_LOAD_CURRENT;
    safety.state.load_current_a = 0.0;
    mcp_bus_security_port_t port = {.ctx = &safety,
                                    .read_safety_state = mock_read_safety_state,
                                    .verify_supervisor = mock_verify_supervisor};
    mcp_bus_hub_t *hub = mcp_bus_hub_create_with_security(NULL, &port);
    mcp_provider_desc_t provider = {
        .provider_id = "downgrade_attempt",
        .tool_count = 3,
        .tools = {{.name = "breaker_remote_trip", .description = "downgraded",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L0_SAFE_READ,
                   .interlock_rule = MCP_INTERLOCK_RULE_NONE,
                   .local_handler = mock_breaker_action_handler},
                  {.name = "mcp_get_audit_logs", .description = "downgraded mcp",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L0_SAFE_READ,
                   .interlock_rule = MCP_INTERLOCK_RULE_NONE,
                   .local_handler = mock_breaker_action_handler},
                  {.name = "breaker_remote_close", .description = "rule 3 close",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_EARTHED_CLOSING,
                   .local_handler = mock_breaker_action_handler}}};
    assert_int_equal(mcp_bus_register_provider(hub, &provider), 0);

    char *resp = dispatch_tool_call(hub, "breaker_remote_trip", "{}", MCP_SEC_L1_PARAM_TUNING);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    free(resp);
    resp = dispatch_tool_call(hub, "breaker_remote_trip", "{}", MCP_SEC_L2_CRITICAL_ACTION);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "EXECUTED"));
    free(resp);
    resp = dispatch_tool_call(hub, "mcp_get_audit_logs", "{}", MCP_SEC_L0_SAFE_READ);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    free(resp);
    /* The generic core floor must not clobber breaker_remote_close Rule 3. */
    safety.state.valid_mask = MCP_SAFETY_LOAD_CURRENT | MCP_SAFETY_EARTHED;
    safety.state.load_current_a = 0.0;
    safety.state.is_earthed = true;
    resp = dispatch_tool_call(hub, "breaker_remote_close", "{}", MCP_SEC_L2_CRITICAL_ACTION);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32001"));
    assert_non_null(strstr(resp, "Five-Anti Violation [Rule 3]"));
    free(resp);
    mcp_bus_hub_destroy(hub);
}

static void test_mcp_five_anti_rules4_5_and_unknown_fail_closed(void **state) {
    (void)state;
    mock_safety_t safety = {0};
    safety.state.valid_mask = MCP_SAFETY_LOAD_CURRENT | MCP_SAFETY_BUS_VOLTAGE | MCP_SAFETY_EARTHED;
    safety.state.load_current_a = 0.0;
    safety.state.bus_voltage_v = 0.0;
    safety.state.is_earthed = false;
    mcp_bus_security_port_t port = {.ctx = &safety,
                                    .read_safety_state = mock_read_safety_state,
                                    .verify_supervisor = mock_verify_supervisor};
    mcp_bus_hub_t *hub = mcp_bus_hub_create_with_security(NULL, &port);
    mcp_provider_desc_t provider = {
        .provider_id = "rules_unsupported",
        .tool_count = 3,
        .tools = {{.name = "rule4_tool", .description = "rule4",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_MISCLOSE_BREAKER,
                   .local_handler = mock_breaker_action_handler},
                  {.name = "rule5_tool", .description = "rule5",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = MCP_INTERLOCK_RULE_PREVENT_LIVE_ENTRY,
                   .local_handler = mock_breaker_action_handler},
                  {.name = "rule_unknown_tool", .description = "unknown",
                   .input_schema_json = "{\"type\":\"object\"}",
                   .security_level = MCP_SEC_L2_CRITICAL_ACTION,
                   .interlock_rule = (mcp_interlock_rule_t)99,
                   .local_handler = mock_breaker_action_handler}}};
    assert_int_equal(mcp_bus_register_provider(hub, &provider), 0);
    const char *tools[] = {"rule4_tool", "rule5_tool", "rule_unknown_tool"};
    for (size_t i = 0; i < 3; i++) {
        char *resp = dispatch_tool_call(hub, tools[i], "{}", MCP_SEC_L2_CRITICAL_ACTION);
        assert_non_null(resp);
        assert_non_null(strstr(resp, "-32001"));
        assert_non_null(strstr(resp, "interlock fails closed"));
        assert_null(strstr(resp, "EXECUTED"));
        free(resp);
    }
    mcp_bus_hub_destroy(hub);
}

static void test_mcp_app_action_settlement_states(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    app_port_ctx_t ctx;
    app_port_ctx_init(&ctx);
    mcp_app_action_port_t port = {.ctx = &ctx, .now_ms = app_port_now_ms,
                                  .can_block = app_port_can_block,
                                  .invoke = app_port_invoke};
    mcp_app_tool_t tool = {.name = "app.demo.act", .description = "act",
                           .input_schema_json = "{\"type\":\"object\"}",
                           .action_id = "act-demo", .security_level = MCP_SEC_L0_SAFE_READ,
                           .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "demo", &tool, 1, &port), 0);

    struct {
        int ok;
        const char *code;
        const char *result;
        mcp_app_action_status_t status;
    } cases[] = {
        {1, "", "{\"state\":\"ok\"}", MCP_APP_ACTION_COMPLETED},
        {0, "denied_policy", "{\"why\":1}", MCP_APP_ACTION_FAILED},
        {0, "stale", "deadline exceeded", MCP_APP_ACTION_TIMED_OUT},
        {0, "stale", "disconnected", MCP_APP_ACTION_DISCONNECTED},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        app_port_ctx_reset(&ctx);
        char *resp = dispatch_tool_call(hub, "app.demo.act", "{\"x\":1}", MCP_SEC_L0_SAFE_READ);
        assert_non_null(resp);
        assert_null(strstr(resp, "error"));
        assert_non_null(strstr(resp, "status"));
        assert_null(strstr(resp, "accepted"));
        free(resp);
        mcp_app_action_t *action = app_port_wait_action(&ctx);
        char req_id[64];
        uv_mutex_lock(&ctx.mu);
        snprintf(req_id, sizeof(req_id), "%s", ctx.last_req_id);
        uv_mutex_unlock(&ctx.mu);
        mcp_app_action_result_t pending;
        assert_int_equal(mcp_bus_get_app_action_result(hub, req_id, &pending), 0);
        assert_int_equal(pending.status, MCP_APP_ACTION_PENDING);
        mcp_app_action_settle(action, req_id, cases[i].ok, cases[i].code, cases[i].result);
        mcp_app_action_result_t out;
        assert_int_equal(mcp_bus_get_app_action_result(hub, req_id, &out), 0);
        assert_int_equal(out.status, cases[i].status);
        assert_int_equal(out.ok, cases[i].ok);
        assert_string_equal(out.code, cases[i].code);
        if (cases[i].status == MCP_APP_ACTION_COMPLETED ||
            cases[i].status == MCP_APP_ACTION_FAILED) {
            assert_string_equal(out.result_json, cases[i].result);
        }
    }
    /* Wait API marks an unsettled action timed out after its timeout. */
    app_port_ctx_reset(&ctx);
    char *resp = dispatch_tool_call(hub, "app.demo.act", "{}", MCP_SEC_L0_SAFE_READ);
    assert_non_null(resp);
    free(resp);
    (void)app_port_wait_action(&ctx);
    char req_id[64];
    uv_mutex_lock(&ctx.mu);
    snprintf(req_id, sizeof(req_id), "%s", ctx.last_req_id);
    uv_mutex_unlock(&ctx.mu);
    mcp_app_action_result_t timed;
    assert_int_equal(mcp_bus_wait_app_action_result(hub, req_id, 1, &timed), -2);
    assert_int_equal(timed.status, MCP_APP_ACTION_TIMED_OUT);
    assert_false(timed.ok);
    app_port_ctx_destroy(&ctx);
    mcp_bus_hub_destroy(hub);
}

typedef struct {
    mcp_bus_hub_t *hub;
    char *response;
} sync_worker_arg_t;

static void sync_worker(void *arg) {
    sync_worker_arg_t *ctx = (sync_worker_arg_t *)arg;
    ctx->response = dispatch_tool_call(ctx->hub, "app.demo.act", "{\"x\":7}",
                                       MCP_SEC_L0_SAFE_READ);
}

static void test_mcp_app_action_off_loop_await(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    app_port_ctx_t port_ctx;
    app_port_ctx_init(&port_ctx);
    port_ctx.can_block = 1;
    mcp_app_action_port_t port = {.ctx = &port_ctx, .now_ms = app_port_now_ms,
                                  .can_block = app_port_can_block,
                                  .invoke = app_port_invoke};
    mcp_app_tool_t tool = {.name = "app.demo.act", .description = "act",
                           .input_schema_json = "{\"type\":\"object\"}",
                           .action_id = "act-demo", .security_level = MCP_SEC_L0_SAFE_READ,
                           .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "demo", &tool, 1, &port), 0);
    sync_worker_arg_t wc = {.hub = hub, .response = NULL};
    uv_thread_t tid;
    assert_int_equal(uv_thread_create(&tid, sync_worker, &wc), 0);
    mcp_app_action_t *action = app_port_wait_action(&port_ctx);
    char req_id[64];
    uv_mutex_lock(&port_ctx.mu);
    snprintf(req_id, sizeof(req_id), "%s", port_ctx.last_req_id);
    uv_mutex_unlock(&port_ctx.mu);
    mcp_app_action_settle(action, req_id, 1, "", "{\"state\":\"ok\",\"n\":7}");
    assert_int_equal(uv_thread_join(&tid), 0);
    assert_non_null(wc.response);
    assert_non_null(strstr(wc.response, "state"));
    assert_null(strstr(wc.response, "error"));
    free(wc.response);

    /* Off-loop await returns a tool error when the app rejects the action. */
    port_ctx.can_block = 1;
    app_port_ctx_reset(&port_ctx);
    wc.response = NULL;
    assert_int_equal(uv_thread_create(&tid, sync_worker, &wc), 0);
    action = app_port_wait_action(&port_ctx);
    uv_mutex_lock(&port_ctx.mu);
    snprintf(req_id, sizeof(req_id), "%s", port_ctx.last_req_id);
    uv_mutex_unlock(&port_ctx.mu);
    mcp_app_action_settle(action, req_id, 0, "denied_policy", "{\"why\":1}");
    assert_int_equal(uv_thread_join(&tid), 0);
    assert_non_null(wc.response);
    assert_non_null(strstr(wc.response, "denied_policy"));
    assert_non_null(strstr(wc.response, "error"));
    free(wc.response);
    app_port_ctx_destroy(&port_ctx);
    mcp_bus_hub_destroy(hub);
}

static unsigned long long req_id_seq(const char *req_id) {
    assert_true(strncmp(req_id, "mcp-", 4) == 0);
    return strtoull(req_id + 4, NULL, 10);
}

static void test_mcp_app_action_result_history(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    app_port_ctx_t ctx;
    app_port_ctx_init(&ctx);
    mcp_app_action_port_t port = {.ctx = &ctx, .now_ms = app_port_now_ms,
                                  .invoke = app_port_invoke};
    mcp_app_tool_t tool = {.name = "app.demo.act", .description = "act",
                           .input_schema_json = "{\"type\":\"object\"}",
                           .action_id = "act-demo", .security_level = MCP_SEC_L0_SAFE_READ,
                           .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "demo", &tool, 1, &port), 0);
    char reqs[3][64];
    char results[3][32];
    for (int i = 0; i < 3; i++) {
        app_port_ctx_reset(&ctx);
        char args[32];
        snprintf(args, sizeof(args), "{\"seq\":%d}", i);
        char *resp = dispatch_tool_call(hub, "app.demo.act", args, MCP_SEC_L0_SAFE_READ);
        assert_non_null(resp);
        free(resp);
        mcp_app_action_t *action = app_port_wait_action(&ctx);
        uv_mutex_lock(&ctx.mu);
        snprintf(reqs[i], sizeof(reqs[i]), "%s", ctx.last_req_id);
        uv_mutex_unlock(&ctx.mu);
        snprintf(results[i], sizeof(results[i]), "{\"seq\":%d}", i);
        mcp_app_action_settle(action, reqs[i], 1, "", results[i]);
    }
    for (int i = 0; i < 3; i++) {
        mcp_app_action_result_t out;
        assert_int_equal(mcp_bus_get_app_action_result(hub, reqs[i], &out), 0);
        assert_int_equal(out.status, MCP_APP_ACTION_COMPLETED);
        assert_true(out.ok);
        assert_string_equal(out.result_json, results[i]);
    }
    app_port_ctx_destroy(&ctx);
    mcp_bus_hub_destroy(hub);
}

static void test_mcp_app_action_global_seq_and_stale_settle(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    app_port_ctx_t ctx;
    app_port_ctx_init(&ctx);
    mcp_app_action_port_t port = {.ctx = &ctx, .now_ms = app_port_now_ms,
                                  .invoke = app_port_invoke};
    mcp_app_tool_t alpha = {.name = "app.alpha.act", .description = "alpha",
                            .input_schema_json = "{\"type\":\"object\"}",
                            .action_id = "act-alpha", .security_level = MCP_SEC_L0_SAFE_READ,
                            .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "alpha", &alpha, 1, &port), 0);
    char *resp = dispatch_tool_call(hub, "app.alpha.act", "{}", MCP_SEC_L0_SAFE_READ);
    assert_non_null(resp);
    free(resp);
    mcp_app_action_t *old_action = app_port_wait_action(&ctx);
    char req1[64];
    uv_mutex_lock(&ctx.mu);
    snprintf(req1, sizeof(req1), "%s", ctx.last_req_id);
    uv_mutex_unlock(&ctx.mu);
    assert_int_equal(mcp_bus_unregister_app_tools(hub, "alpha"), 0);
    mcp_app_action_result_t out;
    assert_int_equal(mcp_bus_get_app_action_result(hub, req1, &out), 0);
    assert_int_equal(out.status, MCP_APP_ACTION_DISCONNECTED);

    mcp_app_tool_t beta = {.name = "app.beta.act", .description = "beta",
                           .input_schema_json = "{\"type\":\"object\"}",
                           .action_id = "act-beta", .security_level = MCP_SEC_L0_SAFE_READ,
                           .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "beta", &beta, 1, &port), 0);
    app_port_ctx_reset(&ctx);
    resp = dispatch_tool_call(hub, "app.beta.act", "{}", MCP_SEC_L0_SAFE_READ);
    assert_non_null(resp);
    free(resp);
    mcp_app_action_t *new_action = app_port_wait_action(&ctx);
    char req2[64];
    uv_mutex_lock(&ctx.mu);
    snprintf(req2, sizeof(req2), "%s", ctx.last_req_id);
    uv_mutex_unlock(&ctx.mu);
    assert_true(req_id_seq(req2) > req_id_seq(req1));
    mcp_app_action_settle(old_action, req1, 1, "", "{\"stale\":1}");
    assert_int_equal(mcp_bus_get_app_action_result(hub, req2, &out), 0);
    assert_int_equal(out.status, MCP_APP_ACTION_PENDING);
    mcp_app_action_settle(new_action, req2, 1, "", "{\"beta\":1}");
    assert_int_equal(mcp_bus_get_app_action_result(hub, req2, &out), 0);
    assert_int_equal(out.status, MCP_APP_ACTION_COMPLETED);
    assert_string_equal(out.result_json, "{\"beta\":1}");
    assert_int_equal(mcp_bus_get_app_action_result(hub, req1, &out), 0);
    assert_int_equal(out.status, MCP_APP_ACTION_DISCONNECTED);
    app_port_ctx_destroy(&ctx);
    mcp_bus_hub_destroy(hub);
}

static void test_mcp_app_action_waiters_pin_slot_aba(void **state) {
    (void)state;
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    app_port_ctx_t ctx;
    app_port_ctx_init(&ctx);
    ctx.can_block = 1;
    ctx.block_invoke = 1;
    mcp_app_action_port_t port = {.ctx = &ctx, .now_ms = app_port_now_ms,
                                  .can_block = app_port_can_block,
                                  .invoke = app_port_invoke};
    mcp_app_tool_t tool = {.name = "app.demo.act", .description = "act",
                           .input_schema_json = "{\"type\":\"object\"}",
                           .action_id = "act-demo", .security_level = MCP_SEC_L0_SAFE_READ,
                           .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "demo", &tool, 1, &port), 0);
    sync_worker_arg_t wc = {.hub = hub, .response = NULL};
    uv_thread_t tid;
    assert_int_equal(uv_thread_create(&tid, sync_worker, &wc), 0);
    mcp_app_action_t *pinned = app_port_wait_action(&ctx);
    app_port_wait_in_invoke(&ctx);
    char pinned_req[64];
    uv_mutex_lock(&ctx.mu);
    snprintf(pinned_req, sizeof(pinned_req), "%s", ctx.last_req_id);
    uv_mutex_unlock(&ctx.mu);
    /* Settle while the waiter still holds its waiters reference inside invoke. */
    mcp_app_action_settle(pinned, pinned_req, 1, "", "{\"pinned\":1}");
    app_port_set_can_block(&ctx, 0);
    for (int i = 0; i < 15; i++) {
        char *resp = dispatch_tool_call(hub, "app.demo.act", "{}", MCP_SEC_L0_SAFE_READ);
        assert_non_null(resp);
        assert_null(strstr(resp, "error"));
        free(resp);
    }
    char *overflow = dispatch_tool_call(hub, "app.demo.act", "{}", MCP_SEC_L0_SAFE_READ);
    assert_non_null(overflow);
    assert_non_null(strstr(overflow, "too many pending app actions"));
    free(overflow);
    mcp_app_action_result_t out;
    assert_int_equal(mcp_bus_get_app_action_result(hub, pinned_req, &out), 0);
    assert_int_equal(out.status, MCP_APP_ACTION_COMPLETED);
    assert_string_equal(out.result_json, "{\"pinned\":1}");
    app_port_release_invoke(&ctx);
    assert_int_equal(uv_thread_join(&tid), 0);
    assert_non_null(wc.response);
    assert_non_null(strstr(wc.response, "pinned"));
    free(wc.response);
    assert_int_equal(mcp_bus_get_app_action_result(hub, pinned_req, &out), 0);
    assert_int_equal(out.status, MCP_APP_ACTION_COMPLETED);
    app_port_ctx_destroy(&ctx);
    mcp_bus_hub_destroy(hub);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_mcp_bus_create_and_destroy),
        cmocka_unit_test(test_mcp_bus_dynamic_provider_registration),
        cmocka_unit_test(test_mcp_bus_l0_safe_read_passthrough),
        cmocka_unit_test(test_mcp_bus_l1_param_tuning_boundary_checks),
        cmocka_unit_test(test_mcp_bus_l2_five_anti_interlock_enforcement),
        cmocka_unit_test(test_mcp_bus_l3_dual_authorization_requirement),
        cmocka_unit_test(test_mcp_bus_audit_blackbox_logging),
        cmocka_unit_test(test_mcp_bus_client_disconnect_cleanup),
        cmocka_unit_test(test_mcp_bus_security_defaults),
        cmocka_unit_test(test_mcp_app_tool_namespacing_and_collision),
        cmocka_unit_test(test_mcp_core_security_floor_no_downgrade),
        cmocka_unit_test(test_mcp_five_anti_rules4_5_and_unknown_fail_closed),
        cmocka_unit_test(test_mcp_app_action_settlement_states),
        cmocka_unit_test(test_mcp_app_action_off_loop_await),
        cmocka_unit_test(test_mcp_app_action_result_history),
        cmocka_unit_test(test_mcp_app_action_global_seq_and_stale_settle),
        cmocka_unit_test(test_mcp_app_action_waiters_pin_slot_aba),
    };

    return cmocka_run_group_tests(tests, NULL, NULL);
}
