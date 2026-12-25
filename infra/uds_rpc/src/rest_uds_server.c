/**
 * @file rest_uds_server.c
 * @brief HTTP/1.1 management plane over AF_UNIX SOCK_STREAM, with the
 *        canonical JSON envelope and SO_PEERCRED gating.
 */

#define _GNU_SOURCE

#include "rest_uds_server.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cjson/cJSON.h>
#include <uv.h>

#include "edge_common.h"
#include "edge_log.h"
#include "rest_internal.h"

typedef struct uds_client_s {
    uv_pipe_t handle;
    uv_write_t write;
    rest_uds_server_t *server;
    struct uds_client_s *next;
    char *in;
    size_t in_len;
    size_t in_cap;
    char *out;
    int responded;
    int closing;
    uint64_t last_active_ms;
} uds_client_t;

struct rest_uds_server_s {
    uv_pipe_t handle;
    uv_loop_t *loop;
    uv_timer_t idle;
    service_t *svc;
    rest_server_state_t state;
    char product[32];
    char path[108];
    uds_client_t *clients;
    uint32_t client_count;
    int idle_started;
    int pending_closes;
    bool stopping;
    char allowed_uids[256];
    const rest_uds_guard_ops_t *ops;
};

static const char *http_reason(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

static void wipe_free_buffer(char *buffer, size_t len) {
    if (!buffer) return;
    if (len > 0) edge_secure_zero(buffer, len);
    free(buffer);
}

static void on_client_close(uv_handle_t *handle) {
    uds_client_t *client = (uds_client_t *)handle->data;
    rest_uds_server_t *srv = client->server;
    if (srv) {
        uds_client_t **slot = &srv->clients;
        while (*slot && *slot != client) slot = &(*slot)->next;
        if (*slot == client) *slot = client->next;
        if (srv->client_count > 0) srv->client_count--;
    }
    wipe_free_buffer(client->in, client->in_cap);
    free(client->out);
    free(client);
    if (!srv) return;
    if (srv->pending_closes > 0) srv->pending_closes--;
    if (srv->stopping && srv->pending_closes == 0) free(srv);
}

static void on_server_close(uv_handle_t *handle) {
    rest_uds_server_t *srv = (rest_uds_server_t *)handle->data;
    if (!srv) return;
    if (srv->pending_closes > 0) srv->pending_closes--;
    if (srv->pending_closes == 0) free(srv);
}

static void on_server_free(uv_handle_t *handle) {
    free((rest_uds_server_t *)handle->data);
}

static void client_close(uds_client_t *client) {
    if (!client || client->closing) return;
    client->closing = 1;
    uv_read_stop((uv_stream_t *)&client->handle);
    if (client->server) client->server->pending_closes++;
    uv_close((uv_handle_t *)&client->handle, on_client_close);
}

static void on_idle_tick(uv_timer_t *timer) {
    rest_uds_server_t *srv = (rest_uds_server_t *)timer->data;
    if (!srv || srv->stopping) return;
    uint64_t now = uv_now(timer->loop);
    for (uds_client_t *client = srv->clients; client; client = client->next) {
        if (!client->closing && now - client->last_active_ms > REST_UDS_IDLE_TIMEOUT_MS) {
            client_close(client);
        }
    }
}

static int input_reserve(uds_client_t *client, size_t extra) {
    const size_t max = REST_UDS_MAX_HEADER + REST_UDS_MAX_BODY;
    if (extra > max || client->in_len > max - extra) return -1;
    size_t need = client->in_len + extra + 1;
    if (need <= client->in_cap) return 0;
    size_t cap = client->in_cap ? client->in_cap : 4096;
    while (cap < need) cap *= 2;
    char *grown = realloc(client->in, cap);
    if (!grown) return -1;
    client->in = grown;
    client->in_cap = cap;
    return 0;
}

static void on_write(uv_write_t *req, int status) {
    (void)status;
    client_close((uds_client_t *)req->handle->data);
}

static void send_response(uds_client_t *client, int status, const char *body) {
    if (client->responded) return;
    client->responded = 1;
    uv_read_stop((uv_stream_t *)&client->handle);

    size_t body_len = body ? strlen(body) : 0;
    int header_len = snprintf(NULL, 0,
                              "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
                              "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                              status, http_reason(status), body_len);
    if (header_len < 0) {
        client_close(client);
        return;
    }
    client->out = malloc((size_t)header_len + body_len + 1);
    if (!client->out) {
        client_close(client);
        return;
    }
    snprintf(client->out, (size_t)header_len + 1,
             "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
             "Content-Length: %zu\r\nConnection: close\r\n\r\n",
             status, http_reason(status), body_len);
    size_t header_size = (size_t)header_len;
    if (body_len) memcpy(client->out + header_size, body, body_len);
    client->out[header_size + body_len] = '\0';

    uv_buf_t buf = uv_buf_init(client->out, (unsigned)(header_size + body_len));
    if (uv_write(&client->write, (uv_stream_t *)&client->handle, &buf, 1, on_write) != 0) {
        client_close(client);
    }
}

/* Handler JSON errors are shaped {"status":"error","reason":"..."} or
 * {"error":"..."}; convert them to the canonical error envelope. */
static char *upper_snake(const char *text) {
    char *out = malloc(96);
    if (!out) return NULL;
    size_t n = 0;
    int underscore = 0;
    for (const char *p = text; *p && n < 95; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c)) {
            out[n++] = (char)toupper(c);
            underscore = 0;
        } else if (!underscore && n > 0) {
            out[n++] = '_';
            underscore = 1;
        }
    }
    while (n > 0 && out[n - 1] == '_') n--;
    if (n == 0) {
        free(out);
        return NULL;
    }
    out[n] = '\0';
    return out;
}

static const char *json_string(cJSON *root, const char *key) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : NULL;
}

static int error_status_for(const char *code) {
    if (!code) return 400;
    if (strstr(code, "NOT_FOUND")) return 404;
    if (strstr(code, "METHOD_NOT_ALLOWED")) return 405;
    return 400;
}

static void handle_request(uds_client_t *client, const char *method, const char *path,
                           const char *body, const char *request_id, const char *actor,
                           const char *idempotency_key) {
    int status = 200;
    char *response = rest_dispatch_product(client->server->svc, client->server->product,
                                           &client->server->state, method, path,
                                           body ? body : "", actor, idempotency_key, &status);
    if (!response) {
        send_response(client, 500,
                      "{\"code\":\"INTERNAL_ERROR\",\"message\":\"no_response\",\"details\":null}");
        return;
    }

    cJSON *parsed = cJSON_Parse(response);
    int envelope_status = status;
    const char *code = NULL;
    const char *message = NULL;
    int is_error = 0;
    if (parsed && cJSON_IsObject(parsed)) {
        const char *state = json_string(parsed, "status");
        const char *error = json_string(parsed, "error");
        const char *code_field = json_string(parsed, "code");
        const char *reason = json_string(parsed, "reason");
        const char *detail = json_string(parsed, "detail");
        if ((state && strcmp(state, "error") == 0) || error) {
            is_error = 1;
            code = code_field ? code_field : (reason ? reason : (error ? error : "request_failed"));
            message = reason ? reason : (detail ? detail : (error ? error : "request failed"));
        }
    } else if (status >= 400) {
        is_error = 1;
        code = "http_error";
        message = "request failed";
    }

    cJSON *out = cJSON_CreateObject();
    if (!out) {
        free(response);
        cJSON_Delete(parsed);
        client_close(client);
        return;
    }
    cJSON_AddStringToObject(out, "request_id", request_id);
    if (is_error) {
        char *snake = upper_snake(code);
        cJSON_AddStringToObject(out, "code", snake ? snake : "REQUEST_FAILED");
        cJSON_AddStringToObject(out, "message", message ? message : "request failed");
        cJSON_AddNullToObject(out, "details");
        free(snake);
        if (envelope_status < 400) envelope_status = error_status_for(code);
    } else if (parsed) {
        cJSON_AddItemToObject(out, "data", parsed);
        parsed = NULL;
    } else {
        cJSON_AddStringToObject(out, "data", response);
    }
    char *envelope = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    cJSON_Delete(parsed);
    free(response);
    send_response(client, envelope_status, envelope ? envelope : "{}");
    free(envelope);
}

static int header_value(const char *headers, const char *name, char *out, size_t out_size) {
    size_t name_len = strlen(name);
    const char *line = headers;
    while (*line) {
        const char *eol = strstr(line, "\r\n");
        size_t len = eol ? (size_t)(eol - line) : strlen(line);
        if (len > name_len && strncasecmp(line, name, name_len) == 0 && line[name_len] == ':') {
            const char *value = line + name_len + 1;
            value += strspn(value, " \t");
            size_t value_len = (size_t)(line + len - value);
            while (value_len > 0 && (value[value_len - 1] == ' ' || value[value_len - 1] == '\t')) {
                value_len--;
            }
            if (value_len >= out_size) value_len = out_size - 1;
            memcpy(out, value, value_len);
            out[value_len] = '\0';
            return 1;
        }
        if (!eol) break;
        line = eol + 2;
    }
    return 0;
}

/* Contract v1.0: [A-Za-z0-9._@-]{1,63}; anything else falls back to "local". */
static int valid_actor(const char *text, size_t len) {
    if (len < 1 || len > 63) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == '@' || c == '-') {
            continue;
        }
        return 0;
    }
    return 1;
}

static void process_input(uds_client_t *client) {
    if (client->responded) return;
    if (!client->in) return;
    char *header_end = strstr(client->in, "\r\n\r\n");
    if (!header_end) {
        if (client->in_len > REST_UDS_MAX_HEADER) {
            send_response(client, 400,
                          "{\"code\":\"HEADER_TOO_LARGE\",\"message\":\"header too large\","
                          "\"details\":null,\"request_id\":\"\"}");
        }
        return;
    }
    size_t header_bytes = (size_t)(header_end - client->in) + 4;

    char *space1 = strchr(client->in, ' ');
    char *space2 = space1 ? strchr(space1 + 1, ' ') : NULL;
    if (!space1 || !space2 || space2 > header_end) {
        send_response(client, 400,
                      "{\"code\":\"BAD_REQUEST\",\"message\":\"malformed request line\","
                      "\"details\":null,\"request_id\":\"\"}");
        return;
    }
    size_t method_len = (size_t)(space1 - client->in);
    size_t path_len = (size_t)(space2 - space1 - 1);
    if (method_len == 0 || method_len >= REST_UDS_MAX_METHOD || path_len == 0 ||
        path_len >= REST_UDS_MAX_PATH) {
        send_response(client, 400,
                      "{\"code\":\"BAD_REQUEST\",\"message\":\"invalid method or path\","
                      "\"details\":null,\"request_id\":\"\"}");
        return;
    }

    size_t content_length = 0;
    char length_text[32];
    /* header_value scans from the start of the request; recompute cleanly below. */
    char *request_line_end = strstr(client->in, "\r\n");
    const char *headers = request_line_end ? request_line_end + 2 : NULL;
    if (!headers) {
        send_response(client, 400,
                      "{\"code\":\"BAD_REQUEST\",\"message\":\"malformed header\","
                      "\"details\":null,\"request_id\":\"\"}");
        return;
    }
    char *header_copy = strndup(headers, header_bytes - (size_t)(headers - client->in));
    if (!header_copy) {
        client_close(client);
        return;
    }
    header_copy[header_bytes - (size_t)(headers - client->in)] = '\0';
    if (header_value(header_copy, "Content-Length", length_text, sizeof(length_text))) {
        char *end = NULL;
        unsigned long long parsed_len = strtoull(length_text, &end, 10);
        if (!end || *end != '\0') {
            free(header_copy);
            send_response(client, 400,
                          "{\"code\":\"BAD_REQUEST\",\"message\":\"invalid content length\","
                          "\"details\":null,\"request_id\":\"\"}");
            return;
        }
        content_length = (size_t)parsed_len;
    }
    char transfer[16];
    int has_transfer = header_value(header_copy, "Transfer-Encoding", transfer, sizeof(transfer));
    /* Parse the request id from the header block only; scanning the whole
     * buffer would pick up a body that mentions X-Request-Id. */
    char request_id_header[128] = {0};
    int has_request_id =
        header_value(header_copy, "X-Request-Id", request_id_header, sizeof(request_id_header));
    /* Parse the actor from the header block only; a body that mentions
     * X-Edge-Actor must never become the acknowledged identity. */
    char actor_header[128] = {0};
    int has_actor = header_value(header_copy, "X-Edge-Actor", actor_header, sizeof(actor_header));
    char idempotency_header[256] = {0};
    int has_idempotency =
        header_value(header_copy, "Idempotency-Key", idempotency_header,
                     sizeof(idempotency_header));
    free(header_copy);
    if (has_transfer) {
        send_response(client, 400,
                      "{\"code\":\"BAD_REQUEST\",\"message\":\"transfer encoding unsupported\","
                      "\"details\":null,\"request_id\":\"\"}");
        return;
    }
    if (content_length > REST_UDS_MAX_BODY) {
        send_response(client, 413,
                      "{\"code\":\"BODY_TOO_LARGE\",\"message\":\"body too large\","
                      "\"details\":null,\"request_id\":\"\"}");
        return;
    }
    if (client->in_len < header_bytes + content_length) return;

    char method[REST_UDS_MAX_METHOD];
    memcpy(method, client->in, method_len);
    method[method_len] = '\0';
    char *path = malloc(path_len + 1);
    if (!path) {
        client_close(client);
        return;
    }
    memcpy(path, space1 + 1, path_len);
    path[path_len] = '\0';

    char *body = NULL;
    if (content_length > 0) {
        body = malloc(content_length + 1);
        if (!body) {
            free(path);
            client_close(client);
            return;
        }
        memcpy(body, client->in + header_bytes, content_length);
        body[content_length] = '\0';
    }

    char request_id[REST_UDS_MAX_REQUEST_ID];
    char header_id[128];
    if (!has_request_id || !request_id_header[0]) {
        uv_loop_t *loop = client->server ? client->server->loop : NULL;
        unsigned long long ts = loop ? (unsigned long long)uv_now(loop)
                                     : (unsigned long long)(uv_hrtime() / 1000000ULL);
        snprintf(header_id, sizeof(header_id), "uds-%d-%llu", (int)getpid(), ts);
    } else {
        snprintf(header_id, sizeof(header_id), "%s", request_id_header);
    }
    size_t id_len = strlen(header_id);
    if (id_len >= sizeof(request_id)) id_len = sizeof(request_id) - 1;
    memcpy(request_id, header_id, id_len);
    request_id[id_len] = '\0';
    for (size_t i = 0; i < id_len; i++) {
        if (!isprint((unsigned char)request_id[i])) request_id[i] = '_';
    }

    char actor[64] = "local";
    size_t actor_len = strlen(actor_header);
    if (has_actor && valid_actor(actor_header, actor_len)) {
        /* valid_actor 已把长度限制在 1..63；按长度复制，避免 GCC -O0 看不清
         * 该上界而对 snprintf 报 -Wformat-truncation。 */
        memcpy(actor, actor_header, actor_len);
        actor[actor_len] = '\0';
    }

    const char *idempotency_key = NULL;
    if (has_idempotency) {
        size_t key_len = strlen(idempotency_header);
        int valid = key_len > 0 && key_len < 128;
        for (size_t i = 0; valid && i < key_len; i++) {
            unsigned char c = (unsigned char)idempotency_header[i];
            if (!isprint(c) || c == ' ') valid = 0;
        }
        if (valid) idempotency_key = idempotency_header;
    }
    handle_request(client, method, path, body, request_id, actor, idempotency_key);
    free(path);
    wipe_free_buffer(body, content_length + 1);
}

static void on_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
    uds_client_t *client = (uds_client_t *)stream->data;
    if (nread < 0) {
        wipe_free_buffer(buf->base, 0);
        client_close(client);
        return;
    }
    if (nread == 0 || client->responded) {
        wipe_free_buffer(buf->base, nread > 0 ? (size_t)nread : 0);
        return;
    }
    if (input_reserve(client, (size_t)nread) != 0) {
        wipe_free_buffer(buf->base, (size_t)nread);
        send_response(client, 413,
                      "{\"code\":\"REQUEST_TOO_LARGE\",\"message\":\"request too large\","
                      "\"details\":null,\"request_id\":\"\"}");
        return;
    }
    memcpy(client->in + client->in_len, buf->base, (size_t)nread);
    client->in_len += (size_t)nread;
    client->in[client->in_len] = '\0';
    wipe_free_buffer(buf->base, (size_t)nread);
    client->last_active_ms = uv_now(stream->loop);
    process_input(client);
}

static void on_alloc(uv_handle_t *handle, size_t suggested, uv_buf_t *buf) {
    (void)handle;
    (void)suggested;
    buf->base = malloc(65536);
    buf->len = buf->base ? 65536 : 0;
}

static void on_reject_close(uv_handle_t *handle) {
    free(handle);
}

/* Accept a connection only to close it. Returning without accept leaves the
 * pending connection readable, and libuv re-arms epoll at 100% CPU. */
static void reject_connection(uv_stream_t *server) {
    uv_pipe_t *reject = calloc(1, sizeof(*reject));
    if (!reject) return;
    uv_pipe_init(server->loop, reject, 0);
    (void)uv_accept(server, (uv_stream_t *)reject);
    uv_close((uv_handle_t *)reject, on_reject_close);
}

static void on_connect(uv_stream_t *server, int status) {
    if (status < 0) return;
    rest_uds_server_t *srv = (rest_uds_server_t *)server->data;
    if (srv->client_count >= REST_UDS_MAX_CLIENTS) {
        reject_connection(server);
        return;
    }
    uds_client_t *client = calloc(1, sizeof(*client));
    if (!client) return;
    client->server = srv;
    client->last_active_ms = uv_now(server->loop);
    client->next = srv->clients;
    srv->clients = client;
    srv->client_count++;
    client->handle.data = client;
    uv_pipe_init(server->loop, &client->handle, 0);
    if (uv_accept(server, (uv_stream_t *)&client->handle) != 0) {
        client_close(client);
        return;
    }

    if (!srv->ops->peer_allowed((uv_stream_t *)&client->handle, geteuid(), srv->allowed_uids)) {
        LOG_WARN(LOG_CAT_CORE, "uds: peer is not allowed on %s", srv->path);
        client_close(client);
        return;
    }
    uv_read_start((uv_stream_t *)&client->handle, on_alloc, on_read);
}

static void resolve_path(const char *path, const char *product, char *out, size_t out_size) {
    if (path && path[0]) {
        snprintf(out, out_size, "%s", path);
        return;
    }
    snprintf(out, out_size, "/run/edgec/%s.sock", (product && product[0]) ? product : "edgec");
}

rest_uds_server_t *rest_uds_server_start(uv_loop_t *loop, service_t *svc, const char *path,
                                         const char *product, const char *allowed_uids,
                                         const rest_uds_guard_ops_t *ops) {
    if (!loop || !svc || !ops || !ops->bind_pipe || !ops->peer_allowed) return NULL;
    rest_uds_server_t *srv = calloc(1, sizeof(*srv));
    if (!srv) return NULL;
    srv->ops = ops;
    snprintf(srv->product, sizeof(srv->product), "%s", (product && product[0]) ? product : "edgec");
    if (allowed_uids) {
        snprintf(srv->allowed_uids, sizeof(srv->allowed_uids), "%s", allowed_uids);
    }
    resolve_path(path, srv->product, srv->path, sizeof(srv->path));
    srv->loop = loop;
    srv->svc = svc;
    uv_pipe_init(loop, &srv->handle, 0);
    srv->handle.data = srv;

    int rc = srv->ops->bind_pipe(&srv->handle, srv->path, 0600);
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "uds: bind %s failed: %s", srv->path, uv_strerror(rc));
        uv_close((uv_handle_t *)&srv->handle, on_server_free);
        return NULL;
    }
    rc = uv_listen((uv_stream_t *)&srv->handle, 16, on_connect);
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "uds: listen %s failed: %s", srv->path, uv_strerror(rc));
        unlink(srv->path);
        uv_close((uv_handle_t *)&srv->handle, on_server_free);
        return NULL;
    }
    uv_timer_init(loop, &srv->idle);
    srv->idle.data = srv;
    uv_timer_start(&srv->idle, on_idle_tick, 1000, 1000);
    srv->idle_started = 1;
    rest_server_state_init(&srv->state);
    rest_system_mark_start(&srv->state, loop);
    return srv;
}

void rest_uds_server_set_legacy_upload(rest_uds_server_t *srv, bool enable) {
    if (srv) srv->state.legacy_upload = enable;
}

void rest_uds_server_stop(rest_uds_server_t *srv) {
    if (!srv || srv->stopping) return;
    /* The server block backs every client's dispatch context, so it may only be
     * freed after the listener and all tracked clients have finished closing. */
    srv->stopping = true;
    rest_server_state_close(&srv->state);
    unlink(srv->path);
    srv->pending_closes++;
    uv_close((uv_handle_t *)&srv->handle, on_server_close);
    if (srv->idle_started) {
        uv_timer_stop(&srv->idle);
        srv->pending_closes++;
        uv_close((uv_handle_t *)&srv->idle, on_server_close);
    }
    for (uds_client_t *client = srv->clients; client; client = client->next) client_close(client);
}
