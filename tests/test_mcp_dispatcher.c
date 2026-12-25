/* Release 构建带 -DNDEBUG，assert() 会被抹成空语句 → 测试变空壳 */
#undef NDEBUG
/**
 * @file test_mcp_dispatcher.c
 * @brief Unit tests for Industrial MCP Dispatcher (AEP-506)
 * @copyright (c) 2026 EdgeOS Project. All rights reserved.
 */

#include <assert.h>
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <uv.h>

#include "datahub.h"
#include "edgeos/edge_mcp_dispatcher.h"
#include "datahub_priv.h"
#include "edge_mcp_datahub_adapter.h"
#include "support/latest_value_shim.h"

static const edge_tag_meta_t k_test_metadata[] = {
    {
        .id = 0x1001,
        .name = "TAG_1001",
        .type = "float",
        .unit = "V",
        .category = "GRID",
        .min = 0.0,
        .max = 300.0,
    },
    {
        .id = 0x1002,
        .name = "PHASE_B_VOLTAGE",
        .type = "float",
        .unit = "V",
        .category = "GRID",
        .min = 0.0,
        .max = 300.0,
    },
};

static edge_mcp_tool_port_t test_point_store_tool_port(void) {
    latest_value_shim_ensure();
    g_lv_shim.ctx.metadata = k_test_metadata;
    g_lv_shim.ctx.metadata_count = 2;
    return edge_mcp_point_store_tool_port(&g_lv_shim.ctx);
}

static datahub_t *create_test_hub(uv_loop_t *loop, const char *name) {
    datahub_t *hub = (datahub_t *)calloc(1, sizeof(datahub_t));
    if (!hub) return NULL;
    shm_unlink(name);
    if (datahub_init(hub, loop, name, 128, k_test_metadata, 2, NULL) != 0) {
        free(hub);
        return NULL;
    }
    return hub;
}

static void destroy_test_hub(datahub_t *hub) {
    if (!hub) return;
    datahub_destroy(hub);
    free(hub);
}

static int fake_read_tag(void *ctx, uint32_t tag_id, edge_mcp_tag_value_t *out) {
    (void)ctx;
    if (tag_id != 0x1001 || !out) return -1;
    *out = (edge_mcp_tag_value_t){
        .tag_id = tag_id,
        .value = 42.5,
        .quality = 0,
        .type = EDGE_MCP_TAG_TYPE_SCALAR,
        .timestamp_ms = 1234,
    };
    return 0;
}

static int fake_write_tag(void *ctx, const edge_mcp_tag_value_t *value) {
    if (!ctx || !value) return -1;
    *(edge_mcp_tag_value_t *)ctx = *value;
    return 0;
}

static void test_dispatcher_with_fake_tool_port(void) {
    printf("[TEST] Testing tool port seam without DataHub...\n");
    edge_mcp_tag_value_t written = {0};
    edge_mcp_env_t env = {
        .tools = {.ctx = &written, .read_tag = fake_read_tag, .write_tag = fake_write_tag},
    };
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);
    assert(disp != NULL);

    char *resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_read_tags\",\"arguments\":{\"tag_ids\":[4097]}}}");
    assert(resp != NULL);
    assert(strstr(resp, "42.5") != NULL);
    free(resp);

    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_write_tag\",\"arguments\":{\"tag_id\":4098,\"value\":50.0}}}");
    assert(resp != NULL);
    cJSON *resp_json = cJSON_Parse(resp);
    assert(resp_json != NULL);
    cJSON *res_obj = cJSON_GetObjectItem(resp_json, "result");
    assert(res_obj != NULL);
    cJSON *content_arr = cJSON_GetObjectItem(res_obj, "content");
    assert(content_arr != NULL);
    cJSON *text_item = cJSON_GetObjectItem(cJSON_GetArrayItem(content_arr, 0), "text");
    assert(text_item != NULL);
    assert(strstr(text_item->valuestring, "\"success\":true") != NULL);
    cJSON_Delete(resp_json);
    free(resp);
    assert(written.tag_id == 4098);
    assert(written.value == 50.0);
    assert(written.type == EDGE_MCP_TAG_TYPE_SCALAR);

    edge_mcp_dispatcher_destroy(disp);
    printf("  --> Tool port seam verified without DataHub.\n");
}

typedef struct {
    int write_calls;
    edge_mcp_tag_value_t last;
} fake_write_port_t;

static int fake_write_counted(void *ctx, const edge_mcp_tag_value_t *value) {
    fake_write_port_t *port = (fake_write_port_t *)ctx;
    if (!port || !value) return -1;
    port->write_calls++;
    port->last = *value;
    return 0;
}

static int fake_meta_only_4097(void *ctx, uint32_t tag_id, edge_mcp_tag_meta_t *out) {
    (void)ctx;
    if (tag_id != 0x1001 || !out) return -1;
    memset(out, 0, sizeof(*out));
    out->tag_id = tag_id;
    return 0;
}

static cJSON *tool_text_payload(const char *resp) {
    cJSON *root = cJSON_Parse(resp);
    assert(root);
    cJSON *result = cJSON_GetObjectItem(root, "result");
    assert(result);
    cJSON *content = cJSON_GetObjectItem(result, "content");
    assert(content);
    cJSON *text = cJSON_GetObjectItem(cJSON_GetArrayItem(content, 0), "text");
    assert(text);
    cJSON *payload = cJSON_Parse(text->valuestring);
    assert(payload);
    cJSON_Delete(root);
    return payload;
}

static void test_write_unknown_tag_rejected(void) {
    printf("[TEST] Testing unknown-tag writes fail and never reach the write port...\n");
    fake_write_port_t port = {0};
    edge_mcp_env_t env = {
        .tools = {
            .ctx = &port,
            .write_tag = fake_write_counted,
            .get_tag_meta = fake_meta_only_4097,
        },
    };
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);
    assert(disp);

    char *resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":21,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_write_tag\",\"arguments\":{\"tag_id\":9999,\"value\":1.0}}}");
    assert(resp);
    cJSON *payload = tool_text_payload(resp);
    cJSON *success = cJSON_GetObjectItem(payload, "success");
    assert(cJSON_IsBool(success));
    assert(!cJSON_IsTrue(success));
    cJSON *code = cJSON_GetObjectItem(payload, "code");
    assert(cJSON_IsNumber(code));
    assert(code->valueint != 0);
    assert(port.write_calls == 0);
    cJSON_Delete(payload);
    free(resp);

    /* Pair the rejection with a known tag, so the test can see a write happen. */
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":22,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_write_tag\",\"arguments\":{\"tag_id\":4097,\"value\":50.0}}}");
    assert(resp);
    payload = tool_text_payload(resp);
    success = cJSON_GetObjectItem(payload, "success");
    assert(cJSON_IsTrue(success));
    assert(port.write_calls == 1);
    assert(port.last.tag_id == 4097);
    cJSON_Delete(payload);
    free(resp);

    edge_mcp_dispatcher_destroy(disp);

    /* No write port at all: nothing was written, so reporting success would be
     * a lie (this is the iems-cli path). */
    disp = edge_mcp_dispatcher_create(NULL);
    assert(disp);
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":23,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_write_tag\",\"arguments\":{\"tag_id\":4097,\"value\":50.0}}}");
    assert(resp);
    payload = tool_text_payload(resp);
    success = cJSON_GetObjectItem(payload, "success");
    assert(cJSON_IsBool(success));
    assert(!cJSON_IsTrue(success));
    code = cJSON_GetObjectItem(payload, "code");
    assert(cJSON_IsNumber(code));
    assert(code->valueint != 0);
    cJSON_Delete(payload);
    free(resp);
    edge_mcp_dispatcher_destroy(disp);

    /* A product without a tag registry (edge-mcp-server) declares it with
     * hide_tag_meta; the dispatcher must not invent one and reject every
     * write. The write port is the only authority there. */
    fake_write_port_t no_registry = {0};
    edge_mcp_env_t no_registry_env = {
        .tools = {.ctx = &no_registry, .write_tag = fake_write_counted},
        .hide_tag_meta = true,
    };
    disp = edge_mcp_dispatcher_create(&no_registry_env);
    assert(disp);
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":24,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_write_tag\",\"arguments\":{\"tag_id\":4097,\"value\":50.0}}}");
    assert(resp);
    payload = tool_text_payload(resp);
    success = cJSON_GetObjectItem(payload, "success");
    assert(cJSON_IsTrue(success));
    assert(no_registry.write_calls == 1);
    cJSON_Delete(payload);
    free(resp);
    edge_mcp_dispatcher_destroy(disp);
    printf("  --> Unknown-tag and no-port writes rejected without calling write.\n");
}

typedef struct {
    const uint32_t *ids;
    size_t count;
    size_t visits;
    int all_abnormal;
} scan_tags_fixture_t;

static int scan_tags_for_each(void *ctx, edge_mcp_tag_iter_fn cb, void *cb_ctx) {
    scan_tags_fixture_t *tags = (scan_tags_fixture_t *)ctx;
    if (!tags || !cb) return -1;
    for (size_t i = 0; i < tags->count; i++) {
        int rc = cb(cb_ctx, tags->ids[i]);
        if (rc != 0) return rc;
    }
    return 0;
}

static int scan_tags_read(void *ctx, uint32_t tag_id, edge_mcp_tag_value_t *out) {
    scan_tags_fixture_t *tags = (scan_tags_fixture_t *)ctx;
    if (!tags || !out) return -1;
    for (size_t i = 0; i < tags->count; i++) {
        if (tags->ids[i] != tag_id) continue;
        tags->visits++;
        *out = (edge_mcp_tag_value_t){
            .tag_id = tag_id,
            .value = tag_id == 0x20000200u ? 1.0 : 220.0,
            .quality = tags->all_abnormal ? 1
                                          : (tag_id == 1001
                                                 ? 1
                                                 : (tag_id == 0x20000200u ? 2 : 0)),
            .type = EDGE_MCP_TAG_TYPE_SCALAR,
            .timestamp_ms = 1,
        };
        return 0;
    }
    return -1;
}

static void test_scan_abnormal_caps_output(void) {
    printf("[TEST] Testing abnormal scan caps output array...\n");
    enum { kTotal = 300, kCap = 256 };
    static uint32_t tag_ids[kTotal];
    for (int i = 0; i < kTotal; i++) tag_ids[i] = (uint32_t)(i + 1);
    scan_tags_fixture_t tags = {
        .ids = tag_ids, .count = kTotal, .visits = 0, .all_abnormal = 1};
    edge_mcp_env_t env = {0};
    env.tools.ctx = &tags;
    env.tools.read_tag = scan_tags_read;
    env.tools.for_each_tag = scan_tags_for_each;
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);
    assert(disp);

    char *resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":32,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_scan_abnormal\",\"arguments\":{}}}");
    assert(resp);
    cJSON *payload = tool_text_payload(resp);
    cJSON *list = cJSON_GetObjectItem(payload, "abnormal_tags");
    assert(cJSON_IsArray(list));
    assert(cJSON_GetArraySize(list) == kCap);
    assert(cJSON_GetObjectItem(payload, "abnormal_count")->valueint == kCap);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(payload, "truncated")));
    assert(tags.visits >= kCap);
    cJSON_Delete(payload);
    free(resp);
    edge_mcp_dispatcher_destroy(disp);
    printf("  --> Abnormal scan output capped at %d entries.\n", kCap);
}

static void test_scan_abnormal_uses_enumerated_tags(void) {
    printf("[TEST] Testing abnormal scan uses enumerated business tag IDs...\n");
    static const uint32_t tag_ids[] = {1001, 0x20000200u, 42};
    scan_tags_fixture_t tags = {.ids = tag_ids, .count = 3, .visits = 0};
    edge_mcp_env_t env = {0};
    env.tools.ctx = &tags;
    env.tools.read_tag = scan_tags_read;
    env.tools.for_each_tag = scan_tags_for_each;
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);
    assert(disp);

    char *resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":30,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_scan_abnormal\",\"arguments\":{}}}");
    assert(resp);
    cJSON *payload = tool_text_payload(resp);
    assert(cJSON_GetObjectItem(payload, "abnormal_count")->valueint == 2);
    cJSON *list = cJSON_GetObjectItem(payload, "abnormal_tags");
    assert(cJSON_IsArray(list));
    assert(cJSON_GetArraySize(list) == 2);
    cJSON *first = cJSON_GetArrayItem(list, 0);
    cJSON *second = cJSON_GetArrayItem(list, 1);
    assert(cJSON_GetObjectItem(first, "tag_id")->valueint == 1001);
    assert(cJSON_GetObjectItem(first, "quality")->valueint == 1);
    assert(cJSON_GetObjectItem(second, "tag_id")->valuedouble == 536871424.0);
    assert(cJSON_GetObjectItem(second, "quality")->valueint == 2);
    assert(tags.visits == 3);
    cJSON_Delete(payload);
    free(resp);
    edge_mcp_dispatcher_destroy(disp);

    /* Without the enumeration callback, scan never probes the old 1..255 range. */
    size_t visits_before = tags.visits;
    edge_mcp_env_t no_enum = {0};
    no_enum.tools.ctx = &tags;
    no_enum.tools.read_tag = scan_tags_read;
    disp = edge_mcp_dispatcher_create(&no_enum);
    assert(disp);
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":31,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_scan_abnormal\",\"arguments\":{}}}");
    assert(resp);
    payload = tool_text_payload(resp);
    assert(cJSON_GetObjectItem(payload, "abnormal_count")->valueint == 0);
    assert(tags.visits == visits_before);
    cJSON_Delete(payload);
    free(resp);
    edge_mcp_dispatcher_destroy(disp);
    printf("  --> Enumerated abnormal scan catches 1001 and DCU OAD 0x20000200.\n");
}

static void test_read_without_port_is_not_found(void) {
    printf("[TEST] Testing reads without a tool port report not_found...\n");
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(NULL);
    assert(disp != NULL);

    char *resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":25,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_read_tags\",\"arguments\":{\"tag_ids\":[4097]}}}");
    assert(resp != NULL);
    cJSON *payload = tool_text_payload(resp);
    cJSON *tags = cJSON_GetObjectItem(payload, "tags");
    assert(cJSON_IsArray(tags));
    cJSON *tag = cJSON_GetArrayItem(tags, 0);
    assert(cJSON_IsNull(cJSON_GetObjectItem(tag, "value")));
    cJSON *status = cJSON_GetObjectItem(tag, "status");
    assert(cJSON_IsString(status));
    assert(strcmp(status->valuestring, "not_found") == 0);
    cJSON_Delete(payload);
    free(resp);
    edge_mcp_dispatcher_destroy(disp);
    printf("  --> Missing read port never fabricates a value.\n");
}

static void test_dispatcher_create_destroy(void) {
    printf("[TEST] Testing MCP Dispatcher lifecycle & default tools registration...\n");
    uv_loop_t *loop = uv_default_loop();
    datahub_t *hub = create_test_hub(loop, "/test_mcp_disp_1");
    assert(hub != NULL);

    edge_mcp_env_t env = {.tools = test_point_store_tool_port(),
                         .loop = loop};

    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);
    assert(disp != NULL);

    cJSON *tools = edge_mcp_list_tools_json(disp);
    assert(tools != NULL);
    assert(cJSON_IsArray(tools));
    int tool_count = cJSON_GetArraySize(tools);
    assert(tool_count == 4);
    printf("  --> Verified %d generic MCP tools registered.\n", tool_count);
    cJSON_Delete(tools);

    edge_mcp_dispatcher_destroy(disp);
    destroy_test_hub(hub);
    printf("  --> Dispatcher create/destroy verified successfully!\n");
}

static void test_jsonrpc_initialize_and_ping(void) {
    printf("[TEST] Testing MCP JSON-RPC 2.0 initialize and ping methods...\n");
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(NULL);
    assert(disp != NULL);

    /* 1. initialize handshake */
    const char *init_req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
    char *resp = edge_mcp_dispatch_json(disp, init_req);
    assert(resp != NULL);

    cJSON *resp_json = cJSON_Parse(resp);
    assert(resp_json != NULL);
    cJSON *id_item = cJSON_GetObjectItem(resp_json, "id");
    assert(id_item && id_item->valueint == 1);
    cJSON *result = cJSON_GetObjectItem(resp_json, "result");
    assert(result != NULL);
    cJSON *server_info = cJSON_GetObjectItem(result, "serverInfo");
    assert(server_info != NULL);
    cJSON *server_name = cJSON_GetObjectItem(server_info, "name");
    assert(server_name && strcmp(server_name->valuestring, "edge-mcp-server") == 0);
    cJSON_Delete(resp_json);
    free(resp);

    /* 2. ping */
    const char *ping_req = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"ping\"}";
    resp = edge_mcp_dispatch_json(disp, ping_req);
    assert(resp != NULL);
    resp_json = cJSON_Parse(resp);
    assert(resp_json != NULL);
    assert(cJSON_GetObjectItem(resp_json, "result") != NULL);
    cJSON_Delete(resp_json);
    free(resp);

    edge_mcp_dispatcher_destroy(disp);
    printf("  --> JSON-RPC initialize & ping verified successfully!\n");
}

static void test_jsonrpc_tools_list_and_call(void) {
    printf("[TEST] Testing MCP tools/list and tools/call on physical DataHub...\n");
    uv_loop_t *loop = uv_default_loop();
    datahub_t *hub = create_test_hub(loop, "/test_mcp_disp_2");
    assert(hub != NULL);

    /* Seed DataHub with physical measurements */
    pipe_msg_t msg1 = {.tag_id = 0x1001,
                       .payload = {.val = {.f = 220.5f}},
                       .quality = 0,
                       .type = PIPEMSG_TYPE_SCALAR,
                       .ts = 1000000ULL};
    assert(latest_value_test_write(hub, &msg1) == 0);

    edge_mcp_env_t env = {.tools = test_point_store_tool_port(), .loop = loop};
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);
    assert(disp != NULL);

    /* 1. tools/list */
    const char *list_req = "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/list\"}";
    char *resp = edge_mcp_dispatch_json(disp, list_req);
    assert(resp != NULL);
    cJSON *resp_json = cJSON_Parse(resp);
    assert(resp_json != NULL);
    cJSON *res_obj = cJSON_GetObjectItem(resp_json, "result");
    assert(res_obj != NULL);
    cJSON *tools_arr = cJSON_GetObjectItem(res_obj, "tools");
    assert(tools_arr && cJSON_GetArraySize(tools_arr) == 4);
    cJSON_Delete(resp_json);
    free(resp);

    /* 2. tools/call datahub_read_tags */
    const char *call_req =
        "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"datahub_read_tags\",\"arguments\":{\"tag_ids\":[4097]}}}";
    resp = edge_mcp_dispatch_json(disp, call_req);
    assert(resp != NULL);
    resp_json = cJSON_Parse(resp);
    assert(resp_json != NULL);
    res_obj = cJSON_GetObjectItem(resp_json, "result");
    assert(res_obj != NULL);
    cJSON *content_arr = cJSON_GetObjectItem(res_obj, "content");
    assert(content_arr && cJSON_GetArraySize(content_arr) > 0);
    cJSON *item0 = cJSON_GetArrayItem(content_arr, 0);
    cJSON *text_item = cJSON_GetObjectItem(item0, "text");
    assert(text_item && strstr(text_item->valuestring, "220.5"));
    cJSON_Delete(resp_json);
    free(resp);

    /* 3. tools/call datahub_write_tag */
    const char *write_req =
        "{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"datahub_write_tag\",\"arguments\":{\"tag_id\":4098,"
        "\"value\":49.98,\"quality\":0}}}";
    resp = edge_mcp_dispatch_json(disp, write_req);
    assert(resp != NULL);
    resp_json = cJSON_Parse(resp);
    assert(resp_json != NULL);
    res_obj = cJSON_GetObjectItem(resp_json, "result");
    assert(res_obj != NULL);
    content_arr = cJSON_GetObjectItem(res_obj, "content");
    item0 = cJSON_GetArrayItem(content_arr, 0);
    text_item = cJSON_GetObjectItem(item0, "text");
    assert(text_item && strstr(text_item->valuestring, "\"success\":true"));
    cJSON_Delete(resp_json);
    free(resp);

    /* Verify DataHub value was actually updated */
    pipe_msg_t read_back = {0};
    assert(latest_value_test_read(hub, 4098, &read_back) == 0);
    assert(read_back.payload.val.f > 49.97f && read_back.payload.val.f < 49.99f);

    /* 4. 演示工具已从组件移除，调用应返回 METHOD_NOT_FOUND */
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":13,\"method\":\"tools/"
        "call\",\"params\":{\"name\":\"io_list_channels\",\"arguments\":{}}}");
    assert(resp != NULL && strstr(resp, "-32601"));
    free(resp);

    edge_mcp_dispatcher_destroy(disp);
    destroy_test_hub(hub);
    printf("  --> Tools list and call verified successfully!\n");
}

static void test_jsonrpc_error_handling(void) {
    printf("[TEST] Testing JSON-RPC 2.0 error handling and edge cases...\n");
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(NULL);
    assert(disp != NULL);

    /* 1. Malformed JSON */
    char *resp = edge_mcp_dispatch_json(disp, "invalid json {");
    assert(resp != NULL);
    assert(strstr(resp, "\"-32700\"") || strstr(resp, "-32700"));
    free(resp);

    /* 2. Missing method */
    resp = edge_mcp_dispatch_json(disp, "{\"jsonrpc\":\"2.0\",\"id\":99}");
    assert(resp != NULL);
    assert(strstr(resp, "-32600"));
    free(resp);

    /* 3. Unknown method */
    resp = edge_mcp_dispatch_json(disp,
                                  "{\"jsonrpc\":\"2.0\",\"id\":99,\"method\":\"unknown_method\"}");
    assert(resp != NULL);
    assert(strstr(resp, "-32601"));
    free(resp);

    /* 4. Unknown tool in tools/call */
    resp = edge_mcp_dispatch_json(disp,
                                  "{\"jsonrpc\":\"2.0\",\"id\":100,\"method\":\"tools/"
                                  "call\",\"params\":{\"name\":\"non_existent_tool\"}}");
    assert(resp != NULL);
    assert(strstr(resp, "-32601"));
    free(resp);

    /* 5. Missing params in tools/call */
    resp =
        edge_mcp_dispatch_json(disp, "{\"jsonrpc\":\"2.0\",\"id\":101,\"method\":\"tools/call\"}");
    assert(resp != NULL);
    assert(strstr(resp, "-32602"));
    free(resp);

    edge_mcp_dispatcher_destroy(disp);
    printf("  --> Error handling verified successfully!\n");
}

static void test_direct_c_api_and_benchmark(void) {
    printf("[TEST] Testing direct C API tool invocation & latency benchmark...\n");
    uv_loop_t *loop = uv_default_loop();
    datahub_t *hub = create_test_hub(loop, "/test_mcp_disp_3");
    edge_mcp_env_t env = {.tools = test_point_store_tool_port(), .loop = loop};
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);

    /* Direct C call */
    char *res_str = NULL;
    int rc = edge_mcp_call_tool(disp, "datahub_get_tag_meta", "{\"tag_id\":4097}", &res_str);
    assert(rc == 0);
    assert(res_str != NULL);
    assert(strstr(res_str, "TAG_1001"));
    free(res_str);
    res_str = NULL;
    rc = edge_mcp_call_tool(disp, "datahub_get_tag_meta", "{\"tag_id\":4098}", &res_str);
    assert(rc == 0);
    assert(strstr(res_str, "PHASE_B_VOLTAGE") != NULL);
    free(res_str);
    res_str = NULL;
    rc = edge_mcp_call_tool(disp, "datahub_get_tag_meta", "{\"tag_id\":9999}", &res_str);
    assert(rc != 0 || (res_str && strstr(res_str, "not found")));
    free(res_str);

    /* High frequency dispatch benchmark: 1000 calls */
    uint64_t start = uv_hrtime();
    int iterations = 1000;
    for (int i = 0; i < iterations; i++) {
        char req[128];
        snprintf(req, sizeof(req), "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"ping\"}", i);
        char *r = edge_mcp_dispatch_json(disp, req);
        free(r);
    }
    uint64_t elapsed_ns = uv_hrtime() - start;
    double avg_us = (double)elapsed_ns / (double)iterations / 1000.0;
    printf("  --> 1000 MCP JSON-RPC dispatches completed in %.2f ms (avg %.2f µs/op)\n",
           (double)elapsed_ns / 1000000.0, avg_us);
    assert(avg_us < 100.0); /* Must be sub-100µs industrial latency */

    edge_mcp_dispatcher_destroy(disp);
    destroy_test_hub(hub);
    printf("  --> Direct C API & benchmark verified successfully!\n");
}

int main(void) {
    printf("=== EdgeOS Industrial MCP Dispatcher Unit Tests (AEP-506) ===\n");
    test_dispatcher_create_destroy();
    test_dispatcher_with_fake_tool_port();
    test_write_unknown_tag_rejected();
    test_scan_abnormal_uses_enumerated_tags();
    test_scan_abnormal_caps_output();
    test_read_without_port_is_not_found();
    test_jsonrpc_initialize_and_ping();
    test_jsonrpc_tools_list_and_call();
    test_jsonrpc_error_handling();
    test_direct_c_api_and_benchmark();
    printf("=== All MCP Dispatcher Tests PASSED ===\n");
    return 0;
}
