/**
 * @file test_edge_io_protocol_paths.c
 * @brief Edge_io protocol, request, and scheduler edge-path unit tests.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "edge_request.h"
#include "net_buf.h"
#include "req_raw_io.h"
#include "sched_time.h"
#include "ws_proto.h"

double sched_policy_14h_from_000030(uv_periodic_t *handle, double now_ms);

static void test_ws_protocol_edges(void **state) {
    (void)state;
    char accept[64];
    assert_int_equal(ws_gen_accept_key("dGhlIHNhbXBsZSBub25jZQ==", accept), 0);
    assert_string_equal(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    char long_key[220];
    memset(long_key, 'a', sizeof(long_key) - 1);
    long_key[sizeof(long_key) - 1] = '\0';
    char long_accept[64];
    assert_int_equal(ws_gen_accept_key(long_key, long_accept), 0);
    assert_int_equal(strlen(long_accept), 28);

    uint8_t payload[3] = {0x01, 0x02, 0x03};
    uint8_t frame[64];
    size_t frame_len = 0;
    assert_int_equal(ws_build_frame(WS_OP_TEXT, payload, sizeof(payload), frame, &frame_len), 0);
    assert_int_equal(frame_len, 5);
    assert_int_equal(frame[0], 0x80 | WS_OP_TEXT);
    assert_int_equal(frame[1], 3);
    assert_memory_equal(frame + 2, payload, sizeof(payload));

    assert_int_equal(ws_build_frame(WS_OP_PING, NULL, 0, frame, &frame_len), 0);
    assert_int_equal(frame_len, 2);
    assert_int_equal(frame[0], 0x80 | WS_OP_PING);
    assert_int_equal(frame[1], 0);

    assert_int_equal(ws_build_frame(WS_OP_TEXT, NULL, 5, frame, &frame_len), 0);
    assert_int_equal(frame_len, 7);

    uint8_t big_payload[130];
    memset(big_payload, 0x5A, sizeof(big_payload));
    uint8_t big_frame[140];
    assert_int_equal(ws_build_frame(WS_OP_BIN, big_payload, sizeof(big_payload), big_frame,
                                    &frame_len),
                     0);
    assert_int_equal(frame_len, 4 + sizeof(big_payload));
    assert_int_equal(big_frame[1], 126);
    assert_int_equal(big_frame[2], 0);
    assert_int_equal(big_frame[3], 130);
    assert_memory_equal(big_frame + 4, big_payload, sizeof(big_payload));

    uint8_t ext_frame[16];
    assert_int_equal(ws_build_frame(WS_OP_BIN, NULL, 70000, ext_frame, &frame_len), 0);
    assert_int_equal(frame_len, 10 + 70000);
    assert_int_equal(ext_frame[1], 127);
    assert_int_equal(ext_frame[7], 0x01);
    assert_int_equal(ext_frame[8], 0x11);
    assert_int_equal(ext_frame[9], 0x70);

    double values[1] = {1.5};
    assert_int_equal(ws_serialize_double_array(1, NULL, 1, frame, &frame_len), -1);
    assert_int_equal(ws_serialize_double_array(1, values, 1, NULL, &frame_len), -1);
    assert_int_equal(ws_serialize_double_array(1, values, 1, frame, NULL), -1);
    assert_int_equal(ws_serialize_double_array(7, values, 0, frame, &frame_len), 0);
    assert_int_equal(frame_len, sizeof(ws_bin_header_t));
    ws_bin_header_t hdr;
    memcpy(&hdr, frame, sizeof(hdr));
    assert_int_equal(hdr.tag_id, 7);
    assert_int_equal(hdr.element_count, 0);
    assert_int_equal(hdr.data_type, 0x01);
}

typedef struct {
    int calls;
    int status;
    net_buf_t *last_buf;
    int last_len;
    uint8_t last_bytes[32];
    void *last_user;
} raw_callback_state_t;

static raw_callback_state_t *g_raw_plain_state;

static void raw_plain_cb(int status, net_buf_t *rx_buf) {
    raw_callback_state_t *s = g_raw_plain_state;
    s->calls++;
    s->status = status;
    s->last_buf = rx_buf;
    if (rx_buf && rx_buf->b.len <= sizeof(s->last_bytes)) {
        s->last_len = rx_buf->b.len;
        memcpy(s->last_bytes, rx_buf->b.data, rx_buf->b.len);
    }
}

static void raw_ex_cb(int status, net_buf_t *rx_buf, void *user_data) {
    raw_callback_state_t *s = (raw_callback_state_t *)user_data;
    s->calls++;
    s->status = status;
    s->last_buf = rx_buf;
    s->last_user = user_data;
    if (rx_buf && rx_buf->b.len <= sizeof(s->last_bytes)) {
        s->last_len = rx_buf->b.len;
        memcpy(s->last_bytes, rx_buf->b.data, rx_buf->b.len);
    }
}

static void test_req_raw_io_paths(void **state) {
    (void)state;
    net_buf_pool_t *pool = net_buf_pool_new(8, 128, 0);
    assert_non_null(pool);

    net_buf_t *tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_non_null(net_buf_append_bytes(tx, "HELLO", 5));

    raw_callback_state_t plain;
    memset(&plain, 0, sizeof(plain));
    g_raw_plain_state = &plain;
    edge_req_t *req = req_raw_io_create(tx, raw_plain_cb);
    assert_non_null(req);
    net_buf_unref(tx);

    assert_int_equal(req->ops->setup(req, NULL), 0);
    net_buf_t *encoded = net_buf_alloc(pool, 0);
    assert_non_null(encoded);
    assert_int_equal(req->ops->encode(req, encoded), 0);
    assert_int_equal(encoded->b.len, 5);
    assert_memory_equal(encoded->b.data, "HELLO", 5);

    net_buf_t *rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    assert_non_null(net_buf_append_bytes(rx, "WORLD", 5));
    size_t consumed = 0;
    assert_int_equal(req->ops->decode(req, rx, &consumed), REQ_STATUS_DONE);
    assert_int_equal(consumed, 5);
    /* A second decode replaces and releases the previously captured RX clone. */
    net_buf_t *rx2 = net_buf_alloc(pool, 0);
    assert_non_null(rx2);
    assert_non_null(net_buf_append_bytes(rx2, "AGAIN", 5));
    assert_int_equal(req->ops->decode(req, rx2, &consumed), REQ_STATUS_DONE);
    assert_int_equal(consumed, 5);
    req->ops->on_finish(req, 0);
    assert_int_equal(plain.calls, 1);
    assert_int_equal(plain.status, 0);
    assert_non_null(plain.last_buf);
    assert_int_equal(plain.last_len, 5);
    assert_memory_equal(plain.last_bytes, "AGAIN", 5);
    req->ops->teardown(req);
    assert_int_equal(plain.calls, 1);
    net_buf_unref(encoded);
    net_buf_unref(rx);
    net_buf_unref(rx2);

    /* EX callback: empty decode keeps rx NULL, completed finish is idempotent. */
    net_buf_t *tx_ex = net_buf_alloc(pool, 0);
    assert_non_null(tx_ex);
    assert_non_null(net_buf_append_bytes(tx_ex, "AB", 2));
    raw_callback_state_t ex;
    memset(&ex, 0, sizeof(ex));
    edge_req_t *req_ex = req_raw_io_create_ex(tx_ex, raw_ex_cb, &ex);
    assert_non_null(req_ex);
    net_buf_unref(tx_ex);
    assert_int_equal(req_ex->ops->setup(req_ex, NULL), 0);
    net_buf_t *empty = net_buf_alloc(pool, 0);
    assert_non_null(empty);
    consumed = 99;
    assert_int_equal(req_ex->ops->decode(req_ex, empty, &consumed), REQ_STATUS_DONE);
    assert_int_equal(consumed, 0);
    assert_int_equal(ex.calls, 0);
    req_ex->ops->on_finish(req_ex, 7);
    assert_int_equal(ex.calls, 1);
    assert_int_equal(ex.status, 7);
    assert_null(ex.last_buf);
    assert_ptr_equal(ex.last_user, &ex);
    req_ex->ops->teardown(req_ex);
    assert_int_equal(ex.calls, 1);
    net_buf_unref(empty);

    /* EX callback teardown before completion must fire once with status < 0. */
    net_buf_t *tx_abort = net_buf_alloc(pool, 0);
    assert_non_null(tx_abort);
    raw_callback_state_t abort_state;
    memset(&abort_state, 0, sizeof(abort_state));
    edge_req_t *req_abort = req_raw_io_create_ex(tx_abort, raw_ex_cb, &abort_state);
    assert_non_null(req_abort);
    net_buf_unref(tx_abort);
    req_abort->ops->teardown(req_abort);
    assert_int_equal(abort_state.calls, 1);
    assert_true(abort_state.status < 0);
    assert_null(abort_state.last_buf);
    assert_ptr_equal(abort_state.last_user, &abort_state);

    /* NULL tx buffer: create succeeds, encode fails closed, teardown frees. */
    raw_callback_state_t null_state;
    memset(&null_state, 0, sizeof(null_state));
    edge_req_t *req_null = req_raw_io_create_ex(NULL, raw_ex_cb, &null_state);
    assert_non_null(req_null);
    net_buf_t *sink = net_buf_alloc(pool, 0);
    assert_non_null(sink);
    assert_int_not_equal(req_null->ops->encode(req_null, sink), 0);
    req_null->ops->teardown(req_null);
    assert_int_equal(null_state.calls, 1);
    net_buf_unref(sink);

    net_buf_pool_unref(pool);
}

static int g_periodic_cb_count;
static int g_periodic_reschedule_count;

static void periodic_cb(uv_periodic_t *handle) {
    (void)handle;
    g_periodic_cb_count++;
}

static double periodic_reschedule_cb(uv_periodic_t *handle, double now_ms) {
    (void)handle;
    g_periodic_reschedule_count++;
    return now_ms + 2.0;
}

static void test_sched_engine_paths(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    g_periodic_cb_count = 0;
    g_periodic_reschedule_count = 0;
    uv_periodic_t handle;
    memset(&handle, 0, sizeof(handle));
    uv_periodic_init(&loop, &handle);
    uv_periodic_start(&handle, periodic_cb);
    for (int i = 0; i < 200 && g_periodic_cb_count < 1; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_int_equal(g_periodic_cb_count, 1);
    uv_periodic_stop(&handle);
    uv_close((uv_handle_t *)&handle.timer, NULL);
    uv_run(&loop, UV_RUN_NOWAIT);

    uv_periodic_t resched;
    memset(&resched, 0, sizeof(resched));
    uv_periodic_init(&loop, &resched);
    uv_periodic_set(&resched, 0, 0, periodic_reschedule_cb);
    uv_periodic_start(&resched, periodic_cb);
    for (int i = 0; i < 1000 && (g_periodic_reschedule_count < 1 || g_periodic_cb_count < 2); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_int_equal(g_periodic_cb_count, 2);
    assert_true(g_periodic_reschedule_count >= 1);
    uv_periodic_stop(&resched);
    uv_close((uv_handle_t *)&resched.timer, NULL);
    uv_run(&loop, UV_RUN_NOWAIT);

    /* 14h alignment policy: small timestamp (anchor today 00:00:30) and large. */
    double next = sched_policy_14h_from_000030(&handle, 1000000.0);
    assert_true(fabs(next - 50430000.0) < 1e-6);
    double late = sched_policy_14h_from_000030(&handle, 3.0 * 86400.0 * 1000.0 + 100.0 * 1000.0);
    assert_true(late > 3.0 * 86400.0 * 1000.0);

    int rc = uv_loop_close(&loop);
    assert_int_equal(rc, 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_ws_protocol_edges),
        cmocka_unit_test(test_req_raw_io_paths),
        cmocka_unit_test(test_sched_engine_paths),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
