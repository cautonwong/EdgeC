/**
 * @file opcua_client_priv.h
 * @brief Private client struct and cross-TU helpers (not public).
 */
#ifndef EDGE_OPCUA_CLIENT_PRIV_H
#define EDGE_OPCUA_CLIENT_PRIV_H

#include "opcua_internal.h"

#define OUA_CFG_STR_MAX (OPCUA_CLIENT_MAX_STRING_LEN + 1u)
#define OUA_ID_SCRATCH 128u
#define OUA_POLICY_ID_MAX 64u
#define OUA_SYM_HEADER_LEN 24u
#define OUA_OPN_HEADER_LEN 79u

typedef struct {
    opcua_status_t status;
    uint32_t server_status;
    const char *detail;
    size_t detail_len;
} oua_fail_t;

struct opcua_client_s {
    opcua_client_config_t cfg;
    oua_limits_t limits;
    char endpoint_url[OUA_CFG_STR_MAX];
    char session_name[OUA_CFG_STR_MAX];
    char application_uri[OUA_CFG_STR_MAX];
    char product_uri[OUA_CFG_STR_MAX];
    char application_name[OUA_CFG_STR_MAX];

    int fd;
    opcua_client_state_t state;
    uint32_t last_service_status;
    uint32_t failure_count;
    uint64_t retry_at_ms;

    uint32_t channel_id;
    uint32_t token_id;
    uint32_t prev_token_id;
    bool has_prev_token;
    bool has_token;
    uint32_t token_lifetime_ms;
    uint64_t token_issued_ms;

    opcua_nodeid_t session_id;
    opcua_nodeid_t auth_token;
    bool has_auth_token;
    char session_id_str[OUA_ID_SCRATCH];
    char auth_token_str[OUA_ID_SCRATCH];
    uint8_t session_id_bytes[OUA_ID_SCRATCH];
    uint8_t auth_token_bytes[OUA_ID_SCRATCH];
    char user_token_policy_id[OUA_POLICY_ID_MAX];
    size_t user_token_policy_id_len;
    bool has_user_token_policy_id;
    uint32_t server_max_request_message_size;

    uint32_t next_request_id;
    uint32_t next_request_handle;
    uint32_t send_seq_next;
    uint32_t recv_seq_last;
    bool has_recv_seq;

    bool outstanding;
    opcua_client_op_t outstanding_op;
    bool outstanding_renew;
    uint32_t outstanding_request_id;
    uint32_t outstanding_request_handle;
    bool deadline_active;
    uint64_t deadline_ms;

    uint32_t negotiated_send;
    uint32_t negotiated_recv;
    uint32_t negotiated_max_message;
    uint32_t negotiated_max_chunks;
    uint32_t rx_max_chunk;

    uint8_t tx_buf[OPCUA_CLIENT_MAX_SEND_BUFFER];
    size_t tx_len;
    size_t tx_off;
    bool tx_chunked;
    uint8_t req_buf[OPCUA_CLIENT_MAX_MESSAGE_SIZE];
    size_t req_len;
    size_t send_body_pos;
    uint32_t send_request_id;
    char send_type[3];

    uint8_t rx_hdr[8];
    size_t rx_hdr_have;
    bool rx_in_payload;
    uint32_t rx_frame_size;
    char rx_type[3];
    char rx_chunk;
    uint8_t rx_chunk_buf[OPCUA_CLIENT_MAX_RECV_BUFFER];
    size_t rx_chunk_have;
    size_t rx_chunk_need;

    uint8_t rx_msg_buf[OPCUA_CLIENT_MAX_MESSAGE_SIZE];
    size_t rx_msg_len;
    uint32_t rx_msg_chunks;
    bool rx_msg_started;
    uint32_t rx_msg_request_id;
    char rx_msg_type[3];

    opcua_data_value_t read_results[OPCUA_CLIENT_MAX_RESULTS];
    uint32_t write_results[OPCUA_CLIENT_MAX_RESULTS];
    opcua_browse_result_t browse_results[OPCUA_CLIENT_MAX_RESULTS];
    opcua_browse_reference_t browse_refs[OPCUA_CLIENT_MAX_REFERENCES];
    opcua_monitored_item_result_t monitored_results[OPCUA_CLIENT_MAX_RESULTS];
    opcua_publish_result_t publish_result;
    uint32_t publish_available[OPCUA_CLIENT_MAX_RESULTS];
    uint32_t publish_statuses[OPCUA_CLIENT_MAX_RESULTS];
    opcua_notification_t notifications[OPCUA_CLIENT_MAX_NOTIFICATIONS];
};

/* Shared helpers implemented in opcua_client.c. */
void oua_cli_set_state(opcua_client_t *client, opcua_client_state_t state);
void oua_cli_emit_error(opcua_client_t *client, opcua_status_t status,
                        uint32_t server_status, const char *detail, size_t detail_len);
void oua_cli_fail(opcua_client_t *client, uint64_t now_ms, const oua_fail_t *fail);
int oua_cli_fail_set(oua_fail_t *fail, opcua_status_t status, uint32_t server_status,
                     const char *detail);
void oua_cli_clear_outstanding(opcua_client_t *client);
void oua_cli_reset_connection(opcua_client_t *client);
opcua_status_t oua_cli_queue_message(opcua_client_t *client, uint64_t now_ms,
                                     opcua_client_op_t op, uint32_t request_id,
                                     uint32_t request_handle, bool renew,
                                     const char msg_type[3], size_t body_len);
opcua_status_t oua_cli_send_opn(opcua_client_t *client, uint64_t now_ms, bool renew);
void oua_cli_finish_close(opcua_client_t *client, uint64_t now_ms);
bool oua_cli_check_recv_seq(opcua_client_t *client, uint32_t seq, oua_fail_t *fail);
void oua_cli_request_header(opcua_client_t *client, uint64_t now_ms,
                            uint32_t request_handle, oua_request_header_t *hdr,
                            bool with_auth);

#endif /* EDGE_OPCUA_CLIENT_PRIV_H */
