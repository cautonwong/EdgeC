/**
 * @file opcua_ops.c
 * @brief Public user operation start_* functions (ACTIVE state only).
 */
#include "opcua_client_priv.h"

#include <string.h>

static int _user_check(const opcua_client_t *c) {
    if (c == NULL) return OPCUA_CLIENT_ERR_ARG;
    if (c->state != OPCUA_CLIENT_STATE_ACTIVE) return OPCUA_CLIENT_ERR_STATE;
    if (c->outstanding) return OPCUA_CLIENT_ERR_BUSY;
    if (c->fd < 0) return OPCUA_CLIENT_ERR_STATE;
    return OPCUA_CLIENT_OK;
}

static void _begin_writer(opcua_client_t *c, oua_writer_t *w, uint32_t type_id) {
    oua_wr_init(w, c->req_buf, sizeof(c->req_buf), &c->limits);
    oua_encode_typeid_w(w, type_id);
}

int opcua_client_start_browse(opcua_client_t *client, uint64_t now_ms,
                              const opcua_nodeid_t *node_id, uint8_t direction,
                              bool include_subtypes, uint32_t node_class_mask,
                              uint32_t result_mask) {
    int rc = _user_check(client);
    if (rc != OPCUA_CLIENT_OK) return rc;
    if (node_id == NULL) return OPCUA_CLIENT_ERR_ARG;
    if (direction > (uint8_t)OPCUA_DIRECTION_BOTH) return OPCUA_CLIENT_ERR_ARG;
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr, true);
    oua_writer_t w;
    _begin_writer(client, &w, OUA_TYPEID_BROWSE_REQUEST);
    oua_encode_browse_req(&w, &hdr, node_id, direction, include_subtypes,
                          node_class_mask, result_mask);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    return (int)oua_cli_queue_message(client, now_ms, OPCUA_CLIENT_OP_BROWSE,
                                      request_id, request_handle, false, "MSG", w.pos);
}

int opcua_client_start_read(opcua_client_t *client, uint64_t now_ms,
                            const opcua_read_request_t *nodes, size_t count,
                            opcua_timestamps_to_return_t timestamps, double max_age) {
    int rc = _user_check(client);
    if (rc != OPCUA_CLIENT_OK) return rc;
    if (nodes == NULL || count == 0u) return OPCUA_CLIENT_ERR_ARG;
    if (count > (size_t)client->limits.max_results) return OPCUA_CLIENT_ERR_TOO_LARGE;
    if ((uint32_t)timestamps > (uint32_t)OPCUA_TIMESTAMPS_NEITHER) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    for (size_t i = 0; i < count; i++) {
        if (nodes[i].node_id == NULL) return OPCUA_CLIENT_ERR_ARG;
    }
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr, true);
    oua_writer_t w;
    _begin_writer(client, &w, OUA_TYPEID_READ_REQUEST);
    oua_encode_read_req(&w, &hdr, nodes, count, timestamps, max_age);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    return (int)oua_cli_queue_message(client, now_ms, OPCUA_CLIENT_OP_READ,
                                      request_id, request_handle, false, "MSG", w.pos);
}

int opcua_client_start_write(opcua_client_t *client, uint64_t now_ms,
                             const opcua_write_request_t *values, size_t count) {
    int rc = _user_check(client);
    if (rc != OPCUA_CLIENT_OK) return rc;
    if (values == NULL || count == 0u) return OPCUA_CLIENT_ERR_ARG;
    if (count > (size_t)client->limits.max_results) return OPCUA_CLIENT_ERR_TOO_LARGE;
    for (size_t i = 0; i < count; i++) {
        if (values[i].node_id == NULL) return OPCUA_CLIENT_ERR_ARG;
    }
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr, true);
    oua_writer_t w;
    _begin_writer(client, &w, OUA_TYPEID_WRITE_REQUEST);
    oua_encode_write_req(&w, &hdr, values, count);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    return (int)oua_cli_queue_message(client, now_ms, OPCUA_CLIENT_OP_WRITE,
                                      request_id, request_handle, false, "MSG", w.pos);
}

int opcua_client_start_create_subscription(opcua_client_t *client, uint64_t now_ms,
                                           const opcua_subscription_params_t *params) {
    int rc = _user_check(client);
    if (rc != OPCUA_CLIENT_OK) return rc;
    if (params == NULL) return OPCUA_CLIENT_ERR_ARG;
    if (params->publishing_interval_ms < 0.0 ||
        params->publishing_interval_ms != params->publishing_interval_ms) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    if (params->lifetime_count == 0u || params->max_keepalive_count == 0u) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr, true);
    oua_writer_t w;
    _begin_writer(client, &w, OUA_TYPEID_CREATE_SUBSCRIPTION_REQUEST);
    oua_encode_create_subscription_req(&w, &hdr, params);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    return (int)oua_cli_queue_message(
        client, now_ms, OPCUA_CLIENT_OP_CREATE_SUBSCRIPTION, request_id,
        request_handle, false, "MSG", w.pos);
}

int opcua_client_start_create_monitored_items(
    opcua_client_t *client, uint64_t now_ms, uint32_t subscription_id,
    const opcua_monitored_item_request_t *items, size_t count,
    opcua_timestamps_to_return_t timestamps) {
    int rc = _user_check(client);
    if (rc != OPCUA_CLIENT_OK) return rc;
    if (items == NULL || count == 0u) return OPCUA_CLIENT_ERR_ARG;
    if (count > (size_t)client->limits.max_results) return OPCUA_CLIENT_ERR_TOO_LARGE;
    if ((uint32_t)timestamps > (uint32_t)OPCUA_TIMESTAMPS_NEITHER) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    for (size_t i = 0; i < count; i++) {
        if (items[i].node_id == NULL) return OPCUA_CLIENT_ERR_ARG;
        if (items[i].monitoring_mode >
            (uint8_t)OPCUA_MONITORING_MODE_REPORTING) {
            return OPCUA_CLIENT_ERR_ARG;
        }
        if (items[i].sampling_interval_ms != items[i].sampling_interval_ms) {
            return OPCUA_CLIENT_ERR_NAN;
        }
    }
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr, true);
    oua_writer_t w;
    _begin_writer(client, &w, OUA_TYPEID_CREATE_MONITORED_ITEMS_REQUEST);
    oua_encode_create_monitored_items_req(&w, &hdr, subscription_id, items, count,
                                          timestamps);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    return (int)oua_cli_queue_message(
        client, now_ms, OPCUA_CLIENT_OP_CREATE_MONITORED_ITEMS, request_id,
        request_handle, false, "MSG", w.pos);
}

int opcua_client_start_publish(opcua_client_t *client, uint64_t now_ms,
                               const opcua_subscription_ack_t *acks, size_t ack_count) {
    int rc = _user_check(client);
    if (rc != OPCUA_CLIENT_OK) return rc;
    if (ack_count > 0u && acks == NULL) return OPCUA_CLIENT_ERR_ARG;
    if (ack_count > (size_t)client->limits.max_results) {
        return OPCUA_CLIENT_ERR_TOO_LARGE;
    }
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr, true);
    oua_writer_t w;
    _begin_writer(client, &w, OUA_TYPEID_PUBLISH_REQUEST);
    oua_encode_publish_req(&w, &hdr, acks, ack_count);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    return (int)oua_cli_queue_message(client, now_ms, OPCUA_CLIENT_OP_PUBLISH,
                                      request_id, request_handle, false, "MSG", w.pos);
}

int opcua_client_start_close_session(opcua_client_t *client, uint64_t now_ms) {
    int rc = _user_check(client);
    if (rc != OPCUA_CLIENT_OK) return rc;
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr, true);
    oua_writer_t w;
    _begin_writer(client, &w, OUA_TYPEID_CLOSE_SESSION_REQUEST);
    oua_encode_close_session_req(&w, &hdr, true);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    opcua_status_t st = oua_cli_queue_message(
        client, now_ms, OPCUA_CLIENT_OP_CLOSE_SESSION, request_id, request_handle,
        false, "MSG", w.pos);
    if (st != OPCUA_CLIENT_OK) return (int)st;
    oua_cli_set_state(client, OPCUA_CLIENT_STATE_CLOSING);
    return OPCUA_CLIENT_OK;
}
