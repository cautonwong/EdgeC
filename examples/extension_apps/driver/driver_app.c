/*
 * Reference Extension App: Southbound driver (native, ABI v2).
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#include "ref_app_common.h"

static int call_ok(edge_app_sdk_t *sdk, const char *fn, const char *args, char *result,
                   size_t cap, const char **err_out) {
    const char *err = edge_app_sdk_call(sdk, fn, args, result, cap);
    if (err_out) *err_out = err;
    return err == NULL ? 0 : -1;
}

static int log_line(edge_app_sdk_t *sdk, const char *level, const char *message) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    cJSON_AddStringToObject(root, "level", level);
    cJSON_AddStringToObject(root, "message", message);
    char *args = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!args) return -1;
    char result[256];
    (void)edge_app_sdk_call(sdk, "log", args, result, sizeof(result));
    free(args);
    return 0;
}

static int report_health(edge_app_sdk_t *sdk) {
    char result[256];
    const char *err = NULL;
    if (call_ok(sdk, "health_report",
                "{\"status\":\"online\",\"error_count\":0,\"detail\":null}", result,
                sizeof(result), &err) != 0) {
        char message[160];
        snprintf(message, sizeof(message), "health_report failed: %s", err ? err : "unknown");
        (void)log_line(sdk, "error", message);
        return -1;
    }
    return 0;
}

static int driver_device_io_ready(void) {
    const char *fds = getenv("EDGEC_DEVICE_FDS");
    if (!fds || !fds[0]) return 0;
    if (strcmp(fds, "4") != 0) return -1;
    if (fcntl(4, F_GETFD) < 0) return -1;
    int flags = fcntl(4, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(4, F_SETFL, flags | O_NONBLOCK);
    char buffer[8];
    ssize_t got = read(4, buffer, sizeof(buffer));
    if (got > 0 && buffer[0] != 'D') return -1;
    return 1;
}

static int driver_ready(void *ctx, edge_app_sdk_t *sdk) {
    (void)ctx;
    int device = driver_device_io_ready();
    if (device < 0) return 7;
    if (device > 0) (void)log_line(sdk, "info", "ref-driver device fd 4 ok");
    if (report_health(sdk) != 0) return 2;
    char resolved[256];
    const char *err = NULL;
    if (call_ok(sdk, "point_resolve", "{\"name\":\"app.ref-driver.value\"}", resolved,
                sizeof(resolved), &err) != 0) {
        char message[160];
        snprintf(message, sizeof(message), "point_resolve failed: %s", err ? err : "unknown");
        (void)log_line(sdk, "error", message);
        return 3;
    }
    cJSON *res = cJSON_Parse(resolved);
    cJSON *handle_item = res ? cJSON_GetObjectItemCaseSensitive(res, "handle") : NULL;
    if (!cJSON_IsNumber(handle_item)) {
        cJSON_Delete(res);
        return 4;
    }
    unsigned handle = (unsigned)handle_item->valuedouble;
    cJSON_Delete(res);

    cJSON *args = cJSON_CreateObject();
    cJSON *items = args ? cJSON_AddArrayToObject(args, "items") : NULL;
    for (int i = 0; i < 10 && items; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) break;
        cJSON_AddNumberToObject(item, "handle", (double)handle);
        cJSON *sample = cJSON_AddObjectToObject(item, "sample");
        cJSON *value = cJSON_AddObjectToObject(sample, "value");
        cJSON_AddNumberToObject(value, "float", (double)(i + 1));
        cJSON_AddStringToObject(sample, "quality", "good");
        cJSON_AddNumberToObject(sample, "source_ts", 1720000000000.0 + i);
        cJSON_AddItemToArray(items, item);
    }
    char *args_text = args ? cJSON_PrintUnformatted(args) : NULL;
    cJSON_Delete(args);
    if (!args_text) return 5;
    char result[512];
    int rc = call_ok(sdk, "point_publish_batch", args_text, result, sizeof(result), &err);
    free(args_text);
    if (rc != 0) {
        char message[160];
        snprintf(message, sizeof(message), "point_publish_batch failed: %s",
                 err ? err : "unknown");
        (void)log_line(sdk, "error", message);
        return 6;
    }
    char message[160];
    snprintf(message, sizeof(message), "ref-driver published 10 samples handle=%u", handle);
    (void)log_line(sdk, "info", message);
    return 0;
}

static int driver_event(void *ctx, edge_app_sdk_t *sdk, const char *kind,
                        const char *payload_json) {
    (void)ctx;
    if (!kind) return 0;
    if (strcmp(kind, "tick") == 0) {
        (void)report_health(sdk);
        return 0;
    }
    if (strcmp(kind, "command_write") == 0) {
        cJSON *payload = cJSON_Parse(payload_json ? payload_json : "{}");
        cJSON *req = payload ? cJSON_GetObjectItemCaseSensitive(payload, "req_id") : NULL;
        if (!cJSON_IsString(req) || !req->valuestring[0]) {
            cJSON_Delete(payload);
            return 0;
        }
        cJSON *ack = cJSON_CreateObject();
        if (!ack) {
            cJSON_Delete(payload);
            return 0;
        }
        cJSON *inner = cJSON_AddObjectToObject(ack, "ack");
        cJSON_AddStringToObject(inner, "req_id", req->valuestring);
        cJSON_AddBoolToObject(inner, "ok", 1);
        cJSON_AddNullToObject(inner, "code");
        cJSON_AddStringToObject(inner, "detail", "driver applied");
        char *args = cJSON_PrintUnformatted(ack);
        cJSON_Delete(ack);
        cJSON_Delete(payload);
        if (args) {
            char result[256];
            (void)edge_app_sdk_call(sdk, "command_ack", args, result, sizeof(result));
            free(args);
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    ref_app_handlers_t handlers = {.on_ready = driver_ready,
                                   .on_event = driver_event,
                                   .ctx = NULL};
    return ref_app_run(argc, argv, &handlers);
}
