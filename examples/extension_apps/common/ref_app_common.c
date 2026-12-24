/**
 * @file ref_app_common.c
 * @brief Minimal native reference-app frame loop over the inherited ABI fd.
 */
#include "ref_app_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#define REF_FRAME_MAX (128u * 1024u)

static int send_json(edge_app_sdk_t *sdk, cJSON *root) {
    char *text = cJSON_PrintUnformatted(root);
    if (!text) return -1;
    int rc = edge_app_sdk_send_frame(sdk, text);
    free(text);
    return rc;
}

static int send_ack(edge_app_sdk_t *sdk, double id, int ok, const char *code) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    cJSON_AddNumberToObject(root, "id", id);
    cJSON_AddBoolToObject(root, "ok", ok ? 1 : 0);
    if (ok) {
        cJSON_AddObjectToObject(root, "result");
    } else {
        cJSON_AddStringToObject(root, "code", code ? code : "internal");
    }
    int rc = send_json(sdk, root);
    cJSON_Delete(root);
    return rc;
}

uint64_t ref_app_last_cursor(const char *json) {
    if (!json) return 0;
    cJSON *root = cJSON_Parse(json);
    if (!root) return 0;
    uint64_t cursor = 0;
    cJSON *records = cJSON_GetObjectItemCaseSensitive(root, "records");
    if (cJSON_IsArray(records)) {
        cJSON *record = NULL;
        cJSON_ArrayForEach(record, records) {
            cJSON *item = cJSON_GetObjectItemCaseSensitive(record, "cursor");
            if (cJSON_IsNumber(item) && item->valuedouble > (double)cursor) {
                cursor = (uint64_t)item->valuedouble;
            }
        }
    }
    cJSON_Delete(root);
    return cursor;
}

int ref_app_run(int argc, char **argv, const ref_app_handlers_t *handlers) {
    int fd = 3;
    // rt-alloc-ok: one-time startup frame buffer for the reference app event loop
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0) fd = atoi(argv[i + 1]);
    }
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) return 10;
    char *frame = malloc(REF_FRAME_MAX);
    if (!frame) {
        edge_app_sdk_destroy(sdk);
        return 11;
    }
    int ready = 0;
    int rc = 0;
    int stop = 0;
    while (!stop) {
        if (edge_app_sdk_next_frame(sdk, frame, REF_FRAME_MAX) != 0) break;
        cJSON *root = cJSON_Parse(frame);
        if (!root) {
            rc = 12;
            break;
        }
        cJSON *fn = cJSON_GetObjectItemCaseSensitive(root, "fn");
        cJSON *id_item = cJSON_GetObjectItemCaseSensitive(root, "id");
        double id = cJSON_IsNumber(id_item) ? id_item->valuedouble : 0;
        if (cJSON_IsString(fn) && strcmp(fn->valuestring, "hello") == 0) {
            cJSON *ack = cJSON_CreateObject();
            if (ack) {
                cJSON_AddNumberToObject(ack, "id", id);
                cJSON_AddBoolToObject(ack, "ok", 1);
                cJSON *result = cJSON_AddObjectToObject(ack, "result");
                cJSON_AddStringToObject(result, "abi", "1.0.0");
                if (send_json(sdk, ack) != 0) rc = 13;
                cJSON_Delete(ack);
            }
            if (rc == 0 && !ready && handlers && handlers->on_ready) {
                rc = handlers->on_ready(handlers->ctx, sdk);
            }
            ready = 1;
        } else if (cJSON_IsString(fn) && strcmp(fn->valuestring, "app_init") == 0) {
            if (!ready && handlers && handlers->on_ready) {
                rc = handlers->on_ready(handlers->ctx, sdk);
            }
            ready = 1;
            if (rc == 0 && send_ack(sdk, id, 1, NULL) != 0) rc = 14;
        } else if (cJSON_IsString(fn) && strcmp(fn->valuestring, "app_on_event") == 0) {
            cJSON *args = cJSON_GetObjectItemCaseSensitive(root, "args");
            cJSON *kind = args ? cJSON_GetObjectItemCaseSensitive(args, "kind") : NULL;
            cJSON *payload = args ? cJSON_GetObjectItemCaseSensitive(args, "payload") : NULL;
            const char *kind_text = cJSON_IsString(kind) ? kind->valuestring : "";
            const char *payload_text = cJSON_IsString(payload) ? payload->valuestring : "{}";
            if (handlers && handlers->on_event) {
                if (handlers->on_event(handlers->ctx, sdk, kind_text, payload_text) != 0) rc = 15;
            }
            cJSON *ack = cJSON_CreateObject();
            if (ack) {
                cJSON_AddNumberToObject(ack, "id", id);
                if (send_json(sdk, ack) != 0 && rc == 0) rc = 16;
                cJSON_Delete(ack);
            }
            if (strcmp(kind_text, "app_will_stop") == 0) stop = 1;
        } else if (cJSON_IsString(fn) && strcmp(fn->valuestring, "app_stop") == 0) {
            if (send_ack(sdk, id, 1, NULL) != 0 && rc == 0) rc = 17;
            stop = 1;
        } else if (send_ack(sdk, id, 0, "not_found") != 0 && rc == 0) {
            rc = 18;
        }
        cJSON_Delete(root);
    }
    free(frame);
    edge_app_sdk_destroy(sdk);
    return rc;
}
