/**
 * @file opcua_client_cases_wire.h
 * @brief Chunk reassembly/outbound chunking/abort/limit test cases.
 * Included by tests/test_opcua_client.c.
 */
#ifndef EDGEC_OPCUA_CLIENT_CASES_WIRE_H
#define EDGEC_OPCUA_CLIENT_CASES_WIRE_H

#include "opcua_client_test.h"

static void test_inbound_chunk_reassembly(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    test_handshake(&t, 100, 400000);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Chunked", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));

    char text[301];
    for (int i = 0; i < 300; i++) text[i] = (char)('a' + (i % 26));
    text[300] = '\0';
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 634);
    bw_response_header(&body, 0, 0);
    bw_i32(&body, 1);
    bw_u8(&body, 0x01);
    bw_u8(&body, 0x0C); /* String scalar */
    bw_str_len(&body, text, 300);
    bw_i32(&body, 0);
    size_t cuts[2] = {10, 120};
    test_send_msg_parts(&t, body.b, body.n, cuts, 2);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_int_equal(t.error_count, 0);
    assert_int_equal(t.response_count, 1);
    assert_int_equal(t.last_result.read.count, 1);
    opcua_string_t sval;
    assert_int_equal(opcua_variant_get_string(&t.last_result.read.values[0].value,
                                              0, &sval), 0);
    assert_int_equal(sval.len, 300);
    assert_memory_equal(sval.data, text, 300);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
    test_ctx_teardown(&t);
}

static void test_outbound_chunking(void **state) {
    (void)state;
    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.send_buffer_size = 8192;
    cfg.recv_buffer_size = 8192;
    test_ctx_t t;
    test_ctx_setup(&t, &cfg);
    test_handshake(&t, 100, 400000);

    uint8_t *big = (uint8_t *)malloc(9000);
    assert_non_null(big);
    for (size_t i = 0; i < 9000; i++) big[i] = (uint8_t)(i & 0xFFu);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Blob", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_variant_t v;
    assert_int_equal(opcua_variant_set_bytes(&v, big, 9000), 0);
    opcua_write_request_t wr = {&node, OPCUA_ATTRIBUTE_ID_VALUE, v};
    assert_int_equal(opcua_client_start_write(t.client, 200, &wr, 1), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);

    uint8_t *assembled = (uint8_t *)malloc(12000);
    assert_non_null(assembled);
    size_t total = 0;
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "MSG", 3), 0);
    assert_int_equal(t.frame.chunk, 'C');
    assert_true(t.frame.size <= 8192);
    uint32_t chunk1_seq = t.frame.seq;
    assert_true(t.frame.body_len > 0);
    memcpy(assembled + total, t.frame.body, t.frame.body_len);
    total += t.frame.body_len;

    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "MSG", 3), 0);
    assert_int_equal(t.frame.chunk, 'F');
    assert_true(t.frame.size <= 8192);
    assert_int_equal(t.frame.seq, chunk1_seq + 1u);
    memcpy(assembled + total, t.frame.body, t.frame.body_len);
    total += t.frame.body_len;
    assert_true(total > 8168u);

    br_t r;
    br_init(&r, assembled, total);
    uint32_t id = 0;
    assert_true(br_read_typeid(&r, &id));
    assert_int_equal(id, 673);
    br_skip_request_header(&r);
    assert_int_equal(br_u32(&r), 1);
    test_nodeid_t parsed;
    br_nodeid(&r, &parsed);
    assert_int_equal(parsed.kind, 1);
    assert_string_equal(parsed.str, "Blob");
    assert_int_equal(br_u32(&r), 13);
    const char *ir = NULL;
    size_t irlen = 0;
    bool irnull = false;
    br_read_string(&r, &ir, &irlen, &irnull);
    assert_true(irnull);
    assert_int_equal(br_u8(&r), 0x01);
    assert_int_equal(br_u8(&r), 0x0F); /* Variant ByteString */
    assert_int_equal(br_u32(&r), 9000);
    assert_true(br_need(&r, 9000));
    assert_memory_equal(r.p + r.pos, big, 9000);
    r.pos += 9000;
    assert_false(r.err);
    assert_int_equal(r.pos, r.len);

    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 676);
    bw_response_header(&body, 0, 0);
    bw_i32(&body, 1);
    bw_u32(&body, 0);
    bw_i32(&body, 0);
    test_send_msg_body(&t, body.b, body.n);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_int_equal(t.last_result.write.count, 1);
    assert_int_equal(t.last_result.write.statuses[0], 0);
    free(assembled);
    free(big);
    test_ctx_teardown(&t);
}

static void test_abort_chunk_recovery(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    test_handshake(&t, 100, 400000);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=AbortMe", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    uint32_t first_reqid = t.frame.reqid;
    const uint8_t partial[6] = {0x01, 0x00, 0x7A, 0x02, 0x00, 0x00};
    test_srv_send_sym_frame(t.sfd, "MSG", 'C', t.channel, t.token,
                            t.server_seq++, t.last_reqid, partial, sizeof(partial));
    bw_t ab;
    bw_init(&ab);
    bw_u32(&ab, 0x80000000u);
    bw_str(&ab, "aborted by test");
    test_srv_send_sym_frame(t.sfd, "MSG", 'A', t.channel, t.token,
                            t.server_seq++, t.last_reqid, ab.b, ab.n);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_ACTIVE);
    assert_int_equal(t.error_count, 1);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_ABORTED);
    assert_int_equal(t.last_err_server, 0x80000000u);
    assert_string_equal(t.last_err_detail, "aborted by test");

    /* Still usable: a fresh read works after the abort. */
    assert_int_equal(opcua_client_start_read(t.client, 210, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 210), 0);
    assert_true(test_server_read(&t, 500));
    assert_true(t.frame.reqid != first_reqid);
    bw_t body;
    bw_init(&body);
    bw_typeid(&body, 634);
    bw_response_header(&body, 0, 0);
    bw_i32(&body, 1);
    bw_u8(&body, 0x01);
    bw_variant_double(&body, 7.5);
    bw_i32(&body, 0);
    test_send_msg_body(&t, body.b, body.n);
    assert_int_equal(opcua_client_poll(t.client, 210), 0);
    assert_int_equal(t.response_count, 1);
    double got = 0.0;
    assert_int_equal(opcua_variant_get_double(&t.last_result.read.values[0].value,
                                              0, &got), 0);
    assert_true(got == 7.5);
    test_ctx_teardown(&t);
}

static void test_oversize_chunk_header(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    test_handshake(&t, 100, 400000);
    const uint8_t hdr[8] = {'M', 'S', 'G', 'F', 0x20, 0x4E, 0x00, 0x00};
    test_srv_write_all(t.sfd, hdr, sizeof(hdr));
    assert_int_equal(opcua_client_poll(t.client, 100),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(t.error_count, 1);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    assert_true(opcua_client_next_retry_ms(t.client) == 1100u);
    test_ctx_teardown(&t);
}

static void test_oversize_message(void **state) {
    (void)state;
    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.max_message_size = 8192;
    test_ctx_t t;
    test_ctx_setup(&t, &cfg);
    test_handshake(&t, 100, 400000);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Big", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    uint8_t *payload = (uint8_t *)calloc(1, 9000);
    assert_non_null(payload);
    test_srv_send_sym_frame(t.sfd, "MSG", 'C', t.channel, t.token,
                            t.server_seq++, t.last_reqid, payload, 5000);
    test_srv_send_sym_frame(t.sfd, "MSG", 'F', t.channel, t.token,
                            t.server_seq++, t.last_reqid, payload, 4000);
    assert_int_equal(opcua_client_poll(t.client, 200),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    free(payload);
    test_ctx_teardown(&t);
}

static void test_oversize_chunk_count(void **state) {
    (void)state;
    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.max_chunk_count = 2;
    test_ctx_t t;
    test_ctx_setup(&t, &cfg);
    test_handshake(&t, 100, 400000);
    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Many", &node, scratch,
                                        sizeof(scratch)), 0);
    opcua_read_request_t req = {&node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(t.client, 200, &req, 1,
                                             OPCUA_TIMESTAMPS_NEITHER, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 200), 0);
    assert_true(test_server_read(&t, 500));
    uint8_t body[12] = {0};
    size_t cuts[2] = {4, 8};
    test_send_msg_parts(&t, body, sizeof(body), cuts, 2);
    assert_int_equal(opcua_client_poll(t.client, 200),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(t.last_err, OPCUA_CLIENT_ERR_TOO_LARGE);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_BACKOFF);
    test_ctx_teardown(&t);
}

#endif /* EDGEC_OPCUA_CLIENT_CASES_WIRE_H */
