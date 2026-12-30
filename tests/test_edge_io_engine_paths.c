/**
 * @file test_edge_io_engine_paths.c
 * @brief Behavioral tests for edge_io request, engine, orchestrator and
 *        passthrough error/lifecycle paths.
 */

#include <arpa/inet.h>
#include <cmocka.h>
#include <errno.h>
#include <netinet/in.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_engine.h"
#include "bus_orchestrator.h"
#include "edge_driver.h"
#include "edge_request.h"
#include "engines/engine_priv_internal.h"
#include "io_executor.h"
#include "io_handle_priv.h"
#include "passthrough_mgr.h"
#include "pipe_msg.h"
#include "req_driver_legacy.h"
#include "session_manager.h"

/* ------------------------------------------------------------------ */
/* Fake driver/session port shared by legacy request and engine tests  */
/* ------------------------------------------------------------------ */

typedef struct {
    const edge_driver_t *driver;
    int create_calls;
    int destroy_calls;
    int create_fail;
    int init_calls;

    int prepare_calls;
    uint32_t last_slave_id;
    uint32_t last_point_id;
    const void *last_meta;
    uint32_t last_meta_len;
    const void *last_desc;
    size_t last_desc_len;
    int last_is_write;
    double last_value;
    uint8_t prepare_priv_first;

    int ctrl_calls;
    int ctrl_rc;
    size_t ctrl_len;
    uint8_t ctrl_bytes[REQ_DRV_PRIV_MAX];
    uint8_t ctrl_priv_first;

    int encode_calls;
    int encode_rc;
    uint8_t encode_byte;
    void *last_session;
    uint8_t last_priv_encode_first;

    int decode_calls;
    int decode_rc;
    size_t decode_consumed;
    double decode_value;
    void *last_session_decode;

    int encode_req_calls;
    int encode_write_calls;
    int legacy_encode_rc;
    uint32_t legacy_tag;
    int legacy_tag_count;
    double last_write_value;
    int legacy_decode_calls;
    int legacy_decode_rc;
    int legacy_msg_count;
    uint32_t resp_tag;
    int last_session_state;

    int slave_rx_calls;
    int slave_rx_rc;
    int slave_resp_byte;
    size_t slave_consume_max;
    int slave_incomplete_calls;
    size_t slave_incomplete_consume;
    int slave_frame_leave_tail;
    size_t slave_rx_last_len;
    uint8_t slave_rx_first_byte;
    int slave_msg_count;
    uint32_t slave_msg_tag[2];
    double slave_msg_val[2];
    int tick_calls;
    int tick_emit;
} fake_state_t;

static fake_state_t g_fs;
static edge_driver_t g_fake_driver;

static int fake_on_init(edge_driver_ctx_t *ctx) {
    (void)ctx;
    g_fs.init_calls++;
    return 0;
}

static int fake_prepare(void *priv, uint32_t slave_id, uint32_t point_id, const void *meta_list,
                        uint32_t meta_list_len, const void *point_desc, size_t point_desc_len,
                        bool is_write, double value) {
    g_fs.prepare_calls++;
    g_fs.last_slave_id = slave_id;
    g_fs.last_point_id = point_id;
    g_fs.last_meta = meta_list;
    g_fs.last_meta_len = meta_list_len;
    g_fs.last_desc = point_desc;
    g_fs.last_desc_len = point_desc_len;
    g_fs.last_is_write = is_write ? 1 : 0;
    g_fs.last_value = value;
    if (priv) {
        g_fs.prepare_priv_first = *((const uint8_t *)priv);
        *((uint8_t *)priv) = 0x5A;
    }
    return 0;
}

static int fake_prepare_control(void *priv, uint32_t slave_id, const void *meta_list,
                                uint32_t meta_list_len, const void *control_desc,
                                size_t control_desc_len) {
    g_fs.ctrl_calls++;
    g_fs.last_slave_id = slave_id;
    g_fs.last_meta = meta_list;
    g_fs.last_meta_len = meta_list_len;
    g_fs.ctrl_len = control_desc_len;
    if (control_desc && control_desc_len <= sizeof(g_fs.ctrl_bytes)) {
        memcpy(g_fs.ctrl_bytes, control_desc, control_desc_len);
    }
    if (priv) {
        g_fs.ctrl_priv_first = *((const uint8_t *)priv);
        *((uint8_t *)priv) = 0x6B;
    }
    return g_fs.ctrl_rc;
}

static int fake_req_encode(void *priv, void *session, net_buf_t *out) {
    g_fs.encode_calls++;
    g_fs.last_session = session;
    if (priv) g_fs.last_priv_encode_first = *((const uint8_t *)priv);
    if (g_fs.encode_rc == 0) (void)net_buf_append_bytes(out, &g_fs.encode_byte, 1);
    return g_fs.encode_rc;
}

static int fake_req_decode(void *priv, void *session, const uint8_t *buf, size_t len,
                           size_t *consumed, double *out_value) {
    (void)priv;
    (void)buf;
    (void)len;
    g_fs.decode_calls++;
    g_fs.last_session_decode = session;
    if (consumed) *consumed = g_fs.decode_consumed;
    if (out_value) *out_value = g_fs.decode_value;
    return g_fs.decode_rc;
}

static int fake_encode_request(edge_driver_ctx_t *ctx, const uint32_t *tag_ids, int tag_count,
                               net_buf_t *out) {
    g_fs.encode_req_calls++;
    g_fs.legacy_tag = (tag_ids && tag_count > 0) ? tag_ids[0] : 0;
    g_fs.legacy_tag_count = tag_count;
    (void)ctx;
    if (g_fs.legacy_encode_rc == 0) (void)net_buf_append_bytes(out, &g_fs.encode_byte, 1);
    return g_fs.legacy_encode_rc;
}

static int fake_encode_write(edge_driver_ctx_t *ctx, uint32_t tag_id, double value,
                             net_buf_t *out) {
    g_fs.encode_write_calls++;
    g_fs.legacy_tag = tag_id;
    g_fs.last_write_value = value;
    (void)ctx;
    if (g_fs.legacy_encode_rc == 0) (void)net_buf_append_bytes(out, &g_fs.encode_byte, 1);
    return g_fs.legacy_encode_rc;
}

static int fake_decode_response(edge_driver_ctx_t *ctx, net_buf_t *in, net_buf_t *resp_out,
                                pipe_msg_t *out_msgs, int *msg_count, size_t *consumed) {
    (void)in;
    (void)resp_out;
    g_fs.legacy_decode_calls++;
    if (ctx) g_fs.last_session_state = ctx->session_state;
    if (consumed) *consumed = g_fs.decode_consumed;
    if (msg_count) *msg_count = g_fs.legacy_msg_count;
    if (g_fs.legacy_decode_rc == 0 && g_fs.legacy_msg_count > 0 && out_msgs) {
        pipe_msg_init_scalar(&out_msgs[0], g_fs.resp_tag, g_fs.decode_value, 77);
    }
    return g_fs.legacy_decode_rc;
}

static int fake_handle_rx(edge_driver_ctx_t *ctx, net_buf_t *in, net_buf_t *resp_out,
                          pipe_msg_t *async_msgs, int *async_count, size_t *consumed) {
    (void)ctx;
    g_fs.slave_rx_calls++;
    g_fs.slave_rx_last_len = in ? (size_t)in->b.len : 0;
    g_fs.slave_rx_first_byte = (in && in->b.len > 0) ? in->b.data[0] : 0;
    if (consumed) *consumed = 0;
    if (g_fs.slave_incomplete_calls > 0) {
        g_fs.slave_incomplete_calls--;
        if (g_fs.slave_incomplete_consume > 0 && in) {
            size_t take = g_fs.slave_incomplete_consume;
            if (take > (size_t)in->b.len) take = (size_t)in->b.len;
            if (consumed) *consumed = take;
        }
        return EDGE_ERR_INCOMPLETE;
    }
    if (g_fs.slave_frame_leave_tail && in && in->b.len < 2) return EDGE_ERR_INCOMPLETE;
    if (g_fs.slave_resp_byte >= 0 && resp_out) {
        uint8_t b = (uint8_t)g_fs.slave_resp_byte;
        (void)net_buf_append_bytes(resp_out, &b, 1);
    }
    if (g_fs.slave_rx_rc < 0) return g_fs.slave_rx_rc;
    if (async_msgs && async_count) {
        int n = g_fs.slave_msg_count;
        if (n > 2) n = 2;
        for (int i = 0; i < n; i++) {
            pipe_msg_init_scalar(&async_msgs[i], g_fs.slave_msg_tag[i], g_fs.slave_msg_val[i],
                                 1000);
        }
        *async_count = n;
    }
    if (consumed && in) {
        size_t take = (size_t)in->b.len;
        if (g_fs.slave_frame_leave_tail && take > 0) {
            take--;
        } else if (g_fs.slave_consume_max && take > g_fs.slave_consume_max) {
            take = g_fs.slave_consume_max;
        }
        *consumed = take;
    }
    return g_fs.slave_rx_rc;
}

static int fake_on_tick(edge_driver_ctx_t *ctx, net_buf_t **out_tx) {
    g_fs.tick_calls++;
    if (!g_fs.tick_emit || !ctx || !ctx->pool || !out_tx) return -1;
    net_buf_t *b = net_buf_alloc(ctx->pool, 0);
    if (!b) return -1;
    uint8_t v = 0x55;
    (void)net_buf_append_bytes(b, &v, 1);
    *out_tx = b;
    return 0;
}

static edge_driver_ctx_t *fake_port_create(void *ctx, const char *protocol, uint32_t device_id) {
    (void)ctx;
    (void)protocol;
    g_fs.create_calls++;
    if (g_fs.create_fail || !g_fs.driver) return NULL;
    edge_driver_ctx_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->driver = g_fs.driver;
    d->device_id = device_id;
    if (d->driver->ctx_size > 0) {
        d->priv = calloc(1, d->driver->ctx_size);
        if (!d->priv) {
            free(d);
            return NULL;
        }
    }
    return d;
}

static void fake_port_destroy(edge_driver_ctx_t *session) {
    g_fs.destroy_calls++;
    if (!session) return;
    free(session->priv);
    free(session);
}

static const edge_driver_session_port_t k_fake_port = {
    .ctx = NULL,
    .create = fake_port_create,
    .destroy = fake_port_destroy,
};

static void _fake_reset(void) {
    memset(&g_fs, 0, sizeof(g_fs));
    memset(&g_fake_driver, 0, sizeof(g_fake_driver));
    g_fs.driver = &g_fake_driver;
    g_fs.slave_resp_byte = -1;
    g_fs.decode_rc = 0;
    g_fs.encode_rc = 0;
    g_fs.encode_byte = 0x11;
}

/* ------------------------------------------------------------------ */
/* Legacy request tests                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    int calls;
    int last_status;
    int result_present;
    pipe_msg_t last_result;
} legacy_cb_state_t;

static void legacy_cb(int status, const pipe_msg_t *result, void *user_data) {
    legacy_cb_state_t *st = (legacy_cb_state_t *)user_data;
    st->calls++;
    st->last_status = status;
    if (result) {
        st->result_present = 1;
        st->last_result = *result;
    } else {
        st->result_present = 0;
    }
}

typedef struct {
    int calls;
    int last_status;
} control_cb_state_t;

static void control_cb(int status, void *user_data) {
    control_cb_state_t *st = (control_cb_state_t *)user_data;
    st->calls++;
    st->last_status = status;
}

static void test_req_driver_legacy_native_paths(void **state) {
    (void)state;
    net_buf_pool_t *pool = net_buf_pool_new(8, 128, 0);
    assert_non_null(pool);
    _fake_reset();
    g_fake_driver.name = "FAKE";
    g_fake_driver.ctx_size = 8;
    g_fake_driver.on_init = fake_on_init;
    g_fake_driver.req_prepare = fake_prepare;
    g_fake_driver.req_prepare_control = fake_prepare_control;
    g_fake_driver.req_encode = fake_req_encode;
    g_fake_driver.req_decode = fake_req_decode;

    master_priv_t mpriv;
    memset(&mpriv, 0, sizeof(mpriv));
    mpriv.pool = pool;
    mpriv.bus_id = 3;
    mpriv.session_mgr = session_manager_create(&k_fake_port, 8, pool);
    assert_non_null(mpriv.session_mgr);

    uint8_t meta[2] = {0xA1, 0xA2};
    uint8_t desc[2] = {0xB1, 0xB2};
    legacy_cb_state_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    edge_req_t *req = req_legacy_driver_create("FAKE", 7, CMD_ACTION_READ, 42, 100, 5, 2.0, 0.0,
                                               meta, (uint32_t)sizeof(meta), desc, sizeof(desc),
                                               legacy_cb, &cbs);
    assert_non_null(req);
    assert_int_equal(req->ops->setup(req, &mpriv), 0);
    assert_int_equal(g_fs.create_calls, 1);
    assert_int_equal(g_fs.init_calls, 1);
    assert_int_equal(g_fs.prepare_calls, 1);
    assert_int_equal(g_fs.last_slave_id, 7);
    assert_int_equal(g_fs.last_point_id, 42);
    assert_ptr_equal(g_fs.last_meta, meta);
    assert_int_equal(g_fs.last_meta_len, (uint32_t)sizeof(meta));
    assert_ptr_equal(g_fs.last_desc, desc);
    assert_int_equal(g_fs.last_desc_len, sizeof(desc));
    assert_int_equal(g_fs.last_is_write, 0);
    assert_true(g_fs.last_value == 0.0);

    edge_driver_ctx_t *dctx = session_manager_get(mpriv.session_mgr, "FAKE", 7);
    assert_non_null(dctx);
    assert_ptr_equal(dctx->driver, &g_fake_driver);
    assert_int_equal(dctx->role, PROTOCOL_ROLE_MASTER);
    assert_ptr_equal(dctx->pool, pool);
    assert_int_equal(dctx->device_id, 7);

    net_buf_t *tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(req->ops->encode(req, tx), 0);
    assert_int_equal(tx->b.len, 1);
    assert_int_equal(tx->b.data[0], 0x11);
    assert_int_equal(g_fs.encode_calls, 1);
    assert_ptr_equal(g_fs.last_session, dctx->priv);
    assert_int_equal(g_fs.last_priv_encode_first, 0x5A);
    net_buf_unref(tx);

    net_buf_t *rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    uint8_t rb = 0x99;
    (void)net_buf_append_bytes(rx, &rb, 1);
    size_t consumed = 77;
    g_fs.decode_rc = EDGE_ERR_INCOMPLETE;
    g_fs.decode_consumed = 0;
    assert_int_equal(req->ops->decode(req, rx, &consumed), EDGE_ERR_INCOMPLETE);
    g_fs.decode_rc = -5;
    assert_int_equal(req->ops->decode(req, rx, &consumed), REQ_STATUS_ERROR);
    g_fs.decode_rc = 0;
    g_fs.decode_consumed = 1;
    g_fs.decode_value = 4.0;
    assert_int_equal(req->ops->decode(req, rx, &consumed), REQ_STATUS_DONE);
    assert_int_equal(consumed, 1);
    assert_int_equal(g_fs.decode_calls, 3);
    assert_ptr_equal(g_fs.last_session_decode, dctx->priv);
    req->ops->on_finish(req, 0);
    assert_int_equal(cbs.calls, 1);
    assert_int_equal(cbs.last_status, 0);
    assert_int_equal(cbs.result_present, 1);
    assert_int_equal(cbs.last_result.tag_id, 100);
    assert_int_equal(cbs.last_result.device_id, 5);
    assert_true(cbs.last_result.payload.val.f > 7.999 && cbs.last_result.payload.val.f < 8.001);
    req->ops->on_finish(req, -3);
    assert_int_equal(cbs.calls, 1);
    req->ops->teardown(req);
    net_buf_unref(rx);

    legacy_cb_state_t cbs2;
    memset(&cbs2, 0, sizeof(cbs2));
    edge_req_t *req2 = req_legacy_driver_create("FAKE", 7, CMD_ACTION_WRITE, 43, 101, 0, 0.0, 5.5,
                                                NULL, 0, NULL, 0, legacy_cb, &cbs2);
    assert_non_null(req2);
    assert_int_equal(req2->ops->setup(req2, &mpriv), 0);
    assert_int_equal(g_fs.create_calls, 1);
    assert_int_equal(g_fs.prepare_calls, 2);
    assert_int_equal(g_fs.last_point_id, 43);
    assert_int_equal(g_fs.last_is_write, 1);
    assert_true(g_fs.last_value == 5.5);
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(req2->ops->encode(req2, tx), 0);
    net_buf_unref(tx);
    g_fs.decode_rc = 0;
    g_fs.decode_consumed = 1;
    g_fs.decode_value = 6.0;
    rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    (void)net_buf_append_bytes(rx, &rb, 1);
    assert_int_equal(req2->ops->decode(req2, rx, &consumed), REQ_STATUS_DONE);
    net_buf_unref(rx);
    req2->ops->on_finish(req2, 0);
    assert_int_equal(cbs2.calls, 1);
    assert_int_equal(cbs2.result_present, 0);
    req2->ops->on_finish(req2, -1);
    assert_int_equal(cbs2.calls, 1);
    req2->ops->teardown(req2);

    session_manager_destroy(mpriv.session_mgr);
    assert_int_equal(g_fs.destroy_calls, 1);
    net_buf_pool_unref(pool);
}

static void test_req_driver_legacy_control_and_error_paths(void **state) {
    (void)state;
    net_buf_pool_t *pool = net_buf_pool_new(8, 128, 0);
    assert_non_null(pool);
    _fake_reset();
    g_fake_driver.name = "CTRL";
    g_fake_driver.req_prepare_control = fake_prepare_control;
    g_fake_driver.req_encode = fake_req_encode;
    g_fake_driver.req_decode = fake_req_decode;

    master_priv_t mpriv;
    memset(&mpriv, 0, sizeof(mpriv));
    mpriv.pool = pool;
    mpriv.session_mgr = session_manager_create(&k_fake_port, 8, pool);
    assert_non_null(mpriv.session_mgr);

    uint8_t meta[2] = {1, 2};
    uint8_t cdesc[3] = {9, 8, 7};
    uint8_t big[129];
    memset(big, 0, sizeof(big));
    control_cb_state_t ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    assert_null(req_legacy_control_create("CTRL", 7, NULL, 0, NULL, 0, control_cb, &ctrl));
    assert_null(req_legacy_control_create("CTRL", 7, NULL, 0, cdesc, 0, control_cb, &ctrl));
    assert_null(req_legacy_control_create("CTRL", 7, NULL, 0, big, sizeof(big), control_cb, &ctrl));
    assert_null(req_legacy_control_create(NULL, 7, NULL, 0, cdesc, sizeof(cdesc), control_cb, &ctrl));
    assert_null(req_legacy_driver_create(NULL, 7, CMD_ACTION_READ, 1, 2, 3, 1.0, 0.0, NULL, 0, NULL,
                                         0, NULL, NULL));
    assert_int_equal(ctrl.calls, 0);

    edge_req_t *creq = req_legacy_control_create("CTRL", 7, meta, 2, cdesc, 3, control_cb, &ctrl);
    assert_non_null(creq);
    assert_int_equal(creq->ops->setup(creq, &mpriv), 0);
    assert_int_equal(g_fs.ctrl_calls, 1);
    assert_int_equal(g_fs.ctrl_len, 3);
    assert_memory_equal(g_fs.ctrl_bytes, cdesc, 3);
    assert_int_equal(g_fs.ctrl_priv_first, 0);
    assert_ptr_equal(g_fs.last_meta, meta);
    assert_int_equal(g_fs.last_meta_len, 2);
    edge_driver_ctx_t *dctx = session_manager_get(mpriv.session_mgr, "CTRL", 7);
    assert_non_null(dctx);

    net_buf_t *tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(creq->ops->encode(creq, tx), 0);
    assert_int_equal(tx->b.len, 1);
    assert_int_equal(g_fs.last_priv_encode_first, 0x6B);
    assert_ptr_equal(g_fs.last_session, dctx->priv);
    net_buf_unref(tx);

    net_buf_t *rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    uint8_t b = 0x42;
    (void)net_buf_append_bytes(rx, &b, 1);
    size_t consumed = 0;
    g_fs.decode_rc = 0;
    g_fs.decode_consumed = 1;
    g_fs.decode_value = 99.0;
    assert_int_equal(creq->ops->decode(creq, rx, &consumed), REQ_STATUS_DONE);
    assert_int_equal(ctrl.calls, 0);
    creq->ops->on_finish(creq, 0);
    assert_int_equal(ctrl.calls, 1);
    assert_int_equal(ctrl.last_status, 0);
    creq->ops->on_finish(creq, -1);
    assert_int_equal(ctrl.calls, 1);
    creq->ops->teardown(creq);
    net_buf_unref(rx);

    /* Control prepare failure. */
    g_fs.ctrl_rc = -1;
    creq = req_legacy_control_create("CTRL", 7, meta, 2, cdesc, 3, control_cb, &ctrl);
    assert_non_null(creq);
    assert_int_equal(creq->ops->setup(creq, &mpriv), -1);
    creq->ops->teardown(creq);
    g_fs.ctrl_rc = 0;

    /* Control action passed through the generic constructor without a descriptor. */
    legacy_cb_state_t cb;
    memset(&cb, 0, sizeof(cb));
    creq = req_legacy_driver_create("CTRL", 7, CMD_ACTION_CONTROL, 0, 0, 7, 1.0, 0.0, meta, 2,
                                    NULL, 0, legacy_cb, &cb);
    assert_non_null(creq);
    assert_int_equal(creq->ops->setup(creq, &mpriv), -1);
    creq->ops->teardown(creq);

    /* Driver without req_prepare_control must fail closed. */
    g_fake_driver.req_prepare_control = NULL;
    creq = req_legacy_control_create("NOCTRL", 7, meta, 2, cdesc, 3, control_cb, &ctrl);
    assert_non_null(creq);
    assert_int_equal(creq->ops->setup(creq, &mpriv), -1);
    creq->ops->teardown(creq);
    g_fake_driver.req_prepare_control = fake_prepare_control;

    /* Control encode without req_encode. */
    g_fake_driver.req_encode = NULL;
    creq = req_legacy_control_create("CTRL", 7, meta, 2, cdesc, 3, control_cb, &ctrl);
    assert_non_null(creq);
    assert_int_equal(creq->ops->setup(creq, &mpriv), 0);
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(creq->ops->encode(creq, tx), REQ_STATUS_ERROR);
    net_buf_unref(tx);
    creq->ops->teardown(creq);
    g_fake_driver.req_encode = fake_req_encode;

    /* Unset request context fails encode/decode. */
    edge_req_t *raw = req_legacy_driver_create("CTRL", 7, CMD_ACTION_READ, 1, 2, 3, 1.0, 0.0, NULL,
                                               0, NULL, 0, legacy_cb, &cb);
    assert_non_null(raw);
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(raw->ops->encode(raw, tx), REQ_STATUS_ERROR);
    net_buf_unref(tx);
    rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    assert_int_equal(raw->ops->decode(raw, rx, &consumed), REQ_STATUS_ERROR);
    net_buf_unref(rx);
    raw->ops->teardown(raw);

    /* Request-native driver without req_prepare: encode/decode fail closed. */
    g_fake_driver.req_prepare = NULL;
    g_fake_driver.req_prepare_control = NULL;
    edge_req_t *nr = req_legacy_driver_create("NOREADY", 9, CMD_ACTION_READ, 5, 6, 7, 1.0, 0.0, NULL,
                                              0, NULL, 0, legacy_cb, &cb);
    assert_non_null(nr);
    assert_int_equal(nr->ops->setup(nr, &mpriv), 0);
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(nr->ops->encode(nr, tx), REQ_STATUS_ERROR);
    net_buf_unref(tx);
    rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    assert_int_equal(nr->ops->decode(nr, rx, &consumed), REQ_STATUS_ERROR);
    net_buf_unref(rx);
    nr->ops->teardown(nr);

    /* Session create failure propagates from setup. */
    g_fs.create_fail = 1;
    edge_req_t *nf = req_legacy_driver_create("NOCREATE", 9, CMD_ACTION_READ, 5, 6, 7, 1.0, 0.0,
                                              NULL, 0, NULL, 0, legacy_cb, &cb);
    assert_non_null(nf);
    assert_int_equal(nf->ops->setup(nf, &mpriv), -1);
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(nf->ops->encode(nf, tx), REQ_STATUS_ERROR);
    net_buf_unref(tx);
    rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    assert_int_equal(nf->ops->decode(nf, rx, &consumed), REQ_STATUS_ERROR);
    net_buf_unref(rx);
    nf->ops->teardown(nf);
    g_fs.create_fail = 0;

    session_manager_destroy(mpriv.session_mgr);
    net_buf_pool_unref(pool);
}

static void test_req_driver_legacy_legacy_paths(void **state) {
    (void)state;
    net_buf_pool_t *pool = net_buf_pool_new(8, 128, 0);
    assert_non_null(pool);
    _fake_reset();
    g_fake_driver.name = "LEG";
    g_fake_driver.encode_request = fake_encode_request;
    g_fake_driver.encode_write = fake_encode_write;
    g_fake_driver.decode_response = fake_decode_response;

    master_priv_t mpriv;
    memset(&mpriv, 0, sizeof(mpriv));
    mpriv.pool = pool;
    mpriv.session_mgr = session_manager_create(&k_fake_port, 8, pool);
    assert_non_null(mpriv.session_mgr);

    uint8_t desc[1] = {1};
    legacy_cb_state_t cb1;
    memset(&cb1, 0, sizeof(cb1));
    edge_req_t *r1 = req_legacy_driver_create("LEG", 3, CMD_ACTION_READ, 42, 100, 0, 1.0, 0.0, NULL,
                                              0, desc, sizeof(desc), legacy_cb, &cb1);
    assert_non_null(r1);
    assert_int_equal(r1->ops->setup(r1, &mpriv), 0);
    assert_int_equal(g_fs.create_calls, 1);
    assert_int_equal(g_fs.prepare_calls, 0);

    legacy_cb_state_t cb1b;
    memset(&cb1b, 0, sizeof(cb1b));
    edge_req_t *r1b = req_legacy_driver_create("LEG", 3, CMD_ACTION_READ, 42, 100, 0, 1.0, 0.0,
                                               NULL, 0, NULL, 0, legacy_cb, &cb1b);
    assert_non_null(r1b);
    assert_int_equal(r1b->ops->setup(r1b, &mpriv), 0);
    assert_int_equal(g_fs.create_calls, 1);

    legacy_cb_state_t cb2;
    memset(&cb2, 0, sizeof(cb2));
    edge_req_t *r2 = req_legacy_driver_create("LEG", 3, CMD_ACTION_WRITE, 43, 101, 0, 1.0, 5.5,
                                              NULL, 0, NULL, 0, legacy_cb, &cb2);
    assert_non_null(r2);
    assert_int_equal(r2->ops->setup(r2, &mpriv), 0);
    assert_int_equal(g_fs.create_calls, 1);

    g_fs.legacy_encode_rc = 0;
    g_fs.encode_byte = 0x22;
    net_buf_t *tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(r1->ops->encode(r1, tx), 0);
    assert_int_equal(g_fs.encode_req_calls, 1);
    assert_int_equal(g_fs.legacy_tag, 42);
    assert_int_equal(g_fs.legacy_tag_count, 1);
    assert_int_equal(tx->b.len, 1);
    assert_int_equal(tx->b.data[0], 0x22);
    net_buf_unref(tx);

    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(r2->ops->encode(r2, tx), 0);
    assert_int_equal(g_fs.encode_write_calls, 1);
    assert_int_equal(g_fs.legacy_tag, 43);
    assert_true(g_fs.last_write_value == 5.5);
    net_buf_unref(tx);

    g_fs.legacy_encode_rc = -1;
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(r2->ops->encode(r2, tx), -1);
    net_buf_unref(tx);
    g_fs.legacy_encode_rc = 0;

    g_fake_driver.encode_request = NULL;
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(r1->ops->encode(r1, tx), REQ_STATUS_ERROR);
    net_buf_unref(tx);
    g_fake_driver.encode_request = fake_encode_request;

    g_fake_driver.encode_write = NULL;
    tx = net_buf_alloc(pool, 0);
    assert_non_null(tx);
    assert_int_equal(r2->ops->encode(r2, tx), REQ_STATUS_ERROR);
    net_buf_unref(tx);
    g_fake_driver.encode_write = fake_encode_write;

    net_buf_t *rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    uint8_t b = 0x33;
    (void)net_buf_append_bytes(rx, &b, 1);
    size_t consumed = 0;

    g_fs.legacy_decode_rc = 0;
    g_fs.legacy_msg_count = 1;
    g_fs.resp_tag = 99;
    g_fs.decode_value = 7.5;
    g_fs.decode_consumed = 1;
    assert_int_equal(r1->ops->decode(r1, rx, &consumed), EDGE_ERR_INCOMPLETE);
    g_fs.resp_tag = 42;
    assert_int_equal(r1->ops->decode(r1, rx, &consumed), REQ_STATUS_DONE);
    assert_int_equal(consumed, 1);
    assert_int_equal(g_fs.last_session_state, 42);
    r1->ops->on_finish(r1, 0);
    assert_int_equal(cb1.calls, 1);
    assert_int_equal(cb1.last_status, 0);
    assert_int_equal(cb1.result_present, 1);
    assert_int_equal(cb1.last_result.tag_id, 42);
    assert_int_equal(cb1.last_result.device_id, 0);
    assert_true(cb1.last_result.payload.val.f > 7.49 && cb1.last_result.payload.val.f < 7.51);
    r1->ops->on_finish(r1, -1);
    assert_int_equal(cb1.calls, 1);

    assert_int_equal(r1b->ops->decode(r1b, rx, &consumed), REQ_STATUS_DONE);
    r1b->ops->on_finish(r1b, CMD_STATUS_TIMEOUT);
    assert_int_equal(cb1b.calls, 1);
    assert_int_equal(cb1b.last_status, CMD_STATUS_TIMEOUT);
    assert_int_equal(cb1b.result_present, 0);

    g_fs.legacy_decode_rc = EDGE_ERR_INCOMPLETE;
    assert_int_equal(r1->ops->decode(r1, rx, &consumed), EDGE_ERR_INCOMPLETE);
    g_fs.legacy_decode_rc = -3;
    assert_int_equal(r1->ops->decode(r1, rx, &consumed), REQ_STATUS_ERROR);

    g_fs.legacy_decode_rc = 0;
    g_fs.legacy_msg_count = 0;
    assert_int_equal(r2->ops->decode(r2, rx, &consumed), REQ_STATUS_DONE);
    assert_int_equal(r1->ops->decode(r1, rx, &consumed), REQ_STATUS_ERROR);
    r2->ops->on_finish(r2, 0);
    assert_int_equal(cb2.calls, 1);
    assert_int_equal(cb2.result_present, 0);
    r2->ops->on_finish(r2, CMD_STATUS_IO_ERROR);
    assert_int_equal(cb2.calls, 1);

    g_fake_driver.decode_response = NULL;
    assert_int_equal(r1->ops->decode(r1, rx, &consumed), REQ_STATUS_ERROR);
    g_fake_driver.decode_response = fake_decode_response;

    r1->ops->teardown(r1);
    r1b->ops->teardown(r1b);
    r2->ops->teardown(r2);
    net_buf_unref(rx);
    session_manager_destroy(mpriv.session_mgr);
    assert_int_equal(g_fs.destroy_calls, 1);
    net_buf_pool_unref(pool);
}

/* ------------------------------------------------------------------ */
/* Orchestrator / engine / passthrough helpers                         */
/* ------------------------------------------------------------------ */

typedef struct {
    uv_loop_t *loop;
    int publish_calls;
    uint32_t last_tag;
    double last_val;
} fake_bus_t;

static edge_loop_t *fake_get_loop(void *ctx) {
    fake_bus_t *b = (fake_bus_t *)ctx;
    return (edge_loop_t *)(void *)b->loop;
}

static int fake_publish(void *ctx, const PipeMsg *msg) {
    fake_bus_t *b = (fake_bus_t *)ctx;
    b->publish_calls++;
    if (msg) {
        b->last_tag = msg->tag_id;
        b->last_val = msg->payload.val.f;
    }
    return 0;
}

typedef struct {
    io_handle_t handle;
    int writes;
    uint8_t last[64];
    size_t last_len;
    int write_rc;
    int enable_read_calls;
    bool last_enable;
    int ioctl_calls;
    int flush_calls;
    int discard_calls;
    int destroy_calls;
} fake_io_t;

static int fio_write_async(io_handle_t *h, net_buf_t *buf) {
    fake_io_t *f = (fake_io_t *)h;
    (void)buf;
    f->writes++;
    size_t n = buf ? (size_t)buf->b.len : 0;
    if (n > sizeof(f->last)) n = sizeof(f->last);
    if (buf && n > 0) memcpy(f->last, buf->b.data, n);
    f->last_len = n;
    return f->write_rc;
}

static int fio_enable_read(io_handle_t *h, bool enable) {
    fake_io_t *f = (fake_io_t *)h;
    f->enable_read_calls++;
    f->last_enable = enable;
    return 0;
}

static int fio_ioctl(io_handle_t *h, int cmd, void *arg) {
    (void)arg;
    fake_io_t *f = (fake_io_t *)h;
    f->ioctl_calls++;
    if (cmd == IO_CTL_FLUSH) f->flush_calls++;
    if (cmd == IO_CTL_DISCARD_RX) f->discard_calls++;
    return 0;
}

static void fio_destroy(io_handle_t *h) { ((fake_io_t *)h)->destroy_calls++; }

static const io_ops_t k_fake_io_ops = {
    .enable_read = fio_enable_read,
    .write_async = fio_write_async,
    .ioctl = fio_ioctl,
    .destroy = fio_destroy,
};

static void _fio_init(fake_io_t *f) {
    memset(f, 0, sizeof(*f));
    f->handle.ops = &k_fake_io_ops;
}

typedef struct {
    int setup_rc;
    int encode_rc;
    int encode_len;
    int encode_calls;
    int encode_fail_on_call;
    int decode_mode;
    int decode_calls;
    int decode_rc;
    size_t decode_consumed;
    int finish_calls;
    int finish_status;
} creq_state_t;

static int creq_setup(edge_req_t *req, void *ctx) {
    (void)ctx;
    creq_state_t *st = (creq_state_t *)req->priv_data;
    return st ? st->setup_rc : -1;
}

static int creq_encode(edge_req_t *req, net_buf_t *buf) {
    creq_state_t *st = (creq_state_t *)req->priv_data;
    st->encode_calls++;
    if (st->encode_fail_on_call > 0 && st->encode_calls >= st->encode_fail_on_call) return -1;
    if (st->encode_rc == 0 && st->encode_len > 0) {
        uint8_t tmp[16];
        size_t n = (size_t)st->encode_len;
        if (n > sizeof(tmp)) n = sizeof(tmp);
        uint8_t fill = (uint8_t)((st->encode_calls == 1) ? 0xAB : 0xCD);
        memset(tmp, fill, n);
        (void)net_buf_append_bytes(buf, tmp, n);
    }
    return st->encode_rc;
}

static int creq_decode(edge_req_t *req, net_buf_t *buf, size_t *consumed) {
    (void)buf;
    creq_state_t *st = (creq_state_t *)req->priv_data;
    st->decode_calls++;
    if (st->decode_mode == 1) {
        if (st->decode_calls == 1 || st->decode_calls == 3) {
            *consumed = 0;
            return EDGE_ERR_INCOMPLETE;
        }
        if (st->decode_calls == 2) {
            *consumed = 1;
            return REQ_STATUS_CONTINUE;
        }
        *consumed = 2;
        return REQ_STATUS_DONE;
    }
    if (st->decode_mode == 2) {
        if (st->decode_calls == 1) {
            *consumed = 0;
            return REQ_STATUS_CONTINUE;
        }
        *consumed = 0;
        return REQ_STATUS_ERROR;
    }
    *consumed = st->decode_consumed;
    return st->decode_rc;
}

static void creq_on_finish(edge_req_t *req, int status) {
    creq_state_t *st = (creq_state_t *)req->priv_data;
    st->finish_calls++;
    st->finish_status = status;
}

static void creq_teardown(edge_req_t *req) { (void)req; }

static const request_ops_t k_creq_ops = {
    .setup = creq_setup,
    .encode = creq_encode,
    .decode = creq_decode,
    .teardown = creq_teardown,
    .on_finish = creq_on_finish,
};

static const request_ops_t k_ops_no_decode = {
    .setup = creq_setup,
    .encode = creq_encode,
    .teardown = creq_teardown,
    .on_finish = creq_on_finish,
};

typedef struct {
    int calls;
    int last_status;
} cmd_done_t;

static void cmd_on_complete(cmd_msg_t *msg, int status) {
    cmd_done_t *d = (cmd_done_t *)msg->user_data;
    if (d) {
        d->calls++;
        d->last_status = status;
    }
}

static void _cmd_init(cmd_msg_t *cmd, edge_req_t *req, uint32_t timeout_ms, cmd_done_t *done) {
    memset(cmd, 0, sizeof(*cmd));
    cmd->action = CMD_ACTION_READ;
    cmd->timeout_ms = timeout_ms;
    snprintf(cmd->req_id, sizeof(cmd->req_id), "test-req");
    cmd->req = req;
    cmd->user_data = done;
    cmd->on_complete = cmd_on_complete;
}

static void _drain_loop(uv_loop_t *loop) {
    for (int i = 0; i < 2000 && uv_loop_alive(loop); i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
}

static void _feed_rx(fake_io_t *fio, net_buf_pool_t *pool, const void *data, size_t len) {
    net_buf_t *rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    if (len > 0) (void)net_buf_append_bytes(rx, data, len);
    fio->handle.cb(&fio->handle, IO_EVENT_RX, rx, fio->handle.user_data);
    net_buf_unref(rx);
}

static int slave_guard_validate(void *ctx, uint32_t tag_id, double value) {
    int *checks = (int *)ctx;
    (void)value;
    (*checks)++;
    return (tag_id == 10) ? -1 : 0;
}

static int direct_execute_cb(void *ctx, int bus_id, cmd_msg_t *cmd) {
    (void)bus_id;
    bus_engine_t *eng = (bus_engine_t *)ctx;
    if (!eng || !eng->run_command) return -1;
    eng->run_command(eng, cmd);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Master engine paths                                                 */
/* ------------------------------------------------------------------ */

static void test_master_engine_success_continue_and_error_paths(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    bus_orchestrator_t *orch = bus_orchestrator_create_in(&storage, &bport, arb, NULL, 2, 8, 5120);
    assert_non_null(orch);
    assert_int_equal(bus_orchestrator_setup_master(orch, 0, "MASTER", 1), 0);
    fake_io_t fio;
    _fio_init(&fio);
    assert_int_equal(bus_orchestrator_attach_io(orch, 0, &fio.handle), 0);
    arbiter_resume(arb);
    net_buf_pool_t *pool = bus_orchestrator_get_pool(orch);

    /* (1) Single-frame success. */
    creq_state_t st;
    memset(&st, 0, sizeof(st));
    st.encode_len = 1;
    st.decode_rc = REQ_STATUS_DONE;
    st.decode_consumed = 2;
    edge_req_t req = {.ops = &k_creq_ops, .priv_data = &st};
    cmd_done_t done;
    memset(&done, 0, sizeof(done));
    cmd_msg_t *cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req, 1000, &done);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(fio.writes, 1);
    assert_int_equal(fio.last_len, 1);
    assert_int_equal(fio.last[0], 0xAB);
    assert_true(fio.last_enable);
    assert_int_equal(st.encode_calls, 1);
    assert_int_equal(st.decode_calls, 0);
    uint8_t two[2] = {0x01, 0x02};
    _feed_rx(&fio, pool, two, sizeof(two));
    assert_int_equal(st.decode_calls, 1);
    assert_int_equal(st.finish_calls, 1);
    assert_int_equal(st.finish_status, CMD_STATUS_SUCCESS);
    assert_int_equal(done.calls, 1);
    assert_int_equal(done.last_status, CMD_STATUS_SUCCESS);
    assert_false(fio.last_enable);
    assert_true(fio.flush_calls >= 1);
    assert_true(fio.discard_calls >= 1);

    /* (2) CONTINUE re-encodes, re-arms the timer, and keeps current_cmd. */
    memset(&st, 0, sizeof(st));
    st.encode_len = 1;
    st.decode_mode = 1;
    edge_req_t req2 = {.ops = &k_creq_ops, .priv_data = &st};
    cmd_done_t done2;
    memset(&done2, 0, sizeof(done2));
    fio.writes = 0;
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req2, 1000, &done2);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(fio.writes, 1);
    uint8_t x1 = 0x58;
    uint8_t x2 = 0x59;
    uint8_t x3 = 0x5A;
    uint8_t x4 = 0x5B;
    _feed_rx(&fio, pool, &x1, 1);
    assert_int_equal(st.decode_calls, 1);
    assert_int_equal(st.encode_calls, 1);
    _feed_rx(&fio, pool, &x2, 1);
    assert_int_equal(st.decode_calls, 2);
    assert_int_equal(st.encode_calls, 2);
    assert_int_equal(fio.writes, 2);
    assert_int_equal(fio.last[0], 0xCD);
    assert_int_equal(st.finish_calls, 0);
    _feed_rx(&fio, pool, &x3, 1);
    assert_int_equal(st.decode_calls, 3);
    assert_int_equal(st.finish_calls, 0);
    _feed_rx(&fio, pool, &x4, 1);
    assert_int_equal(st.decode_calls, 4);
    assert_int_equal(st.finish_calls, 1);
    assert_int_equal(st.finish_status, CMD_STATUS_SUCCESS);
    assert_int_equal(done2.calls, 1);
    assert_int_equal(done2.last_status, CMD_STATUS_SUCCESS);

    /* (3) CONTINUE whose follow-up encode fails settles as PROTO_ERROR. */
    memset(&st, 0, sizeof(st));
    st.encode_len = 1;
    st.decode_mode = 2;
    st.encode_fail_on_call = 2;
    edge_req_t req3 = {.ops = &k_creq_ops, .priv_data = &st};
    cmd_done_t done3;
    memset(&done3, 0, sizeof(done3));
    fio.writes = 0;
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req3, 1000, &done3);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    _feed_rx(&fio, pool, &x1, 1);
    assert_int_equal(st.encode_calls, 2);
    assert_int_equal(fio.writes, 1);
    assert_int_equal(st.finish_calls, 1);
    assert_int_equal(st.finish_status, CMD_STATUS_PROTO_ERROR);
    assert_int_equal(done3.calls, 1);
    assert_int_equal(done3.last_status, CMD_STATUS_PROTO_ERROR);

    /* (4) Request ops missing decode. */
    creq_state_t st4;
    memset(&st4, 0, sizeof(st4));
    edge_req_t req4 = {.ops = &k_ops_no_decode, .priv_data = &st4};
    cmd_done_t done4;
    memset(&done4, 0, sizeof(done4));
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req4, 1000, &done4);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(st4.finish_calls, 1);
    assert_int_equal(st4.finish_status, CMD_STATUS_PROTO_ERROR);
    assert_int_equal(done4.calls, 1);
    assert_int_equal(done4.last_status, CMD_STATUS_PROTO_ERROR);

    /* (5) setup failure. */
    memset(&st4, 0, sizeof(st4));
    st4.setup_rc = -1;
    edge_req_t req5 = {.ops = &k_creq_ops, .priv_data = &st4};
    cmd_done_t done5;
    memset(&done5, 0, sizeof(done5));
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req5, 1000, &done5);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(st4.finish_calls, 1);
    assert_int_equal(st4.finish_status, CMD_STATUS_PROTO_ERROR);
    assert_int_equal(done5.last_status, CMD_STATUS_PROTO_ERROR);

    /* (6) encode failure. */
    memset(&st4, 0, sizeof(st4));
    st4.encode_rc = -1;
    edge_req_t req6 = {.ops = &k_creq_ops, .priv_data = &st4};
    cmd_done_t done6;
    memset(&done6, 0, sizeof(done6));
    fio.writes = 0;
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req6, 1000, &done6);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(st4.finish_calls, 1);
    assert_int_equal(st4.finish_status, CMD_STATUS_PROTO_ERROR);
    assert_int_equal(fio.writes, 0);

    /* (7) encode produced zero bytes. */
    memset(&st4, 0, sizeof(st4));
    edge_req_t req7 = {.ops = &k_creq_ops, .priv_data = &st4};
    cmd_done_t done7;
    memset(&done7, 0, sizeof(done7));
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req7, 1000, &done7);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(st4.finish_calls, 1);
    assert_int_equal(st4.finish_status, CMD_STATUS_PROTO_ERROR);
    assert_int_equal(fio.writes, 0);

    /* (8) write_async failure settles synchronously. */
    memset(&st4, 0, sizeof(st4));
    st4.encode_len = 1;
    edge_req_t req8 = {.ops = &k_creq_ops, .priv_data = &st4};
    cmd_done_t done8;
    memset(&done8, 0, sizeof(done8));
    fio.write_rc = -1;
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req8, 1000, &done8);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(st4.finish_calls, 1);
    assert_int_equal(st4.finish_status, CMD_STATUS_PROTO_ERROR);
    assert_int_equal(done8.calls, 1);
    assert_int_equal(done8.last_status, CMD_STATUS_PROTO_ERROR);
    fio.write_rc = 0;

    /* (9) NULL request completes with IO_ERROR. */
    cmd_done_t done9;
    memset(&done9, 0, sizeof(done9));
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, NULL, 1000, &done9);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    assert_int_equal(done9.calls, 1);
    assert_int_equal(done9.last_status, CMD_STATUS_IO_ERROR);

    /* (10) RX chunk larger than the accumulator is dropped. */
    uint8_t *big = malloc(5000);
    assert_non_null(big);
    memset(big, 0x11, 5000);
    _feed_rx(&fio, pool, big, 5000);
    free(big);

    bus_orchestrator_destroy(orch);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_master_engine_timeout_and_disconnected_paths(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    bus_orchestrator_t *orch = bus_orchestrator_create_in(&storage, &bport, arb, NULL, 2, 8, 5120);
    assert_non_null(orch);
    assert_int_equal(bus_orchestrator_setup_master(orch, 0, "MASTER", 1), 0);
    assert_int_equal(bus_orchestrator_setup_master(orch, 1, "MASTER", 2), 0);
    fake_io_t fio;
    _fio_init(&fio);
    assert_int_equal(bus_orchestrator_attach_io(orch, 0, &fio.handle), 0);
    arbiter_resume(arb);

    /* Engine timer timeout (arbiter deadline pushed out to avoid its scan). */
    creq_state_t st;
    memset(&st, 0, sizeof(st));
    st.encode_len = 1;
    st.decode_rc = REQ_STATUS_DONE;
    st.decode_consumed = 1;
    edge_req_t req = {.ops = &k_creq_ops, .priv_data = &st};
    cmd_done_t done;
    memset(&done, 0, sizeof(done));
    cmd_msg_t *cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req, 20, &done);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    cmd->deadline_ns = uv_hrtime() + 60000000000ULL;
    for (int i = 0; i < 500 && st.finish_calls == 0; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_int_equal(st.finish_calls, 1);
    assert_int_equal(st.finish_status, CMD_STATUS_TIMEOUT);
    assert_int_equal(done.calls, 1);
    assert_int_equal(done.last_status, CMD_STATUS_TIMEOUT);
    assert_false(fio.last_enable);
    assert_true(fio.flush_calls >= 1);
    assert_true(fio.discard_calls >= 1);

    /* Disconnected bus: request on_finish runs once per command and logs once. */
    creq_state_t st_d;
    memset(&st_d, 0, sizeof(st_d));
    edge_req_t req_d = {.ops = &k_creq_ops, .priv_data = &st_d};
    cmd_done_t done_d1;
    memset(&done_d1, 0, sizeof(done_d1));
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req_d, 1000, &done_d1);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 1, cmd), 0);
    assert_int_equal(st_d.finish_calls, 1);
    assert_int_equal(st_d.finish_status, CMD_STATUS_IO_ERROR);
    assert_int_equal(done_d1.calls, 1);
    assert_int_equal(done_d1.last_status, CMD_STATUS_IO_ERROR);

    cmd_done_t done_d2;
    memset(&done_d2, 0, sizeof(done_d2));
    st_d.finish_calls = 0;
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req_d, 1000, &done_d2);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 1, cmd), 0);
    assert_int_equal(st_d.finish_calls, 1);
    assert_int_equal(st_d.finish_status, CMD_STATUS_IO_ERROR);
    assert_int_equal(done_d2.calls, 1);
    assert_int_equal(done_d2.last_status, CMD_STATUS_IO_ERROR);

    bus_orchestrator_destroy(orch);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_master_engine_stale_settlement_paths(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    net_buf_pool_t *pool = net_buf_pool_new(8, 256, 0);
    assert_non_null(pool);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    const edge_driver_session_port_t no_port = {0};
    bus_engine_t *eng = engine_create_master(&no_port, 0, "DIRECT", 1, &loop, arb, &bport, pool);
    assert_non_null(eng);
    fake_io_t fio;
    _fio_init(&fio);
    eng->attach(eng, &fio.handle);
    arb_executor_ops_t eops = {.ctx = eng, .execute = direct_execute_cb};
    arbiter_set_executor(arb, eops);
    arbiter_resume(arb);

    /* Stale engine timeout after the arbiter already settled and freed cmd. */
    creq_state_t st;
    memset(&st, 0, sizeof(st));
    st.encode_len = 1;
    st.decode_rc = REQ_STATUS_DONE;
    st.decode_consumed = 1;
    edge_req_t req = {.ops = &k_creq_ops, .priv_data = &st};
    cmd_done_t done;
    memset(&done, 0, sizeof(done));
    cmd_msg_t *cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req, 25, &done);
    assert_int_equal(arbiter_submit_cmd(arb, 0, cmd), 0);
    assert_int_equal(fio.writes, 1);
    assert_int_equal(fio.enable_read_calls, 1);
    assert_true(fio.last_enable);
    cmd->deadline_ns = 1;
    assert_int_equal(arbiter_check_timeouts(arb), 1);
    assert_int_equal(done.calls, 1);
    assert_int_equal(done.last_status, CMD_STATUS_TIMEOUT);
    int before = fio.enable_read_calls;
    for (int i = 0; i < 500 && fio.enable_read_calls == before; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_true(fio.enable_read_calls > before);
    assert_false(fio.last_enable);
    assert_int_equal(st.finish_calls, 0);

    /* Stale completion delivered on IO_EVENT_ERROR. */
    creq_state_t st2;
    memset(&st2, 0, sizeof(st2));
    st2.encode_len = 1;
    st2.decode_rc = REQ_STATUS_DONE;
    st2.decode_consumed = 1;
    edge_req_t req2 = {.ops = &k_creq_ops, .priv_data = &st2};
    cmd_done_t done2;
    memset(&done2, 0, sizeof(done2));
    cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, &req2, 1000, &done2);
    assert_int_equal(arbiter_submit_cmd(arb, 0, cmd), 0);
    /* Previous timeout leaves an arbiter recovery window; pump until cmd2 dispatches. */
    for (int i = 0; i < 500 && fio.writes < 2; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_int_equal(fio.writes, 2);
    cmd->deadline_ns = 1;
    assert_int_equal(arbiter_check_timeouts(arb), 1);
    int before2 = fio.enable_read_calls;
    fio.handle.cb(&fio.handle, IO_EVENT_ERROR, NULL, fio.handle.user_data);
    assert_true(fio.enable_read_calls > before2);
    assert_false(fio.last_enable);
    assert_int_equal(st2.finish_calls, 0);

    eng->detach(eng);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    net_buf_pool_unref(pool);
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* ------------------------------------------------------------------ */
/* Slave engine paths                                                  */
/* ------------------------------------------------------------------ */

static void test_slave_engine_paths(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    _fake_reset();
    g_fake_driver.handle_rx = fake_handle_rx;
    g_fake_driver.on_tick = fake_on_tick;
    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    bus_orchestrator_t *orch =
        bus_orchestrator_create_in(&storage, &bport, arb, &k_fake_port, 2, 8, 1024);
    assert_non_null(orch);
    assert_int_equal(bus_orchestrator_setup_slave(orch, 1, "SLAVE", 5), 0);
    fake_io_t fio;
    _fio_init(&fio);
    assert_int_equal(bus_orchestrator_attach_io(orch, 1, &fio.handle), 0);
    arbiter_resume(arb);

    int guard_checks = 0;
    edge_io_guard_port_t guard = {.ctx = &guard_checks, .validate_telemetry = slave_guard_validate};
    bus_orchestrator_set_guard_port(orch, &guard);
    assert_ptr_equal(bus_orchestrator_get_guard_port(orch), &guard);

    g_fs.slave_rx_rc = 0;
    g_fs.slave_resp_byte = 0x77;
    g_fs.slave_msg_count = 2;
    g_fs.slave_msg_tag[0] = 10;
    g_fs.slave_msg_val[0] = 1.5;
    g_fs.slave_msg_tag[1] = 20;
    g_fs.slave_msg_val[1] = 2.5;
    net_buf_pool_t *pool = bus_orchestrator_get_pool(orch);
    uint8_t in_byte = 0x01;
    _feed_rx(&fio, pool, &in_byte, 1);
    assert_int_equal(g_fs.slave_rx_calls, 1);
    assert_int_equal(guard_checks, 2);
    assert_int_equal(bus.publish_calls, 1);
    assert_int_equal(bus.last_tag, 20);
    assert_true(bus.last_val == 2.5);
    assert_int_equal(fio.writes, 1);
    assert_int_equal(fio.last_len, 1);
    assert_int_equal(fio.last[0], 0x77);

    /* Oversized RX chunk is dropped before touching the accumulator. */
    net_buf_pool_t *bigpool = net_buf_pool_new(1, 12000, 0);
    assert_non_null(bigpool);
    net_buf_t *big = net_buf_alloc(bigpool, 0);
    assert_non_null(big);
    uint8_t *chunk = malloc(11000);
    assert_non_null(chunk);
    memset(chunk, 0x22, 11000);
    (void)net_buf_append_bytes(big, chunk, 11000);
    free(chunk);
    fio.handle.cb(&fio.handle, IO_EVENT_RX, big, fio.handle.user_data);
    net_buf_unref(big);
    net_buf_pool_unref(bigpool);
    assert_int_equal(g_fs.slave_rx_calls, 1);
    assert_int_equal(fio.writes, 1);

    /* Negative driver rc clears the response length and skips publishing. */
    g_fs.slave_rx_rc = -1;
    g_fs.slave_resp_byte = 0x88;
    g_fs.slave_msg_count = 1;
    _feed_rx(&fio, pool, &in_byte, 1);
    assert_int_equal(g_fs.slave_rx_calls, 2);
    assert_int_equal(fio.writes, 1);
    assert_int_equal(bus.publish_calls, 1);
    g_fs.slave_rx_rc = 0;

    /* Empty response: no write; empty async list: no publish. */
    g_fs.slave_resp_byte = -1;
    g_fs.slave_msg_count = 0;
    _feed_rx(&fio, pool, &in_byte, 1);
    assert_int_equal(g_fs.slave_rx_calls, 3);
    assert_int_equal(fio.writes, 1);
    assert_int_equal(bus.publish_calls, 1);

    /* Slave engine rejects submitted commands with IO_ERROR. */
    cmd_done_t done;
    memset(&done, 0, sizeof(done));
    cmd_msg_t *cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    _cmd_init(cmd, NULL, 100, &done);
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 1, cmd), 0);
    assert_int_equal(done.calls, 1);
    assert_int_equal(done.last_status, CMD_STATUS_IO_ERROR);

    /* Timer tick emits driver heartbeat frames via write_async. */
    int writes_before = fio.writes;
    g_fs.tick_emit = 1;
    for (int i = 0; i < 1500 && fio.writes == writes_before; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_true(fio.writes > writes_before);
    assert_int_equal(fio.last_len, 1);
    assert_int_equal(fio.last[0], 0x55);
    assert_true(g_fs.tick_calls >= 1);

    /* Reconnect/replace: attaching a different handle destroys the old one,
     * while re-attaching the same handle is an idempotent no-op. */
    fake_io_t fio2;
    _fio_init(&fio2);
    assert_int_equal(bus_orchestrator_attach_io(orch, 1, &fio2.handle), 0);
    assert_int_equal(fio.destroy_calls, 1);
    assert_int_equal(fio2.destroy_calls, 0);
    assert_ptr_equal(bus_orchestrator_get_io(orch, 1), &fio2.handle);
    assert_int_equal(bus_orchestrator_attach_io(orch, 1, &fio2.handle), 0);
    assert_int_equal(fio2.destroy_calls, 0);

    bus_orchestrator_destroy(orch);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_slave_rx_accumulator_compaction_and_error_recovery(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    _fake_reset();
    g_fake_driver.handle_rx = fake_handle_rx;
    net_buf_pool_t *pool = net_buf_pool_new(8, 256, 0);
    assert_non_null(pool);
    bus_engine_t *eng =
        engine_create_slave(&k_fake_port, 2, "SLAVE", 1, &loop, NULL, &bport, pool);
    assert_non_null(eng);
    fake_io_t fio1;
    fake_io_t fio2;
    _fio_init(&fio1);
    _fio_init(&fio2);
    eng->attach(eng, &fio1.handle);

    /* 300 one-byte frames must all be processed: consumed bytes are reclaimed. */
    g_fs.slave_consume_max = 1;
    g_fs.slave_resp_byte = -1;
    g_fs.slave_rx_rc = 0;
    for (int i = 0; i < 300; i++) {
        uint8_t b = (uint8_t)i;
        _feed_rx(&fio1, pool, &b, 1);
    }
    assert_int_equal(g_fs.slave_rx_calls, 300);
    assert_int_equal(fio1.writes, 0);

    /* Partial frames stay buffered; consumed leftovers move back to the start. */
    g_fs.slave_rx_calls = 0;
    g_fs.slave_consume_max = 0;
    g_fs.slave_frame_leave_tail = 1;
    uint8_t prev = 0;
    for (int i = 0; i < 300; i++) {
        uint8_t b = (uint8_t)(0x40 + i);
        _feed_rx(&fio1, pool, &b, 1);
        if (i == 0) {
            assert_int_equal(g_fs.slave_rx_last_len, 1);
        } else {
            assert_int_equal(g_fs.slave_rx_last_len, 2);
            assert_int_equal(g_fs.slave_rx_first_byte, prev);
        }
        prev = b;
    }
    assert_int_equal(g_fs.slave_rx_calls, 300);
    assert_int_equal(fio1.writes, 0);

    /* Link error discards the partial frame and detaches the handle. */
    uint8_t stale = 0x99;
    _feed_rx(&fio1, pool, &stale, 1);
    g_fs.slave_frame_leave_tail = 0;
    g_fs.slave_rx_calls = 0;
    fio1.handle.cb(&fio1.handle, IO_EVENT_ERROR, NULL, fio1.handle.user_data);
    uint8_t ignored = 0x77;
    _feed_rx(&fio1, pool, &ignored, 1);
    assert_int_equal(g_fs.slave_rx_calls, 0);

    /* Re-attach starts from a clean accumulator and routes output to the new handle. */
    eng->attach(eng, &fio2.handle);
    g_fs.slave_resp_byte = 0x5a;
    g_fs.slave_rx_rc = 0;
    uint8_t frame[2] = {0x01, 0x02};
    _feed_rx(&fio2, pool, frame, sizeof(frame));
    assert_int_equal(g_fs.slave_rx_calls, 1);
    assert_int_equal(g_fs.slave_rx_last_len, 2);
    assert_int_equal(fio2.writes, 1);
    assert_int_equal(fio2.last_len, 1);
    assert_int_equal(fio2.last[0], 0x5a);
    assert_int_equal(fio1.writes, 0);

    /* INCOMPLETE with consumed bytes: complete segment leaves the accumulator,
     * the unconsumed remainder stays for the next chunk. */
    g_fs.slave_resp_byte = -1;
    g_fs.slave_rx_rc = 0;
    g_fs.slave_rx_calls = 0;
    g_fs.slave_incomplete_calls = 1;
    g_fs.slave_incomplete_consume = 1;
    uint8_t pair[2] = {0xAB, 0xCD};
    _feed_rx(&fio2, pool, pair, sizeof(pair));
    assert_int_equal(g_fs.slave_rx_calls, 1);
    assert_int_equal(g_fs.slave_rx_last_len, 2);
    g_fs.slave_incomplete_calls = 1;
    g_fs.slave_incomplete_consume = 0;
    uint8_t next_byte = 0xEF;
    _feed_rx(&fio2, pool, &next_byte, 1);
    assert_int_equal(g_fs.slave_rx_calls, 2);
    assert_int_equal(g_fs.slave_rx_last_len, 2);
    assert_int_equal(g_fs.slave_rx_first_byte, 0xCD);
    g_fs.slave_incomplete_consume = 0;

    eng->detach(eng);
    _drain_loop(&loop);
    net_buf_pool_unref(pool);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_slave_engine_add_protocol(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    net_buf_pool_t *pool = net_buf_pool_new(8, 256, 0);
    assert_non_null(pool);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    _fake_reset();
    g_fake_driver.name = "SLAVE";
    bus_engine_t *eng =
        engine_create_slave(&k_fake_port, 2, NULL, 1, &loop, NULL, &bport, pool);
    assert_non_null(eng);
    assert_int_equal(g_fs.create_calls, 0);
    assert_int_equal(engine_slave_add_protocol(eng, "SLAVE", 5), 0);
    assert_int_equal(g_fs.create_calls, 1);
    eng->detach(eng);
    _drain_loop(&loop);
    net_buf_pool_unref(pool);
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* ------------------------------------------------------------------ */
/* Passthrough manager paths                                           */
/* ------------------------------------------------------------------ */

static uint16_t _pick_free_port_any(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(fd >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = 0;
    assert_int_equal(bind(fd, (struct sockaddr *)&addr, sizeof(addr)), 0);
    socklen_t len = sizeof(addr);
    assert_int_equal(getsockname(fd, (struct sockaddr *)&addr, &len), 0);
    uint16_t port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static int _connect_client(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(fd >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    int rc = -1;
    for (int i = 0; i < 200; i++) {
        rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
        if (rc == 0) break;
        uv_sleep(5);
    }
    assert_int_equal(rc, 0);
    struct timeval tv = {2, 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

static int _recv_until(uv_loop_t *loop, int fd, void *buf, size_t len, int max_ms) {
    for (int i = 0; i < max_ms; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        ssize_t n = recv(fd, buf, len, MSG_DONTWAIT);
        if (n > 0) return (int)n;
        if (n == 0) return 0;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -1;
        uv_sleep(1);
    }
    return -999;
}

static bool _wait_peer_closed(uv_loop_t *loop, int fd, int max_ms) {
    char b;
    for (int i = 0; i < max_ms; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        ssize_t n = recv(fd, &b, 1, MSG_DONTWAIT);
        if (n == 0) return true;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return true;
        uv_sleep(1);
    }
    return false;
}

static void test_passthrough_tunnel_and_reject_paths(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    bus_orchestrator_t *orch = bus_orchestrator_create_in(&storage, &bport, arb, NULL, 2, 8, 1024);
    assert_non_null(orch);
    fake_io_t fio;
    _fio_init(&fio);
    assert_int_equal(bus_orchestrator_attach_io(orch, 0, &fio.handle), 0);
    void (*orig_cb)(io_handle_t *, io_event_t, void *, void *) = fio.handle.cb;
    void *orig_user = fio.handle.user_data;

    uint16_t port = _pick_free_port_any();
    passthrough_mgr_t *mgr = passthrough_mgr_create(&loop, orch, arb);
    assert_non_null(mgr);
    passthrough_config_t cfg = {.port = port, .target_bus_id = 0};
    assert_int_equal(passthrough_mgr_start(mgr, &cfg, 1), 1);

    int fd = _connect_client(port);
    for (int i = 0; i < 1000 && fio.handle.cb == orig_cb; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_true(fio.handle.cb != orig_cb);

    /* Client -> hijacked IO. */
    assert_int_equal(send(fd, "PING", 4, 0), 4);
    for (int i = 0; i < 1000 && fio.writes == 0; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_int_equal(fio.writes, 1);
    assert_int_equal(fio.last_len, 4);
    assert_memory_equal(fio.last, "PING", 4);

    /* Hijacked IO -> client (uv_write completion releases the buffer). */
    net_buf_t *outbuf = net_buf_alloc(bus_orchestrator_get_pool(orch), 0);
    assert_non_null(outbuf);
    (void)net_buf_append_bytes(outbuf, "PONG", 4);
    fio.handle.cb(&fio.handle, IO_EVENT_TX_DONE, NULL, fio.handle.user_data);
    fio.handle.cb(&fio.handle, IO_EVENT_RX, outbuf, fio.handle.user_data);
    net_buf_unref(outbuf);
    char rbuf[16];
    int n = _recv_until(&loop, fd, rbuf, sizeof(rbuf), 1000);
    assert_int_equal(n, 4);
    assert_memory_equal(rbuf, "PONG", 4);
    for (int i = 0; i < 20; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_int_equal(fio.writes, 1);

    /* Second session is accepted into a temporary handle and rejected. */
    int fd2 = _connect_client(port);
    bool rejected = _wait_peer_closed(&loop, fd2, 1000);
    assert_true(rejected);
    for (int i = 0; i < 20; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    close(fd2);

    /* First session close restores IO ownership and exclusive hold. */
    close(fd);
    for (int i = 0; i < 1000 && (fio.handle.cb != orig_cb || fio.handle.user_data != orig_user);
         i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_true(fio.handle.cb == orig_cb);
    assert_ptr_equal(fio.handle.user_data, orig_user);

    passthrough_mgr_destroy(mgr);
    bus_orchestrator_destroy(orch);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_passthrough_no_io_reject_path(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    bus_orchestrator_t *orch = bus_orchestrator_create_in(&storage, &bport, arb, NULL, 1, 4, 256);
    assert_non_null(orch);
    uint16_t port = _pick_free_port_any();
    passthrough_mgr_t *mgr = passthrough_mgr_create(&loop, orch, arb);
    assert_non_null(mgr);
    passthrough_config_t cfg = {.port = port, .target_bus_id = 0};
    assert_int_equal(passthrough_mgr_start(mgr, &cfg, 1), 1);
    int fd = _connect_client(port);
    bool closed = _wait_peer_closed(&loop, fd, 1000);
    assert_true(closed);
    for (int i = 0; i < 20; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    close(fd);
    passthrough_mgr_destroy(mgr);
    bus_orchestrator_destroy(orch);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_passthrough_destroy_active_session(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    bus_orchestrator_t *orch = bus_orchestrator_create_in(&storage, &bport, arb, NULL, 1, 4, 256);
    assert_non_null(orch);
    fake_io_t fio;
    _fio_init(&fio);
    assert_int_equal(bus_orchestrator_attach_io(orch, 0, &fio.handle), 0);
    void (*orig_cb)(io_handle_t *, io_event_t, void *, void *) = fio.handle.cb;
    void *orig_user = fio.handle.user_data;

    uint16_t port = _pick_free_port_any();
    passthrough_mgr_t *mgr = passthrough_mgr_create(&loop, orch, arb);
    assert_non_null(mgr);
    passthrough_config_t cfg = {.port = port, .target_bus_id = 0};
    assert_int_equal(passthrough_mgr_start(mgr, &cfg, 1), 1);
    int fd = _connect_client(port);
    for (int i = 0; i < 1000 && fio.handle.cb == orig_cb; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(1);
    }
    assert_true(fio.handle.cb != orig_cb);

    passthrough_mgr_destroy(mgr);
    assert_true(fio.handle.cb == orig_cb);
    assert_ptr_equal(fio.handle.user_data, orig_user);
    close(fd);

    /* Exclusive hold is released: a normal command dispatches on the bus. */
    arbiter_resume(arb);
    cmd_msg_t *cmd = malloc(sizeof(*cmd));
    assert_non_null(cmd);
    memset(cmd, 0, sizeof(*cmd));
    cmd->action = CMD_ACTION_READ;
    cmd->timeout_ms = 100;
    cmd->priority = (uint8_t)ARBITER_PRIO_NORMAL;
    assert_int_equal(arbiter_submit_cmd(arb, 0, cmd), 0);
    arbiter_bus_status_t statuses[1];
    assert_int_equal(arbiter_get_statuses(arb, statuses, 1), 1);
    assert_true(statuses[0].is_busy);
    arbiter_on_io_done(arb, 0, cmd, CMD_STATUS_SUCCESS);

    bus_orchestrator_destroy(orch);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_passthrough_start_failure_paths(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    arbiter_t *arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    fake_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.loop = &loop;
    edge_bus_datahub_port_t bport = {
        .ctx = &bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    bus_orchestrator_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    bus_orchestrator_t *orch = bus_orchestrator_create_in(&storage, &bport, arb, NULL, 1, 4, 256);
    assert_non_null(orch);
    assert_int_equal(passthrough_mgr_start(NULL, NULL, 0), -1);
    passthrough_mgr_destroy(NULL);
    passthrough_mgr_t *mgr = passthrough_mgr_create(&loop, orch, arb);
    assert_non_null(mgr);
    assert_int_equal(passthrough_mgr_start(mgr, NULL, 0), -1);
    uint16_t port = _pick_free_port_any();
    passthrough_config_t cfgs[2] = {
        {.port = port, .target_bus_id = 0},
        {.port = port, .target_bus_id = 1},
    };
    assert_int_equal(passthrough_mgr_start(mgr, cfgs, 2), 1);
    passthrough_mgr_destroy(mgr);
    bus_orchestrator_destroy(orch);
    arbiter_destroy(arb);
    _drain_loop(&loop);
    assert_int_equal(uv_loop_close(&loop), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_req_driver_legacy_native_paths),
        cmocka_unit_test(test_req_driver_legacy_control_and_error_paths),
        cmocka_unit_test(test_req_driver_legacy_legacy_paths),
        cmocka_unit_test(test_master_engine_success_continue_and_error_paths),
        cmocka_unit_test(test_master_engine_timeout_and_disconnected_paths),
        cmocka_unit_test(test_master_engine_stale_settlement_paths),
        cmocka_unit_test(test_slave_engine_paths),
        cmocka_unit_test(test_slave_rx_accumulator_compaction_and_error_recovery),
        cmocka_unit_test(test_slave_engine_add_protocol),
        cmocka_unit_test(test_passthrough_tunnel_and_reject_paths),
        cmocka_unit_test(test_passthrough_no_io_reject_path),
        cmocka_unit_test(test_passthrough_destroy_active_session),
        cmocka_unit_test(test_passthrough_start_failure_paths),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
