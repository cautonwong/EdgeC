/**
 * @file iems_control_points.c
 * @brief Management-plane ports: device inventory, point store and the alarm
 *        ack/silence/query surface.
 */

#include "iems_app_manager_adapter.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <cjson/cJSON.h>
#include <sqlite3.h>
#include <uv.h>

#include "edge_time_trust.h"
#include "iems_alarm_management.h"
#include "point_store.h"
#include "sqlite_service.h"

char *iems_control_devices_json(void *ctx) {
    iems_control_ctx_t *c = (iems_control_ctx_t *)ctx;
    sqlite3 *db = (c && c->db) ? (sqlite3 *)sqlite_svc_get_db_handle(c->db) : NULL;
    if (!db) return NULL;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT id, addr, protocol FROM inventory ORDER BY id", -1,
                           &stmt, NULL) != SQLITE_OK) {
        return NULL;
    }
    cJSON *array = cJSON_CreateArray();
    if (!array) {
        sqlite3_finalize(stmt);
        return NULL;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        cJSON *row = cJSON_CreateObject();
        if (!row) continue;
        cJSON_AddNumberToObject(row, "id", sqlite3_column_int(stmt, 0));
        const unsigned char *addr = sqlite3_column_text(stmt, 1);
        const unsigned char *protocol = sqlite3_column_text(stmt, 2);
        cJSON_AddStringToObject(row, "addr", addr ? (const char *)addr : "");
        cJSON_AddStringToObject(row, "protocol", protocol ? (const char *)protocol : "");
        cJSON_AddItemToArray(array, row);
    }
    sqlite3_finalize(stmt);
    char *json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    return json;
}

char *iems_control_points_latest_json(void *ctx, const char *handles_csv) {
    iems_control_ctx_t *c = (iems_control_ctx_t *)ctx;
    if (!c || !c->store || !handles_csv) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON *items = cJSON_AddArrayToObject(root, "items");
    if (!items) {
        cJSON_Delete(root);
        return NULL;
    }
    uint64_t now_ns = uv_hrtime();
    const char *p = handles_csv;
    while (*p) {
        char *end = NULL;
        unsigned long handle = strtoul(p, &end, 10);
        if (end == p) break;
        p = *end == ',' ? end + 1 : end;
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddNumberToObject(item, "handle", (double)handle);
        point_slot_t slot;
        bool stale = false;
        int rc = point_store_read(c->store, (uint32_t)handle, &slot, &stale);
        if (rc == 0) {
            cJSON_AddBoolToObject(item, "found", 1);
            cJSON_AddNumberToObject(item, "quality", slot.quality);
            cJSON_AddNumberToObject(item, "flags", slot.flags);
            cJSON_AddBoolToObject(item, "stale",
                                  stale || point_store_is_stale(&slot, now_ns));
            cJSON_AddNumberToObject(item, "server_ts_ns", (double)slot.server_ts_ns);
            switch (slot.value_type) {
                case EDGE_VAL_F64:
                    cJSON_AddNumberToObject(item, "value", slot.val.f64);
                    break;
                case EDGE_VAL_BOOL:
                    cJSON_AddBoolToObject(item, "value", slot.val.u64 != 0);
                    break;
                case EDGE_VAL_U64:
                    cJSON_AddNumberToObject(item, "value", (double)slot.val.u64);
                    break;
                default:
                    cJSON_AddNumberToObject(item, "value", (double)slot.val.i64);
                    break;
            }
        } else {
            cJSON_AddBoolToObject(item, "found", 0);
        }
        cJSON_AddItemToArray(items, item);
        if (!*p) break;
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/* --- Alarm management surface (gate §4 item 4 proposal; ratification pending) --- */

static char *_alarm_json_error(int status_code, const char *code, int *status) {
    if (status) *status = status_code;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "status", "error");
    cJSON_AddStringToObject(root, "code", code);
    cJSON_AddStringToObject(root, "reason", code);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

static void _alarm_iso_time(int64_t ms, char *out, size_t cap) {
    if (cap == 0) return;
    out[0] = '\0';
    if (ms <= 0) return;
    time_t seconds = (time_t)(ms / 1000);
    int millis = (int)(ms % 1000);
    struct tm broken;
    char base[32];
    if (!gmtime_r(&seconds, &broken)) return;
    if (strftime(base, sizeof(base), "%Y-%m-%dT%H:%M:%S", &broken) == 0) return;
    snprintf(out, cap, "%s.%03dZ", base, millis);
}

static const char *_alarm_state_name(uint8_t state) {
    switch (state) {
        case IEMS_ALARM_MGMT_ACKED:
            return "acked";
        case IEMS_ALARM_MGMT_CLEARED:
            return "cleared";
        case IEMS_ALARM_MGMT_SILENCED:
            return "silenced";
        default:
            return "active";
    }
}

static cJSON *_alarm_item_json(const iems_alarm_mgmt_row_t *row) {
    cJSON *item = cJSON_CreateObject();
    if (!item) return NULL;
    char text[40];
    snprintf(text, sizeof(text), "%llu", (unsigned long long)row->id);
    cJSON_AddStringToObject(item, "id", text);
    _alarm_iso_time(row->ts_ms, text, sizeof(text));
    cJSON_AddStringToObject(item, "ts", text);
    cJSON_AddStringToObject(item, "level", row->level);
    cJSON_AddStringToObject(item, "source", row->source);
    cJSON_AddStringToObject(item, "code", row->code);
    cJSON_AddStringToObject(item, "message", row->message);
    cJSON_AddStringToObject(item, "state", _alarm_state_name(row->state));
    cJSON_AddNumberToObject(item, "count", row->count);
    _alarm_iso_time(row->last_at_ms, text, sizeof(text));
    cJSON_AddStringToObject(item, "lastAt", text);
    if (row->silenced_until_ms > 0) {
        _alarm_iso_time(row->silenced_until_ms, text, sizeof(text));
        cJSON_AddStringToObject(item, "silencedUntil", text);
    } else {
        cJSON_AddNullToObject(item, "silencedUntil");
    }
    if (row->ack_by[0]) {
        cJSON_AddStringToObject(item, "ackBy", row->ack_by);
    } else {
        cJSON_AddNullToObject(item, "ackBy");
    }
    if (row->ack_at_ms > 0) {
        _alarm_iso_time(row->ack_at_ms, text, sizeof(text));
        cJSON_AddStringToObject(item, "ackAt", text);
    } else {
        cJSON_AddNullToObject(item, "ackAt");
    }
    return item;
}

char *iems_control_alarms_json(void *ctx, int archived, uint32_t limit, int *status) {
    iems_control_ctx_t *c = (iems_control_ctx_t *)ctx;
    if (!c || !c->alarm_store) return _alarm_json_error(503, "ALARM_STORE_UNAVAILABLE", status);
    uint32_t cap = limit ? limit : 1u;
    if (cap > 1000u) cap = 1000u;
    iems_alarm_mgmt_row_t *rows = calloc(cap, sizeof(*rows));
    if (!rows) return _alarm_json_error(500, "OUT_OF_MEMORY", status);
    uint32_t count = 0;
    int rc = iems_alarm_store_query(c->alarm_store, archived, (int64_t)edge_time_now_wall_ms(),
                                    cap, rows, cap, &count);
    if (rc != IEMS_ALARM_STORE_OK) {
        free(rows);
        return _alarm_json_error(500, "ALARM_STORE_FAILED", status);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *items = root ? cJSON_AddArrayToObject(root, "items") : NULL;
    if (!items) {
        cJSON_Delete(root);
        free(rows);
        return _alarm_json_error(500, "OUT_OF_MEMORY", status);
    }
    for (uint32_t i = 0; i < count; i++) {
        cJSON *item = _alarm_item_json(&rows[i]);
        if (item) cJSON_AddItemToArray(items, item);
    }
    free(rows);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return _alarm_json_error(500, "OUT_OF_MEMORY", status);
    if (status) *status = 200;
    return json;
}

static bool _alarm_parse_id(const char *text, uint64_t *out) {
    if (!text || text[0] == '\0') return false;
    for (const char *p = text; *p; p++) {
        if (!isdigit((unsigned char)*p)) return false;
    }
    errno = 0;
    unsigned long long v = strtoull(text, NULL, 10);
    if (errno == ERANGE || v == 0 || v > (unsigned long long)INT64_MAX) return false;
    *out = (uint64_t)v;
    return true;
}

static char *_alarm_mutation_json(int rc, const iems_alarm_mgmt_row_t *row,
                                  const char *invalid_code, int *status) {
    if (rc == IEMS_ALARM_STORE_NOT_FOUND) return _alarm_json_error(404, "NOT_FOUND", status);
    if (rc == IEMS_ALARM_STORE_INVALID) return _alarm_json_error(400, invalid_code, status);
    if (rc != IEMS_ALARM_STORE_OK) return _alarm_json_error(500, "ALARM_STORE_FAILED", status);
    cJSON *item = _alarm_item_json(row);
    if (!item) return _alarm_json_error(500, "OUT_OF_MEMORY", status);
    char *json = cJSON_PrintUnformatted(item);
    cJSON_Delete(item);
    if (!json) return _alarm_json_error(500, "OUT_OF_MEMORY", status);
    if (status) *status = 200;
    return json;
}

char *iems_control_alarm_ack(void *ctx, const char *id, const char *actor, int *status) {
    iems_control_ctx_t *c = (iems_control_ctx_t *)ctx;
    if (!c || !c->alarm_store) return _alarm_json_error(503, "ALARM_STORE_UNAVAILABLE", status);
    uint64_t alarm_id = 0;
    if (!_alarm_parse_id(id, &alarm_id)) return _alarm_json_error(404, "NOT_FOUND", status);
    iems_alarm_mgmt_row_t row;
    int rc = iems_alarm_store_ack(c->alarm_store, alarm_id, actor ? actor : "local",
                                  (int64_t)edge_time_now_wall_ms(), &row);
    return _alarm_mutation_json(rc, &row, "INVALID_ARGUMENT", status);
}

char *iems_control_alarm_silence(void *ctx, const char *id, int64_t duration_minutes,
                                 int *status) {
    iems_control_ctx_t *c = (iems_control_ctx_t *)ctx;
    if (!c || !c->alarm_store) return _alarm_json_error(503, "ALARM_STORE_UNAVAILABLE", status);
    uint64_t alarm_id = 0;
    if (!_alarm_parse_id(id, &alarm_id)) return _alarm_json_error(404, "NOT_FOUND", status);
    iems_alarm_mgmt_row_t row;
    int rc = iems_alarm_store_silence(c->alarm_store, alarm_id, duration_minutes,
                                      (int64_t)edge_time_now_wall_ms(), &row);
    return _alarm_mutation_json(rc, &row, "INVALID_DURATION", status);
}

char *iems_control_alarm_unsilence(void *ctx, const char *id, int *status) {
    iems_control_ctx_t *c = (iems_control_ctx_t *)ctx;
    if (!c || !c->alarm_store) return _alarm_json_error(503, "ALARM_STORE_UNAVAILABLE", status);
    uint64_t alarm_id = 0;
    if (!_alarm_parse_id(id, &alarm_id)) return _alarm_json_error(404, "NOT_FOUND", status);
    iems_alarm_mgmt_row_t row;
    int rc = iems_alarm_store_unsilence(c->alarm_store, alarm_id,
                                        (int64_t)edge_time_now_wall_ms(), &row);
    return _alarm_mutation_json(rc, &row, "INVALID_ARGUMENT", status);
}

