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

#include "app_host_server_internal.h"

static void secure_zero(void *ptr, size_t len) {
    volatile unsigned char *bytes = (volatile unsigned char *)ptr;
    while (len--) *bytes++ = 0;
}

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
    if (!cJSON_IsString(status) || ah_json_u32(error_count, &errors) != 0 || !srv->ports->health_report ||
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
    if (ah_json_u32(handle, &submitted_handle) != 0 || !cJSON_IsString(req_id) ||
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
    if (!cJSON_IsObject(ack) || !cJSON_IsString(req_id) || !req_id->valuestring[0] ||
        !cJSON_IsBool(ok) || (code && !cJSON_IsNull(code) && !cJSON_IsString(code)) ||
        (detail && !cJSON_IsNull(detail) && !cJSON_IsString(detail))) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_pending_command_t *slot = ah_find_command(srv, req_id->valuestring);
    if (!slot) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    const char *code_text = cJSON_IsString(code) ? code->valuestring : "";
    const char *detail_text = cJSON_IsString(detail) ? detail->valuestring : "";
    ah_settle_command(srv, slot, cJSON_IsTrue(ok) ? 1 : 0, code_text, detail_text);
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_stream_pull(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *after = args ? cJSON_GetObjectItemCaseSensitive(args, "after_cursor") : NULL;
    cJSON *limit_item = args ? cJSON_GetObjectItemCaseSensitive(args, "limit") : NULL;
    uint64_t after_cursor = 0;
    uint32_t limit = 0;
    if (!srv->ports->stream_pull || ah_json_u64(after, &after_cursor) != 0 ||
        ah_json_u32(limit_item, &limit) != 0 || limit == 0 || limit > 64) {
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
    if (!cJSON_IsString(key) || !key->valuestring[0] || !srv->ports->secret_get) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    char escaped[APP_HOST_SETTING_SIZE * 2];
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->secret_get(srv->ports->ctx, key->valuestring, srv->setting_value,
                               sizeof(srv->setting_value), reason, sizeof(reason)) != 0) {
        secure_zero(srv->setting_value, sizeof(srv->setting_value));
        ah_send_error(srv, id, reason[0] ? reason : "internal");
        return;
    }
    if (ah_json_escape(srv->setting_value, escaped, sizeof(escaped)) != 0) {
        secure_zero(srv->setting_value, sizeof(srv->setting_value));
        secure_zero(escaped, sizeof(escaped));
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
        secure_zero(srv->setting_value, sizeof(srv->setting_value));
        secure_zero(escaped, sizeof(escaped));
        ah_send_error(srv, id, "too_large");
        return;
    }
    memcpy(srv->setting_frame, prefix, (size_t)prefix_len);
    memcpy(srv->setting_frame + prefix_len, escaped, escaped_len);
    memcpy(srv->setting_frame + prefix_len + escaped_len, suffix, sizeof(suffix));
    (void)ah_send_json(srv, srv->setting_frame);
    secure_zero(srv->setting_value, sizeof(srv->setting_value));
    secure_zero(escaped, sizeof(escaped));
    secure_zero(srv->setting_frame, sizeof(srv->setting_frame));
}

int app_host_v2_dispatch(app_host_server_t *srv, uint64_t id, const char *fn, cJSON *args) {
    if (strcmp(fn, "point_publish_batch") == 0) {
        handle_point_publish_batch(srv, id, args);
        return 1;
    }
    int known = strcmp(fn, "health_report") == 0 || strcmp(fn, "command_submit") == 0 ||
                strcmp(fn, "command_ack") == 0 || strcmp(fn, "stream_pull") == 0 ||
                strcmp(fn, "stream_ack") == 0 || strcmp(fn, "secret_get") == 0;
    if (!known) return 0;
    if (!app_host_rate_debit(srv, 1, 0)) {
        ah_send_error(srv, id, "rate_limited");
        return 1;
    }
    if (strcmp(fn, "health_report") == 0) {
        handle_health_report(srv, id, args);
    } else if (strcmp(fn, "command_submit") == 0) {
        handle_command_submit(srv, id, args);
    } else if (strcmp(fn, "command_ack") == 0) {
        handle_command_ack(srv, id, args);
    } else if (strcmp(fn, "stream_pull") == 0) {
        handle_stream_pull(srv, id, args);
    } else if (strcmp(fn, "stream_ack") == 0) {
        handle_stream_ack(srv, id, args);
    } else {
        handle_secret_get(srv, id, args);
    }
    return 1;
}
