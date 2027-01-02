/**
 * @file opcua_services.c
 * @brief Encoders for client request bodies and decoders for server response
 *        bodies (OPC UA Part 4 service structures, ns=0 encoding TypeIds).
 *
 * Field order follows OPC UA Part 4/6 and was cross-checked against the
 * vendored reference implementation's generated type/encoding-id tables.
 * All decoders are bounded by oua_limits_t and fail closed on malformed
 * lengths or trailing bytes (checked by the caller).
 */
#include "opcua_internal.h"

#include <limits.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Encode helpers                                                            */
/* ------------------------------------------------------------------------- */
void oua_encode_typeid_w(oua_writer_t *w, uint32_t type_id) {
    opcua_nodeid_t id;
    memset(&id, 0, sizeof(id));
    id.kind = (uint8_t)OPCUA_NODEID_NUMERIC;
    id.ns = 0;
    id.id.numeric = type_id;
    oua_encode_nodeid_w(w, &id);
}

void oua_encode_null_nodeid_w(oua_writer_t *w) {
    opcua_nodeid_t id;
    memset(&id, 0, sizeof(id));
    id.kind = (uint8_t)OPCUA_NODEID_NUMERIC;
    id.ns = 0;
    id.id.numeric = 0;
    oua_encode_nodeid_w(w, &id);
}

static opcua_string_t _null_string(void) {
    opcua_string_t s;
    s.data = NULL;
    s.len = 0;
    s.is_null = true;
    return s;
}

void oua_encode_request_header(oua_writer_t *w, const oua_request_header_t *hdr) {
    if (hdr->auth_token != NULL) {
        oua_encode_nodeid_w(w, hdr->auth_token);
    } else {
        oua_encode_null_nodeid_w(w);
    }
    oua_wr_i64(w, hdr->timestamp);
    oua_wr_u32(w, hdr->request_handle);
    oua_wr_u32(w, 0u); /* returnDiagnostics */
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true}); /* auditEntryId */
    oua_wr_u32(w, hdr->timeout_hint);
    oua_encode_empty_extension_object_w(w);
}

void oua_encode_open_secure_channel_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                        uint32_t requested_lifetime, bool renew) {
    oua_encode_request_header(w, hdr);
    oua_wr_u32(w, 0u); /* clientProtocolVersion */
    oua_wr_u32(w, renew ? 1u : 0u);
    oua_wr_u32(w, 1u); /* MessageSecurityMode NONE */
    opcua_bytes_t null_nonce = {NULL, 0, true};
    oua_wr_bytes(w, &null_nonce);
    oua_wr_u32(w, requested_lifetime);
}

void oua_encode_create_session_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                   const oua_create_session_params_t *params) {
    oua_encode_request_header(w, hdr);
    /* ApplicationDescription */
    oua_wr_string(w, &params->application_uri);
    oua_wr_string(w, &params->product_uri);
    opcua_localized_text_t app_name;
    app_name.locale = _null_string();
    app_name.text = params->application_name;
    oua_encode_lt_w(w, &app_name);
    oua_wr_u32(w, 0u); /* ApplicationType Client */
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true}); /* gatewayServerUri */
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true}); /* discoveryProfileUri */
    oua_wr_u32(w, 0u); /* discoveryUrls String[] empty */
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true}); /* serverUri */
    oua_wr_string(w, &params->endpoint_url);
    oua_wr_string(w, &params->session_name);
    oua_wr_bytes(w, &(opcua_bytes_t){NULL, 0, true}); /* clientNonce */
    oua_wr_bytes(w, &(opcua_bytes_t){NULL, 0, true}); /* clientCertificate */
    oua_wr_f64(w, params->requested_session_timeout_ms);
    oua_wr_u32(w, params->max_response_message_size);
}

void oua_encode_activate_session_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                     const opcua_string_t *policy_id) {
    oua_encode_request_header(w, hdr);
    /* clientSignature SignatureData */
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true});
    oua_wr_bytes(w, &(opcua_bytes_t){NULL, 0, true});
    oua_wr_u32(w, 0u); /* clientSoftwareCertificates empty */
    oua_wr_u32(w, 0u); /* localeIds empty */
    /* userIdentityToken ExtensionObject: AnonymousIdentityToken (321) */
    opcua_nodeid_t anon;
    memset(&anon, 0, sizeof(anon));
    anon.kind = (uint8_t)OPCUA_NODEID_NUMERIC;
    anon.ns = 0;
    anon.id.numeric = OUA_TYPEID_ANONYMOUS_IDENTITY_TOKEN;
    oua_encode_nodeid_w(w, &anon);
    oua_wr_u8(w, 1u); /* binary body */
    size_t body_len = 4u + ((policy_id != NULL && !policy_id->is_null) ? policy_id->len : 0u);
    if (body_len > (size_t)INT32_MAX) {
        if (w->st == OPCUA_CLIENT_OK) w->st = OPCUA_CLIENT_ERR_TOO_LARGE;
        return;
    }
    oua_wr_i32(w, (int32_t)body_len);
    if (policy_id != NULL) {
        oua_wr_string(w, policy_id);
    } else {
        oua_wr_string(w, &(opcua_string_t){NULL, 0, true});
    }
    /* userTokenSignature SignatureData */
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true});
    oua_wr_bytes(w, &(opcua_bytes_t){NULL, 0, true});
}

void oua_encode_browse_req(oua_writer_t *w, const oua_request_header_t *hdr,
                           const opcua_nodeid_t *node_id, uint8_t direction,
                           bool include_subtypes, uint32_t node_class_mask,
                           uint32_t result_mask) {
    oua_encode_request_header(w, hdr);
    oua_encode_null_nodeid_w(w); /* viewId */
    oua_wr_i64(w, 0); /* timestamp */
    oua_wr_u32(w, 0u); /* viewVersion */
    oua_wr_u32(w, 0u); /* requestedMaxReferencesPerNode */
    oua_wr_u32(w, 1u); /* nodesToBrowse count */
    oua_encode_nodeid_w(w, node_id);
    oua_wr_u32(w, (uint32_t)direction);
    oua_encode_null_nodeid_w(w); /* referenceTypeId */
    oua_wr_bool(w, include_subtypes);
    oua_wr_u32(w, node_class_mask);
    oua_wr_u32(w, result_mask);
}

static void _encode_read_value_id(oua_writer_t *w, const opcua_nodeid_t *node_id,
                                  uint32_t attribute_id) {
    oua_encode_nodeid_w(w, node_id);
    oua_wr_u32(w, attribute_id);
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true}); /* indexRange */
    oua_wr_u16(w, 0u); /* dataEncoding.ns */
    oua_wr_string(w, &(opcua_string_t){NULL, 0, true}); /* dataEncoding.name */
}

void oua_encode_read_req(oua_writer_t *w, const oua_request_header_t *hdr,
                         const opcua_read_request_t *nodes, size_t count,
                         opcua_timestamps_to_return_t timestamps, double max_age) {
    oua_encode_request_header(w, hdr);
    oua_wr_f64(w, max_age);
    oua_wr_u32(w, (uint32_t)timestamps);
    oua_wr_u32(w, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        _encode_read_value_id(w, nodes[i].node_id, nodes[i].attribute_id);
    }
}

void oua_encode_write_req(oua_writer_t *w, const oua_request_header_t *hdr,
                          const opcua_write_request_t *values, size_t count) {
    oua_encode_request_header(w, hdr);
    oua_wr_u32(w, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        oua_encode_nodeid_w(w, values[i].node_id);
        oua_wr_u32(w, values[i].attribute_id);
        oua_wr_string(w, &(opcua_string_t){NULL, 0, true}); /* indexRange */
        opcua_data_value_t dv;
        memset(&dv, 0, sizeof(dv));
        dv.has_value = true;
        dv.value = values[i].value;
        oua_encode_dv_w(w, &dv, 0);
    }
}

void oua_encode_create_subscription_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                        const opcua_subscription_params_t *params) {
    oua_encode_request_header(w, hdr);
    oua_wr_f64(w, params->publishing_interval_ms);
    oua_wr_u32(w, params->lifetime_count);
    oua_wr_u32(w, params->max_keepalive_count);
    oua_wr_u32(w, params->max_notifications_per_publish);
    oua_wr_bool(w, params->publishing_enabled);
    oua_wr_u8(w, params->priority);
}

void oua_encode_create_monitored_items_req(
    oua_writer_t *w, const oua_request_header_t *hdr, uint32_t subscription_id,
    const opcua_monitored_item_request_t *items, size_t count,
    opcua_timestamps_to_return_t timestamps) {
    oua_encode_request_header(w, hdr);
    oua_wr_u32(w, subscription_id);
    oua_wr_u32(w, (uint32_t)timestamps);
    oua_wr_u32(w, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        _encode_read_value_id(w, items[i].node_id, items[i].attribute_id);
        oua_wr_u32(w, (uint32_t)items[i].monitoring_mode);
        oua_wr_u32(w, items[i].client_handle);
        oua_wr_f64(w, items[i].sampling_interval_ms);
        oua_encode_empty_extension_object_w(w); /* filter */
        oua_wr_u32(w, items[i].queue_size);
        oua_wr_bool(w, items[i].discard_oldest);
    }
}

void oua_encode_publish_req(oua_writer_t *w, const oua_request_header_t *hdr,
                            const opcua_subscription_ack_t *acks, size_t ack_count) {
    oua_encode_request_header(w, hdr);
    oua_wr_u32(w, (uint32_t)ack_count);
    for (size_t i = 0; i < ack_count; i++) {
        oua_wr_u32(w, acks[i].subscription_id);
        oua_wr_u32(w, acks[i].sequence_number);
    }
}

void oua_encode_close_session_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                  bool delete_subscriptions) {
    oua_encode_request_header(w, hdr);
    oua_wr_bool(w, delete_subscriptions);
}

void oua_encode_close_secure_channel_req(oua_writer_t *w,
                                         const oua_request_header_t *hdr) {
    oua_encode_request_header(w, hdr);
}

/* ------------------------------------------------------------------------- */
/* Decode helpers                                                            */
/* ------------------------------------------------------------------------- */
static void _skip_diag_info_array(oua_reader_t *r) {
    bool is_null = false;
    size_t count = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &count);
    if (r->st != OPCUA_CLIENT_OK) return;
    (void)is_null;
    for (size_t i = 0; i < count; i++) {
        oua_skip_diag_r(r, r->limits->max_diag_depth);
        if (r->st != OPCUA_CLIENT_OK) return;
    }
}

static bool _str_equals_c(const opcua_string_t *s, const char *lit) {
    if (s == NULL || s->is_null || s->data == NULL) return false;
    size_t n = strlen(lit);
    return s->len == n && memcmp(s->data, lit, n) == 0;
}

opcua_status_t oua_decode_response_header(oua_reader_t *r,
                                          oua_response_header_t *out) {
    if (r == NULL || out == NULL) return OPCUA_CLIENT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->timestamp = oua_rd_i64(r);
    out->request_handle = oua_rd_u32(r);
    out->service_result = oua_rd_u32(r);
    oua_skip_diag_r(r, r->limits->max_diag_depth);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    bool is_null = false;
    size_t count = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &count);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < count; i++) {
        opcua_string_t s;
        oua_rd_string(r, r->limits->max_string_len, &s);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
    }
    opcua_extension_object_t eo;
    oua_decode_ext_r(r, &eo);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_decode_opn_response_body(oua_reader_t *r, oua_opn_response_t *out) {
    if (r == NULL || out == NULL) return OPCUA_CLIENT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->server_protocol_version = oua_rd_u32(r);
    out->channel_id = oua_rd_u32(r);
    out->token_id = oua_rd_u32(r);
    out->created_at = oua_rd_i64(r);
    out->revised_lifetime = oua_rd_u32(r);
    oua_rd_bytes(r, r->limits->max_bytestring_len, &out->server_nonce);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    if (out->revised_lifetime == 0u) return OPCUA_CLIENT_ERR_PROTOCOL;
    return OPCUA_CLIENT_OK;
}

static void _decode_application_description(oua_reader_t *r) {
    opcua_string_t s;
    oua_rd_string(r, r->limits->max_string_len, &s);
    oua_rd_string(r, r->limits->max_string_len, &s);
    opcua_localized_text_t lt;
    oua_decode_lt_r(r, &lt);
    (void)oua_rd_u32(r); /* applicationType */
    oua_rd_string(r, r->limits->max_string_len, &s);
    oua_rd_string(r, r->limits->max_string_len, &s);
    bool is_null = false;
    size_t count = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &count);
    if (r->st != OPCUA_CLIENT_OK) return;
    for (size_t i = 0; i < count; i++) {
        oua_rd_string(r, r->limits->max_string_len, &s);
        if (r->st != OPCUA_CLIENT_OK) return;
    }
}

static void _decode_endpoint_description(oua_reader_t *r,
                                         oua_create_session_result_t *out) {
    opcua_string_t endpoint_url;
    oua_rd_string(r, r->limits->max_string_len, &endpoint_url);
    _decode_application_description(r);
    if (r->st != OPCUA_CLIENT_OK) return;
    opcua_bytes_t cert;
    oua_rd_bytes(r, r->limits->max_bytestring_len, &cert);
    uint32_t security_mode = oua_rd_u32(r);
    opcua_string_t security_policy;
    oua_rd_string(r, r->limits->max_string_len, &security_policy);
    if (r->st != OPCUA_CLIENT_OK) return;
    bool endpoint_none = security_mode == 1u &&
                         _str_equals_c(&security_policy, OUA_SECURITY_POLICY_NONE_URI);
    bool is_null = false;
    size_t token_count = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &token_count);
    if (r->st != OPCUA_CLIENT_OK) return;
    for (size_t i = 0; i < token_count; i++) {
        opcua_string_t policy_id;
        oua_rd_string(r, r->limits->max_string_len, &policy_id);
        uint32_t token_type = oua_rd_u32(r);
        opcua_string_t tmp;
        oua_rd_string(r, r->limits->max_string_len, &tmp); /* issuedTokenType */
        oua_rd_string(r, r->limits->max_string_len, &tmp); /* issuerEndpointUrl */
        oua_rd_string(r, r->limits->max_string_len, &tmp); /* securityPolicyUri */
        if (r->st != OPCUA_CLIENT_OK) return;
        if (endpoint_none && token_type == 0u && !out->has_policy_id &&
            !policy_id.is_null && policy_id.data != NULL &&
            policy_id.len <= sizeof(out->policy_id)) {
            if (policy_id.len > 0u) {
                memcpy(out->policy_id, policy_id.data, policy_id.len);
            }
            out->policy_id_len = policy_id.len;
            out->has_policy_id = true;
        }
    }
    opcua_string_t transport;
    oua_rd_string(r, r->limits->max_string_len, &transport);
    (void)oua_rd_u8(r); /* securityLevel */
}

opcua_status_t oua_decode_create_session_body(oua_reader_t *r,
                                              oua_create_session_result_t *out) {
    if (r == NULL || out == NULL) return OPCUA_CLIENT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    oua_decode_nodeid_r(r, &out->session_id);
    oua_decode_nodeid_r(r, &out->authentication_token);
    out->revised_session_timeout = oua_rd_f64(r);
    opcua_bytes_t tmp_bytes;
    oua_rd_bytes(r, r->limits->max_bytestring_len, &tmp_bytes); /* serverNonce */
    oua_rd_bytes(r, r->limits->max_bytestring_len, &tmp_bytes); /* serverCertificate */
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    bool is_null = false;
    size_t endpoints = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &endpoints);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < endpoints; i++) {
        _decode_endpoint_description(r, out);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
    }
    size_t certs = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &certs);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < certs; i++) {
        opcua_bytes_t b;
        oua_rd_bytes(r, r->limits->max_bytestring_len, &b);
        oua_rd_bytes(r, r->limits->max_bytestring_len, &b);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
    }
    opcua_string_t alg;
    oua_rd_string(r, r->limits->max_string_len, &alg);
    oua_rd_bytes(r, r->limits->max_bytestring_len, &tmp_bytes);
    out->max_request_message_size = oua_rd_u32(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_decode_activate_session_body(oua_reader_t *r,
                                                oua_activate_session_result_t *out) {
    if (r == NULL || out == NULL) return OPCUA_CLIENT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    oua_rd_bytes(r, r->limits->max_bytestring_len, &out->server_nonce);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    bool is_null = false;
    size_t count = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &count);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    out->results_count = count;
    for (size_t i = 0; i < count; i++) {
        uint32_t status = oua_rd_u32(r);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        if (i == 0) out->first_result = status;
    }
    _skip_diag_info_array(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

static void _decode_reference_description(oua_reader_t *r,
                                          opcua_browse_reference_t *out) {
    memset(out, 0, sizeof(*out));
    oua_decode_nodeid_r(r, &out->reference_type_id);
    out->is_forward = oua_rd_bool(r);
    oua_decode_expanded_r(r, &out->node_id);
    oua_decode_qn_r(r, &out->browse_name);
    oua_decode_lt_r(r, &out->display_name);
    out->node_class = oua_rd_u32(r);
    oua_decode_expanded_r(r, &out->type_definition);
}

opcua_status_t oua_decode_browse_body(oua_reader_t *r,
                                      opcua_browse_result_t *results,
                                      size_t results_cap, size_t *results_count,
                                      opcua_browse_reference_t *refs,
                                      size_t refs_cap, size_t *refs_total) {
    if (r == NULL || results == NULL || results_count == NULL || refs_total == NULL) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    *results_count = 0;
    *refs_total = 0;
    bool is_null = false;
    size_t count = 0;
    oua_rd_array_count(r, results_cap, &is_null, &count);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < count; i++) {
        opcua_browse_result_t *res = &results[i];
        memset(res, 0, sizeof(*res));
        res->status_code = oua_rd_u32(r);
        oua_rd_bytes(r, r->limits->max_bytestring_len, &res->continuation_point);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        bool refs_null = false;
        size_t ref_count = 0;
        size_t room = refs_cap - *refs_total;
        oua_rd_array_count(r, room, &refs_null, &ref_count);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        size_t start = *refs_total;
        for (size_t j = 0; j < ref_count; j++) {
            _decode_reference_description(r, &refs[start + j]);
            if (r->st != OPCUA_CLIENT_OK) return r->st;
        }
        *refs_total += ref_count;
        res->reference_count = ref_count;
        res->references = ref_count > 0 ? &refs[start] : NULL;
        *results_count += 1;
    }
    _skip_diag_info_array(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_decode_read_body(oua_reader_t *r, opcua_data_value_t *values,
                                    size_t cap, size_t *count) {
    if (r == NULL || values == NULL || count == NULL) return OPCUA_CLIENT_ERR_ARG;
    *count = 0;
    bool is_null = false;
    size_t n = 0;
    oua_rd_array_count(r, cap, &is_null, &n);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < n; i++) {
        oua_decode_dv_r(r, &values[i], 0);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        *count += 1;
    }
    _skip_diag_info_array(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_decode_write_body(oua_reader_t *r, uint32_t *statuses, size_t cap,
                                     size_t *count) {
    if (r == NULL || statuses == NULL || count == NULL) return OPCUA_CLIENT_ERR_ARG;
    *count = 0;
    bool is_null = false;
    size_t n = 0;
    oua_rd_array_count(r, cap, &is_null, &n);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < n; i++) {
        statuses[i] = oua_rd_u32(r);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        *count += 1;
    }
    _skip_diag_info_array(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_decode_create_subscription_body(
    oua_reader_t *r, opcua_subscription_result_t *out) {
    if (r == NULL || out == NULL) return OPCUA_CLIENT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->subscription_id = oua_rd_u32(r);
    out->revised_publishing_interval = oua_rd_f64(r);
    out->revised_lifetime_count = oua_rd_u32(r);
    out->revised_max_keep_alive_count = oua_rd_u32(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_decode_monitored_items_body(
    oua_reader_t *r, opcua_monitored_item_result_t *results, size_t cap,
    size_t *count) {
    if (r == NULL || results == NULL || count == NULL) return OPCUA_CLIENT_ERR_ARG;
    *count = 0;
    bool is_null = false;
    size_t n = 0;
    oua_rd_array_count(r, cap, &is_null, &n);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < n; i++) {
        opcua_monitored_item_result_t *res = &results[i];
        memset(res, 0, sizeof(*res));
        res->status_code = oua_rd_u32(r);
        res->monitored_item_id = oua_rd_u32(r);
        res->revised_sampling_interval = oua_rd_f64(r);
        res->revised_queue_size = oua_rd_u32(r);
        oua_decode_ext_r(r, &res->filter_result);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        *count += 1;
    }
    _skip_diag_info_array(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

static opcua_status_t _decode_data_change_body(oua_reader_t *r, uint32_t subscription_id,
                                               uint32_t seq,
                                               opcua_notification_t *notifications,
                                               size_t notif_cap, size_t *notif_count) {
    bool is_null = false;
    size_t items = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &items);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < items; i++) {
        if (*notif_count >= notif_cap) return OPCUA_CLIENT_ERR_TOO_LARGE;
        uint32_t client_handle = oua_rd_u32(r);
        opcua_data_value_t dv;
        oua_decode_dv_r(r, &dv, 0);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        opcua_notification_t *n = &notifications[*notif_count];
        memset(n, 0, sizeof(*n));
        n->subscription_id = subscription_id;
        n->sequence_number = seq;
        n->kind = OPCUA_NOTIFICATION_DATA_CHANGE;
        n->client_handle = client_handle;
        n->value = dv;
        *notif_count += 1;
    }
    _skip_diag_info_array(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}

static opcua_status_t _decode_status_change_body(oua_reader_t *r,
                                                 uint32_t subscription_id,
                                                 uint32_t seq,
                                                 opcua_notification_t *notifications,
                                                 size_t notif_cap,
                                                 size_t *notif_count) {
    uint32_t status = oua_rd_u32(r);
    oua_skip_diag_r(r, r->limits->max_diag_depth);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    if (*notif_count >= notif_cap) return OPCUA_CLIENT_ERR_TOO_LARGE;
    opcua_notification_t *n = &notifications[*notif_count];
    memset(n, 0, sizeof(*n));
    n->subscription_id = subscription_id;
    n->sequence_number = seq;
    n->kind = OPCUA_NOTIFICATION_STATUS_CHANGE;
    n->status_code = status;
    *notif_count += 1;
    return OPCUA_CLIENT_OK;
}

opcua_status_t oua_decode_publish_body(oua_reader_t *r, opcua_publish_result_t *out,
                                       opcua_notification_t *notifications,
                                       size_t notif_cap, size_t *notif_count,
                                       uint32_t *available, size_t avail_cap,
                                       size_t *avail_count, uint32_t *results,
                                       size_t results_cap, size_t *results_count) {
    if (r == NULL || out == NULL || notifications == NULL || notif_count == NULL ||
        available == NULL || avail_count == NULL || results == NULL ||
        results_count == NULL) {
        return OPCUA_CLIENT_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));
    *notif_count = 0;
    *avail_count = 0;
    *results_count = 0;
    uint32_t subscription_id = oua_rd_u32(r);
    out->subscription_id = subscription_id;
    bool is_null = false;
    size_t n = 0;
    oua_rd_array_count(r, avail_cap, &is_null, &n);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < n; i++) {
        available[i] = oua_rd_u32(r);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        *avail_count += 1;
    }
    out->available_sequence_numbers = available;
    out->available_sequence_number_count = *avail_count;
    out->more_notifications = oua_rd_bool(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    /* NotificationMessage */
    uint32_t seq = oua_rd_u32(r);
    int64_t publish_time = oua_rd_i64(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    size_t eo_count = 0;
    oua_rd_array_count(r, r->limits->max_array_items, &is_null, &eo_count);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < eo_count; i++) {
        opcua_extension_object_t eo;
        oua_decode_ext_r(r, &eo);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        bool known = eo.type_id.kind == (uint8_t)OPCUA_NODEID_NUMERIC &&
                     eo.type_id.ns == 0 &&
                     (eo.type_id.id.numeric == OUA_TYPEID_DATA_CHANGE_NOTIFICATION ||
                      eo.type_id.id.numeric == OUA_TYPEID_STATUS_CHANGE_NOTIFICATION ||
                      eo.type_id.id.numeric ==
                          OUA_TYPEID_STATUS_CHANGE_NOTIFICATION_LEGACY);
        if (!known) {
            if (*notif_count >= notif_cap) return OPCUA_CLIENT_ERR_TOO_LARGE;
            opcua_notification_t *note = &notifications[*notif_count];
            memset(note, 0, sizeof(*note));
            note->subscription_id = subscription_id;
            note->sequence_number = seq;
            note->kind = OPCUA_NOTIFICATION_OTHER;
            note->type_id = eo.type_id;
            note->body = eo.body;
            *notif_count += 1;
            continue;
        }
        if (eo.encoding != 1u || eo.body.is_null || eo.body.data == NULL) {
            return OPCUA_CLIENT_ERR_PROTOCOL;
        }
        oua_reader_t sub;
        oua_rd_init(&sub, eo.body.data, eo.body.len, r->limits);
        opcua_status_t st;
        if (eo.type_id.id.numeric == OUA_TYPEID_DATA_CHANGE_NOTIFICATION) {
            st = _decode_data_change_body(&sub, subscription_id, seq, notifications,
                                          notif_cap, notif_count);
        } else {
            st = _decode_status_change_body(&sub, subscription_id, seq, notifications,
                                            notif_cap, notif_count);
        }
        if (st != OPCUA_CLIENT_OK) return st;
        if (sub.pos != sub.len) return OPCUA_CLIENT_ERR_PROTOCOL;
    }
    out->sequence_number = seq;
    out->publish_time = publish_time;
    out->notification_count = eo_count;
    oua_rd_array_count(r, results_cap, &is_null, &n);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    for (size_t i = 0; i < n; i++) {
        results[i] = oua_rd_u32(r);
        if (r->st != OPCUA_CLIENT_OK) return r->st;
        *results_count += 1;
    }
    out->results = results;
    out->result_count = *results_count;
    _skip_diag_info_array(r);
    if (r->st != OPCUA_CLIENT_OK) return r->st;
    return OPCUA_CLIENT_OK;
}
