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
#include "dcu_poller.h"
#include "point_store.h"
#include "rest_control_port.h"
#include "rest_uds_server.h"
#include "edge_uds_security.h"
#include "config_load.h"
#include "edge_points_latest.h"

static char *dcu_devices_json(void *ctx) {
    dcu_node_t *node = (dcu_node_t *)ctx;
    dcu_inventory_t *inv = node ? dcu_node_get_inventory(node) : NULL;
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
    dcu_node_t *node = (dcu_node_t *)ctx;
    return edge_points_latest_json(node ? dcu_node_get_point_store(node) : NULL, handles_csv);
}

static char *dcu_poll_stats_json(void *ctx) {
    dcu_node_t *node = (dcu_node_t *)ctx;
    dcu_poller_t *poller = node ? dcu_node_get_poller(node) : NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON *channels = cJSON_AddArrayToObject(root, "channels");
    cJSON *totals = cJSON_AddObjectToObject(root, "totals");
    if (!channels || !totals) {
        cJSON_Delete(root);
        return NULL;
    }
    uint64_t total_success = 0, total_visit_fail = 0, total_timeout = 0;
    uint64_t total_poll = 0, total_fails = 0;
    uint64_t total_zombie = 0, total_deferred = 0;
    uint32_t total_in_flight = 0, total_queue = 0, broken_channels = 0;
    for (uint32_t ch = 0; ch < DCU_MAX_CHANNELS; ch++) {
        edge_poll_stats_t st;
        edge_poll_policy_t pol;
        memset(&st, 0, sizeof(st));
        memset(&pol, 0, sizeof(pol));
        if (!poller || dcu_poller_get_channel_stats(poller, ch, &st) != 0 ||
            dcu_poller_get_channel_policy(poller, ch, &pol) != 0) {
            continue;
        }
        double success_rate =
            (st.success_count + st.visit_fail_count) > 0
                ? (double)st.success_count / (double)(st.success_count + st.visit_fail_count)
                : 0.0;
        double timeout_rate =
            st.poll_count > 0 ? (double)st.timeout_count / (double)st.poll_count : 0.0;
        cJSON *row = cJSON_CreateObject();
        if (!row) continue;
        cJSON_AddNumberToObject(row, "channel", ch);
        cJSON_AddNumberToObject(row, "success_rate", success_rate);
        cJSON_AddNumberToObject(row, "timeout_rate", timeout_rate);
        cJSON_AddNumberToObject(row, "success_count", (double)st.success_count);
        cJSON_AddNumberToObject(row, "timeout_count", (double)st.timeout_count);
        cJSON_AddNumberToObject(row, "error_count", (double)st.error_count);
        cJSON_AddNumberToObject(row, "poll_count", (double)st.poll_count);
        cJSON_AddNumberToObject(row, "consecutive_fails", (double)st.consecutive_fails);
        cJSON_AddNumberToObject(row, "in_flight", st.in_flight);
        cJSON_AddNumberToObject(row, "queue_depth", st.queue_depth);
        cJSON_AddNumberToObject(row, "zombie_recycled_count", (double)st.zombie_recycled_count);
        cJSON_AddNumberToObject(row, "queue_deferred_count", (double)st.queue_deferred_count);
        cJSON_AddBoolToObject(row, "circuit_broken", st.is_circuit_broken);
        cJSON_AddNumberToObject(row, "max_in_flight", pol.max_in_flight);
        cJSON_AddNumberToObject(row, "timeout_ms", pol.timeout_ms);
        cJSON_AddNumberToObject(row, "circuit_break_threshold", pol.circuit_break_threshold);
        cJSON_AddNumberToObject(row, "max_queue_depth", pol.max_queue_depth);
        cJSON_AddItemToArray(channels, row);
        total_success += st.success_count;
        total_visit_fail += st.visit_fail_count;
        total_timeout += st.timeout_count;
        total_poll += st.poll_count;
        total_fails += st.consecutive_fails;
        total_in_flight += st.in_flight;
        total_queue += st.queue_depth;
        total_zombie += st.zombie_recycled_count;
        total_deferred += st.queue_deferred_count;
        if (st.is_circuit_broken) broken_channels++;
    }
    double sum_success_rate =
        (total_success + total_visit_fail) > 0
            ? (double)total_success / (double)(total_success + total_visit_fail)
            : 0.0;
    double sum_timeout_rate = total_poll > 0 ? (double)total_timeout / (double)total_poll : 0.0;
    cJSON_AddNumberToObject(totals, "success_rate", sum_success_rate);
    cJSON_AddNumberToObject(totals, "timeout_rate", sum_timeout_rate);
    cJSON_AddNumberToObject(totals, "consecutive_fails", (double)total_fails);
    cJSON_AddNumberToObject(totals, "in_flight", total_in_flight);
    cJSON_AddNumberToObject(totals, "queue_depth", total_queue);
    cJSON_AddNumberToObject(totals, "zombie_recycled_count", (double)total_zombie);
    cJSON_AddNumberToObject(totals, "queue_deferred_count", (double)total_deferred);
    cJSON_AddNumberToObject(totals, "circuit_broken_channels", broken_channels);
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
    memset(port, 0, sizeof(*port));
    /* Inventory and point-store readers get their own owner; the app platform
     * later sets ctx to itself and must not clobber this slot. */
    port->inventory_ctx = node;
    port->apps_json = dcu_apps_json;
    port->devices_json = dcu_devices_json;
    port->points_latest_json = dcu_points_latest_json;
    port->poll_stats_json = dcu_poll_stats_json;
}

static const rest_uds_guard_ops_t k_rest_uds_guard_ops = {
    .bind_pipe = edge_uds_bind,
    .peer_allowed = edge_uds_peer_allowed,
};

static rest_uds_server_t *dcu_management_start(uv_loop_t *loop, service_t *svc) {
    const char *sock = dcu_config_get("EDGE_UDS_SOCK");
    if (sock && !sock[0]) sock = NULL;
    return rest_uds_server_start(loop, svc, sock, "dcu", dcu_config_get("EDGE_ALLOWED_PEER_UIDS"),
                                 &k_rest_uds_guard_ops);
}

static rest_uds_server_t *g_server;

int dcu_management_boot(uv_loop_t *loop, service_t *svc, dcu_node_t *node,
                        dcu_app_platform_t *platform) {
    static rest_control_port_t port;
    dcu_management_port_init(&port, node);
    if (platform) {
        /* App-platform callbacks; inventory/point-store reads keep inventory_ctx. */
        dcu_app_platform_fill_port(platform, &port);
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
