/* Release builds define NDEBUG, which erases assert() into an empty statement. */
#undef NDEBUG
/**
 * @file test_iems_mcp_session.c
 * @brief G4 Consumer: MCP reads the product's persisted point store.
 */

#include <assert.h>
#include <cjson/cJSON.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "edgeos/edge_mcp_dispatcher.h"
#include "iems_driver_adapter.h"
#include "iems_mcp_session.h"
#include "iems_node.h"
#include "point_store.h"

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int write_scalar(point_store_t *store, uint32_t tag_id, double value, uint8_t quality) {
    int mapped = iems_tag_map_fn(tag_id, 0);
    if (mapped < 0) return -1;
    point_slot_t slot = {
        .handle = (uint32_t)mapped,
        .source_ts_ns = now_ns(),
        .server_ts_ns = now_ns(),
        .value_type = (uint8_t)EDGE_VAL_F64,
        .quality = quality,
        .flags = (uint8_t)EDGE_POINT_FLAG_VALID,
    };
    slot.val.f64 = value;
    return point_store_write(store, (uint32_t)mapped, &slot);
}

/* tools/call replies carry the tool payload inside result.content[0].text. */
static cJSON *tool_payload(const char *response) {
    cJSON *root = cJSON_Parse(response);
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

static void test_product_snapshot_and_wal_read(void) {
    char snap[] = "/tmp/test_iems_mcp_session_snap_XXXXXX";
    char wal[] = "/tmp/test_iems_mcp_session_wal_XXXXXX";
    int fd = mkstemp(snap);
    assert(fd >= 0);
    close(fd);
    fd = mkstemp(wal);
    assert(fd >= 0);
    close(fd);
    /* save_snapshot/wal_append create the files themselves. */
    unlink(snap);
    unlink(wal);

    point_store_t store;
    point_slot_t *slots = aligned_alloc(64, (size_t)IEMS_DATAHUB_CAPACITY * sizeof(point_slot_t));
    assert(slots);
    assert(point_store_init(&store, slots, IEMS_APP_BASE, IEMS_APP_SLOT_TOTAL, NULL, NULL) == 0);

    /* The snapshot carries abnormal 1001; the WAL frame after it carries good 1002. */
    assert(write_scalar(&store, IEMS_TAG_VOLTAGE_PHASE_A, 220.5, (uint8_t)EDGE_QUAL_BAD) == 0);
    assert(point_store_save_snapshot(&store, snap) == 0);
    assert(write_scalar(&store, IEMS_TAG_CURRENT_PHASE_A, 12.25, (uint8_t)EDGE_QUAL_GOOD) == 0);
    int current = iems_tag_map_fn(IEMS_TAG_CURRENT_PHASE_A, 0);
    assert(current >= 0);
    assert(point_store_wal_append(&store, wal, (uint32_t)current) == 0);
    free(slots);

    iems_mcp_session_t *session = iems_mcp_session_open(snap, wal);
    assert(session);
    edge_mcp_env_t env = {.tools = iems_mcp_session_tool_port(session)};
    edge_mcp_dispatcher_t *disp = edge_mcp_dispatcher_create(&env);
    assert(disp);

    char *resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_read_tags\",\"arguments\":{\"tag_ids\":[1001,1002,60000]}}}");
    assert(resp);
    cJSON *payload = tool_payload(resp);
    cJSON *tags = cJSON_GetObjectItem(payload, "tags");
    assert(cJSON_IsArray(tags));
    assert(cJSON_GetArraySize(tags) == 3);

    cJSON *tag = cJSON_GetArrayItem(tags, 0);
    assert(cJSON_GetObjectItem(tag, "tag_id")->valueint == 1001);
    assert(fabs(cJSON_GetObjectItem(tag, "value")->valuedouble - 220.5) < 1e-9);
    tag = cJSON_GetArrayItem(tags, 1);
    assert(cJSON_GetObjectItem(tag, "tag_id")->valueint == 1002);
    assert(fabs(cJSON_GetObjectItem(tag, "value")->valuedouble - 12.25) < 1e-9);
    /* An unmapped tag is not_found; the adapter never coerces 0.0. */
    tag = cJSON_GetArrayItem(tags, 2);
    assert(cJSON_IsNull(cJSON_GetObjectItem(tag, "value")));
    cJSON *status = cJSON_GetObjectItem(tag, "status");
    assert(cJSON_IsString(status));
    assert(strcmp(status->valuestring, "not_found") == 0);
    cJSON_Delete(payload);
    free(resp);

    /* Metadata is the product catalog, not a test table. */
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_get_tag_meta\",\"arguments\":{\"tag_id\":1001}}}");
    assert(resp);
    payload = tool_payload(resp);
    cJSON *name = cJSON_GetObjectItem(payload, "name");
    assert(cJSON_IsString(name));
    assert(strcmp(name->valuestring, "VOLTAGE_PHASE_A") == 0);
    cJSON_Delete(payload);
    free(resp);

    /* The view is read-only: a write must fail, not report success. */
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_write_tag\",\"arguments\":{\"tag_id\":1001,\"value\":1.0}}}");
    assert(resp);
    payload = tool_payload(resp);
    cJSON *success = cJSON_GetObjectItem(payload, "success");
    assert(cJSON_IsBool(success));
    assert(!cJSON_IsTrue(success));
    cJSON_Delete(payload);
    free(resp);

    /* Scanning abnormal tags enumerates registered metadata IDs, not 1..255. */
    resp = edge_mcp_dispatch_json(
        disp,
        "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"datahub_scan_abnormal\",\"arguments\":{}}}");
    assert(resp);
    payload = tool_payload(resp);
    assert(cJSON_GetObjectItem(payload, "abnormal_count")->valueint == 1);
    cJSON *abnormal = cJSON_GetObjectItem(payload, "abnormal_tags");
    assert(cJSON_IsArray(abnormal));
    assert(cJSON_GetArraySize(abnormal) == 1);
    cJSON *abnormal_tag = cJSON_GetArrayItem(abnormal, 0);
    assert(cJSON_GetObjectItem(abnormal_tag, "tag_id")->valueint == 1001);
    assert(cJSON_GetObjectItem(abnormal_tag, "quality")->valueint == 1);
    cJSON_Delete(payload);
    free(resp);

    edge_mcp_dispatcher_destroy(disp);
    iems_mcp_session_close(session);
    unlink(snap);
    unlink(wal);
}

int main(void) {
    printf("[TEST] MCP reads the persisted product point store...\n");
    test_product_snapshot_and_wal_read();
    printf("  --> Snapshot+WAL value read, unknown tag not_found, write rejected.\n");
    return 0;
}
