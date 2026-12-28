/**
 * @file app_host_v2.c
 * @brief edgeos:app@2.0.0 host-v2 handlers (split from app_host_server.c).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "app_host_quarantine.h"
#include "app_host_server_internal.h"

static void handle_point_publish_batch(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *items = args ? cJSON_GetObjectItemCaseSensitive(args, "items") : NULL;
    if (!cJSON_IsArray(items) || !srv->ports->publish_batch) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    int count = cJSON_GetArraySize(items);
    if (count <= 0 || count > 64) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    if (!app_host_rate_debit(srv, 1, (uint32_t)count)) {
        ah_send_error(srv, id, "rate_limited");
        return;
    }
    app_host_batch_item_t *batch = srv->v2_batch;
    int index = 0;
    int parse_ok = 1;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        cJSON *handle = cJSON_GetObjectItemCaseSensitive(item, "handle");
        cJSON *sample = cJSON_GetObjectItemCaseSensitive(item, "sample");
        if (ah_json_u32(handle, &batch[index].handle) != 0 ||
            ah_parse_sample(sample, &batch[index].sample) != 0) {
            parse_ok = 0;
            break;
        }
        index++;
    }
    if (!parse_ok) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    uint32_t accepted = 0;
    char reason[APP_HOST_REASON_SIZE] = "";
    int rc = srv->ports->publish_batch(srv->ports->ctx, batch, (size_t)count, &accepted, reason,
                                       sizeof(reason));
    if (rc != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer),
             "{\"id\":%llu,\"ok\":true,\"result\":{\"count\":%u}}",
             (unsigned long long)id, accepted);
    (void)ah_send_json(srv, buffer);
}

static void handle_health_report(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *status = args ? cJSON_GetObjectItemCaseSensitive(args, "status") : NULL;
    cJSON *error_count = args ? cJSON_GetObjectItemCaseSensitive(args, "error_count") : NULL;
    cJSON *detail = args ? cJSON_GetObjectItemCaseSensitive(args, "detail") : NULL;
    uint32_t errors = 0;
    if (!status || !cJSON_IsString(status) || ah_json_u32(error_count, &errors) != 0 ||
        !srv->ports->health_report ||
        (detail && !cJSON_IsNull(detail) && !cJSON_IsString(detail))) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    uint8_t parsed = APP_HOST_HEALTH_ONLINE;
    if (strcmp(status->valuestring, "degraded") == 0) {
        parsed = APP_HOST_HEALTH_DEGRADED;
    } else if (strcmp(status->valuestring, "offline") == 0) {
        parsed = APP_HOST_HEALTH_OFFLINE;
    } else if (strcmp(status->valuestring, "online") != 0) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->health_report(srv->ports->ctx, parsed, errors,
                                  cJSON_IsString(detail) ? detail->valuestring : NULL, reason,
                                  sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_command_submit(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *handle = args ? cJSON_GetObjectItemCaseSensitive(args, "handle") : NULL;
    cJSON *value = args ? cJSON_GetObjectItemCaseSensitive(args, "value") : NULL;
    cJSON *req_id = args ? cJSON_GetObjectItemCaseSensitive(args, "req_id") : NULL;
    uint32_t submitted_handle = 0;
    if (ah_json_u32(handle, &submitted_handle) != 0 || !req_id || !cJSON_IsString(req_id) ||
        !req_id->valuestring[0] || !srv->ports->command_submit) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_sample_t sample;
    if (ah_parse_sample_value(value, &sample) != 0) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    char out_req[APP_HOST_REQ_ID_SIZE] = "";
    if (srv->ports->command_submit(srv->ports->ctx, submitted_handle, &sample,
                                   req_id->valuestring, out_req, sizeof(out_req), reason,
                                   sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "denied_policy");
        return;
    }
    char escaped[APP_HOST_REQ_ID_SIZE * 2];
    if (ah_json_escape(out_req, escaped, sizeof(escaped)) != 0) {
        ah_send_error(srv, id, "too_large");
        return;
    }
    snprintf(srv->setting_frame, sizeof(srv->setting_frame),
             "{\"id\":%llu,\"ok\":true,\"result\":{\"req_id\":\"%s\"}}",
             (unsigned long long)id, escaped);
    (void)ah_send_json(srv, srv->setting_frame);
}

static void handle_command_ack(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *ack = args ? cJSON_GetObjectItemCaseSensitive(args, "ack") : NULL;
    cJSON *req_id = ack ? cJSON_GetObjectItemCaseSensitive(ack, "req_id") : NULL;
    cJSON *ok = ack ? cJSON_GetObjectItemCaseSensitive(ack, "ok") : NULL;
    cJSON *code = ack ? cJSON_GetObjectItemCaseSensitive(ack, "code") : NULL;
    cJSON *detail = ack ? cJSON_GetObjectItemCaseSensitive(ack, "detail") : NULL;
    if (!cJSON_IsObject(ack) || !req_id || !cJSON_IsString(req_id) || !req_id->valuestring[0] ||
        !ok || !cJSON_IsBool(ok) || (code && !cJSON_IsNull(code) && !cJSON_IsString(code)) ||
        (detail && !cJSON_IsNull(detail) && !cJSON_IsString(detail))) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_pending_command_t *slot =
        ah_find_command(srv, req_id->valuestring, APP_INFLIGHT_COMMAND);
    if (!slot) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    const char *code_text = cJSON_IsString(code) ? code->valuestring : "";
    const char *detail_text = cJSON_IsString(detail) ? detail->valuestring : "";
    ah_settle_command(srv, slot, cJSON_IsTrue(ok) ? 1 : 0, code_text, detail_text);
    if (srv->closing) return;
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_stream_pull(app_host_server_t *srv, uint64_t id, cJSON *args) {
    if (!srv->ports->stream_pull) {
        ah_send_error(srv, id, "not_supported");
        return;
    }
    cJSON *after = args ? cJSON_GetObjectItemCaseSensitive(args, "after_cursor") : NULL;
    cJSON *limit_item = args ? cJSON_GetObjectItemCaseSensitive(args, "limit") : NULL;
    uint64_t after_cursor = 0;
    uint32_t limit = 0;
    if (ah_json_u64(after, &after_cursor) != 0 || ah_json_u32(limit_item, &limit) != 0 ||
        limit == 0 || limit > 64) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_stream_record_t *records = srv->v2_records;
    size_t count = 0;
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->stream_pull(srv->ports->ctx, after_cursor, limit, records, limit, &count,
                                reason, sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    cJSON *array = cJSON_AddArrayToObject(result, "records");
    int build_ok = root != NULL && result != NULL && array != NULL;
    for (size_t i = 0; i < count && build_ok; i++) {
        char value[256];
        if (ah_sample_value_json(&records[i].sample, value, sizeof(value)) < 0) {
            build_ok = 0;
            break;
        }
        cJSON *obj = cJSON_CreateObject();
        if (!obj) {
            build_ok = 0;
            break;
        }
        cJSON_AddNumberToObject(obj, "cursor", (double)records[i].cursor);
        cJSON_AddNumberToObject(obj, "handle", (double)records[i].handle);
        cJSON_AddNumberToObject(obj, "ts_ms", (double)records[i].ts_ms);
        cJSON *sample = cJSON_CreateObject();
        cJSON *parsed_value = cJSON_Parse(value);
        if (!sample || !parsed_value) {
            cJSON_Delete(obj);
            cJSON_Delete(sample);
            cJSON_Delete(parsed_value);
            build_ok = 0;
            break;
        }
        cJSON_AddItemToObject(sample, "value", parsed_value);
        cJSON_AddStringToObject(sample, "quality", ah_quality_name(records[i].sample.quality));
        cJSON_AddNumberToObject(sample, "source_ts", (double)records[i].sample.source_ts);
        cJSON_AddItemToObject(obj, "sample", sample);
        cJSON_AddItemToArray(array, obj);
    }
    if (!build_ok) {
        cJSON_Delete(root);
        ah_send_error(srv, id, "internal");
        return;
    }
    cJSON_AddNumberToObject(root, "id", (double)id);
    cJSON_AddBoolToObject(root, "ok", 1);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        ah_send_error(srv, id, "internal");
        return;
    }
    int sent = ah_send_json(srv, out);
    free(out);
    if (sent != 0) return;
}

static void handle_stream_ack(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *cursor = args ? cJSON_GetObjectItemCaseSensitive(args, "cursor") : NULL;
    uint64_t parsed = 0;
    if (!srv->ports->stream_ack || ah_json_u64(cursor, &parsed) != 0) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->stream_ack(srv->ports->ctx, parsed, reason, sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_secret_get(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *key = args ? cJSON_GetObjectItemCaseSensitive(args, "key") : NULL;
    if (!key || !cJSON_IsString(key) || !key->valuestring[0] || !srv->ports->secret_get) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    char escaped[APP_HOST_SETTING_SIZE * 2];
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->secret_get(srv->ports->ctx, key->valuestring, srv->setting_value,
                               sizeof(srv->setting_value), reason, sizeof(reason)) != 0) {
        ah_secure_zero(srv->setting_value, sizeof(srv->setting_value));
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    if (ah_json_escape(srv->setting_value, escaped, sizeof(escaped)) != 0) {
        ah_secure_zero(srv->setting_value, sizeof(srv->setting_value));
        ah_secure_zero(escaped, sizeof(escaped));
        ah_send_error(srv, id, "too_large");
        return;
    }
    char prefix[64];
    int prefix_len = snprintf(prefix, sizeof(prefix),
                              "{\"id\":%llu,\"ok\":true,\"result\":{\"value\":\"",
                              (unsigned long long)id);
    const char suffix[] = "\"}}";
    size_t escaped_len = strlen(escaped);
    size_t total = (prefix_len < 0 ? 0 : (size_t)prefix_len) + escaped_len + sizeof(suffix);
    if (prefix_len < 0 || total > sizeof(srv->setting_frame)) {
        ah_secure_zero(srv->setting_value, sizeof(srv->setting_value));
        ah_secure_zero(escaped, sizeof(escaped));
        ah_send_error(srv, id, "too_large");
        return;
    }
    memcpy(srv->setting_frame, prefix, (size_t)prefix_len);
    memcpy(srv->setting_frame + prefix_len, escaped, escaped_len);
    memcpy(srv->setting_frame + prefix_len + escaped_len, suffix, sizeof(suffix));
    (void)ah_send_json_sensitive(srv, srv->setting_frame);
    ah_secure_zero(srv->setting_value, sizeof(srv->setting_value));
    ah_secure_zero(escaped, sizeof(escaped));
    ah_secure_zero(srv->setting_frame, sizeof(srv->setting_frame));
}

static void handle_alarm_raise(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *code = args ? cJSON_GetObjectItemCaseSensitive(args, "code") : NULL;
    cJSON *severity = args ? cJSON_GetObjectItemCaseSensitive(args, "severity") : NULL;
    cJSON *detail = args ? cJSON_GetObjectItemCaseSensitive(args, "detail") : NULL;
    if (!code || !cJSON_IsString(code) || !code->valuestring[0] ||
        strlen(code->valuestring) >= 64 || !severity || !cJSON_IsString(severity) ||
        (strcmp(severity->valuestring, "info") != 0 &&
         strcmp(severity->valuestring, "warn") != 0 &&
         strcmp(severity->valuestring, "error") != 0 &&
         strcmp(severity->valuestring, "critical") != 0) ||
        (detail && !cJSON_IsNull(detail) &&
         (!cJSON_IsString(detail) || strlen(detail->valuestring) >= 128)) ||
        !srv->ports->alarm_raise) {
        ah_send_error(srv, id,
                      srv->ports->alarm_raise ? "invalid" : "not_supported");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->alarm_raise(srv->ports->ctx, code->valuestring, severity->valuestring,
                                cJSON_IsString(detail) ? detail->valuestring : "", reason,
                                sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_alarm_clear(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *code = args ? cJSON_GetObjectItemCaseSensitive(args, "code") : NULL;
    if (!code || !cJSON_IsString(code) || !code->valuestring[0] ||
        strlen(code->valuestring) >= 64 || !srv->ports->alarm_clear) {
        ah_send_error(srv, id,
                      srv->ports->alarm_clear ? "invalid" : "not_supported");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->alarm_clear(srv->ports->ctx, code->valuestring, reason, sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_point_history_query(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *handle = args ? cJSON_GetObjectItemCaseSensitive(args, "handle") : NULL;
    cJSON *start = args ? cJSON_GetObjectItemCaseSensitive(args, "start_ms") : NULL;
    cJSON *end = args ? cJSON_GetObjectItemCaseSensitive(args, "end_ms") : NULL;
    cJSON *max_rows = args ? cJSON_GetObjectItemCaseSensitive(args, "max_rows") : NULL;
    uint32_t handle_value = 0;
    uint64_t start_ms = 0;
    uint64_t end_ms = 0;
    uint32_t rows_max = 0;
    if (!srv->ports->point_history_query || ah_json_u32(handle, &handle_value) != 0 ||
        ah_json_u64(start, &start_ms) != 0 || ah_json_u64(end, &end_ms) != 0 ||
        ah_json_u32(max_rows, &rows_max) != 0 || rows_max == 0 || rows_max > 500 ||
        end_ms < start_ms) {
        ah_send_error(srv, id,
                      srv->ports->point_history_query ? "invalid" : "not_supported");
        return;
    }
    app_host_history_row_t *rows = srv->v2_history;
    size_t count = 0;
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->point_history_query(srv->ports->ctx, handle_value, start_ms, end_ms,
                                        rows_max, rows, rows_max, &count, reason,
                                        sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    if (count > rows_max) count = rows_max;
    cJSON *root = cJSON_CreateObject();
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    cJSON *array = cJSON_AddArrayToObject(result, "rows");
    int build_ok = root != NULL && result != NULL && array != NULL;
    for (size_t i = 0; i < count && build_ok; i++) {
        char value[256];
        if (ah_sample_value_json(&rows[i].sample, value, sizeof(value)) < 0) {
            build_ok = 0;
            break;
        }
        cJSON *parsed_value = cJSON_Parse(value);
        cJSON *obj = cJSON_CreateObject();
        if (!parsed_value || !obj) {
            cJSON_Delete(parsed_value);
            cJSON_Delete(obj);
            build_ok = 0;
            break;
        }
        cJSON_AddNumberToObject(obj, "ts_ms", (double)rows[i].ts_ms);
        cJSON_AddItemToObject(obj, "value", parsed_value);
        cJSON_AddStringToObject(obj, "quality", ah_quality_name(rows[i].sample.quality));
        cJSON_AddItemToArray(array, obj);
    }
    if (!build_ok) {
        cJSON_Delete(root);
        ah_send_error(srv, id, "internal");
        return;
    }
    cJSON_AddNumberToObject(root, "id", (double)id);
    cJSON_AddBoolToObject(root, "ok", 1);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        ah_send_error(srv, id, "internal");
        return;
    }
    (void)ah_send_json(srv, out);
    free(out);
}

static void handle_action_ack(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *ack = args ? cJSON_GetObjectItemCaseSensitive(args, "ack") : NULL;
    cJSON *req_id = ack ? cJSON_GetObjectItemCaseSensitive(ack, "req_id") : NULL;
    cJSON *ok = ack ? cJSON_GetObjectItemCaseSensitive(ack, "ok") : NULL;
    cJSON *result_json = ack ? cJSON_GetObjectItemCaseSensitive(ack, "result_json") : NULL;
    cJSON *code = ack ? cJSON_GetObjectItemCaseSensitive(ack, "code") : NULL;
    if (!cJSON_IsObject(ack) || !req_id || !cJSON_IsString(req_id) || !req_id->valuestring[0] ||
        !ok || !cJSON_IsBool(ok) ||
        (result_json && !cJSON_IsNull(result_json) && !cJSON_IsString(result_json)) ||
        (code && !cJSON_IsNull(code) && !cJSON_IsString(code))) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_pending_command_t *slot =
        ah_find_command(srv, req_id->valuestring, APP_INFLIGHT_ACTION);
    if (!slot) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    const char *result_text = cJSON_IsString(result_json) ? result_json->valuestring : "";
    const char *code_text = cJSON_IsString(code) ? code->valuestring : "";
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->action_ack &&
        srv->ports->action_ack(srv->ports->ctx, req_id->valuestring, cJSON_IsTrue(ok) ? 1 : 0,
                               result_text, code_text, reason, sizeof(reason)) != 0) {
        ah_settle_command(srv, slot, 0, reason[0] ? reason : "internal", result_text);
        if (srv->closing) return;
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    if (srv->closing) return;
    ah_settle_command(srv, slot, cJSON_IsTrue(ok) ? 1 : 0, code_text, result_text);
    if (srv->closing) return;
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}


static void handle_point_read_batch(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *handles = args ? cJSON_GetObjectItemCaseSensitive(args, "handles") : NULL;
    if (!srv->ports->read) {
        ah_send_error(srv, id, "not_supported");
        return;
    }
    if (!cJSON_IsArray(handles)) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    int count = cJSON_GetArraySize(handles);
    if (count <= 0 || count > 64) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    if (!app_host_rate_debit(srv, (uint32_t)count, 0)) {
        ah_send_error(srv, id, "rate_limited");
        return;
    }
    uint32_t parsed[64];
    int index = 0;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, handles) {
        if (index >= 64 || ah_json_u32(item, &parsed[index]) != 0) {
            ah_send_error(srv, id, "invalid");
            return;
        }
        index++;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    cJSON *items = cJSON_AddArrayToObject(result, "items");
    int build_ok = root != NULL && result != NULL && items != NULL;
    char reason[APP_HOST_REASON_SIZE] = "";
    for (int i = 0; i < count && build_ok; i++) {
        app_host_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        reason[0] = '\0';
        if (srv->ports->read(srv->ports->ctx, parsed[i], &sample, reason, sizeof(reason)) != 0) {
            cJSON_Delete(root);
            ah_send_error(srv, id, reason[0] ? reason : "internal");
            return;
        }
        char value[256];
        if (ah_sample_value_json(&sample, value, sizeof(value)) < 0) {
            build_ok = 0;
            break;
        }
        cJSON *parsed_value = cJSON_Parse(value);
        cJSON *entry = cJSON_CreateObject();
        cJSON *sample_obj = cJSON_CreateObject();
        if (!parsed_value || !entry || !sample_obj) {
            cJSON_Delete(parsed_value);
            cJSON_Delete(entry);
            cJSON_Delete(sample_obj);
            build_ok = 0;
            break;
        }
        cJSON_AddNumberToObject(entry, "handle", (double)parsed[i]);
        cJSON_AddItemToObject(sample_obj, "value", parsed_value);
        cJSON_AddStringToObject(sample_obj, "quality", ah_quality_name(sample.quality));
        cJSON_AddNumberToObject(sample_obj, "source_ts", (double)sample.source_ts);
        cJSON_AddItemToObject(entry, "sample", sample_obj);
        cJSON_AddItemToArray(items, entry);
    }
    if (!build_ok) {
        cJSON_Delete(root);
        ah_send_error(srv, id, "internal");
        return;
    }
    cJSON_AddNumberToObject(root, "id", (double)id);
    cJSON_AddBoolToObject(root, "ok", 1);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        ah_send_error(srv, id, "internal");
        return;
    }
    (void)ah_send_json(srv, out);
    free(out);
}

static void handle_point_list(app_host_server_t *srv, uint64_t id, cJSON *args) {
    if (!srv->ports->point_list) {
        ah_send_error(srv, id, "not_supported");
        return;
    }
    cJSON *offset_item = args ? cJSON_GetObjectItemCaseSensitive(args, "offset") : NULL;
    cJSON *limit_item = args ? cJSON_GetObjectItemCaseSensitive(args, "limit") : NULL;
    uint32_t offset = 0;
    uint32_t limit = 0;
    if (ah_json_u32(offset_item, &offset) != 0 || ah_json_u32(limit_item, &limit) != 0 ||
        limit == 0 || limit > 64) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_point_info_t *points = srv->v2_points;
    size_t count = 0;
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->point_list(srv->ports->ctx, offset, limit, points, 64, &count, reason,
                               sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    if (count > limit) count = limit;
    cJSON *root = cJSON_CreateObject();
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    cJSON *array = cJSON_AddArrayToObject(result, "points");
    int build_ok = root != NULL && result != NULL && array != NULL;
    for (size_t i = 0; i < count && build_ok; i++) {
        cJSON *obj = cJSON_CreateObject();
        if (!obj) {
            build_ok = 0;
            break;
        }
        cJSON_AddNumberToObject(obj, "handle", (double)points[i].handle);
        cJSON_AddStringToObject(obj, "name", points[i].name);
        cJSON_AddStringToObject(obj, "access",
                                points[i].access == APP_HOST_ACCESS_PUBLISH ? "publish" : "read");
        cJSON_AddItemToArray(array, obj);
    }
    if (!build_ok) {
        cJSON_Delete(root);
        ah_send_error(srv, id, "internal");
        return;
    }
    cJSON_AddNumberToObject(root, "id", (double)id);
    cJSON_AddBoolToObject(root, "ok", 1);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        ah_send_error(srv, id, "internal");
        return;
    }
    (void)ah_send_json(srv, out);
    free(out);
}

static void handle_kv_get(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *key = args ? cJSON_GetObjectItemCaseSensitive(args, "key") : NULL;
    if (!key || !cJSON_IsString(key) || !key->valuestring || !key->valuestring[0] ||
        !srv->ports->kv_get) {
        ah_send_error(srv, id, srv->ports->kv_get ? "invalid" : "not_supported");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->kv_get(srv->ports->ctx, key->valuestring, srv->setting_value,
                           sizeof(srv->setting_value), reason, sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    if (!root || !result) {
        cJSON_Delete(root);
        ah_send_error(srv, id, "internal");
        return;
    }
    cJSON_AddNumberToObject(root, "id", (double)id);
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddStringToObject(result, "value", srv->setting_value);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        ah_send_error(srv, id, "internal");
        return;
    }
    (void)ah_send_json(srv, out);
    free(out);
}

static void handle_kv_set(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *key = args ? cJSON_GetObjectItemCaseSensitive(args, "key") : NULL;
    cJSON *value = args ? cJSON_GetObjectItemCaseSensitive(args, "value") : NULL;
    if (!key || !cJSON_IsString(key) || !key->valuestring || !key->valuestring[0] ||
        !value || !cJSON_IsString(value) || !value->valuestring || !srv->ports->kv_set) {
        ah_send_error(srv, id, srv->ports->kv_set ? "invalid" : "not_supported");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->kv_set(srv->ports->ctx, key->valuestring, value->valuestring, reason,
                           sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_kv_delete(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *key = args ? cJSON_GetObjectItemCaseSensitive(args, "key") : NULL;
    if (!key || !cJSON_IsString(key) || !key->valuestring || !key->valuestring[0] ||
        !srv->ports->kv_delete) {
        ah_send_error(srv, id, srv->ports->kv_delete ? "invalid" : "not_supported");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->kv_delete(srv->ports->ctx, key->valuestring, reason, sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

typedef void (*app_host_v2_handler_t)(app_host_server_t *srv, uint64_t id, cJSON *args);

typedef struct {
    const char *fn;
    app_host_v2_handler_t handler;
    uint8_t debit; /* 0 when the handler performs its own rate debit */
} app_host_v2_route_t;

static const app_host_v2_route_t kV2Routes[] = {
    {"point_publish_batch", handle_point_publish_batch, 0},
    {"health_report", handle_health_report, 1},
    {"command_submit", handle_command_submit, 1},
    {"command_ack", handle_command_ack, 1},
    {"stream_pull", handle_stream_pull, 1},
    {"stream_ack", handle_stream_ack, 1},
    {"secret_get", handle_secret_get, 1},
    {"alarm_raise", handle_alarm_raise, 1},
    {"alarm_clear", handle_alarm_clear, 1},
    {"point_history_query", handle_point_history_query, 1},
    {"action_ack", handle_action_ack, 1},
    {"point_read_batch", handle_point_read_batch, 0},
    {"point_list", handle_point_list, 1},
    {"kv_get", handle_kv_get, 1},
    {"kv_set", handle_kv_set, 1},
    {"kv_delete", handle_kv_delete, 1},
};

int app_host_v2_dispatch(app_host_server_t *srv, uint64_t id, const char *fn, cJSON *args) {
    const app_host_v2_route_t *route = NULL;
    for (size_t i = 0; i < sizeof(kV2Routes) / sizeof(kV2Routes[0]); i++) {
        if (strcmp(fn, kV2Routes[i].fn) == 0) {
            route = &kV2Routes[i];
            break;
        }
    }
    if (!route) return 0;
    if (route->debit && !app_host_rate_debit(srv, 1, 0)) {
        ah_send_error(srv, id, "rate_limited");
        return 1;
    }
    /* ADR-0024 CPU/I/O 分离计量：CPU 用线程 CPU 时钟，墙钟含 I/O 等待；
     * 本次只累计与计数超预算，不中断执行（硬中止待 WAMR 真机验证）。 */
    app_cpu_meter_t meter;
    app_cpu_meter_begin(&meter, app_thread_cpu_ns(), app_wall_ns());
    route->handler(srv, id, args);
    app_cpu_sample_t sample = app_cpu_meter_end(&meter, app_thread_cpu_ns(), app_wall_ns());
    srv->cpu_total_ns += sample.cpu_ns;
    srv->io_wait_total_ns += sample.io_ns;
    if (app_cpu_meter_verdict(&sample, APP_CPU_BUDGET_DEFAULT_MS, 0) == APP_CPU_OVER_BUDGET) {
        srv->cpu_over_budget_count++;
    }
    return 1;
}
