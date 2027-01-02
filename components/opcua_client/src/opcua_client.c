/**
 * @file opcua_client.c
 * @brief Client config/lifecycle, TX chunking, RX drain and poll loop.
 *
 * Zero heap, no globals, no sockets created here. All transport state lives in
 * caller-provided storage.
 */
#include "opcua_client_priv.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define OUA_DEFAULT_SESSION_NAME "EdgeC"
#define OUA_DEFAULT_APP_URI "urn:edgec:opcua-client"
#define OUA_DEFAULT_PRODUCT_URI "urn:edgec:opcua-client"
#define OUA_DEFAULT_APP_NAME "EdgeC OPC UA Client"
#define OUA_DEFAULT_POLICY_ID "anonymous"

/* ------------------------------------------------------------------------- */
/* Config validation / construction                                          */
/* ------------------------------------------------------------------------- */
static int _resolve_u32(uint32_t in, uint32_t def, uint32_t cap, uint32_t min,
                        uint32_t *out) {
    uint32_t v = in != 0u ? in : def;
    if (v > cap) return OPCUA_CLIENT_ERR_TOO_LARGE;
    if (v < min) return OPCUA_CLIENT_ERR_ARG;
    *out = v;
    return OPCUA_CLIENT_OK;
}

static int _resolve_string(const char *in, const char *fallback, size_t max_len,
                           const char **out) {
    const char *s = in != NULL ? in : fallback;
    if (s == NULL) return OPCUA_CLIENT_ERR_ARG;
    if (strlen(s) > max_len) return OPCUA_CLIENT_ERR_TOO_LARGE;
    *out = s;
    return OPCUA_CLIENT_OK;
}

static int _resolve_config(const opcua_client_config_t *in, opcua_client_config_t *out,
                           oua_limits_t *limits) {
    if (in == NULL || out == NULL || limits == NULL) return OPCUA_CLIENT_ERR_ARG;
    if (in->security_mode != OPCUA_CLIENT_SECURITY_NONE ||
        in->security_extension != NULL) {
        return OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED;
    }
    if (in->endpoint_url == NULL || in->endpoint_url[0] == '\0') {
        return OPCUA_CLIENT_ERR_ARG;
    }
    *out = *in;
    oua_limits_defaults(limits);
    int rc;
    rc = _resolve_u32(in->send_buffer_size, OPCUA_CLIENT_DEFAULT_SEND_BUFFER_SIZE,
                      OPCUA_CLIENT_MAX_SEND_BUFFER, OPCUA_CLIENT_MIN_CHUNK_SIZE,
                      &limits->send_buffer_size);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->recv_buffer_size, OPCUA_CLIENT_DEFAULT_RECV_BUFFER_SIZE,
                      OPCUA_CLIENT_MAX_RECV_BUFFER, OPCUA_CLIENT_MIN_CHUNK_SIZE,
                      &limits->recv_buffer_size);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_message_size, OPCUA_CLIENT_DEFAULT_MAX_MESSAGE_SIZE,
                      OPCUA_CLIENT_MAX_MESSAGE_SIZE, OPCUA_CLIENT_MIN_CHUNK_SIZE,
                      &limits->max_message_size);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_chunk_count, OPCUA_CLIENT_DEFAULT_MAX_CHUNK_COUNT,
                      OPCUA_CLIENT_MAX_CHUNK_COUNT, 1u, &limits->max_chunk_count);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_string_len, OPCUA_CLIENT_DEFAULT_MAX_STRING_LEN,
                      OPCUA_CLIENT_MAX_STRING_LEN, 1u, &limits->max_string_len);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_bytestring_len, OPCUA_CLIENT_DEFAULT_MAX_BYTESTRING_LEN,
                      OPCUA_CLIENT_MAX_BYTESTRING_LEN, 1u,
                      &limits->max_bytestring_len);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_array_items, OPCUA_CLIENT_DEFAULT_MAX_ARRAY_ITEMS,
                      OPCUA_CLIENT_MAX_ARRAY_ITEMS, 1u, &limits->max_array_items);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_results, OPCUA_CLIENT_DEFAULT_MAX_RESULTS,
                      OPCUA_CLIENT_MAX_RESULTS, 1u, &limits->max_results);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_references, OPCUA_CLIENT_DEFAULT_MAX_REFERENCES,
                      OPCUA_CLIENT_MAX_REFERENCES, 1u, &limits->max_references);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->max_notifications, OPCUA_CLIENT_DEFAULT_MAX_NOTIFICATIONS,
                      OPCUA_CLIENT_MAX_NOTIFICATIONS, 1u,
                      &limits->max_notifications);
    if (rc != OPCUA_CLIENT_OK) return rc;
    limits->max_nesting = (int)OPCUA_CLIENT_MAX_NESTING_DEPTH;
    limits->max_diag_depth = (int)OPCUA_CLIENT_MAX_DIAG_DEPTH;
    rc = _resolve_u32(in->request_timeout_ms, OPCUA_CLIENT_DEFAULT_TIMEOUT_MS,
                      0xFFFFFFFFu, 1u, &out->request_timeout_ms);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->token_lifetime_ms,
                      OPCUA_CLIENT_DEFAULT_TOKEN_LIFETIME_MS, 0xFFFFFFFFu, 1u,
                      &out->token_lifetime_ms);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->backoff_base_ms, OPCUA_CLIENT_DEFAULT_BACKOFF_BASE_MS,
                      0xFFFFFFFFu, 1u, &out->backoff_base_ms);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_u32(in->backoff_cap_ms, OPCUA_CLIENT_DEFAULT_BACKOFF_CAP_MS,
                      0xFFFFFFFFu, 1u, &out->backoff_cap_ms);
    if (rc != OPCUA_CLIENT_OK) return rc;
    if (out->backoff_cap_ms < out->backoff_base_ms) return OPCUA_CLIENT_ERR_ARG;
    out->send_buffer_size = limits->send_buffer_size;
    out->recv_buffer_size = limits->recv_buffer_size;
    out->max_message_size = limits->max_message_size;
    out->max_chunk_count = limits->max_chunk_count;
    out->max_string_len = limits->max_string_len;
    out->max_bytestring_len = limits->max_bytestring_len;
    out->max_array_items = limits->max_array_items;
    out->max_results = limits->max_results;
    out->max_references = limits->max_references;
    out->max_notifications = limits->max_notifications;
    rc = _resolve_string(in->endpoint_url, NULL, limits->max_string_len,
                         &out->endpoint_url);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_string(in->session_name, OUA_DEFAULT_SESSION_NAME,
                         limits->max_string_len, &out->session_name);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_string(in->application_uri, OUA_DEFAULT_APP_URI,
                         limits->max_string_len, &out->application_uri);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_string(in->product_uri, OUA_DEFAULT_PRODUCT_URI,
                         limits->max_string_len, &out->product_uri);
    if (rc != OPCUA_CLIENT_OK) return rc;
    rc = _resolve_string(in->application_name, OUA_DEFAULT_APP_NAME,
                         limits->max_string_len, &out->application_name);
    if (rc != OPCUA_CLIENT_OK) return rc;
    return OPCUA_CLIENT_OK;
}

void opcua_client_config_defaults(opcua_client_config_t *cfg) {
    if (cfg == NULL) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->security_mode = OPCUA_CLIENT_SECURITY_NONE;
    cfg->owns_fd = false;
    cfg->request_timeout_ms = OPCUA_CLIENT_DEFAULT_TIMEOUT_MS;
    cfg->token_lifetime_ms = OPCUA_CLIENT_DEFAULT_TOKEN_LIFETIME_MS;
    cfg->backoff_base_ms = OPCUA_CLIENT_DEFAULT_BACKOFF_BASE_MS;
    cfg->backoff_cap_ms = OPCUA_CLIENT_DEFAULT_BACKOFF_CAP_MS;
    cfg->send_buffer_size = OPCUA_CLIENT_DEFAULT_SEND_BUFFER_SIZE;
    cfg->recv_buffer_size = OPCUA_CLIENT_DEFAULT_RECV_BUFFER_SIZE;
    cfg->max_message_size = OPCUA_CLIENT_DEFAULT_MAX_MESSAGE_SIZE;
    cfg->max_chunk_count = OPCUA_CLIENT_DEFAULT_MAX_CHUNK_COUNT;
    cfg->max_string_len = OPCUA_CLIENT_DEFAULT_MAX_STRING_LEN;
    cfg->max_bytestring_len = OPCUA_CLIENT_DEFAULT_MAX_BYTESTRING_LEN;
    cfg->max_array_items = OPCUA_CLIENT_DEFAULT_MAX_ARRAY_ITEMS;
    cfg->max_results = OPCUA_CLIENT_DEFAULT_MAX_RESULTS;
    cfg->max_references = OPCUA_CLIENT_DEFAULT_MAX_REFERENCES;
    cfg->max_notifications = OPCUA_CLIENT_DEFAULT_MAX_NOTIFICATIONS;
}

int opcua_client_config_validate(const opcua_client_config_t *cfg) {
    opcua_client_config_t resolved;
    oua_limits_t limits;
    return (int)_resolve_config(cfg, &resolved, &limits);
}

size_t opcua_client_storage_size(void) {
    return sizeof(opcua_client_t);
}

static void _copy_str(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}

static void _default_policy_id(opcua_client_t *c) {
    const char *p = OUA_DEFAULT_POLICY_ID;
    size_t n = strlen(p);
    memcpy(c->user_token_policy_id, p, n);
    c->user_token_policy_id_len = n;
    c->has_user_token_policy_id = true;
}

opcua_client_t *opcua_client_create_in(void *storage, size_t storage_size,
                                       const opcua_client_config_t *cfg) {
    if (storage == NULL || cfg == NULL) return NULL;
    if (storage_size < sizeof(opcua_client_t)) return NULL;
    if (((uintptr_t)storage % 8u) != 0u) return NULL;
    opcua_client_config_t resolved;
    oua_limits_t limits;
    if (_resolve_config(cfg, &resolved, &limits) != OPCUA_CLIENT_OK) return NULL;
    opcua_client_t *c = (opcua_client_t *)storage;
    memset(c, 0, sizeof(*c));
    c->limits = limits;
    c->cfg = resolved;
    _copy_str(c->endpoint_url, sizeof(c->endpoint_url), resolved.endpoint_url);
    _copy_str(c->session_name, sizeof(c->session_name), resolved.session_name);
    _copy_str(c->application_uri, sizeof(c->application_uri),
              resolved.application_uri);
    _copy_str(c->product_uri, sizeof(c->product_uri), resolved.product_uri);
    _copy_str(c->application_name, sizeof(c->application_name),
              resolved.application_name);
    c->cfg.endpoint_url = c->endpoint_url;
    c->cfg.session_name = c->session_name;
    c->cfg.application_uri = c->application_uri;
    c->cfg.product_uri = c->product_uri;
    c->cfg.application_name = c->application_name;
    c->fd = -1;
    c->state = OPCUA_CLIENT_STATE_IDLE;
    _default_policy_id(c);
    return c;
}

/* ------------------------------------------------------------------------- */
/* State / error / reset helpers                                             */
/* ------------------------------------------------------------------------- */
void oua_cli_set_state(opcua_client_t *client, opcua_client_state_t state) {
    if (client->state == state) return;
    client->state = state;
    if (client->cfg.on_state != NULL) {
        client->cfg.on_state(client->cfg.callback_ctx, state);
    }
}

void oua_cli_emit_error(opcua_client_t *client, opcua_status_t status,
                        uint32_t server_status, const char *detail, size_t detail_len) {
    if (client->cfg.on_error != NULL) {
        client->cfg.on_error(client->cfg.callback_ctx, status, server_status, detail,
                             detail_len);
    }
}

int oua_cli_fail_set(oua_fail_t *fail, opcua_status_t status, uint32_t server_status,
                     const char *detail) {
    fail->status = status;
    fail->server_status = server_status;
    fail->detail = detail;
    fail->detail_len = detail != NULL ? strlen(detail) : 0u;
    return (int)status;
}

void oua_cli_clear_outstanding(opcua_client_t *client) {
    client->outstanding = false;
    client->outstanding_op = OPCUA_CLIENT_OP_NONE;
    client->outstanding_renew = false;
    client->outstanding_request_id = 0;
    client->outstanding_request_handle = 0;
    client->deadline_active = false;
    client->deadline_ms = 0;
}

static void _reset_rx(opcua_client_t *c) {
    c->rx_hdr_have = 0;
    c->rx_in_payload = false;
    c->rx_frame_size = 0;
    c->rx_chunk_have = 0;
    c->rx_chunk_need = 0;
    c->rx_msg_len = 0;
    c->rx_msg_chunks = 0;
    c->rx_msg_started = false;
    c->rx_msg_request_id = 0;
    memset(c->rx_type, 0, sizeof(c->rx_type));
    c->rx_chunk = 0;
    memset(c->rx_msg_type, 0, sizeof(c->rx_msg_type));
}

static void _reset_tx(opcua_client_t *c) {
    c->tx_len = 0;
    c->tx_off = 0;
    c->tx_chunked = false;
    c->req_len = 0;
    c->send_body_pos = 0;
    c->send_request_id = 0;
    memset(c->send_type, 0, sizeof(c->send_type));
}

static void _reset_protocol(opcua_client_t *c) {
    c->channel_id = 0;
    c->token_id = 0;
    c->prev_token_id = 0;
    c->has_prev_token = false;
    c->has_token = false;
    c->token_lifetime_ms = 0;
    c->token_issued_ms = 0;
    memset(&c->session_id, 0, sizeof(c->session_id));
    memset(&c->auth_token, 0, sizeof(c->auth_token));
    c->has_auth_token = false;
    c->session_id_str[0] = '\0';
    c->auth_token_str[0] = '\0';
    c->server_max_request_message_size = 0;
    c->next_request_id = 0;
    c->next_request_handle = 0;
    c->send_seq_next = 0;
    c->recv_seq_last = 0;
    c->has_recv_seq = false;
    oua_cli_clear_outstanding(c);
    c->negotiated_send = 0;
    c->negotiated_recv = 0;
    c->negotiated_max_message = 0;
    c->negotiated_max_chunks = 0;
    c->rx_max_chunk = c->cfg.recv_buffer_size;
    _reset_tx(c);
    _reset_rx(c);
    _default_policy_id(c);
}

void oua_cli_reset_connection(opcua_client_t *client) {
    if (client->fd >= 0) {
        if (client->cfg.owns_fd) {
            (void)close(client->fd);
        }
        client->fd = -1;
    }
    _reset_protocol(client);
}

static uint64_t _backoff_delay(const opcua_client_t *c) {
    uint64_t delay = (uint64_t)c->cfg.backoff_base_ms;
    uint64_t cap = (uint64_t)c->cfg.backoff_cap_ms;
    uint32_t n = c->failure_count;
    for (uint32_t i = 0; i < n && delay < cap; i++) {
        if (delay > cap / 2u) {
            delay = cap;
        } else {
            delay *= 2u;
        }
    }
    if (delay > cap) delay = cap;
    return delay;
}

void oua_cli_fail(opcua_client_t *client, uint64_t now_ms, const oua_fail_t *fail) {
    if (fail->status != OPCUA_CLIENT_OK) {
        if (fail->server_status != 0u) {
            client->last_service_status = fail->server_status;
        }
        oua_cli_emit_error(client, fail->status, fail->server_status, fail->detail,
                           fail->detail_len);
    }
    uint64_t delay = _backoff_delay(client);
    if (client->failure_count < 0xFFFFFFFFu) client->failure_count++;
    oua_cli_reset_connection(client);
    client->retry_at_ms = now_ms + delay;
    oua_cli_set_state(client, OPCUA_CLIENT_STATE_BACKOFF);
}

/* ------------------------------------------------------------------------- */
/* Attach / start                                                            */
/* ------------------------------------------------------------------------- */
int opcua_client_attach_fd(opcua_client_t *client, int fd) {
    if (client == NULL || fd < 0) return OPCUA_CLIENT_ERR_ARG;
    if (client->fd >= 0) return OPCUA_CLIENT_ERR_STATE;
    switch (client->state) {
        case OPCUA_CLIENT_STATE_IDLE:
        case OPCUA_CLIENT_STATE_BACKOFF:
        case OPCUA_CLIENT_STATE_CLOSED:
        case OPCUA_CLIENT_STATE_FAILED:
            break;
        default:
            return OPCUA_CLIENT_ERR_STATE;
    }
    client->fd = fd;
    return OPCUA_CLIENT_OK;
}

int opcua_client_start(opcua_client_t *client, uint64_t now_ms) {
    if (client == NULL) return OPCUA_CLIENT_ERR_ARG;
    if (client->fd < 0) return OPCUA_CLIENT_ERR_STATE;
    if (client->state == OPCUA_CLIENT_STATE_BACKOFF &&
        now_ms < client->retry_at_ms) {
        return OPCUA_CLIENT_ERR_STATE;
    }
    if (client->state != OPCUA_CLIENT_STATE_IDLE &&
        client->state != OPCUA_CLIENT_STATE_BACKOFF &&
        client->state != OPCUA_CLIENT_STATE_CLOSED) {
        return OPCUA_CLIENT_ERR_STATE;
    }
    bool keep_backoff = client->state == OPCUA_CLIENT_STATE_BACKOFF;
    if (!keep_backoff) {
        client->failure_count = 0;
        client->retry_at_ms = 0;
    }
    _reset_protocol(client);

    size_t url_len = strlen(client->endpoint_url);
    size_t total = 8u + 20u + 4u + url_len;
    if (total > sizeof(client->tx_buf) ||
        total > client->cfg.send_buffer_size) {
        return OPCUA_CLIENT_ERR_TOO_LARGE;
    }
    oua_writer_t w;
    oua_wr_init(&w, client->tx_buf, sizeof(client->tx_buf), &client->limits);
    oua_wr_u8(&w, 'H');
    oua_wr_u8(&w, 'E');
    oua_wr_u8(&w, 'L');
    oua_wr_u8(&w, 'F');
    oua_wr_u32(&w, (uint32_t)total);
    oua_wr_u32(&w, 0u); /* protocolVersion */
    oua_wr_u32(&w, client->cfg.recv_buffer_size);
    oua_wr_u32(&w, client->cfg.send_buffer_size);
    oua_wr_u32(&w, client->cfg.max_message_size);
    oua_wr_u32(&w, client->cfg.max_chunk_count);
    opcua_string_t url;
    url.data = client->endpoint_url;
    url.len = url_len;
    url.is_null = false;
    oua_wr_string(&w, &url);
    if (w.st != OPCUA_CLIENT_OK) return (int)w.st;
    client->tx_len = w.pos;
    client->tx_off = 0;
    client->tx_chunked = false;
    client->deadline_ms = now_ms + (uint64_t)client->cfg.request_timeout_ms;
    client->deadline_active = true;
    oua_cli_set_state(client, OPCUA_CLIENT_STATE_HELLO_SENT);
    return OPCUA_CLIENT_OK;
}

bool oua_cli_check_recv_seq(opcua_client_t *client, uint32_t seq, oua_fail_t *fail) {
    if (!client->has_recv_seq) {
        client->has_recv_seq = true;
        client->recv_seq_last = seq;
        return true;
    }
    uint32_t expected = client->recv_seq_last + 1u;
    if (seq != expected) {
        oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                         "sequence number out of order");
        return false;
    }
    client->recv_seq_last = seq;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Request header helper, queueing, TX                                       */
/* ------------------------------------------------------------------------- */
void oua_cli_request_header(opcua_client_t *client, uint64_t now_ms,
                            uint32_t request_handle, oua_request_header_t *hdr,
                            bool with_auth) {
    hdr->auth_token = (with_auth && client->has_auth_token) ? &client->auth_token : NULL;
    oua_datetime_from_now_ms(now_ms, &hdr->timestamp);
    hdr->request_handle = request_handle;
    hdr->timeout_hint = client->cfg.request_timeout_ms;
}

opcua_status_t oua_cli_queue_message(opcua_client_t *client, uint64_t now_ms,
                                     opcua_client_op_t op, uint32_t request_id,
                                     uint32_t request_handle, bool renew,
                                     const char msg_type[3], size_t body_len) {
    if (client->tx_len != 0 || client->tx_off != 0 || client->tx_chunked) {
        return OPCUA_CLIENT_ERR_BUSY;
    }
    if (body_len == 0u) return OPCUA_CLIENT_ERR_ARG;
    if (client->negotiated_send <= OUA_SYM_HEADER_LEN) return OPCUA_CLIENT_ERR_TOO_LARGE;
    uint32_t cap = client->negotiated_send - OUA_SYM_HEADER_LEN;
    if (body_len > (size_t)client->negotiated_max_message) {
        return OPCUA_CLIENT_ERR_TOO_LARGE;
    }
    if (client->server_max_request_message_size != 0u &&
        body_len > (size_t)client->server_max_request_message_size) {
        return OPCUA_CLIENT_ERR_TOO_LARGE;
    }
    uint64_t chunks = ((uint64_t)body_len + (uint64_t)cap - 1u) / (uint64_t)cap;
    if (chunks == 0u || chunks > (uint64_t)client->negotiated_max_chunks) {
        return OPCUA_CLIENT_ERR_TOO_LARGE;
    }
    client->req_len = body_len;
    client->send_body_pos = 0;
    client->send_request_id = request_id;
    client->send_type[0] = msg_type[0];
    client->send_type[1] = msg_type[1];
    client->send_type[2] = msg_type[2];
    client->tx_chunked = true;
    client->tx_len = 0;
    client->tx_off = 0;
    client->next_request_id = request_id;
    client->next_request_handle = request_handle;
    client->outstanding = true;
    client->outstanding_op = op;
    client->outstanding_renew = renew;
    client->outstanding_request_id = request_id;
    client->outstanding_request_handle = request_handle;
    client->deadline_ms = now_ms + (uint64_t)client->cfg.request_timeout_ms;
    client->deadline_active = true;
    return OPCUA_CLIENT_OK;
}

static opcua_status_t _prepare_chunk(opcua_client_t *c) {
    if (c->negotiated_send <= OUA_SYM_HEADER_LEN) return OPCUA_CLIENT_ERR_TOO_LARGE;
    size_t cap = (size_t)c->negotiated_send - OUA_SYM_HEADER_LEN;
    size_t remaining = c->req_len - c->send_body_pos;
    size_t n = remaining > cap ? cap : remaining;
    bool final = n == remaining;
    size_t total = OUA_SYM_HEADER_LEN + n;
    if (total > sizeof(c->tx_buf)) return OPCUA_CLIENT_ERR_TOO_LARGE;
    oua_writer_t w;
    oua_wr_init(&w, c->tx_buf, sizeof(c->tx_buf), &c->limits);
    oua_wr_u8(&w, (uint8_t)c->send_type[0]);
    oua_wr_u8(&w, (uint8_t)c->send_type[1]);
    oua_wr_u8(&w, (uint8_t)c->send_type[2]);
    oua_wr_u8(&w, final ? (uint8_t)'F' : (uint8_t)'C');
    oua_wr_u32(&w, (uint32_t)total);
    oua_wr_u32(&w, c->channel_id);
    oua_wr_u32(&w, c->token_id);
    c->send_seq_next = c->send_seq_next + 1u;
    oua_wr_u32(&w, c->send_seq_next);
    oua_wr_u32(&w, c->send_request_id);
    oua_wr_fixed(&w, c->req_buf + c->send_body_pos, n);
    if (w.st != OPCUA_CLIENT_OK) return w.st;
    c->tx_len = w.pos;
    c->tx_off = 0;
    c->send_body_pos += n;
    if (final) c->tx_chunked = false;
    return OPCUA_CLIENT_OK;
}

static bool _errno_wouldblock(int e) {
#if defined(EWOULDBLOCK) && (EWOULDBLOCK != EAGAIN)
    return e == EAGAIN || e == EWOULDBLOCK;
#else
    return e == EAGAIN;
#endif
}

static opcua_status_t _flush_tx(opcua_client_t *c) {
    if (c->fd < 0) return OPCUA_CLIENT_ERR_TRANSPORT;
    while (c->tx_off < c->tx_len) {
        ssize_t n = send(c->fd, c->tx_buf + c->tx_off, c->tx_len - c->tx_off,
                         MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            c->tx_off += (size_t)n;
            continue;
        }
        if (n == 0) return OPCUA_CLIENT_ERR_TRANSPORT;
        if (errno == EINTR) continue;
        if (_errno_wouldblock(errno)) return OPCUA_CLIENT_OK;
        return OPCUA_CLIENT_ERR_TRANSPORT;
    }
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_cli_send_opn(opcua_client_t *client, uint64_t now_ms, bool renew) {
    uint32_t request_id = client->next_request_id + 1u;
    uint32_t request_handle = client->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(client, now_ms, request_handle, &hdr,
                           renew && client->has_auth_token);
    oua_writer_t body;
    oua_wr_init(&body, client->req_buf, sizeof(client->req_buf), &client->limits);
    oua_encode_typeid_w(&body, OUA_TYPEID_OPEN_SECURE_CHANNEL_REQUEST);
    oua_encode_open_secure_channel_req(&body, &hdr, client->cfg.token_lifetime_ms,
                                       renew);
    if (body.st != OPCUA_CLIENT_OK) return body.st;
    size_t body_len = body.pos;
    size_t total = OUA_OPN_HEADER_LEN + body_len;
    uint32_t send_limit = client->negotiated_send != 0u ? client->negotiated_send
                                                        : client->cfg.send_buffer_size;
    if (total > sizeof(client->tx_buf) || total > send_limit) {
        return OPCUA_CLIENT_ERR_TOO_LARGE;
    }
    oua_writer_t w;
    oua_wr_init(&w, client->tx_buf, sizeof(client->tx_buf), &client->limits);
    oua_wr_u8(&w, 'O');
    oua_wr_u8(&w, 'P');
    oua_wr_u8(&w, 'N');
    oua_wr_u8(&w, 'F');
    oua_wr_u32(&w, (uint32_t)total);
    oua_wr_u32(&w, renew ? client->channel_id : 0u);
    oua_wr_i32(&w, (int32_t)OUA_SECURITY_POLICY_NONE_LEN);
    oua_wr_fixed(&w, (const uint8_t *)(const void *)OUA_SECURITY_POLICY_NONE_URI,
                 OUA_SECURITY_POLICY_NONE_LEN);
    oua_wr_i32(&w, -1); /* SenderCertificate null */
    oua_wr_i32(&w, -1); /* ReceiverCertificateThumbprint null */
    client->send_seq_next = client->send_seq_next + 1u;
    oua_wr_u32(&w, client->send_seq_next);
    oua_wr_u32(&w, request_id);
    oua_wr_fixed(&w, client->req_buf, body_len);
    if (w.st != OPCUA_CLIENT_OK) return w.st;
    client->req_len = body_len;
    client->tx_len = w.pos;
    client->tx_off = 0;
    client->tx_chunked = false;
    client->next_request_id = request_id;
    client->next_request_handle = request_handle;
    client->outstanding = true;
    client->outstanding_op = OPCUA_CLIENT_OP_OPEN_SECURE_CHANNEL;
    client->outstanding_renew = renew;
    client->outstanding_request_id = request_id;
    client->outstanding_request_handle = request_handle;
    client->deadline_ms = now_ms + (uint64_t)client->cfg.request_timeout_ms;
    client->deadline_active = true;
    if (!renew) {
        oua_cli_set_state(client, OPCUA_CLIENT_STATE_CHANNEL_OPENING);
    }
    return OPCUA_CLIENT_OK;
}

/* ------------------------------------------------------------------------- */
/* Poll loop                                                                 */
/* ------------------------------------------------------------------------- */
int opcua_client_poll(opcua_client_t *client, uint64_t now_ms) {
    if (client == NULL) return OPCUA_CLIENT_ERR_ARG;
    switch (client->state) {
        case OPCUA_CLIENT_STATE_IDLE:
        case OPCUA_CLIENT_STATE_BACKOFF:
        case OPCUA_CLIENT_STATE_CLOSED:
        case OPCUA_CLIENT_STATE_FAILED:
            return OPCUA_CLIENT_OK;
        default:
            break;
    }
    if (client->fd < 0) {
        oua_fail_t fail;
        oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_TRANSPORT, 0, "no fd attached");
        oua_cli_fail(client, now_ms, &fail);
        return OPCUA_CLIENT_ERR_TRANSPORT;
    }
    for (unsigned iter = 0; iter < 64u; iter++) {
        if (client->deadline_active && now_ms >= client->deadline_ms) {
            oua_fail_t fail;
            oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_TIMEOUT, 0, "request timeout");
            oua_cli_fail(client, now_ms, &fail);
            return OPCUA_CLIENT_ERR_TIMEOUT;
        }
        bool progress = false;
        if (client->tx_len == 0 && client->tx_off == 0 && client->tx_chunked &&
            client->send_body_pos < client->req_len) {
            opcua_status_t st = _prepare_chunk(client);
            if (st != OPCUA_CLIENT_OK) {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, st, 0, "outbound chunk failed");
                oua_cli_fail(client, now_ms, &fail);
                return (int)st;
            }
            progress = true;
        }
        if (client->tx_off < client->tx_len) {
            opcua_status_t st = _flush_tx(client);
            if (st != OPCUA_CLIENT_OK) {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_TRANSPORT, 0, "send failed");
                oua_cli_fail(client, now_ms, &fail);
                return OPCUA_CLIENT_ERR_TRANSPORT;
            }
            if (client->tx_off >= client->tx_len) {
                client->tx_len = 0;
                client->tx_off = 0;
                progress = true;
            }
        }
        for (;;) {
            uint8_t tmp[256];
            ssize_t n = recv(client->fd, tmp, sizeof(tmp), MSG_DONTWAIT);
            if (n > 0) {
                progress = true;
                int st = oua_client_rx_bytes(client, now_ms, tmp, (size_t)n);
                if (st != (int)OPCUA_CLIENT_OK) return st;
                if (client->fd < 0 || client->state == OPCUA_CLIENT_STATE_BACKOFF ||
                    client->state == OPCUA_CLIENT_STATE_CLOSED) {
                    return OPCUA_CLIENT_OK;
                }
            } else if (n == 0) {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_TRANSPORT, 0,
                                 "connection closed");
                oua_cli_fail(client, now_ms, &fail);
                return OPCUA_CLIENT_ERR_TRANSPORT;
            } else if (errno == EINTR) {
                continue;
            } else if (_errno_wouldblock(errno)) {
                break;
            } else {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_TRANSPORT, 0, "recv failed");
                oua_cli_fail(client, now_ms, &fail);
                return OPCUA_CLIENT_ERR_TRANSPORT;
            }
        }
        if (client->state == OPCUA_CLIENT_STATE_ACTIVE && !client->outstanding &&
            client->tx_len == 0 && client->tx_off == 0 && !client->tx_chunked &&
            client->fd >= 0 && client->has_token && client->token_lifetime_ms > 0u) {
            uint64_t due = client->token_issued_ms +
                           ((uint64_t)client->token_lifetime_ms * 3u) / 4u;
            if (now_ms >= due) {
                opcua_status_t st = oua_cli_send_opn(client, now_ms, true);
                if (st != OPCUA_CLIENT_OK) {
                    oua_fail_t fail;
                    oua_cli_fail_set(&fail, st, 0, "channel renewal failed");
                    oua_cli_fail(client, now_ms, &fail);
                    return (int)st;
                }
                progress = true;
            }
        }
        if (!progress) break;
    }
    return OPCUA_CLIENT_OK;
}

/* ------------------------------------------------------------------------- */
/* Accessors                                                                 */
/* ------------------------------------------------------------------------- */
opcua_client_state_t opcua_client_state(const opcua_client_t *client) {
    return client != NULL ? client->state : OPCUA_CLIENT_STATE_FAILED;
}

int opcua_client_fd(const opcua_client_t *client) {
    return client != NULL ? client->fd : -1;
}

uint64_t opcua_client_next_retry_ms(const opcua_client_t *client) {
    if (client == NULL || client->state != OPCUA_CLIENT_STATE_BACKOFF) return 0u;
    return client->retry_at_ms;
}

uint32_t opcua_client_last_service_status(const opcua_client_t *client) {
    return client != NULL ? client->last_service_status : 0u;
}

uint32_t opcua_client_backoff_attempts(const opcua_client_t *client) {
    return client != NULL ? client->failure_count : 0u;
}
