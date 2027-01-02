/**
 * @file opcua_session.c
 * @brief Receive framing/chunk reassembly, handshake progression and response
 *        dispatch for the OPC UA client.
 */
#include "opcua_client_priv.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */
static opcua_string_t _view(const char *s) {
    opcua_string_t v;
    v.data = s;
    v.len = s != NULL ? strlen(s) : 0u;
    v.is_null = s == NULL;
    return v;
}

static bool _type_is(const char type[3], char a, char b, char c) {
    return type[0] == a && type[1] == b && type[2] == c;
}

static bool _known_response_type(uint32_t id) {
    switch (id) {
        case OUA_TYPEID_CREATE_SESSION_RESPONSE:
        case OUA_TYPEID_ACTIVATE_SESSION_RESPONSE:
        case OUA_TYPEID_CLOSE_SESSION_RESPONSE:
        case OUA_TYPEID_BROWSE_RESPONSE:
        case OUA_TYPEID_READ_RESPONSE:
        case OUA_TYPEID_WRITE_RESPONSE:
        case OUA_TYPEID_CREATE_SUBSCRIPTION_RESPONSE:
        case OUA_TYPEID_CREATE_MONITORED_ITEMS_RESPONSE:
        case OUA_TYPEID_PUBLISH_RESPONSE:
            return true;
        default:
            return false;
    }
}

static opcua_status_t _expected_response_type(opcua_client_op_t op, uint32_t *out) {
    switch (op) {
        case OPCUA_CLIENT_OP_CREATE_SESSION:
            *out = OUA_TYPEID_CREATE_SESSION_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_ACTIVATE_SESSION:
            *out = OUA_TYPEID_ACTIVATE_SESSION_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_BROWSE:
            *out = OUA_TYPEID_BROWSE_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_READ:
            *out = OUA_TYPEID_READ_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_WRITE:
            *out = OUA_TYPEID_WRITE_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_CREATE_SUBSCRIPTION:
            *out = OUA_TYPEID_CREATE_SUBSCRIPTION_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_CREATE_MONITORED_ITEMS:
            *out = OUA_TYPEID_CREATE_MONITORED_ITEMS_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_PUBLISH:
            *out = OUA_TYPEID_PUBLISH_RESPONSE;
            return OPCUA_CLIENT_OK;
        case OPCUA_CLIENT_OP_CLOSE_SESSION:
            *out = OUA_TYPEID_CLOSE_SESSION_RESPONSE;
            return OPCUA_CLIENT_OK;
        default:
            return OPCUA_CLIENT_ERR_PROTOCOL;
    }
}

/* ------------------------------------------------------------------------- */
/* Outbound handshake steps                                                  */
/* ------------------------------------------------------------------------- */
static opcua_status_t _send_create_session(opcua_client_t *c, uint64_t now_ms) {
    uint32_t request_id = c->next_request_id + 1u;
    uint32_t request_handle = c->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(c, now_ms, request_handle, &hdr, false);
    oua_create_session_params_t params;
    params.application_uri = _view(c->application_uri);
    params.product_uri = _view(c->product_uri);
    params.application_name = _view(c->application_name);
    params.endpoint_url = _view(c->endpoint_url);
    params.session_name = _view(c->session_name);
    params.requested_session_timeout_ms = 60000.0;
    params.max_response_message_size = c->cfg.max_message_size;
    oua_writer_t w;
    oua_wr_init(&w, c->req_buf, sizeof(c->req_buf), &c->limits);
    oua_encode_typeid_w(&w, OUA_TYPEID_CREATE_SESSION_REQUEST);
    oua_encode_create_session_req(&w, &hdr, &params);
    if (w.st != OPCUA_CLIENT_OK) return w.st;
    opcua_status_t st = oua_cli_queue_message(
        c, now_ms, OPCUA_CLIENT_OP_CREATE_SESSION, request_id, request_handle, false,
        "MSG", w.pos);
    if (st != OPCUA_CLIENT_OK) return st;
    oua_cli_set_state(c, OPCUA_CLIENT_STATE_SESSION_CREATING);
    return OPCUA_CLIENT_OK;
}

static opcua_status_t _send_activate_session(opcua_client_t *c, uint64_t now_ms) {
    uint32_t request_id = c->next_request_id + 1u;
    uint32_t request_handle = c->next_request_handle + 1u;
    oua_request_header_t hdr;
    oua_cli_request_header(c, now_ms, request_handle, &hdr, true);
    opcua_string_t policy;
    if (c->has_user_token_policy_id) {
        policy.data = c->user_token_policy_id;
        policy.len = c->user_token_policy_id_len;
        policy.is_null = false;
    } else {
        policy = _view("anonymous");
    }
    oua_writer_t w;
    oua_wr_init(&w, c->req_buf, sizeof(c->req_buf), &c->limits);
    oua_encode_typeid_w(&w, OUA_TYPEID_ACTIVATE_SESSION_REQUEST);
    oua_encode_activate_session_req(&w, &hdr, &policy);
    if (w.st != OPCUA_CLIENT_OK) return w.st;
    opcua_status_t st = oua_cli_queue_message(
        c, now_ms, OPCUA_CLIENT_OP_ACTIVATE_SESSION, request_id, request_handle, false,
        "MSG", w.pos);
    if (st != OPCUA_CLIENT_OK) return st;
    oua_cli_set_state(c, OPCUA_CLIENT_STATE_ACTIVATING);
    return OPCUA_CLIENT_OK;
}

/* ------------------------------------------------------------------------- */
/* RX byte-stream parser and frame handlers                                  */
/* ------------------------------------------------------------------------- */
static int _handle_frame(opcua_client_t *c, uint64_t now_ms, const char type[3],
                         char chunk, const uint8_t *payload, size_t len,
                         oua_fail_t *fail);
static int _process_message(opcua_client_t *c, uint64_t now_ms, const uint8_t *body,
                            size_t len, oua_fail_t *fail);
static bool _policy_is_none(const opcua_string_t *policy) {
    if (policy == NULL || policy->is_null || policy->data == NULL) return false;
    if (policy->len != OUA_SECURITY_POLICY_NONE_LEN) return false;
    return memcmp(policy->data, OUA_SECURITY_POLICY_NONE_URI,
                  OUA_SECURITY_POLICY_NONE_LEN) == 0;
}

int oua_client_rx_bytes(opcua_client_t *client, uint64_t now_ms,
                        const uint8_t *data, size_t len) {
    if (client == NULL || (data == NULL && len > 0u)) return OPCUA_CLIENT_ERR_ARG;
    size_t off = 0;
    while (off < len) {
        if (!client->rx_in_payload) {
            size_t need = 8u - client->rx_hdr_have;
            size_t take = len - off < need ? len - off : need;
            if (take > 0u) {
                memcpy(client->rx_hdr + client->rx_hdr_have, data + off, take);
            }
            client->rx_hdr_have += take;
            off += take;
            if (client->rx_hdr_have < 8u) continue;
            client->rx_hdr_have = 0;
            client->rx_type[0] = (char)client->rx_hdr[0];
            client->rx_type[1] = (char)client->rx_hdr[1];
            client->rx_type[2] = (char)client->rx_hdr[2];
            client->rx_chunk = (char)client->rx_hdr[3];
            uint32_t size = (uint32_t)client->rx_hdr[4] |
                            ((uint32_t)client->rx_hdr[5] << 8) |
                            ((uint32_t)client->rx_hdr[6] << 16) |
                            ((uint32_t)client->rx_hdr[7] << 24);
            bool known_type = _type_is(client->rx_type, 'A', 'C', 'K') ||
                              _type_is(client->rx_type, 'O', 'P', 'N') ||
                              _type_is(client->rx_type, 'M', 'S', 'G') ||
                              _type_is(client->rx_type, 'E', 'R', 'R');
            if (!known_type) {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                 "unknown message type");
                oua_cli_fail(client, now_ms, &fail);
                return OPCUA_CLIENT_ERR_PROTOCOL;
            }
            bool is_msg = _type_is(client->rx_type, 'M', 'S', 'G');
            bool chunk_ok = is_msg ? (client->rx_chunk == 'C' ||
                                      client->rx_chunk == 'F' ||
                                      client->rx_chunk == 'A')
                                   : (client->rx_chunk == 'F');
            if (!chunk_ok) {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                 "invalid chunk type");
                oua_cli_fail(client, now_ms, &fail);
                return OPCUA_CLIENT_ERR_PROTOCOL;
            }
            uint32_t limit = client->rx_max_chunk != 0u
                                 ? client->rx_max_chunk
                                 : client->cfg.recv_buffer_size;
            if (size < 8u || size > limit) {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                 "chunk size exceeds negotiated buffer");
                oua_cli_fail(client, now_ms, &fail);
                return OPCUA_CLIENT_ERR_TOO_LARGE;
            }
            client->rx_frame_size = size;
            client->rx_chunk_need = (size_t)(size - 8u);
            client->rx_chunk_have = 0;
            client->rx_in_payload = true;
            if (client->rx_chunk_need > sizeof(client->rx_chunk_buf)) {
                oua_fail_t fail;
                oua_cli_fail_set(&fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                 "chunk exceeds local buffer");
                oua_cli_fail(client, now_ms, &fail);
                return OPCUA_CLIENT_ERR_TOO_LARGE;
            }
        }
        if (client->rx_in_payload) {
            size_t need = client->rx_chunk_need - client->rx_chunk_have;
            size_t take = len - off < need ? len - off : need;
            if (take > 0u) {
                memcpy(client->rx_chunk_buf + client->rx_chunk_have, data + off, take);
                client->rx_chunk_have += take;
                off += take;
            }
            if (client->rx_chunk_have < client->rx_chunk_need) continue;
            char type[3] = {client->rx_type[0], client->rx_type[1],
                            client->rx_type[2]};
            char chunk = client->rx_chunk;
            client->rx_in_payload = false;
            client->rx_chunk_have = 0;
            client->rx_chunk_need = 0;
            oua_fail_t fail;
            memset(&fail, 0, sizeof(fail));
            int st = _handle_frame(client, now_ms, type, chunk, client->rx_chunk_buf,
                                   client->rx_frame_size - 8u, &fail);
            if (st != (int)OPCUA_CLIENT_OK) {
                if (fail.status == OPCUA_CLIENT_OK) {
                    oua_cli_fail_set(&fail, (opcua_status_t)st, fail.server_status,
                                     "frame processing failed");
                }
                oua_cli_fail(client, now_ms, &fail);
                return st;
            }
            if (client->state == OPCUA_CLIENT_STATE_CLOSED ||
                client->state == OPCUA_CLIENT_STATE_BACKOFF ||
                client->fd < 0) {
                break;
            }
        }
    }
    return OPCUA_CLIENT_OK;
}

static opcua_status_t _handle_ack(opcua_client_t *c, uint64_t now_ms,
                                  const uint8_t *payload, size_t len,
                                  oua_fail_t *fail) {
    if (c->state != OPCUA_CLIENT_STATE_HELLO_SENT) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "unexpected ACK");
    }
    if (len != 20u) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "bad ACK length");
    }
    oua_reader_t r;
    oua_rd_init(&r, payload, len, &c->limits);
    (void)oua_rd_u32(&r); /* protocolVersion */
    uint32_t ack_recv = oua_rd_u32(&r);
    uint32_t ack_send = oua_rd_u32(&r);
    uint32_t ack_max_msg = oua_rd_u32(&r);
    uint32_t ack_max_chunk = oua_rd_u32(&r);
    if (r.st != OPCUA_CLIENT_OK) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "truncated ACK");
    }
    if (ack_recv < OPCUA_CLIENT_MIN_CHUNK_SIZE ||
        ack_send < OPCUA_CLIENT_MIN_CHUNK_SIZE) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "ACK buffer below 8192");
    }
    uint32_t neg_send = c->cfg.send_buffer_size < ack_recv ? c->cfg.send_buffer_size
                                                           : ack_recv;
    uint32_t neg_recv = c->cfg.recv_buffer_size < ack_send ? c->cfg.recv_buffer_size
                                                           : ack_send;
    if (neg_send < OPCUA_CLIENT_MIN_CHUNK_SIZE ||
        neg_recv < OPCUA_CLIENT_MIN_CHUNK_SIZE) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "negotiated buffer below 8192");
    }
    uint32_t neg_max_msg = c->cfg.max_message_size;
    if (ack_max_msg != 0u) {
        if (ack_max_msg < OPCUA_CLIENT_MIN_CHUNK_SIZE) {
            return (opcua_status_t)oua_cli_fail_set(
                fail, OPCUA_CLIENT_ERR_PROTOCOL, 0, "ACK max message below 8192");
        }
        if (ack_max_msg < neg_max_msg) neg_max_msg = ack_max_msg;
    }
    uint32_t neg_max_chunks = c->cfg.max_chunk_count;
    if (ack_max_chunk != 0u && ack_max_chunk < neg_max_chunks) {
        neg_max_chunks = ack_max_chunk;
    }
    if (neg_max_chunks == 0u) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "invalid max chunk count");
    }
    c->negotiated_send = neg_send;
    c->negotiated_recv = neg_recv;
    c->negotiated_max_message = neg_max_msg;
    c->negotiated_max_chunks = neg_max_chunks;
    c->rx_max_chunk = neg_recv;
    opcua_status_t st = oua_cli_send_opn(c, now_ms, false);
    if (st != OPCUA_CLIENT_OK) {
        return (opcua_status_t)oua_cli_fail_set(fail, st, 0, "OpenSecureChannel failed");
    }
    return OPCUA_CLIENT_OK;
}

static opcua_status_t _handle_opn_frame(opcua_client_t *c, uint64_t now_ms,
                                        const uint8_t *payload, size_t len,
                                        oua_fail_t *fail) {
    bool initial = c->state == OPCUA_CLIENT_STATE_CHANNEL_OPENING;
    bool renew = c->state == OPCUA_CLIENT_STATE_ACTIVE && c->outstanding &&
                 c->outstanding_op == OPCUA_CLIENT_OP_OPEN_SECURE_CHANNEL &&
                 c->outstanding_renew;
    if (!initial && !renew) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "unexpected OPN in this state");
    }
    oua_reader_t r;
    oua_rd_init(&r, payload, len, &c->limits);
    uint32_t header_channel = oua_rd_u32(&r);
    opcua_string_t policy;
    oua_rd_string(&r, 256u, &policy);
    opcua_bytes_t sender_cert;
    oua_rd_bytes(&r, c->limits.max_bytestring_len, &sender_cert);
    opcua_bytes_t receiver_thumb;
    oua_rd_bytes(&r, c->limits.max_bytestring_len, &receiver_thumb);
    uint32_t seq = oua_rd_u32(&r);
    uint32_t req_id = oua_rd_u32(&r);
    if (r.st != OPCUA_CLIENT_OK) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "truncated OPN header");
    }
    if (!_policy_is_none(&policy)) {
        return (opcua_status_t)oua_cli_fail_set(
            fail, OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED, 0,
            "SecurityPolicy other than None is unsupported");
    }
    if ((!sender_cert.is_null && sender_cert.len > 0u) ||
        (!receiver_thumb.is_null && receiver_thumb.len > 0u)) {
        return (opcua_status_t)oua_cli_fail_set(
            fail, OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED, 0,
            "certificates are unsupported under SecurityPolicy None");
    }
    if (!oua_cli_check_recv_seq(c, seq, fail)) {
        return (opcua_status_t)fail->status;
    }
    if (!c->outstanding || c->outstanding_request_id != req_id ||
        c->outstanding_op != OPCUA_CLIENT_OP_OPEN_SECURE_CHANNEL) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "OPN RequestId mismatch");
    }
    opcua_expanded_nodeid_t type_id;
    oua_decode_expanded_r(&r, &type_id);
    if (r.st != OPCUA_CLIENT_OK) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "bad OPN response type id");
    }
    if (type_id.has_namespace_uri || type_id.has_server_index ||
        type_id.node_id.kind != (uint8_t)OPCUA_NODEID_NUMERIC ||
        type_id.node_id.ns != 0u) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_UNKNOWN_TYPE,
                                                0, "unknown OPN response TypeId");
    }
    uint32_t id = type_id.node_id.id.numeric;
    if (id != OUA_TYPEID_OPEN_SECURE_CHANNEL_RESPONSE &&
        id != OUA_TYPEID_SERVICE_FAULT) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_UNKNOWN_TYPE,
                                                0, "unknown OPN response TypeId");
    }
    oua_response_header_t hdr;
    opcua_status_t st = oua_decode_response_header(&r, &hdr);
    if (st != OPCUA_CLIENT_OK) {
        return (opcua_status_t)oua_cli_fail_set(fail, st, 0,
                                                "bad OPN response header");
    }
    if (id == OUA_TYPEID_SERVICE_FAULT) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_SERVICE,
                                                hdr.service_result, "service fault");
    }
    if (hdr.service_result != 0u) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_SERVICE,
                                                hdr.service_result,
                                                "OpenSecureChannel failed");
    }
    oua_opn_response_t opn;
    st = oua_decode_opn_response_body(&r, &opn);
    if (st != OPCUA_CLIENT_OK || r.pos != r.len) {
        return (opcua_status_t)oua_cli_fail_set(
            fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
            "bad OpenSecureChannel response body");
    }
    if (header_channel != opn.channel_id) {
        return (opcua_status_t)oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                                "OPN channel id mismatch");
    }
    if (renew) {
        c->prev_token_id = c->token_id;
        c->has_prev_token = true;
        c->token_id = opn.token_id;
        c->token_lifetime_ms = opn.revised_lifetime;
        c->token_issued_ms = now_ms;
        oua_cli_clear_outstanding(c);
        return OPCUA_CLIENT_OK;
    }
    c->channel_id = opn.channel_id;
    c->token_id = opn.token_id;
    c->prev_token_id = 0;
    c->has_prev_token = false;
    c->has_token = true;
    c->token_lifetime_ms = opn.revised_lifetime;
    c->token_issued_ms = now_ms;
    oua_cli_clear_outstanding(c);
    oua_cli_set_state(c, OPCUA_CLIENT_STATE_CHANNEL_OPEN);
    st = _send_create_session(c, now_ms);
    if (st != OPCUA_CLIENT_OK) {
        return (opcua_status_t)oua_cli_fail_set(fail, st, 0,
                                                "CreateSession send failed");
    }
    return OPCUA_CLIENT_OK;
}

static int _handle_symmetric_chunk(opcua_client_t *c, uint64_t now_ms, char chunk,
                                   const uint8_t *payload, size_t len,
                                   oua_fail_t *fail) {
    if (len < 16u) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "truncated symmetric header");
    }
    oua_reader_t r;
    oua_rd_init(&r, payload, len, &c->limits);
    uint32_t channel_id = oua_rd_u32(&r);
    uint32_t token_id = oua_rd_u32(&r);
    uint32_t seq = oua_rd_u32(&r);
    uint32_t req_id = oua_rd_u32(&r);
    if (r.st != OPCUA_CLIENT_OK) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "truncated symmetric header");
    }
    if (channel_id != c->channel_id) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "secure channel id mismatch");
    }
    bool token_ok = token_id == c->token_id ||
                    (c->has_prev_token && token_id == c->prev_token_id);
    if (!token_ok) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "security token id mismatch");
    }
    if (!oua_cli_check_recv_seq(c, seq, fail)) return (int)fail->status;
    if (!c->outstanding || c->outstanding_request_id != req_id) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "response RequestId mismatch");
    }
    size_t body_len = len - 16u;
    const uint8_t *body = payload + 16u;
    if (chunk == 'C') {
        if (body_len == 0u) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "empty intermediate chunk");
        }
        if (!c->rx_msg_started) {
            c->rx_msg_started = true;
            c->rx_msg_len = 0;
            c->rx_msg_chunks = 0;
            c->rx_msg_request_id = req_id;
            c->rx_msg_type[0] = 'M';
            c->rx_msg_type[1] = 'S';
            c->rx_msg_type[2] = 'G';
        } else if (c->rx_msg_request_id != req_id) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "interleaved chunk RequestId");
        }
        c->rx_msg_chunks++;
        if (c->rx_msg_chunks > c->negotiated_max_chunks) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                    "chunk count exceeds negotiated limit");
        }
        if (c->rx_msg_len + body_len > (size_t)c->negotiated_max_message) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                    "message exceeds negotiated max size");
        }
        if (c->rx_msg_len + body_len > sizeof(c->rx_msg_buf)) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                    "message exceeds local buffer");
        }
        if (body_len > 0u) memcpy(c->rx_msg_buf + c->rx_msg_len, body, body_len);
        c->rx_msg_len += body_len;
        return OPCUA_CLIENT_OK;
    }
    if (chunk == 'A') {
        c->rx_msg_started = false;
        c->rx_msg_len = 0;
        c->rx_msg_chunks = 0;
        uint32_t status = 0;
        opcua_string_t reason;
        reason.data = NULL;
        reason.len = 0;
        reason.is_null = true;
        if (body_len >= 4u) {
            oua_reader_t ar;
            oua_rd_init(&ar, body, body_len, &c->limits);
            status = oua_rd_u32(&ar);
            if (ar.st == OPCUA_CLIENT_OK && ar.pos < ar.len) {
                oua_rd_string(&ar, c->limits.max_string_len, &reason);
            }
        }
        if (c->state == OPCUA_CLIENT_STATE_ACTIVE &&
            c->outstanding_op != OPCUA_CLIENT_OP_OPEN_SECURE_CHANNEL) {
            oua_cli_clear_outstanding(c);
            c->last_service_status = status;
            oua_cli_emit_error(c, OPCUA_CLIENT_ERR_ABORTED, status, reason.data,
                               reason.data != NULL ? reason.len : 0u);
            return OPCUA_CLIENT_OK;
        }
        oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_ABORTED, status, "request aborted");
        return OPCUA_CLIENT_ERR_ABORTED;
    }
    /* Final chunk. */
    if (c->rx_msg_started) {
        if (c->rx_msg_request_id != req_id) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "chunk RequestId mismatch");
        }
        c->rx_msg_chunks++;
    } else {
        c->rx_msg_len = 0;
        c->rx_msg_chunks = 1;
    }
    if (c->rx_msg_chunks > c->negotiated_max_chunks) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                "chunk count exceeds negotiated limit");
    }
    if (c->rx_msg_len + body_len > (size_t)c->negotiated_max_message) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                "message exceeds negotiated max size");
    }
    if (c->rx_msg_len + body_len > sizeof(c->rx_msg_buf)) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_TOO_LARGE, 0,
                                "message exceeds local buffer");
    }
    if (body_len > 0u) memcpy(c->rx_msg_buf + c->rx_msg_len, body, body_len);
    size_t total = c->rx_msg_len + body_len;
    c->rx_msg_started = false;
    c->rx_msg_len = 0;
    c->rx_msg_chunks = 0;
    if (total == 0u) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "empty final message");
    }
    return _process_message(c, now_ms, c->rx_msg_buf, total, fail);
}

static int _handle_frame(opcua_client_t *c, uint64_t now_ms, const char type[3],
                         char chunk, const uint8_t *payload, size_t len,
                         oua_fail_t *fail) {
    if (_type_is(type, 'E', 'R', 'R')) {
        if (len < 4u) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "truncated ERR frame");
        }
        oua_reader_t r;
        oua_rd_init(&r, payload, len, &c->limits);
        uint32_t error = oua_rd_u32(&r);
        opcua_string_t reason;
        oua_rd_string(&r, c->limits.max_string_len, &reason);
        if (r.st != OPCUA_CLIENT_OK || r.pos != r.len) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "malformed ERR frame");
        }
        fail->status = OPCUA_CLIENT_ERR_PROTOCOL;
        fail->server_status = error;
        fail->detail = reason.data;
        fail->detail_len = reason.data != NULL ? reason.len : 0u;
        return OPCUA_CLIENT_ERR_PROTOCOL;
    }
    if (_type_is(type, 'A', 'C', 'K')) {
        opcua_status_t st = _handle_ack(c, now_ms, payload, len, fail);
        return (int)st;
    }
    if (_type_is(type, 'O', 'P', 'N')) {
        opcua_status_t st = _handle_opn_frame(c, now_ms, payload, len, fail);
        return (int)st;
    }
    if (_type_is(type, 'M', 'S', 'G')) {
        return _handle_symmetric_chunk(c, now_ms, chunk, payload, len, fail);
    }
    return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                            "unsupported frame type");
}

/* ------------------------------------------------------------------------- */
/* Response dispatch                                                         */
/* ------------------------------------------------------------------------- */
static int _handle_service_fault(opcua_client_t *c, uint64_t now_ms, oua_reader_t *r,
                                 oua_fail_t *fail) {
    oua_response_header_t hdr;
    opcua_status_t st = oua_decode_response_header(r, &hdr);
    if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "bad ServiceFault");
    }
    c->last_service_status = hdr.service_result;
    if (c->state == OPCUA_CLIENT_STATE_CLOSING &&
        c->outstanding_op == OPCUA_CLIENT_OP_CLOSE_SESSION) {
        oua_cli_emit_error(c, OPCUA_CLIENT_ERR_SERVICE, hdr.service_result,
                           "service fault", 13u);
        oua_cli_finish_close(c, now_ms);
        return OPCUA_CLIENT_OK;
    }
    if (c->state == OPCUA_CLIENT_STATE_ACTIVE) {
        oua_cli_clear_outstanding(c);
        oua_cli_emit_error(c, OPCUA_CLIENT_ERR_SERVICE, hdr.service_result,
                           "service fault", 13u);
        return OPCUA_CLIENT_OK;
    }
    return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_SERVICE, hdr.service_result,
                            "service fault");
}

static int _handle_service_result_error(opcua_client_t *c, uint64_t now_ms,
                                        uint32_t service_result, oua_fail_t *fail) {
    c->last_service_status = service_result;
    if (c->state == OPCUA_CLIENT_STATE_CLOSING &&
        c->outstanding_op == OPCUA_CLIENT_OP_CLOSE_SESSION) {
        oua_cli_emit_error(c, OPCUA_CLIENT_ERR_SERVICE, service_result,
                           "service result error", 20u);
        oua_cli_finish_close(c, now_ms);
        return OPCUA_CLIENT_OK;
    }
    if (c->state == OPCUA_CLIENT_STATE_ACTIVE) {
        oua_cli_clear_outstanding(c);
        oua_cli_emit_error(c, OPCUA_CLIENT_ERR_SERVICE, service_result,
                           "service result error", 20u);
        return OPCUA_CLIENT_OK;
    }
    return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_SERVICE, service_result,
                            "service result error");
}

static int _process_session_response(opcua_client_t *c, uint64_t now_ms,
                                     opcua_client_op_t op, oua_reader_t *r,
                                     uint32_t request_handle, oua_fail_t *fail) {
    opcua_status_t st;
    switch (op) {
        case OPCUA_CLIENT_OP_CREATE_SESSION: {
            oua_create_session_result_t res;
            st = oua_decode_create_session_body(r, &res);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad CreateSession response");
            }
            opcua_status_t cp = oua_copy_nodeid_owned(
                &res.session_id, &c->session_id, c->session_id_str,
                sizeof(c->session_id_str), c->session_id_bytes,
                sizeof(c->session_id_bytes));
            if (cp == OPCUA_CLIENT_OK) {
                cp = oua_copy_nodeid_owned(
                    &res.authentication_token, &c->auth_token, c->auth_token_str,
                    sizeof(c->auth_token_str), c->auth_token_bytes,
                    sizeof(c->auth_token_bytes));
            }
            if (cp != OPCUA_CLIENT_OK) {
                return oua_cli_fail_set(fail, cp, 0,
                                        "session NodeId too large for scratch");
            }
            c->has_auth_token = true;
            if (res.has_policy_id && res.policy_id_len <= sizeof(c->user_token_policy_id)) {
                if (res.policy_id_len > 0u) {
                    memcpy(c->user_token_policy_id, res.policy_id, res.policy_id_len);
                }
                c->user_token_policy_id_len = res.policy_id_len;
                c->has_user_token_policy_id = true;
            }
            c->server_max_request_message_size = res.max_request_message_size;
            oua_cli_clear_outstanding(c);
            oua_cli_set_state(c, OPCUA_CLIENT_STATE_SESSION_CREATED);
            st = _send_activate_session(c, now_ms);
            if (st != OPCUA_CLIENT_OK) {
                return oua_cli_fail_set(fail, st, 0,
                                        "ActivateSession send failed");
            }
            return OPCUA_CLIENT_OK;
        }
        case OPCUA_CLIENT_OP_ACTIVATE_SESSION: {
            oua_activate_session_result_t res;
            st = oua_decode_activate_session_body(r, &res);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad ActivateSession response");
            }
            if (res.results_count > 0u && res.first_result != 0u) {
                c->last_service_status = res.first_result;
                return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_SERVICE,
                                        res.first_result,
                                        "ActivateSession rejected");
            }
            oua_cli_clear_outstanding(c);
            c->failure_count = 0;
            c->retry_at_ms = 0;
            oua_cli_set_state(c, OPCUA_CLIENT_STATE_ACTIVE);
            return OPCUA_CLIENT_OK;
        }
        case OPCUA_CLIENT_OP_CLOSE_SESSION: {
            if (r->pos != r->len) {
                return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                        "trailing bytes in CloseSession response");
            }
            oua_cli_clear_outstanding(c);
            opcua_client_result_t result;
            memset(&result, 0, sizeof(result));
            result.op = OPCUA_CLIENT_OP_CLOSE_SESSION;
            result.request_handle = request_handle;
            result.close_session.status_code = 0;
            if (c->cfg.on_response != NULL) {
                c->cfg.on_response(c->cfg.callback_ctx, &result);
            }
            oua_cli_finish_close(c, now_ms);
            return OPCUA_CLIENT_OK;
        }
        default:
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "response for unsupported operation");
    }
}

static int _process_service_response(opcua_client_t *c, uint64_t now_ms,
                                     opcua_client_op_t op, oua_reader_t *r,
                                     uint32_t request_handle, oua_fail_t *fail) {
    (void)now_ms;
    opcua_status_t st;
    switch (op) {
        case OPCUA_CLIENT_OP_BROWSE: {
            size_t count = 0;
            size_t refs_total = 0;
            st = oua_decode_browse_body(r, c->browse_results,
                                        c->limits.max_results, &count, c->browse_refs,
                                        c->limits.max_references, &refs_total);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad Browse response");
            }
            oua_cli_clear_outstanding(c);
            opcua_client_result_t result;
            memset(&result, 0, sizeof(result));
            result.op = OPCUA_CLIENT_OP_BROWSE;
            result.request_handle = request_handle;
            result.browse.results = c->browse_results;
            result.browse.count = count;
            if (c->cfg.on_response != NULL) {
                c->cfg.on_response(c->cfg.callback_ctx, &result);
            }
            return OPCUA_CLIENT_OK;
        }
        case OPCUA_CLIENT_OP_READ: {
            size_t count = 0;
            st = oua_decode_read_body(r, c->read_results, c->limits.max_results,
                                      &count);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad Read response");
            }
            oua_cli_clear_outstanding(c);
            opcua_client_result_t result;
            memset(&result, 0, sizeof(result));
            result.op = OPCUA_CLIENT_OP_READ;
            result.request_handle = request_handle;
            result.read.values = c->read_results;
            result.read.count = count;
            if (c->cfg.on_response != NULL) {
                c->cfg.on_response(c->cfg.callback_ctx, &result);
            }
            return OPCUA_CLIENT_OK;
        }
        case OPCUA_CLIENT_OP_WRITE: {
            size_t count = 0;
            st = oua_decode_write_body(r, c->write_results, c->limits.max_results,
                                       &count);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad Write response");
            }
            oua_cli_clear_outstanding(c);
            opcua_client_result_t result;
            memset(&result, 0, sizeof(result));
            result.op = OPCUA_CLIENT_OP_WRITE;
            result.request_handle = request_handle;
            result.write.statuses = c->write_results;
            result.write.count = count;
            if (c->cfg.on_response != NULL) {
                c->cfg.on_response(c->cfg.callback_ctx, &result);
            }
            return OPCUA_CLIENT_OK;
        }
        case OPCUA_CLIENT_OP_CREATE_SUBSCRIPTION: {
            opcua_subscription_result_t sub;
            st = oua_decode_create_subscription_body(r, &sub);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad CreateSubscription response");
            }
            oua_cli_clear_outstanding(c);
            opcua_client_result_t result;
            memset(&result, 0, sizeof(result));
            result.op = OPCUA_CLIENT_OP_CREATE_SUBSCRIPTION;
            result.request_handle = request_handle;
            result.subscription = sub;
            if (c->cfg.on_response != NULL) {
                c->cfg.on_response(c->cfg.callback_ctx, &result);
            }
            return OPCUA_CLIENT_OK;
        }
        case OPCUA_CLIENT_OP_CREATE_MONITORED_ITEMS: {
            size_t count = 0;
            st = oua_decode_monitored_items_body(r, c->monitored_results,
                                                 c->limits.max_results, &count);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad CreateMonitoredItems response");
            }
            oua_cli_clear_outstanding(c);
            opcua_client_result_t result;
            memset(&result, 0, sizeof(result));
            result.op = OPCUA_CLIENT_OP_CREATE_MONITORED_ITEMS;
            result.request_handle = request_handle;
            result.monitored.results = c->monitored_results;
            result.monitored.count = count;
            if (c->cfg.on_response != NULL) {
                c->cfg.on_response(c->cfg.callback_ctx, &result);
            }
            return OPCUA_CLIENT_OK;
        }
        case OPCUA_CLIENT_OP_PUBLISH: {
            opcua_publish_result_t pub;
            size_t notif_count = 0;
            size_t avail_count = 0;
            size_t result_count = 0;
            st = oua_decode_publish_body(
                r, &pub, c->notifications, c->limits.max_notifications,
                &notif_count, c->publish_available, c->limits.max_results,
                &avail_count, c->publish_statuses, c->limits.max_results,
                &result_count);
            if (st != OPCUA_CLIENT_OK || r->pos != r->len) {
                return oua_cli_fail_set(
                    fail, st != OPCUA_CLIENT_OK ? st : OPCUA_CLIENT_ERR_PROTOCOL, 0,
                    "bad Publish response");
            }
            c->publish_result = pub;
            oua_cli_clear_outstanding(c);
            opcua_client_result_t result;
            memset(&result, 0, sizeof(result));
            result.op = OPCUA_CLIENT_OP_PUBLISH;
            result.request_handle = request_handle;
            result.publish = pub;
            if (c->cfg.on_response != NULL) {
                c->cfg.on_response(c->cfg.callback_ctx, &result);
            }
            if (c->cfg.on_notification != NULL) {
                for (size_t i = 0; i < notif_count; i++) {
                    c->cfg.on_notification(c->cfg.callback_ctx, &c->notifications[i]);
                }
            }
            return OPCUA_CLIENT_OK;
        }
        default:
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "response for unsupported operation");
    }
}

static int _process_message(opcua_client_t *c, uint64_t now_ms, const uint8_t *body,
                            size_t len, oua_fail_t *fail) {
    oua_reader_t r;
    oua_rd_init(&r, body, len, &c->limits);
    opcua_expanded_nodeid_t type_id;
    oua_decode_expanded_r(&r, &type_id);
    if (r.st != OPCUA_CLIENT_OK) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "bad response TypeId");
    }
    if (type_id.has_namespace_uri || type_id.has_server_index ||
        type_id.node_id.kind != (uint8_t)OPCUA_NODEID_NUMERIC ||
        type_id.node_id.ns != 0u) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_UNKNOWN_TYPE, 0,
                                "unknown response TypeId");
    }
    uint32_t msg_type = type_id.node_id.id.numeric;
    if (!c->outstanding) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "unsolicited response");
    }
    if (msg_type == OUA_TYPEID_SERVICE_FAULT) {
        return _handle_service_fault(c, now_ms, &r, fail);
    }
    uint32_t expected = 0;
    opcua_status_t exp_st = _expected_response_type(c->outstanding_op, &expected);
    if (exp_st != OPCUA_CLIENT_OK) {
        if (_known_response_type(msg_type)) {
            return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                    "response not valid for outstanding request");
        }
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_UNKNOWN_TYPE, 0,
                                "unknown response TypeId");
    }
    if (!_known_response_type(msg_type)) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_UNKNOWN_TYPE, 0,
                                "unknown response TypeId");
    }
    if (msg_type != expected) {
        return oua_cli_fail_set(fail, OPCUA_CLIENT_ERR_PROTOCOL, 0,
                                "response TypeId does not match outstanding request");
    }
    oua_response_header_t hdr;
    opcua_status_t st = oua_decode_response_header(&r, &hdr);
    if (st != OPCUA_CLIENT_OK) {
        return oua_cli_fail_set(fail, st, 0, "bad response header");
    }
    if (hdr.service_result != 0u) {
        return _handle_service_result_error(c, now_ms, hdr.service_result, fail);
    }
    uint32_t request_handle = c->outstanding_request_handle;
    switch (c->outstanding_op) {
        case OPCUA_CLIENT_OP_CREATE_SESSION:
        case OPCUA_CLIENT_OP_ACTIVATE_SESSION:
        case OPCUA_CLIENT_OP_CLOSE_SESSION:
            return _process_session_response(c, now_ms, c->outstanding_op, &r,
                                             request_handle, fail);
        default:
            return _process_service_response(c, now_ms, c->outstanding_op, &r,
                                             request_handle, fail);
    }
}

/* ------------------------------------------------------------------------- */
/* Best-effort close (CloseSession response -> CLO CloseSecureChannel)       */
/* ------------------------------------------------------------------------- */
static void _best_effort_send(opcua_client_t *c) {
    if (c->fd < 0) return;
    size_t off = 0;
    for (unsigned spins = 0; spins < 64u && off < c->tx_len; spins++) {
        ssize_t n = send(c->fd, c->tx_buf + off, c->tx_len - off,
                         MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
}

void oua_cli_finish_close(opcua_client_t *c, uint64_t now_ms) {
    if (c->fd >= 0 && c->has_token) {
        uint32_t request_id = c->next_request_id + 1u;
        uint32_t request_handle = c->next_request_handle + 1u;
        oua_request_header_t hdr;
        oua_cli_request_header(c, now_ms, request_handle, &hdr, true);
        oua_writer_t body;
        oua_wr_init(&body, c->req_buf, sizeof(c->req_buf), &c->limits);
        oua_encode_typeid_w(&body, OUA_TYPEID_CLOSE_SECURE_CHANNEL_REQUEST);
        oua_encode_close_secure_channel_req(&body, &hdr);
        uint32_t send_limit = c->negotiated_send != 0u ? c->negotiated_send
                                                       : c->cfg.send_buffer_size;
        if (body.st == OPCUA_CLIENT_OK &&
            OUA_SYM_HEADER_LEN + body.pos <= sizeof(c->tx_buf) &&
            OUA_SYM_HEADER_LEN + body.pos <= (size_t)send_limit) {
            size_t total = OUA_SYM_HEADER_LEN + body.pos;
            oua_writer_t w;
            oua_wr_init(&w, c->tx_buf, sizeof(c->tx_buf), &c->limits);
            oua_wr_u8(&w, 'C');
            oua_wr_u8(&w, 'L');
            oua_wr_u8(&w, 'O');
            oua_wr_u8(&w, 'F');
            oua_wr_u32(&w, (uint32_t)total);
            oua_wr_u32(&w, c->channel_id);
            oua_wr_u32(&w, c->token_id);
            c->send_seq_next = c->send_seq_next + 1u;
            oua_wr_u32(&w, c->send_seq_next);
            oua_wr_u32(&w, request_id);
            oua_wr_fixed(&w, c->req_buf, body.pos);
            if (w.st == OPCUA_CLIENT_OK) {
                c->tx_len = w.pos;
                c->tx_off = 0;
                c->tx_chunked = false;
                _best_effort_send(c);
            }
        }
    }
    oua_cli_reset_connection(c);
    oua_cli_set_state(c, OPCUA_CLIENT_STATE_CLOSED);
}

/* ------------------------------------------------------------------------- */
/* Internal test/fuzz hooks                                                  */
/* ------------------------------------------------------------------------- */
void oua_test_force_hello_sent(opcua_client_t *client, uint64_t now_ms) {
    (void)now_ms;
    if (client == NULL) return;
    oua_cli_reset_connection(client);
    client->rx_max_chunk = client->cfg.recv_buffer_size;
    client->state = OPCUA_CLIENT_STATE_HELLO_SENT;
}

void oua_test_force_active(opcua_client_t *client, uint64_t now_ms) {
    if (client == NULL) return;
    oua_cli_reset_connection(client);
    client->rx_max_chunk = client->cfg.recv_buffer_size;
    client->negotiated_send = client->cfg.send_buffer_size;
    client->negotiated_recv = client->cfg.recv_buffer_size;
    client->negotiated_max_message = client->cfg.max_message_size;
    client->negotiated_max_chunks = client->cfg.max_chunk_count;
    client->channel_id = 1;
    client->token_id = 2;
    client->has_token = true;
    client->token_lifetime_ms = 600000u;
    client->token_issued_ms = now_ms;
    client->auth_token.kind = (uint8_t)OPCUA_NODEID_NUMERIC;
    client->auth_token.ns = 1;
    client->auth_token.id.numeric = 43;
    client->has_auth_token = true;
    client->next_request_id = 1;
    client->next_request_handle = 1;
    client->outstanding = true;
    client->outstanding_op = OPCUA_CLIENT_OP_READ;
    client->outstanding_request_id = 1;
    client->outstanding_request_handle = 1;
    client->deadline_active = false;
    client->failure_count = 0;
    client->state = OPCUA_CLIENT_STATE_ACTIVE;
}
