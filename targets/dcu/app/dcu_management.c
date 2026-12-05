/**
 * @file dcu_management.c
 * @brief DCU management plane over UDS: real inventory and point-store reads.
 */

#include "dcu_management.h"

#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>
#include <uv.h>

#include "dcu_app_platform.h"
#include "dcu_inventory.h"
#include "edge_log.h"
#include "dcu_node.h"
#include "point_store.h"
#include "rest_control_port.h"
#include "rest_uds_server.h"
#include "config_load.h"

/* The REST control port has one ctx shared by every handler. When the app
 * platform fills the port it replaces that ctx with its own object, so the
 * DCU-local readers must take their node from module state, not from ctx
 * (otherwise /api/v1/devices casts the platform pointer to dcu_mgmt_ctx_t). */
static dcu_node_t *g_mgmt_node;

static char *dcu_devices_json(void *ctx) {
    (void)ctx;
    dcu_inventory_t *inv = g_mgmt_node ? dcu_node_get_inventory(g_mgmt_node) : NULL;
    cJSON *array = cJSON_CreateArray();
    if (!array) return NULL;
    if (inv) {
        for (uint16_t i = 0; i < inv->count; i++) {
            const production_meter_t *meter = &inv->meters[i];
            cJSON *row = cJSON_CreateObject();
            if (!row) continue;
            cJSON_AddStringToObject(row, "id", meter->address);
            cJSON_AddStringToObject(row, "addr", meter->address);
            cJSON_AddStringToObject(row, "protocol", meter->protocol);
            cJSON_AddBoolToObject(row, "online", meter->is_online);
            cJSON_AddItemToArray(array, row);
        }
    }
    char *json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    return json;
}

static char *dcu_points_latest_json(void *ctx, const char *handles_csv) {
    (void)ctx;
    point_store_t *store = g_mgmt_node ? dcu_node_get_point_store(g_mgmt_node) : NULL;
    if (!store || !handles_csv) return NULL;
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
        int rc = point_store_read(store, (uint32_t)handle, &slot, &stale);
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

static char *dcu_apps_json(void *ctx) {
    (void)ctx;
    return strdup("[]");
}

static void dcu_management_port_init(void *port_ptr, dcu_node_t *node) {
    rest_control_port_t *port = (rest_control_port_t *)port_ptr;
    g_mgmt_node = node;
    memset(port, 0, sizeof(*port));
    port->apps_json = dcu_apps_json;
    port->devices_json = dcu_devices_json;
    port->points_latest_json = dcu_points_latest_json;
}

static rest_uds_server_t *dcu_management_start(uv_loop_t *loop, service_t *svc) {
    const char *sock = dcu_config_get("EDGE_UDS_SOCK");
    if (sock && !sock[0]) sock = NULL;
    return rest_uds_server_start(loop, svc, sock, "dcu", dcu_config_get("EDGE_ALLOWED_PEER_UIDS"));
}

static rest_uds_server_t *g_server;

int dcu_management_boot(uv_loop_t *loop, service_t *svc, dcu_node_t *node,
                        dcu_app_platform_t *platform) {
    static rest_control_port_t port;
    dcu_management_port_init(&port, node);
    if (platform) {
        /* App-platform callbacks; inventory/point-store reads stay DCU-local. */
        char *(*devices_json)(void *) = port.devices_json;
        char *(*points_latest_json)(void *, const char *) = port.points_latest_json;
        dcu_app_platform_fill_port(platform, &port);
        port.devices_json = devices_json;
        port.points_latest_json = points_latest_json;
    }
    service_set_control_port(svc, &port);
    g_server = dcu_management_start(loop, svc);
    if (!g_server) {
        LOG_ERROR(LOG_CAT_CORE, "uds: management socket unavailable; boot aborted");
        return -1;
    }
    return 0;
}

void dcu_management_stop(void) {
    rest_uds_server_stop(g_server);
    g_server = NULL;
}
