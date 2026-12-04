/**
 * @file iems_control_points.c
 * @brief Read-only management-plane ports: device inventory and point store.
 */

#include "iems_app_manager_adapter.h"

#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>
#include <sqlite3.h>
#include <uv.h>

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

