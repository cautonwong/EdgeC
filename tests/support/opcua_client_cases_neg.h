/**
 * @file opcua_client_cases_neg.h
 * @brief Negative-path, timeout/backoff/renew and profile tests.
 * Included by tests/test_opcua_client.c.
 */
#ifndef EDGEC_OPCUA_CLIENT_CASES_NEG_H
#define EDGEC_OPCUA_CLIENT_CASES_NEG_H

#include "opcua_client_test.h"

static inline double _nan_double(void) {
    uint64_t bits = 0x7FF8000000000000ULL;
    double d = 0.0;
    memcpy(&d, &bits, sizeof(d));
    return d;
}

static void test_neg_state_and_busy(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=S", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 0, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0),
                     OPCUA_CLIENT_ERR_STATE);
    assert_int_equal(test_srv_read_frame(t.sfd, t.frame_buf, sizeof(t.frame_buf),
                                         30), 0);

    test_handshake(&t, 100, 400000);
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0),
                     OPCUA_CLIENT_ERR_BUSY);
    assert_int_equal(opcua_client_start_browse(t.client, 200, &node,
                                               OPCUA_DIRECTION_FORWARD, true, 0, 0),
                     OPCUA_CLIENT_ERR_BUSY);
    opcua_variant_t v;
    assert_int_equal(opcua_variant_set_double(&v, 1.0), 0);
    opcua_write_request_t wr = {&node, OPCUA_ATTRIBUTE_ID_VALUE, v};
    assert_int_equal(opcua_client_start_write(t.client, 200, &wr, 1),
                     OPCUA_CLIENT_ERR_BUSY);
    opcua_subscription_params_t sp = {1000.0, 10, 5, 0, true, 0};
    assert_int_equal(opcua_client_start_create_subscription(t.client, 200, &sp),
                     OPCUA_CLIENT_ERR_BUSY);
    assert_int_equal(opcua_client_start_publish(t.client, 200, NULL, 0),
                     OPCUA_CLIENT_ERR_BUSY);
    assert_int_equal(opcua_client_start_close_session(t.client, 200),
                     OPCUA_CLIENT_ERR_BUSY);

    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 634);
    bw_response_header(&body, 0, 0);
    bw_i32(&body, 1);
    bw_u8(&body, 0x01);
    bw_variant_double(&body, 1.25);
    bw_i32(&body, 0);
    test_send_msg_body(&t, body.b, body.n);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_int_equal(t.response_count, 1);
    test_ctx_teardown(&t);
}

static void test_neg_activate_in_wrong_state(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    assert_int_equal(opcua_client_start(t.client, 100), 0);
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_true(test_server_read(&t, 500));
    test_srv_send_ack(t.sfd, 8192, 8192, 65536, 64);
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_true(test_server_read(&t, 500));
    test_send_opn_response(&t, 1, 1, 400000);
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_int_equal(opcua_client_state(t.client),
                     OPCUA_CLIENT_STATE_SESSION_CREATING);
    assert_true(test_server_read(&t, 500));
    /* Wrong response TypeId for CreateSession: ActivateSessionResponse 470. */
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 470);
    bw_activate_session_resp_body(&body);
    test_send_msg_body(&t, body.b, body.n);
    assert_int_equal(opcua_client_poll(t.client, 100),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_PROTOCOL);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    test_ctx_teardown(&t);
}

static void test_neg_requestid_and_sequence(void **state) {
    (void)state;
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        char scratch[64];
        opcua_nodeid_t node;
        assert_int_equal(opcua_nodeid_parse("ns=2;s=ReqId", &node, scratch,
                                            sizeof(scratch)), 0);
        opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1);
        bw_u8(&body, 0x01);
        bw_variant_double(&body, 1.0);
        bw_i32(&body, 0);
        test_srv_send_sym_frame(t.sfd, "MSG", 'F', t.channel, t.token,
                                t.server_seq++, t.last_reqid + 1u, body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 200),
                         OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
        test_ctx_teardown(&t);
    }
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        char scratch[64];
        opcua_nodeid_t node;
        assert_int_equal(opcua_nodeid_parse("ns=2;s=Seq", &node, scratch,
                                            sizeof(scratch)), 0);
        opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1);
        bw_u8(&body, 0x01);
        bw_variant_double(&body, 1.0);
        bw_i32(&body, 0);
        test_srv_send_sym_frame(t.sfd, "MSG", 'F', t.channel, t.token,
                                t.server_seq + 5u, t.last_reqid, body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 200),
                         OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_PROTOCOL);
        test_ctx_teardown(&t);
    }
}

static void test_neg_unknown_type_and_servicefault(void **state) {
    (void)state;
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        char scratch[64];
        opcua_nodeid_t node;
        assert_int_equal(opcua_nodeid_parse("ns=2;s=Unknown", &node, scratch,
                                            sizeof(scratch)), 0);
        opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 9999);
        bw_response_header(&body, 0, 0);
        test_send_msg_body(&t, body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 200),
                         OPCUA_CLIENT_ERR_UNKNOWN_TYPE);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_UNKNOWN_TYPE);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
        test_ctx_teardown(&t);
    }
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        char scratch[64];
        opcua_nodeid_t node;
        assert_int_equal(opcua_nodeid_parse("ns=2;s=Fault", &node, scratch,
                                            sizeof(scratch)), 0);
        opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 397); /* ServiceFault */
        bw_response_header(&body, 0, 0x80340000u);
        test_send_msg_body(&t, body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_int_equal(t.error_count, 1);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_SERVICE);
        assert_int_equal(t.last_err_server, 0x80340000u);
        assert_int_equal(opcua_client_last_service_status(t.client), 0x80340000u);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
        assert_int_equal(t.response_count, 0);

        /* Still usable after a ServiceFault. */
        assert_int_equal(opcua_client_start_read(t.client, 210, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 210), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body2;
        bw_init(&body2);
        bw_typeid(&body2, 634);
        bw_response_header(&body2, 0, 0);
        bw_i32(&body2, 1);
        bw_u8(&body2, 0x01);
        bw_variant_double(&body2, 8.5);
        bw_i32(&body2, 0);
        test_send_msg_body(&t, body2.b, body2.n);
        assert_int_equal(opcua_client_poll(t.client, 210), 0);
        assert_int_equal(t.response_count, 1);
        double got = 0.0;
        assert_int_equal(opcua_variant_get_double(&t.last_result.read.values[0].value,
                                                  0, &got), 0);
        assert_true(got == 8.5);
        test_ctx_teardown(&t);
    }
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        char scratch[64];
        opcua_nodeid_t node;
        assert_int_equal(opcua_nodeid_parse("ns=2;s=BadResult", &node, scratch,
                                            sizeof(scratch)), 0);
        opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0x80000000u);
        test_send_msg_body(&t, body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_SERVICE);
        assert_int_equal(t.last_err_server, 0x80000000u);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
        test_ctx_teardown(&t);
    }
}

static void test_neg_nan_lengthlies_policy(void **state) {
    (void)state;
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Val", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1);
        bw_u8(&body, 0x01);
        bw_u8(&body, 0x0B);
        bw_f64(&body, _nan_double());
        bw_i32(&body, 0);
        test_send_msg_body(&t, body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 200), OPCUA_CLIENT_ERR_NAN);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_NAN);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
        test_ctx_teardown(&t);
    }
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1);
        bw_u8(&body, 0x01);
        bw_u8(&body, 0x0C);
        bw_i32(&body, 100); /* lies: only 2 bytes follow */
        bw_raw(&body, "ab", 2);
        test_send_msg_body(&t, body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 200),
                         OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
        test_ctx_teardown(&t);
    }
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        double dn = _nan_double();
        opcua_variant_t v;
        assert_int_equal(opcua_variant_set_double(&v, dn), OPCUA_CLIENT_ERR_NAN);
        memset(&v, 0, sizeof(v));
        v.type_id = OPCUA_TYPE_DOUBLE;
        v.length = 1;
        v.scalar.f64 = dn;
        opcua_write_request_t wr = {&node, OPCUA_ATTRIBUTE_ID_VALUE, v};
        assert_int_equal(opcua_client_start_write(t.client, 200, &wr, 1),
                         OPCUA_CLIENT_ERR_NAN);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
        assert_int_equal(t.error_count, 0);
        assert_int_equal(test_srv_read_frame(t.sfd, t.frame_buf, sizeof(t.frame_buf),
                                             30), 0);
        /* Nothing was queued; a real read still works. */
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        test_ctx_teardown(&t);
    }
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        assert_int_equal(opcua_client_start(t.client, 100), 0);
        assert_int_equal(opcua_client_poll(t.client, 100), 0);
        assert_true(test_server_read(&t, 500));
        test_srv_send_ack(t.sfd, 8192, 8192, 65536, 64);
        assert_int_equal(opcua_client_poll(t.client, 100), 0);
        assert_true(test_server_read(&t, 500));
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 449);
        bw_open_secure_channel_resp_body(&body, 1, 1, 400000);
        test_srv_send_opn_frame(t.sfd, 1, t.server_seq++, t.last_reqid,
                                "http://opcfoundation.org/UA/SecurityPolicy#Basic128Rsa15",
                                body.b, body.n);
        assert_int_equal(opcua_client_poll(t.client, 100),
                         OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
        test_ctx_teardown(&t);
    }
}

static void test_neg_err_frame(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    test_handshake(&t, 100, 400000);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=ErrFrame", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    const char *reason = "protocol rejected";
    size_t rlen = strlen(reason);
    bw_t f;
    bw_init(&f);
    bw_raw(&f, "ERRF", 4);
    bw_u32(&f, (uint32_t)(8 + 4 + 4 + rlen));
    bw_u32(&f, 0x80B10000u);
    bw_str_len(&f, reason, rlen);
    test_srv_write_all(t.sfd, f.b, f.n);
    assert_int_equal(opcua_client_poll(t.client, 200), OPCUA_CLIENT_ERR_PROTOCOL);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_PROTOCOL);
    assert_int_equal(t.last_err_server, 0x80B10000u);
    assert_string_equal(t.last_err_detail, reason);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    test_ctx_teardown(&t);
}

static void test_neg_truncated_chunk_eof(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    test_handshake(&t, 100, 400000);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Trunc", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    bw_t f;
    bw_init(&f);
    bw_raw(&f, "MSGF", 4);
    bw_u32(&f, 100); /* claims 92 payload bytes */
    uint8_t partial[10] = {0};
    bw_raw(&f, partial, sizeof(partial));
    test_srv_write_all(t.sfd, f.b, f.n);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    close(t.sfd);
    t.sfd = -1;
    assert_int_equal(opcua_client_poll(t.client, 200),
                     OPCUA_CLIENT_ERR_TRANSPORT);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_TRANSPORT);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    test_ctx_teardown(&t);
}

static inline void _replace_fd_pair(test_ctx_t *t) {
    if (t->sfd >= 0) close(t->sfd);
    if (t->cfd >= 0) close(t->cfd);
    t->sfd = -1;
    t->cfd = -1;
    int fds[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    t->cfd = fds[0];
    t->sfd = fds[1];
    t->server_seq = 1;
    t->channel = 1;
    t->token = 1;
    assert_int_equal(opcua_client_attach_fd(t->client, t->cfd), 0);
}

static void test_timeout_backoff_reconnect_renew(void **state) {
    (void)state;
    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.request_timeout_ms = 500;
    cfg.backoff_base_ms = 1000;
    cfg.backoff_cap_ms = 8000;
    cfg.token_lifetime_ms = 400000;
    test_ctx_t t;
    test_ctx_setup(&t, &cfg);

    assert_int_equal(opcua_client_start(t.client, 0), 0);
    assert_int_equal(opcua_client_poll(t.client, 0), 0);
    assert_int_equal(opcua_client_poll(t.client, 499), 0);
    assert_int_equal(opcua_client_poll(t.client, 500), OPCUA_CLIENT_ERR_TIMEOUT);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_TIMEOUT);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    assert_true(opcua_client_next_retry_ms(t.client) == 1500u);
    assert_int_equal(opcua_client_backoff_attempts(t.client), 1);
    assert_true(fcntl(t.cfd, F_GETFD) >= 0); /* caller still owns fd */

    _replace_fd_pair(&t);
    assert_int_equal(opcua_client_start(t.client, 1000), OPCUA_CLIENT_ERR_STATE);
    assert_int_equal(opcua_client_start(t.client, 1500), 0);
    assert_int_equal(opcua_client_poll(t.client, 1500), 0);
    assert_int_equal(opcua_client_poll(t.client, 1999), 0);
    assert_int_equal(opcua_client_poll(t.client, 2000), OPCUA_CLIENT_ERR_TIMEOUT);
    assert_true(opcua_client_next_retry_ms(t.client) == 4000u);
    assert_int_equal(opcua_client_backoff_attempts(t.client), 2);

    _replace_fd_pair(&t);
    assert_int_equal(opcua_client_start(t.client, 4000), 0);
    assert_int_equal(opcua_client_poll(t.client, 4000), 0);
    assert_int_equal(opcua_client_poll(t.client, 4500), OPCUA_CLIENT_ERR_TIMEOUT);
    assert_true(opcua_client_next_retry_ms(t.client) == 8500u);
    assert_int_equal(opcua_client_backoff_attempts(t.client), 3);

    _replace_fd_pair(&t);
    assert_int_equal(opcua_client_start(t.client, 8500), 0);
    assert_int_equal(opcua_client_poll(t.client, 8500), 0);
    assert_int_equal(opcua_client_poll(t.client, 9000), OPCUA_CLIENT_ERR_TIMEOUT);
    assert_true(opcua_client_next_retry_ms(t.client) == 17000u); /* capped 8000 */
    assert_int_equal(opcua_client_backoff_attempts(t.client), 4);
    int errors_before_success = t.error_count;

    _replace_fd_pair(&t);
    test_handshake(&t, 17000, 4000);
    assert_int_equal(t.error_count, errors_before_success);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
    assert_int_equal(opcua_client_backoff_attempts(t.client), 0);
    assert_true(opcua_client_next_retry_ms(t.client) == 0u);

    /* Renewal is due at 17000 + 4000 * 3/4 = 20000. */
    assert_int_equal(opcua_client_poll(t.client, 19999), 0);
    assert_int_equal(test_srv_read_frame(t.sfd, t.frame_buf, sizeof(t.frame_buf),
                                         30), 0);
    assert_int_equal(opcua_client_poll(t.client, 20000), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "OPN", 3), 0);
    assert_int_equal(t.frame.chunk, 'F');
    assert_int_equal(t.frame.channel, 1);
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 446);
        br_skip_request_header(&r);
        assert_int_equal(br_u32(&r), 0); /* clientProtocolVersion */
        assert_int_equal(br_u32(&r), 1); /* requestType Renew */
        assert_int_equal(br_u32(&r), 1); /* securityMode None */
        br_skip_string(&r);              /* clientNonce null */
        assert_int_equal(br_u32(&r), cfg.token_lifetime_ms);
        assert_false(r.err);
    }
    test_send_opn_response(&t, 1, 2, 4000);
    t.token = 2;
    assert_int_equal(opcua_client_poll(t.client, 20000), 0);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
    assert_int_equal(t.error_count, errors_before_success);

    /* Next MSG request uses the new token; old token response still accepted. */
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=AfterRenew", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 20100, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 20100), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(t.frame.token, 2);
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 634);
    bw_response_header(&body, 0, 0);
    bw_i32(&body, 1);
    bw_u8(&body, 0x01);
    bw_variant_double(&body, 3.25);
    bw_i32(&body, 0);
    /* Old token 1 is still accepted while transitioning to token 2. */
    test_srv_send_sym_frame(t.sfd, "MSG", 'F', t.channel, 1, t.server_seq++,
                            t.last_reqid, body.b, body.n);
    assert_int_equal(opcua_client_poll(t.client, 20100), 0);
    double got = 0.0;
    assert_int_equal(opcua_variant_get_double(&t.last_result.read.values[0].value,
                                              0, &got), 0);
    assert_true(got == 3.25);

    /* Reaching ACTIVE reset the backoff schedule to base again. */
    assert_int_equal(opcua_client_start_read(t.client, 30000, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 30000), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(opcua_client_poll(t.client, 30500), OPCUA_CLIENT_ERR_TIMEOUT);
    assert_true(opcua_client_next_retry_ms(t.client) == 31500u);
    assert_int_equal(opcua_client_backoff_attempts(t.client), 1);
    test_ctx_teardown(&t);
}

static void _run_profile_read_case(const char *yaml_path, double base_value) {
    char ids[8][80];
    size_t count = parse_profile_node_ids(yaml_path, ids, 8);
    assert_int_equal(count, 4);
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    test_handshake(&t, 100, 400000);

    char scratch[4][64];
    opcua_nodeid_t nodes[4];
    opcua_read_request_t reqs[4];
    for (size_t i = 0; i < count; i++) {
        assert_int_equal(opcua_nodeid_parse(ids[i], &nodes[i], scratch[i],
                                            sizeof(scratch[i])), 0);
        reqs[i].node_id = &nodes[i];
        reqs[i].attribute_id = OPCUA_ATTRIBUTE_ID_VALUE;
    }
    assert_int_equal(opcua_client_start_read(t.client, 200, reqs, count,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 631);
        br_skip_request_header(&r);
        br_skip(&r, 8); /* maxAge */
        assert_int_equal(br_u32(&r), OPCUA_TIMESTAMPS_NEITHER);
        assert_int_equal(br_u32(&r), 4);
        for (size_t i = 0; i < count; i++) {
            test_nodeid_t got;
            br_nodeid(&r, &got);
            assert_int_equal(got.ns, nodes[i].ns);
            if (nodes[i].kind == OPCUA_NODEID_NUMERIC) {
                assert_int_equal(got.kind, 0);
                assert_int_equal(got.num, nodes[i].id.numeric);
            } else if (nodes[i].kind == OPCUA_NODEID_STRING) {
                assert_int_equal(got.kind, 1);
                assert_int_equal(got.str_len, nodes[i].id.str.len);
                assert_memory_equal(got.str, nodes[i].id.str.data,
                                    nodes[i].id.str.len);
            } else {
                assert_true(false);
            }
            assert_int_equal(br_u32(&r), 13);
            const char *ir = NULL;
            size_t irlen = 0;
            bool irnull = false;
            br_read_string(&r, &ir, &irlen, &irnull);
            assert_true(irnull);
            assert_int_equal(br_u16(&r), 0); /* dataEncoding.ns */
            const char *dn = NULL;
            size_t dnlen = 0;
            bool dnnull = false;
            br_read_string(&r, &dn, &dnlen, &dnnull);
            assert_true(dnnull);
        }
        assert_false(r.err);
        assert_int_equal(r.pos, r.len);
    }
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, (int32_t)count);
        for (size_t i = 0; i < count; i++) {
            bw_u8(&body, 0x01);
            bw_variant_double(&body, base_value + (double)i);
        }
        bw_i32(&body, 0);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_int_equal(t.last_result.read.count, 4);
    for (size_t i = 0; i < count; i++) {
        double got = 0.0;
        assert_int_equal(opcua_variant_get_double(
                             &t.last_result.read.values[i].value, 0, &got),
                         0);
        assert_true(got == base_value + (double)i);
    }
    test_ctx_teardown(&t);
}

static void test_dual_profile_yaml_read_wire(void **state) {
    (void)state;
    char plc_path[512];
    char robot_path[512];
    char map_path[512];
    snprintf(plc_path, sizeof(plc_path), "%s/plc_profile.yaml", OPCUA_PROFILE_DIR);
    snprintf(robot_path, sizeof(robot_path), "%s/robot_controller_profile.yaml",
             OPCUA_PROFILE_DIR);
    snprintf(map_path, sizeof(map_path), "%s/edge_point_mapping.yaml",
             OPCUA_PROFILE_DIR);
    _run_profile_read_case(plc_path, 10.0);
    _run_profile_read_case(robot_path, 20.0);

    char ids1[8][80], ids2[8][80];
    assert_int_equal(parse_profile_node_ids(plc_path, ids1, 8), 4);
    assert_int_equal(parse_profile_node_ids(robot_path, ids2, 8), 4);
    assert_string_not_equal(ids1[0], ids2[0]);

    assert_true(file_contains(plc_path, "kind: edge_point_mapping"));
    assert_true(file_contains(plc_path, "protocol: opcua"));
    assert_true(file_contains(plc_path, "schema_version: 1"));
    assert_true(file_contains(robot_path, "kind: edge_point_mapping"));
    assert_true(file_contains(robot_path, "protocol: opcua"));
    assert_true(file_contains(robot_path, "schema_version: 1"));
    assert_true(file_contains(map_path, "kind: edge_point_mapping"));
    assert_true(file_contains(map_path, "profiles/plc_profile.yaml"));
    assert_true(file_contains(map_path, "profiles/robot_controller_profile.yaml"));
}

static void test_neg_result_cap_exceeded(void **state) {
    (void)state;
    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.max_results = 1;
    test_ctx_t t;
    test_ctx_setup(&t, &cfg);
    test_handshake(&t, 100, 400000);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Cap", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 634);
    bw_response_header(&body, 0, 0);
    bw_i32(&body, 2); /* exceeds configured max_results=1 */
    bw_u8(&body, 0x01);
    bw_variant_double(&body, 1.0);
    bw_u8(&body, 0x01);
    bw_variant_double(&body, 2.0);
    bw_i32(&body, 0);
    test_send_msg_body(&t, body.b, body.n);
    assert_int_equal(opcua_client_poll(t.client, 200),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    test_ctx_teardown(&t);
}

static void test_neg_empty_chunk_body(void **state) {
    (void)state;
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=EmptyChunk", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        /* Zero-length intermediate ('C') chunk must be rejected fail-closed. */
        test_srv_send_sym_frame(t.sfd, "MSG", 'C', t.channel, t.token,
                                t.server_seq++, t.last_reqid, NULL, 0);
        assert_int_equal(opcua_client_poll(t.client, 200),
                         OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(t.error_count, 1);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
        assert_int_equal(t.response_count, 0);
        test_ctx_teardown(&t);
    }
    {
        test_ctx_t t;
        test_ctx_setup(&t, NULL);
        test_handshake(&t, 100, 400000);
        assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                                 OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
        assert_int_equal(opcua_client_poll(t.client, 200), 0);
        assert_true(test_server_read(&t, 500));
        /* Zero-length final ('F') chunk must be rejected fail-closed. */
        test_srv_send_sym_frame(t.sfd, "MSG", 'F', t.channel, t.token,
                                t.server_seq++, t.last_reqid, NULL, 0);
        assert_int_equal(opcua_client_poll(t.client, 200),
                         OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_PROTOCOL);
        assert_int_equal(t.error_count, 1);
        assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
        assert_int_equal(t.response_count, 0);
        test_ctx_teardown(&t);
    }
}

static void test_neg_empty_policy_id(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    assert_int_equal(opcua_client_start(t.client, 100), 0);
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "HEL", 3), 0);
    test_srv_send_ack(t.sfd, 8192, 8192, 65536, 64);
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "OPN", 3), 0);
    test_send_opn_response(&t, 1, 1, 400000);
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "MSG", 3), 0);
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 464);
        bw_create_session_resp_body_policy(&body, "");
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_int_equal(opcua_client_state(t.client),
                     OPCUA_CLIENT_STATE_ACTIVATING);
    assert_int_equal(t.error_count, 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "MSG", 3), 0);
    assert_int_equal(t.frame.chunk, 'F');
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 467); /* ActivateSessionRequest */
        br_skip_request_header(&r);
        br_skip_string(&r); /* clientSignature.algorithm */
        br_skip_string(&r); /* clientSignature.signature */
        assert_int_equal(br_u32(&r), 0); /* clientSoftwareCertificates */
        assert_int_equal(br_u32(&r), 0); /* localeIds */
        br_skip_nodeid(&r);              /* AnonymousIdentityToken type id */
        assert_int_equal(br_u8(&r), 1);  /* binary body */
        assert_int_equal(br_u32(&r), 4); /* empty policyId string length */
        const char *pid = NULL;
        size_t pid_len = 99;
        bool pid_null = true;
        br_read_string(&r, &pid, &pid_len, &pid_null);
        assert_false(r.err);
        assert_false(pid_null);
        assert_int_equal(pid_len, 0u);
    }
    test_send_activate_response(&t);
    assert_int_equal(opcua_client_poll(t.client, 100), 0);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
    assert_int_equal(t.error_count, 0);

    /* Session remains usable after an empty policy id. */
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=AfterEmptyPolicy", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1);
        bw_u8(&body, 0x01);
        bw_variant_double(&body, 4.5);
        bw_i32(&body, 0);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_int_equal(t.response_count, 1);
    {
        double got = 0.0;
        assert_int_equal(opcua_variant_get_double(
                             &t.last_result.read.values[0].value, 0, &got),
                         0);
        assert_true(got == 4.5);
    }
    test_ctx_teardown(&t);
}

#endif /* EDGEC_OPCUA_CLIENT_CASES_NEG_H */
