/**
 * @file opcua_client_test.h
 * @brief Test-only fake OPC UA server byte writer/reader and client harness.
 *
 * Independent of the component's codec: all wire bytes are written/parsed by
 * hand here so expectations do not derive from the implementation under test.
 */
#ifndef EDGEC_OPCUA_CLIENT_TEST_H
#define EDGEC_OPCUA_CLIENT_TEST_H

#include <cmocka.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "opcua_client.h"

/* ------------------------------------------------------------------------- */
/* Byte writer                                                               */
/* ------------------------------------------------------------------------- */
typedef struct {
    uint8_t b[8192];
    size_t n;
} bw_t;

static inline void bw_init(bw_t *w) {
    memset(w, 0, sizeof(*w));
}

static inline void bw_raw(bw_t *w, const void *data, size_t len) {
    assert_true(w->n + len <= sizeof(w->b));
    if (len > 0) memcpy(w->b + w->n, data, len);
    w->n += len;
}

static inline void bw_u8(bw_t *w, uint8_t v) {
    bw_raw(w, &v, 1);
}

static inline void bw_u16(bw_t *w, uint16_t v) {
    uint8_t t[2] = {(uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu)};
    bw_raw(w, t, 2);
}

static inline void bw_u32(bw_t *w, uint32_t v) {
    uint8_t t[4] = {(uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu),
                    (uint8_t)((v >> 16) & 0xFFu), (uint8_t)((v >> 24) & 0xFFu)};
    bw_raw(w, t, 4);
}

static inline void bw_i32(bw_t *w, int32_t v) {
    bw_u32(w, (uint32_t)v);
}

static inline void bw_i64(bw_t *w, int64_t v) {
    uint64_t u = 0;
    memcpy(&u, &v, sizeof(u));
    uint8_t t[8];
    for (int i = 0; i < 8; i++) t[i] = (uint8_t)((u >> (8 * i)) & 0xFFu);
    bw_raw(w, t, 8);
}

static inline void bw_f64(bw_t *w, double v) {
    uint64_t u = 0;
    memcpy(&u, &v, sizeof(u));
    uint8_t t[8];
    for (int i = 0; i < 8; i++) t[i] = (uint8_t)((u >> (8 * i)) & 0xFFu);
    bw_raw(w, t, 8);
}

static inline void bw_str_len(bw_t *w, const char *s, size_t len) {
    bw_i32(w, (int32_t)len);
    if (len > 0) bw_raw(w, s, len);
}

static inline void bw_str(bw_t *w, const char *s) {
    bw_str_len(w, s, s != NULL ? strlen(s) : 0);
}

static inline void bw_null_str(bw_t *w) {
    bw_i32(w, -1);
}

static inline void bw_bytes_len(bw_t *w, const uint8_t *p, size_t len) {
    bw_i32(w, (int32_t)len);
    if (len > 0) bw_raw(w, p, len);
}

static inline void bw_null_bytes(bw_t *w) {
    bw_i32(w, -1);
}

static inline void bw_nodeid_num(bw_t *w, uint16_t ns, uint32_t id) {
    if (ns == 0 && id <= 255u) {
        bw_u8(w, 0);
        bw_u8(w, (uint8_t)id);
    } else if (ns <= 255u && id <= 65535u) {
        bw_u8(w, 1);
        bw_u8(w, (uint8_t)ns);
        bw_u16(w, (uint16_t)id);
    } else {
        bw_u8(w, 2);
        bw_u16(w, ns);
        bw_u32(w, id);
    }
}

static inline void bw_nodeid_str(bw_t *w, uint16_t ns, const char *s) {
    bw_u8(w, 3);
    bw_u16(w, ns);
    bw_str(w, s);
}

static inline void bw_typeid(bw_t *w, uint32_t id) {
    bw_nodeid_num(w, 0, id);
}

static inline void bw_lt_text(bw_t *w, const char *text) {
    bw_u8(w, 0x02);
    bw_str(w, text);
}

static inline void bw_qn(bw_t *w, uint16_t ns, const char *name) {
    bw_u16(w, ns);
    bw_str(w, name);
}

static inline void bw_variant_double(bw_t *w, double value) {
    bw_u8(w, 0x0B);
    bw_f64(w, value);
}

static inline void bw_variant_double_array(bw_t *w, const double *vals, size_t count) {
    bw_u8(w, 0x8B);
    bw_i32(w, (int32_t)count);
    for (size_t i = 0; i < count; i++) bw_f64(w, vals[i]);
}

static inline void bw_response_header(bw_t *w, uint32_t handle, uint32_t result) {
    bw_i64(w, 0);
    bw_u32(w, handle);
    bw_u32(w, result);
    bw_u8(w, 0); /* DiagnosticInfo mask */
    bw_i32(w, 0); /* stringTable empty */
    bw_nodeid_num(w, 0, 0);
    bw_u8(w, 0); /* AdditionalHeader ExtensionObject encoding 0 */
}

static inline void bw_ext_object(bw_t *w, uint32_t type_id, const uint8_t *body,
                                 size_t body_len) {
    bw_typeid(w, type_id);
    bw_u8(w, 1); /* binary */
    bw_bytes_len(w, body, body_len);
}

static inline void bw_open_secure_channel_resp_body(
    bw_t *w, uint32_t channel_id, uint32_t token_id, uint32_t lifetime_ms) {
    uint32_t dummy_handle = 0;
    bw_response_header(w, dummy_handle, 0);
    bw_u32(w, 0); /* serverProtocolVersion */
    bw_u32(w, channel_id);
    bw_u32(w, token_id);
    bw_i64(w, 0); /* createdAt */
    bw_u32(w, lifetime_ms);
    bw_null_bytes(w); /* serverNonce */
}

static inline void bw_create_session_resp_body_policy(bw_t *w, const char *policy_id) {
    bw_response_header(w, 0, 0);
    bw_nodeid_num(w, 1, 10); /* sessionId */
    bw_nodeid_num(w, 1, 11); /* authenticationToken */
    bw_f64(w, 60000.0);
    bw_null_bytes(w); /* serverNonce */
    bw_null_bytes(w); /* serverCertificate */
    bw_i32(w, 1);     /* serverEndpoints count */
    bw_str(w, "opc.tcp://test:4840");
    bw_str(w, "urn:edgec:test-server"); /* ApplicationDescription.applicationUri */
    bw_str(w, "urn:edgec:test-server"); /* productUri */
    bw_lt_text(w, "TestServer");
    bw_u32(w, 0); /* applicationType */
    bw_null_str(w);
    bw_null_str(w);
    bw_i32(w, 0); /* discoveryUrls empty */
    bw_null_bytes(w); /* serverCertificate */
    bw_u32(w, 1);     /* securityMode = None */
    bw_str(w, "http://opcfoundation.org/UA/SecurityPolicy#None");
    bw_i32(w, 1); /* userIdentityTokens count */
    bw_str(w, policy_id);
    bw_u32(w, 0); /* Anonymous */
    bw_null_str(w); /* issuedTokenType */
    bw_null_str(w); /* issuerEndpointUrl */
    bw_null_str(w); /* securityPolicyUri */
    bw_str(w, "http://opcfoundation.org/UA-Profile/Transport/uatcp-uasc-uabinary");
    bw_u8(w, 0);  /* securityLevel */
    bw_i32(w, 0); /* serverSoftwareCertificates empty */
    bw_null_str(w);   /* serverSignature.algorithm */
    bw_null_bytes(w); /* serverSignature.signature */
    bw_u32(w, 0);     /* maxRequestMessageSize */
}

static inline void bw_create_session_resp_body(bw_t *w) {
    bw_create_session_resp_body_policy(w, "anonymous");
}

static inline void bw_activate_session_resp_body(bw_t *w) {
    bw_response_header(w, 0, 0);
    bw_null_bytes(w); /* serverNonce */
    bw_i32(w, 0);     /* results empty */
    bw_i32(w, 0);     /* diagnosticInfos empty */
}

static inline void bw_data_value_double(bw_t *w, double value, bool with_status,
                                        uint32_t status) {
    uint8_t mask = 0x01u | (with_status ? 0x02u : 0u);
    bw_u8(w, mask);
    bw_variant_double(w, value);
    if (with_status) bw_u32(w, status);
}

/* ------------------------------------------------------------------------- */
/* Byte reader (test-side parser)                                            */
/* ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *p;
    size_t len;
    size_t pos;
    bool err;
} br_t;

static inline void br_init(br_t *r, const uint8_t *p, size_t len) {
    r->p = p;
    r->len = len;
    r->pos = 0;
    r->err = false;
}

static inline bool br_need(br_t *r, size_t n) {
    if (r->err || n > r->len - r->pos) {
        r->err = true;
        return false;
    }
    return true;
}

static inline uint8_t br_u8(br_t *r) {
    if (!br_need(r, 1)) return 0;
    return r->p[r->pos++];
}

static inline uint16_t br_u16(br_t *r) {
    if (!br_need(r, 2)) return 0;
    uint16_t v = (uint16_t)r->p[r->pos] | (uint16_t)((uint16_t)r->p[r->pos + 1] << 8);
    r->pos += 2;
    return v;
}

static inline uint32_t br_u32(br_t *r) {
    if (!br_need(r, 4)) return 0;
    uint32_t v = (uint32_t)r->p[r->pos] | ((uint32_t)r->p[r->pos + 1] << 8) |
                 ((uint32_t)r->p[r->pos + 2] << 16) |
                 ((uint32_t)r->p[r->pos + 3] << 24);
    r->pos += 4;
    return v;
}

static inline uint64_t br_u64(br_t *r) {
    if (!br_need(r, 8)) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)r->p[r->pos + (size_t)i] << (8 * i);
    r->pos += 8;
    return v;
}

static inline void br_skip(br_t *r, size_t n) {
    if (!br_need(r, n)) return;
    r->pos += n;
}

static inline void br_skip_string(br_t *r) {
    int32_t n = (int32_t)br_u32(r);
    if (r->err) return;
    if (n < -1) {
        r->err = true;
        return;
    }
    if (n > 0) br_skip(r, (size_t)n);
}

static inline void br_read_string(br_t *r, const char **out, size_t *out_len,
                                  bool *is_null) {
    int32_t n = (int32_t)br_u32(r);
    *out = NULL;
    *out_len = 0;
    *is_null = false;
    if (r->err) return;
    if (n == -1) {
        *is_null = true;
        return;
    }
    if (n < -1 || !br_need(r, n > 0 ? (size_t)n : 0)) {
        r->err = true;
        return;
    }
    *out = (const char *)(const void *)(r->p + r->pos);
    *out_len = (size_t)n;
    r->pos += (size_t)n;
}

typedef struct {
    uint8_t kind; /* 0 numeric, 1 string, 2 guid, 3 bytestring */
    uint16_t ns;
    uint32_t num;
    char str[128];
    size_t str_len;
    uint8_t guid[16];
    size_t bytes_len;
} test_nodeid_t;

static inline void br_nodeid(br_t *r, test_nodeid_t *out) {
    memset(out, 0, sizeof(*out));
    uint8_t enc = br_u8(r);
    uint8_t base = (uint8_t)(enc & 0x3Fu);
    switch (base) {
        case 0:
            out->kind = 0;
            out->ns = 0;
            out->num = br_u8(r);
            break;
        case 1:
            out->kind = 0;
            out->ns = br_u8(r);
            out->num = br_u16(r);
            break;
        case 2:
            out->kind = 0;
            out->ns = br_u16(r);
            out->num = br_u32(r);
            break;
        case 3: {
            out->kind = 1;
            out->ns = br_u16(r);
            const char *s;
            size_t len;
            bool is_null;
            br_read_string(r, &s, &len, &is_null);
            if (!r->err && !is_null) {
                out->str_len = len < sizeof(out->str) - 1 ? len : sizeof(out->str) - 1;
                if (out->str_len > 0) memcpy(out->str, s, out->str_len);
                out->str[out->str_len] = '\0';
            }
            break;
        }
        case 4:
            out->kind = 2;
            out->ns = br_u16(r);
            if (br_need(r, 16)) {
                memcpy(out->guid, r->p + r->pos, 16);
                r->pos += 16;
            }
            break;
        case 5: {
            out->kind = 3;
            out->ns = br_u16(r);
            int32_t n = (int32_t)br_u32(r);
            if (r->err) return;
            if (n < -1) {
                r->err = true;
                return;
            }
            if (n > 0) {
                out->bytes_len = (size_t)n;
                br_skip(r, (size_t)n);
            }
            break;
        }
        default:
            r->err = true;
            break;
    }
}

static inline void br_skip_nodeid(br_t *r) {
    test_nodeid_t nid;
    br_nodeid(r, &nid);
}

static inline bool br_read_typeid(br_t *r, uint32_t *id) {
    test_nodeid_t nid;
    br_nodeid(r, &nid);
    if (r->err || nid.kind != 0 || nid.ns != 0) return false;
    *id = nid.num;
    return true;
}

static inline void br_skip_ext_object(br_t *r) {
    br_skip_nodeid(r);
    uint8_t enc = br_u8(r);
    if (r->err) return;
    if (enc == 1 || enc == 2) {
        br_skip_string(r);
    } else if (enc != 0) {
        r->err = true;
    }
}

static inline void br_skip_request_header(br_t *r) {
    br_skip_nodeid(r); /* authenticationToken */
    br_skip(r, 8);     /* timestamp */
    (void)br_u32(r);   /* requestHandle */
    (void)br_u32(r);   /* returnDiagnostics */
    br_skip_string(r); /* auditEntryId */
    (void)br_u32(r);   /* timeoutHint */
    br_skip_ext_object(r);
}

/* ------------------------------------------------------------------------- */
/* Frame parsing / fake server                                               */
/* ------------------------------------------------------------------------- */
typedef struct {
    char type[3];
    char chunk;
    uint32_t size;
    uint32_t channel;
    uint32_t token;
    uint32_t seq;
    uint32_t reqid;
    const uint8_t *body;
    size_t body_len;
} test_frame_t;

static inline bool test_parse_client_frame(const uint8_t *buf, size_t n,
                                           test_frame_t *f) {
    memset(f, 0, sizeof(*f));
    if (n < 8) return false;
    f->type[0] = (char)buf[0];
    f->type[1] = (char)buf[1];
    f->type[2] = (char)buf[2];
    f->chunk = (char)buf[3];
    f->size = (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
              ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
    if (f->size < 8 || f->size > n) return false;
    if ((f->type[0] == 'O' && f->type[1] == 'P' && f->type[2] == 'N')) {
        br_t r;
        br_init(&r, buf + 8, f->size - 8);
        f->channel = br_u32(&r);
        br_skip_string(&r); /* SecurityPolicyUri */
        br_skip_string(&r); /* SenderCertificate */
        br_skip_string(&r); /* ReceiverCertificateThumbprint */
        f->seq = br_u32(&r);
        f->reqid = br_u32(&r);
        if (r.err) return false;
        f->body = buf + 8 + r.pos;
        f->body_len = f->size - 8 - r.pos;
        return true;
    }
    if ((f->type[0] == 'M' && f->type[1] == 'S' && f->type[2] == 'G') ||
        (f->type[0] == 'C' && f->type[1] == 'L' && f->type[2] == 'O')) {
        if (f->size < 24) return false;
        f->channel = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8) |
                     ((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
        f->token = (uint32_t)buf[12] | ((uint32_t)buf[13] << 8) |
                   ((uint32_t)buf[14] << 16) | ((uint32_t)buf[15] << 24);
        f->seq = (uint32_t)buf[16] | ((uint32_t)buf[17] << 8) |
                 ((uint32_t)buf[18] << 16) | ((uint32_t)buf[19] << 24);
        f->reqid = (uint32_t)buf[20] | ((uint32_t)buf[21] << 8) |
                   ((uint32_t)buf[22] << 16) | ((uint32_t)buf[23] << 24);
        f->body = buf + 24;
        f->body_len = f->size - 24;
        return true;
    }
    f->body = buf + 8;
    f->body_len = f->size - 8;
    return true;
}

static inline size_t test_srv_read_frame(int fd, uint8_t *out, size_t cap,
                                         int timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0) return 0;
    size_t have = 0;
    while (have < 8) {
        ssize_t n = recv(fd, out + have, 8 - have, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        have += (size_t)n;
    }
    uint32_t size = (uint32_t)out[4] | ((uint32_t)out[5] << 8) |
                    ((uint32_t)out[6] << 16) | ((uint32_t)out[7] << 24);
    if (size < 8 || size > cap) return 0;
    while (have < size) {
        ssize_t n = recv(fd, out + have, size - have, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        have += (size_t)n;
    }
    return have;
}

static inline void test_srv_write_all(int fd, const uint8_t *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, 0);
        if (n < 0 && errno == EINTR) continue;
        assert_true(n > 0);
        off += (size_t)n;
    }
}

static inline void test_srv_send_opn_frame(int fd, uint32_t channel, uint32_t seq,
                                           uint32_t reqid, const char *policy_uri,
                                           const uint8_t *body, size_t body_len) {
    bw_t f;
    bw_init(&f);
    uint32_t total = (uint32_t)(8 + 4 + 4 + strlen(policy_uri) + 4 + 4 + 8 +
                                body_len);
    bw_raw(&f, "OPNF", 4);
    bw_u32(&f, total);
    bw_u32(&f, channel);
    bw_str(&f, policy_uri);
    bw_null_bytes(&f); /* sender certificate */
    bw_null_bytes(&f); /* receiver thumbprint */
    bw_u32(&f, seq);
    bw_u32(&f, reqid);
    bw_raw(&f, body, body_len);
    test_srv_write_all(fd, f.b, f.n);
}

static inline void test_srv_send_sym_frame(int fd, const char *type, char chunk,
                                           uint32_t channel, uint32_t token,
                                           uint32_t seq, uint32_t reqid,
                                           const uint8_t *part, size_t part_len) {
    bw_t f;
    bw_init(&f);
    bw_raw(&f, type, 3);
    bw_u8(&f, (uint8_t)chunk);
    bw_u32(&f, (uint32_t)(24 + part_len));
    bw_u32(&f, channel);
    bw_u32(&f, token);
    bw_u32(&f, seq);
    bw_u32(&f, reqid);
    if (part_len > 0) bw_raw(&f, part, part_len);
    test_srv_write_all(fd, f.b, f.n);
}

static inline void test_srv_send_ack(int fd, uint32_t recv_buf, uint32_t send_buf,
                                     uint32_t max_msg, uint32_t max_chunks) {
    bw_t f;
    bw_init(&f);
    bw_raw(&f, "ACKF", 4);
    bw_u32(&f, 28);
    bw_u32(&f, 0); /* protocolVersion */
    bw_u32(&f, recv_buf);
    bw_u32(&f, send_buf);
    bw_u32(&f, max_msg);
    bw_u32(&f, max_chunks);
    test_srv_write_all(fd, f.b, f.n);
}

/* ------------------------------------------------------------------------- */
/* Test context and callbacks                                                */
/* ------------------------------------------------------------------------- */
typedef struct {
    opcua_notification_kind_t kind;
    uint32_t subscription_id;
    uint32_t sequence_number;
    uint32_t client_handle;
    uint32_t status_code;
    bool has_double;
    double double_value;
    uint32_t other_type_id;
} note_cap_t;

typedef struct {
    opcua_client_t *client;
    void *raw_storage;
    int cfd;
    int sfd;
    uint32_t server_seq;
    uint32_t last_reqid;
    uint32_t channel;
    uint32_t token;
    opcua_client_config_t cfg;

    uint8_t frame_buf[8192];
    test_frame_t frame;

    opcua_client_state_t last_state;
    opcua_client_state_t states[64];
    size_t state_count;
    int error_count;
    opcua_client_status_t last_err;
    uint32_t last_err_server;
    char last_err_detail[160];
    int response_count;
    opcua_client_op_t last_op;
    opcua_client_result_t last_result;
    size_t notif_count_at_response;
    note_cap_t notes[16];
    size_t note_count;
} test_ctx_t;

static inline void test_cb_state(void *ctx, opcua_client_state_t state) {
    test_ctx_t *t = (test_ctx_t *)ctx;
    t->last_state = state;
    if (t->state_count < 64u) t->states[t->state_count++] = state;
}

static inline void test_cb_error(void *ctx, opcua_client_status_t status,
                                 uint32_t server_status, const char *detail,
                                 size_t detail_len) {
    test_ctx_t *t = (test_ctx_t *)ctx;
    t->error_count++;
    t->last_err = status;
    t->last_err_server = server_status;
    size_t n = detail_len;
    if (n > sizeof(t->last_err_detail) - 1u) n = sizeof(t->last_err_detail) - 1u;
    if (detail != NULL && n > 0) memcpy(t->last_err_detail, detail, n);
    t->last_err_detail[n] = '\0';
}

static inline void test_cb_response(void *ctx, const opcua_client_result_t *result) {
    test_ctx_t *t = (test_ctx_t *)ctx;
    t->response_count++;
    t->last_op = result->op;
    t->last_result = *result;
    t->notif_count_at_response = t->note_count;
}

static inline void test_cb_notification(void *ctx,
                                        const opcua_notification_t *n) {
    test_ctx_t *t = (test_ctx_t *)ctx;
    if (t->note_count < 16u) {
        note_cap_t *c = &t->notes[t->note_count];
        memset(c, 0, sizeof(*c));
        c->kind = n->kind;
        c->subscription_id = n->subscription_id;
        c->sequence_number = n->sequence_number;
        c->client_handle = n->client_handle;
        c->status_code = n->status_code;
        if (n->kind == OPCUA_NOTIFICATION_DATA_CHANGE && n->value.has_value) {
            double d = 0.0;
            if (opcua_variant_get_double(&n->value.value, 0, &d) == 0) {
                c->has_double = true;
                c->double_value = d;
            }
        }
        if (n->kind == OPCUA_NOTIFICATION_OTHER && n->type_id.kind == 0 &&
            n->type_id.ns == 0) {
            c->other_type_id = n->type_id.id.numeric;
        }
    }
    t->note_count++;
}

static inline void test_ctx_setup(test_ctx_t *t,
                                  const opcua_client_config_t *override_cfg) {
    memset(t, 0, sizeof(*t));
    opcua_client_config_defaults(&t->cfg);
    t->cfg.endpoint_url = "opc.tcp://test:4840";
    if (override_cfg != NULL) {
        t->cfg = *override_cfg;
        if (t->cfg.endpoint_url == NULL) t->cfg.endpoint_url = "opc.tcp://test:4840";
    }
    t->cfg.on_state = test_cb_state;
    t->cfg.on_error = test_cb_error;
    t->cfg.on_response = test_cb_response;
    t->cfg.on_notification = test_cb_notification;
    t->cfg.callback_ctx = t;
    size_t sz = opcua_client_storage_size();
    t->raw_storage = malloc(sz + 16u);
    assert_non_null(t->raw_storage);
    uintptr_t p = ((uintptr_t)t->raw_storage + 15u) & ~(uintptr_t)15u;
    t->client = opcua_client_create_in((void *)p, sz, &t->cfg);
    assert_non_null(t->client);
    int fds[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    t->cfd = fds[0];
    t->sfd = fds[1];
    assert_int_equal(opcua_client_attach_fd(t->client, t->cfd), 0);
    t->server_seq = 1;
    t->channel = 1;
    t->token = 1;
}

static inline void test_ctx_teardown(test_ctx_t *t) {
    if (t->sfd >= 0) close(t->sfd);
    if (t->cfd >= 0 && !t->cfg.owns_fd) close(t->cfd);
    free(t->raw_storage);
    memset(t, 0, sizeof(*t));
    t->sfd = -1;
    t->cfd = -1;
}

static inline bool test_server_read(test_ctx_t *t, int timeout_ms) {
    size_t n = test_srv_read_frame(t->sfd, t->frame_buf, sizeof(t->frame_buf),
                                   timeout_ms);
    if (n == 0) {
        memset(&t->frame, 0, sizeof(t->frame));
        return false;
    }
    if (!test_parse_client_frame(t->frame_buf, n, &t->frame)) return false;
    if ((t->frame.type[0] == 'M' && t->frame.type[1] == 'S' &&
         t->frame.type[2] == 'G') ||
        (t->frame.type[0] == 'O' && t->frame.type[1] == 'P' &&
         t->frame.type[2] == 'N') ||
        (t->frame.type[0] == 'C' && t->frame.type[1] == 'L' &&
         t->frame.type[2] == 'O')) {
        t->last_reqid = t->frame.reqid;
    }
    return true;
}

static inline void test_send_opn_response(test_ctx_t *t, uint32_t channel,
                                          uint32_t token, uint32_t lifetime_ms) {
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 449);
    bw_open_secure_channel_resp_body(&body, channel, token, lifetime_ms);
    test_srv_send_opn_frame(t->sfd, channel, t->server_seq++, t->last_reqid,
                            "http://opcfoundation.org/UA/SecurityPolicy#None",
                            body.b, body.n);
}

static inline void test_send_msg_body(test_ctx_t *t, const uint8_t *body, size_t len) {
    test_srv_send_sym_frame(t->sfd, "MSG", 'F', t->channel, t->token,
                            t->server_seq++, t->last_reqid, body, len);
}

static inline void test_send_msg_parts(test_ctx_t *t, const uint8_t *body, size_t len,
                                       const size_t *cuts, size_t cut_count) {
    size_t start = 0;
    for (size_t i = 0; i <= cut_count; i++) {
        size_t end = i < cut_count ? cuts[i] : len;
        bool final = i == cut_count;
        test_srv_send_sym_frame(t->sfd, "MSG", final ? 'F' : 'C', t->channel,
                                t->token, t->server_seq++, t->last_reqid,
                                body + start, end - start);
        start = end;
    }
}

static inline void test_send_create_session_response(test_ctx_t *t) {
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 464);
    bw_create_session_resp_body(&body);
    test_send_msg_body(t, body.b, body.n);
}

static inline void test_send_activate_response(test_ctx_t *t) {
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 470);
    bw_activate_session_resp_body(&body);
    test_send_msg_body(t, body.b, body.n);
}

static inline void test_handshake_from_started(test_ctx_t *t, uint64_t now_ms,
                                               uint32_t lifetime_ms) {
    assert_int_equal(opcua_client_poll(t->client, now_ms), 0);
    assert_true(test_server_read(t, 500));
    assert_int_equal(memcmp(t->frame.type, "HEL", 3), 0);
    test_srv_send_ack(t->sfd, 8192, 8192, 65536, 64);
    assert_int_equal(opcua_client_poll(t->client, now_ms), 0);
    assert_true(test_server_read(t, 500));
    assert_int_equal(memcmp(t->frame.type, "OPN", 3), 0);
    assert_int_equal(t->frame.chunk, 'F');
    test_send_opn_response(t, 1, 1, lifetime_ms);
    assert_int_equal(opcua_client_poll(t->client, now_ms), 0);
    assert_true(test_server_read(t, 500));
    assert_int_equal(memcmp(t->frame.type, "MSG", 3), 0);
    assert_int_equal(t->frame.chunk, 'F');
    test_send_create_session_response(t);
    assert_int_equal(opcua_client_poll(t->client, now_ms), 0);
    assert_true(test_server_read(t, 500));
    assert_int_equal(memcmp(t->frame.type, "MSG", 3), 0);
    test_send_activate_response(t);
    assert_int_equal(opcua_client_poll(t->client, now_ms), 0);
    assert_int_equal(opcua_client_state(t->client), OPCUA_CLIENT_STATE_ACTIVE);
}

static inline void test_handshake(test_ctx_t *t, uint64_t now_ms,
                                  uint32_t lifetime_ms) {
    assert_int_equal(opcua_client_start(t->client, now_ms), 0);
    test_handshake_from_started(t, now_ms, lifetime_ms);
}

#endif /* EDGEC_OPCUA_CLIENT_TEST_H */
