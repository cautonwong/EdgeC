/**
 * @file app_host_server_actions.c
 * @brief MCP action invoke submission, including thread-safe off-loop handoff.
 */

#include "app_host_server_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>
#include <uv.h>

static int action_req_pending(const app_host_server_t *srv, const char *req_id) {
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (srv->commands[i].active && strcmp(srv->commands[i].req_id, req_id) == 0) {
            return 1;
        }
    }
    return 0;
}

static void fail_action_cb(app_host_command_done_cb_t cb, void *ctx, const char *req_id,
                           const char *code, const char *detail) {
    if (cb) cb(ctx, req_id ? req_id : "", 0, code ? code : "internal", detail ? detail : "");
}

static int queue_action_submit(app_host_server_t *srv, const char *action_id, const char *req_id,
                               const char *args_json, uint64_t deadline_ms,
                               app_host_command_done_cb_t cb, void *ctx) {
    if (strlen(action_id) >= APP_HOST_REQ_ID_SIZE || strlen(req_id) >= APP_HOST_REQ_ID_SIZE) {
        fail_action_cb(cb, ctx, req_id, "invalid", "");
        return -1;
    }
    size_t args_len = strlen(args_json);
    if (args_len >= APP_HOST_EVENT_PAYLOAD_SIZE) {
        fail_action_cb(cb, ctx, req_id, "too_large", "");
        return -1;
    }
    app_host_pending_action_submit_t *slot = NULL;
    uv_mutex_lock(&srv->queue_lock);
    if (srv->closing) {
        uv_mutex_unlock(&srv->queue_lock);
        fail_action_cb(cb, ctx, req_id, "stale", "disconnected");
        return -1;
    }
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_ACTION_SUBMITS; i++) {
        if (!srv->action_submits[i].used) {
            slot = &srv->action_submits[i];
            break;
        }
    }
    if (!slot) {
        uv_mutex_unlock(&srv->queue_lock);
        fail_action_cb(cb, ctx, req_id, "busy", "");
        return -2;
    }
    slot->used = 1;
    snprintf(slot->action_id, sizeof(slot->action_id), "%s", action_id);
    snprintf(slot->req_id, sizeof(slot->req_id), "%s", req_id);
    slot->deadline_ms = deadline_ms;
    slot->cb = cb;
    slot->ctx = ctx;
    memcpy(slot->args_json, args_json, args_len + 1);
    int send_rc = uv_async_send(&srv->wake);
    if (send_rc != 0) {
        memset(slot, 0, sizeof(*slot));
        uv_mutex_unlock(&srv->queue_lock);
        fail_action_cb(cb, ctx, req_id, "internal", "");
        return -1;
    }
    uv_mutex_unlock(&srv->queue_lock);
    return 0;
}

static int send_action_invoke_on_loop(app_host_server_t *srv, const char *action_id,
                                      const char *req_id, const char *args_json,
                                      uint64_t deadline_ms, app_host_command_done_cb_t cb,
                                      void *ctx) {
    app_host_pending_command_t *slot = NULL;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (!srv->commands[i].active) {
            slot = &srv->commands[i];
            break;
        }
    }
    if (!slot) return -2;
    if (action_req_pending(srv, req_id)) return -1;
    cJSON *parsed = cJSON_Parse(args_json);
    if (!parsed || !cJSON_IsObject(parsed)) {
        cJSON_Delete(parsed);
        return -1;
    }
    cJSON *payload = cJSON_CreateObject();
    if (!payload) {
        cJSON_Delete(parsed);
        return -1;
    }
    cJSON_AddStringToObject(payload, "action_id", action_id);
    cJSON_AddStringToObject(payload, "req_id", req_id);
    cJSON_AddItemToObject(payload, "args", parsed);
    cJSON_AddNumberToObject(payload, "deadline_ms", (double)deadline_ms);
    char *payload_json = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if (!payload_json) return -1;
    if (strlen(payload_json) >= APP_HOST_EVENT_PAYLOAD_SIZE ||
        ah_queue_platform_event(srv, "action_invoke", payload_json, 1) != 0) {
        free(payload_json);
        return -1;
    }
    free(payload_json);
    slot->active = 1;
    slot->kind = APP_INFLIGHT_ACTION;
    snprintf(slot->req_id, sizeof(slot->req_id), "%s", req_id);
    slot->deadline_ms = deadline_ms;
    slot->cb = cb;
    slot->ctx = ctx;
    ah_server_drain(srv);
    ah_keepalive_rearm(srv);
    return 0;
}

int app_host_server_send_action_invoke(app_host_server_t *srv, const char *action_id,
                                       const char *req_id, const char *args_json,
                                       uint64_t deadline_ms, app_host_command_done_cb_t cb,
                                       void *ctx) {
    if (!srv || !action_id || !action_id[0] || !req_id || !req_id[0] || !args_json ||
        strlen(action_id) >= APP_HOST_REQ_ID_SIZE || strlen(req_id) >= APP_HOST_REQ_ID_SIZE) {
        return -1;
    }
    if (!ah_server_is_loop_thread(srv)) {
        return queue_action_submit(srv, action_id, req_id, args_json, deadline_ms, cb, ctx);
    }
    uv_mutex_lock(&srv->queue_lock);
    int closing = srv->closing;
    uv_mutex_unlock(&srv->queue_lock);
    if (closing) return -1;
    return send_action_invoke_on_loop(srv, action_id, req_id, args_json, deadline_ms, cb, ctx);
}

void ah_drain_action_submits(app_host_server_t *srv) {
    if (!srv) return;
    for (;;) {
        int idx = -1;
        int closing = 0;
        uv_mutex_lock(&srv->queue_lock);
        closing = srv->closing;
        for (size_t i = 0; i < APP_HOST_MAX_PENDING_ACTION_SUBMITS; i++) {
            if (srv->action_submits[i].used == 1) {
                srv->action_submits[i].used = 2;
                idx = (int)i;
                break;
            }
        }
        uv_mutex_unlock(&srv->queue_lock);
        if (idx < 0) return;
        app_host_pending_action_submit_t *slot = &srv->action_submits[idx];
        char req_id[APP_HOST_REQ_ID_SIZE];
        snprintf(req_id, sizeof(req_id), "%s", slot->req_id);
        app_host_command_done_cb_t cb = slot->cb;
        void *ctx = slot->ctx;
        if (closing) {
            fail_action_cb(cb, ctx, req_id, "stale", "disconnected");
        } else {
            int rc = send_action_invoke_on_loop(srv, slot->action_id, slot->req_id, slot->args_json,
                                                slot->deadline_ms, cb, ctx);
            if (rc != 0) fail_action_cb(cb, ctx, req_id, rc == -2 ? "busy" : "invalid", "");
        }
        uv_mutex_lock(&srv->queue_lock);
        memset(slot, 0, sizeof(*slot));
        uv_mutex_unlock(&srv->queue_lock);
    }
}

void ah_fail_action_submits(app_host_server_t *srv) {
    if (!srv) return;
    for (;;) {
        int idx = -1;
        uv_mutex_lock(&srv->queue_lock);
        for (size_t i = 0; i < APP_HOST_MAX_PENDING_ACTION_SUBMITS; i++) {
            if (srv->action_submits[i].used == 1) {
                srv->action_submits[i].used = 2;
                idx = (int)i;
                break;
            }
        }
        uv_mutex_unlock(&srv->queue_lock);
        if (idx < 0) return;
        app_host_pending_action_submit_t *slot = &srv->action_submits[idx];
        char req_id[APP_HOST_REQ_ID_SIZE];
        snprintf(req_id, sizeof(req_id), "%s", slot->req_id);
        app_host_command_done_cb_t cb = slot->cb;
        void *ctx = slot->ctx;
        fail_action_cb(cb, ctx, req_id, "stale", "disconnected");
        uv_mutex_lock(&srv->queue_lock);
        memset(slot, 0, sizeof(*slot));
        uv_mutex_unlock(&srv->queue_lock);
    }
}
