/**
 * @file opcua_internal.h
 * @brief Internal codec/service/client helpers for opcua_client.
 *
 * Not a public header. Kept free of heap and platform I/O.
 */
#ifndef EDGE_OPCUA_CLIENT_INTERNAL_H
#define EDGE_OPCUA_CLIENT_INTERNAL_H

#include "opcua_client.h"

typedef opcua_client_status_t opcua_status_t;

#ifdef __cplusplus
extern "C" {
#endif

#define OUA_SECURITY_POLICY_NONE_URI "http://opcfoundation.org/UA/SecurityPolicy#None"
#define OUA_SECURITY_POLICY_NONE_LEN 47u

/* Service binary encoding TypeIds (ns=0). */
#define OUA_TYPEID_SERVICE_FAULT 397u
#define OUA_TYPEID_OPEN_SECURE_CHANNEL_REQUEST 446u
#define OUA_TYPEID_OPEN_SECURE_CHANNEL_RESPONSE 449u
#define OUA_TYPEID_CLOSE_SECURE_CHANNEL_REQUEST 452u
#define OUA_TYPEID_CREATE_SESSION_REQUEST 461u
#define OUA_TYPEID_CREATE_SESSION_RESPONSE 464u
#define OUA_TYPEID_ACTIVATE_SESSION_REQUEST 467u
#define OUA_TYPEID_ACTIVATE_SESSION_RESPONSE 470u
#define OUA_TYPEID_CLOSE_SESSION_REQUEST 473u
#define OUA_TYPEID_CLOSE_SESSION_RESPONSE 476u
#define OUA_TYPEID_BROWSE_REQUEST 527u
#define OUA_TYPEID_BROWSE_RESPONSE 530u
#define OUA_TYPEID_READ_REQUEST 631u
#define OUA_TYPEID_READ_RESPONSE 634u
#define OUA_TYPEID_WRITE_REQUEST 673u
#define OUA_TYPEID_WRITE_RESPONSE 676u
#define OUA_TYPEID_CREATE_MONITORED_ITEMS_REQUEST 751u
#define OUA_TYPEID_CREATE_MONITORED_ITEMS_RESPONSE 754u
#define OUA_TYPEID_CREATE_SUBSCRIPTION_REQUEST 787u
#define OUA_TYPEID_CREATE_SUBSCRIPTION_RESPONSE 790u
#define OUA_TYPEID_DATA_CHANGE_NOTIFICATION 811u
#define OUA_TYPEID_STATUS_CHANGE_NOTIFICATION 820u
#define OUA_TYPEID_STATUS_CHANGE_NOTIFICATION_LEGACY 818u
#define OUA_TYPEID_PUBLISH_REQUEST 826u
#define OUA_TYPEID_PUBLISH_RESPONSE 829u
#define OUA_TYPEID_ANONYMOUS_IDENTITY_TOKEN 321u

typedef struct {
    uint32_t send_buffer_size;
    uint32_t recv_buffer_size;
    uint32_t max_message_size;
    uint32_t max_chunk_count;
    uint32_t max_string_len;
    uint32_t max_bytestring_len;
    uint32_t max_array_items;
    uint32_t max_results;
    uint32_t max_references;
    uint32_t max_notifications;
    int max_nesting;
    int max_diag_depth;
} oua_limits_t;

void oua_limits_defaults(oua_limits_t *limits);

/* ---------------------------- reader / writer ---------------------------- */
typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
    opcua_status_t st;
    const oua_limits_t *limits;
} oua_reader_t;

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    opcua_status_t st;
    const oua_limits_t *limits;
} oua_writer_t;

void oua_rd_init(oua_reader_t *r, const uint8_t *buf, size_t len,
                 const oua_limits_t *limits);
void oua_wr_init(oua_writer_t *w, uint8_t *buf, size_t cap,
                 const oua_limits_t *limits);

uint8_t oua_rd_u8(oua_reader_t *r);
uint16_t oua_rd_u16(oua_reader_t *r);
uint32_t oua_rd_u32(oua_reader_t *r);
uint64_t oua_rd_u64(oua_reader_t *r);
int8_t oua_rd_i8(oua_reader_t *r);
int16_t oua_rd_i16(oua_reader_t *r);
int32_t oua_rd_i32(oua_reader_t *r);
int64_t oua_rd_i64(oua_reader_t *r);
float oua_rd_f32(oua_reader_t *r);
double oua_rd_f64(oua_reader_t *r);
bool oua_rd_bool(oua_reader_t *r);
void oua_rd_fixed(oua_reader_t *r, uint8_t *out, size_t n);
void oua_rd_string(oua_reader_t *r, size_t max_len, opcua_string_t *out);
void oua_rd_bytes(oua_reader_t *r, size_t max_len, opcua_bytes_t *out);
void oua_rd_array_count(oua_reader_t *r, size_t max_items, bool *is_null,
                        size_t *count);

void oua_wr_u8(oua_writer_t *w, uint8_t v);
void oua_wr_u16(oua_writer_t *w, uint16_t v);
void oua_wr_u32(oua_writer_t *w, uint32_t v);
void oua_wr_u64(oua_writer_t *w, uint64_t v);
void oua_wr_i8(oua_writer_t *w, int8_t v);
void oua_wr_i16(oua_writer_t *w, int16_t v);
void oua_wr_i32(oua_writer_t *w, int32_t v);
void oua_wr_i64(oua_writer_t *w, int64_t v);
void oua_wr_f32(oua_writer_t *w, float v);
void oua_wr_f64(oua_writer_t *w, double v);
void oua_wr_bool(oua_writer_t *w, bool v);
void oua_wr_fixed(oua_writer_t *w, const uint8_t *data, size_t n);
void oua_wr_string(oua_writer_t *w, const opcua_string_t *s);
void oua_wr_bytes(oua_writer_t *w, const opcua_bytes_t *b);
void oua_wr_cstring(oua_writer_t *w, const char *s);
void oua_wr_array_count(oua_writer_t *w, size_t count);

/* Codec internals. */
void oua_encode_nodeid_w(oua_writer_t *w, const opcua_nodeid_t *node_id);
void oua_decode_nodeid_r(oua_reader_t *r, opcua_nodeid_t *out);
void oua_encode_expanded_w(oua_writer_t *w, const opcua_expanded_nodeid_t *node_id);
void oua_decode_expanded_r(oua_reader_t *r, opcua_expanded_nodeid_t *out);
void oua_encode_qn_w(oua_writer_t *w, const opcua_qualified_name_t *qn);
void oua_decode_qn_r(oua_reader_t *r, opcua_qualified_name_t *out);
void oua_encode_lt_w(oua_writer_t *w, const opcua_localized_text_t *lt);
void oua_decode_lt_r(oua_reader_t *r, opcua_localized_text_t *out);
void oua_encode_ext_w(oua_writer_t *w, const opcua_extension_object_t *eo);
void oua_decode_ext_r(oua_reader_t *r, opcua_extension_object_t *out);
void oua_encode_variant_w(oua_writer_t *w, const opcua_variant_t *variant, int depth);
void oua_decode_variant_r(oua_reader_t *r, opcua_variant_t *out, int depth);
void oua_encode_dv_w(oua_writer_t *w, const opcua_data_value_t *value, int depth);
void oua_decode_dv_r(oua_reader_t *r, opcua_data_value_t *out, int depth);
void oua_skip_diag_r(oua_reader_t *r, int depth);
void oua_encode_typeid_w(oua_writer_t *w, uint32_t type_id);
void oua_encode_null_nodeid_w(oua_writer_t *w);
void oua_encode_empty_extension_object_w(oua_writer_t *w);

void oua_datetime_from_now_ms(uint64_t now_ms, int64_t *out);
opcua_status_t oua_copy_nodeid_owned(const opcua_nodeid_t *src, opcua_nodeid_t *dst,
                                     char *str_buf, size_t str_cap, uint8_t *bytes_buf,
                                     size_t bytes_cap);

/* -------------------------- service encoders ----------------------------- */
typedef struct {
    const opcua_nodeid_t *auth_token; /* NULL => null NodeId */
    int64_t timestamp;
    uint32_t request_handle;
    uint32_t timeout_hint;
} oua_request_header_t;

typedef struct {
    opcua_string_t application_uri;
    opcua_string_t product_uri;
    opcua_string_t application_name;
    opcua_string_t endpoint_url;
    opcua_string_t session_name;
    double requested_session_timeout_ms;
    uint32_t max_response_message_size;
} oua_create_session_params_t;

void oua_encode_request_header(oua_writer_t *w, const oua_request_header_t *hdr);
void oua_encode_open_secure_channel_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                        uint32_t requested_lifetime, bool renew);
void oua_encode_create_session_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                   const oua_create_session_params_t *params);
void oua_encode_activate_session_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                     const opcua_string_t *policy_id);
void oua_encode_browse_req(oua_writer_t *w, const oua_request_header_t *hdr,
                           const opcua_nodeid_t *node_id, uint8_t direction,
                           bool include_subtypes, uint32_t node_class_mask,
                           uint32_t result_mask);
void oua_encode_read_req(oua_writer_t *w, const oua_request_header_t *hdr,
                         const opcua_read_request_t *nodes, size_t count,
                         opcua_timestamps_to_return_t timestamps, double max_age);
void oua_encode_write_req(oua_writer_t *w, const oua_request_header_t *hdr,
                          const opcua_write_request_t *values, size_t count);
void oua_encode_create_subscription_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                        const opcua_subscription_params_t *params);
void oua_encode_create_monitored_items_req(
    oua_writer_t *w, const oua_request_header_t *hdr, uint32_t subscription_id,
    const opcua_monitored_item_request_t *items, size_t count,
    opcua_timestamps_to_return_t timestamps);
void oua_encode_publish_req(oua_writer_t *w, const oua_request_header_t *hdr,
                            const opcua_subscription_ack_t *acks, size_t ack_count);
void oua_encode_close_session_req(oua_writer_t *w, const oua_request_header_t *hdr,
                                  bool delete_subscriptions);
void oua_encode_close_secure_channel_req(oua_writer_t *w,
                                         const oua_request_header_t *hdr);

/* -------------------------- service decoders ----------------------------- */
typedef struct {
    int64_t timestamp;
    uint32_t request_handle;
    uint32_t service_result;
} oua_response_header_t;

typedef struct {
    uint32_t server_protocol_version;
    uint32_t channel_id;
    uint32_t token_id;
    int64_t created_at;
    uint32_t revised_lifetime;
    opcua_bytes_t server_nonce;
} oua_opn_response_t;

typedef struct {
    opcua_nodeid_t session_id;
    opcua_nodeid_t authentication_token;
    double revised_session_timeout;
    uint32_t max_request_message_size;
    bool has_policy_id;
    char policy_id[64];
    size_t policy_id_len;
} oua_create_session_result_t;

typedef struct {
    opcua_bytes_t server_nonce;
    size_t results_count;
    uint32_t first_result;
} oua_activate_session_result_t;

opcua_status_t oua_decode_response_header(oua_reader_t *r,
                                          oua_response_header_t *out);
opcua_status_t oua_decode_opn_response_body(oua_reader_t *r, oua_opn_response_t *out);
opcua_status_t oua_decode_create_session_body(oua_reader_t *r,
                                              oua_create_session_result_t *out);
opcua_status_t oua_decode_activate_session_body(oua_reader_t *r,
                                                oua_activate_session_result_t *out);
opcua_status_t oua_decode_browse_body(oua_reader_t *r,
                                      opcua_browse_result_t *results,
                                      size_t results_cap, size_t *results_count,
                                      opcua_browse_reference_t *refs,
                                      size_t refs_cap, size_t *refs_total);
opcua_status_t oua_decode_read_body(oua_reader_t *r, opcua_data_value_t *values,
                                    size_t cap, size_t *count);
opcua_status_t oua_decode_write_body(oua_reader_t *r, uint32_t *statuses, size_t cap,
                                     size_t *count);
opcua_status_t oua_decode_create_subscription_body(
    oua_reader_t *r, opcua_subscription_result_t *out);
opcua_status_t oua_decode_monitored_items_body(
    oua_reader_t *r, opcua_monitored_item_result_t *results, size_t cap,
    size_t *count);
opcua_status_t oua_decode_publish_body(oua_reader_t *r, opcua_publish_result_t *out,
                                       opcua_notification_t *notifications,
                                       size_t notif_cap, size_t *notif_count,
                                       uint32_t *available, size_t avail_cap,
                                       size_t *avail_count, uint32_t *results,
                                       size_t results_cap, size_t *results_count);

/* Internal test/fuzz hooks (not part of the public API). */
int oua_client_rx_bytes(opcua_client_t *client, uint64_t now_ms,
                        const uint8_t *data, size_t len);
void oua_test_force_hello_sent(opcua_client_t *client, uint64_t now_ms);
void oua_test_force_active(opcua_client_t *client, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_OPCUA_CLIENT_INTERNAL_H */
