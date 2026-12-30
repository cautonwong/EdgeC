/**
 * @file test_protocol_master_loopback.c
 * @brief 协议主站/从站驱动闭环：DLMS / DLT698 / Modbus RTU+TCP 地址过滤与广播
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dlms_codec.h"
#include "dlms_cosem.h"
#include "dlms_hdlc.h"
#include "dlt645_codec.h"
#include "dlt698_codec.h"
#include "driver_dlms.h"
#include "driver_dlt698.h"
#include "edge_driver.h"
#include "modbus_codec.h"
#include "net_buf.h"
#include "session_manager.h"

extern const edge_driver_t dlms_driver;
extern const edge_driver_t dlt698_driver;
extern const edge_driver_t modbus_rtu_driver;
extern const edge_driver_t modbus_tcp_driver;

/* ==================== DLMS loopback ==================== */

typedef struct {
    net_buf_pool_t pool;
    edge_driver_ctx_t master;
    edge_driver_ctx_t slave;
    uint8_t* master_buf;
    uint8_t* slave_buf;
    alignas(max_align_t) uint8_t master_req[REQ_DRV_PRIV_MAX];
    alignas(max_align_t) uint8_t slave_req[REQ_DRV_PRIV_MAX];
} dlms_loop_t;

typedef struct {
    int resolve_calls;
    double resolve_raw;
    int accept_calls;
    uint32_t accepted_point;
    double accepted_value;
} dlms_port_t;

static int dlms_test_resolve(void* ctx, uint32_t point_id, const void* desc, size_t desc_len,
                             edge_point_value_t* out) {
    (void)point_id;
    (void)desc;
    (void)desc_len;
    dlms_port_t* p = (dlms_port_t*)ctx;
    p->resolve_calls++;
    memset(out, 0, sizeof(*out));
    out->raw = (int32_t)p->resolve_raw;
    out->value = p->resolve_raw;
    out->width = 2;
    out->type = (uint8_t)DLMS_TYPE_UINT16;
    return 0;
}

static int dlms_test_accept(void* ctx, uint32_t point_id, double value) {
    dlms_port_t* p = (dlms_port_t*)ctx;
    p->accept_calls++;
    p->accepted_point = point_id;
    p->accepted_value = value;
    return 0;
}

static void dlms_loop_init(dlms_loop_t* l) {
    memset(l, 0, sizeof(*l));
    assert_int_equal(net_buf_pool_init(&l->pool, 32, 512, 0, NULL, NULL), 0);
    assert_true(dlms_driver.ctx_size > 0);
    l->master_buf = calloc(1, dlms_driver.ctx_size);
    l->slave_buf = calloc(1, dlms_driver.ctx_size);
    assert_non_null(l->master_buf);
    assert_non_null(l->slave_buf);

    l->master = (edge_driver_ctx_t){.driver = &dlms_driver,
                                    .priv = l->master_buf,
                                    .role = PROTOCOL_ROLE_MASTER,
                                    .pool = &l->pool};
    l->slave = (edge_driver_ctx_t){.driver = &dlms_driver,
                                   .priv = l->slave_buf,
                                   .role = PROTOCOL_ROLE_SLAVE,
                                   .pool = &l->pool};
    assert_int_equal(dlms_driver.on_init(&l->master), 0);
    assert_int_equal(dlms_driver.on_init(&l->slave), 0);
}

static void dlms_loop_fini(dlms_loop_t* l) {
    /* on_init 会复位 HDLC 并释放 last_tx_frame/reassembly_buf */
    (void)dlms_driver.on_init(&l->master);
    (void)dlms_driver.on_init(&l->slave);
    free(l->master_buf);
    free(l->slave_buf);
    net_buf_pool_destroy(&l->pool);
}

static int dlms_slave_exchange(dlms_loop_t* l, const net_buf_t* wire,
                               const edge_slave_source_ops_t* src, void* src_ctx,
                               net_buf_t* out, size_t* consumed) {
    memset(l->slave_req, 0, sizeof(l->slave_req));
    return dlms_driver.req_slave_exchange(l->slave_req, l->slave.priv, wire->b.data, wire->b.len,
                                          src, src_ctx, out, consumed);
}

static void dlms_master_tick(dlms_loop_t* l, int* rc, net_buf_t** tx) {
    *tx = NULL;
    *rc = dlms_driver.req_tick(l->master.priv, NULL, NULL, NULL, NULL, &l->pool, tx);
}

static void dlms_test_slave_src(edge_slave_source_ops_t* src) {
    memset(src, 0, sizeof(*src));
    src->resolve = dlms_test_resolve;
    src->accept = dlms_test_accept;
}

/* SNRM -> (slave UA) -> master decode -> AARQ -> (slave AARE) -> master decode -> READY */
static void dlms_test_handshake(dlms_loop_t* l, const edge_slave_source_ops_t* src,
                                dlms_port_t* port) {
    int rc = 0;
    size_t consumed = 0;
    double val = 0.0;

    /* 1. SNRM / UA */
    net_buf_t* tx = NULL;
    dlms_master_tick(l, &rc, &tx);
    assert_int_equal(rc, 0);
    assert_non_null(tx);
    net_buf_t* resp = net_buf_alloc(&l->pool, 0);
    assert_non_null(resp);
    assert_int_equal(dlms_slave_exchange(l, tx, src, port, resp, &consumed), 0);
    assert_true(resp->b.len > 0);
    net_buf_unref(tx);
    memset(l->master_req, 0, sizeof(l->master_req));
    assert_int_equal(dlms_driver.req_decode(l->master_req, l->master.priv, resp->b.data,
                                            resp->b.len, &consumed, &val),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, resp->b.len);
    net_buf_unref(resp);

    /* 2. AARQ / AARE */
    tx = NULL;
    dlms_master_tick(l, &rc, &tx);
    assert_int_equal(rc, 0);
    assert_non_null(tx);
    resp = net_buf_alloc(&l->pool, 0);
    assert_non_null(resp);
    assert_int_equal(dlms_slave_exchange(l, tx, src, port, resp, &consumed), 0);
    assert_true(resp->b.len > 0);
    net_buf_unref(tx);
    memset(l->master_req, 0, sizeof(l->master_req));
    assert_int_equal(dlms_driver.req_decode(l->master_req, l->master.priv, resp->b.data,
                                            resp->b.len, &consumed, &val),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, resp->b.len);
    net_buf_unref(resp);

    /* 3. 会话推进到 READY（无发送帧） */
    tx = NULL;
    dlms_master_tick(l, &rc, &tx);
    assert_null(tx);
}

static void test_dlms_loopback_handshake_get_set(void** state) {
    (void)state;
    dlms_loop_t l;
    dlms_loop_init(&l);
    edge_slave_source_ops_t src;
    dlms_test_slave_src(&src);
    dlms_port_t port;
    memset(&port, 0, sizeof(port));
    dlms_test_handshake(&l, &src, &port);

    /* GET：主站组帧 -> 从站组应答 -> 主站解码 2200 */
    dlms_point_t pt = {.obis = {0, 0, 1, 0, 0, 255},
                       .class_id = 3,
                       .attribute_index = 2,
                       .data_type = 0};
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_prepare(l.master_req, 1, 0, NULL, 0, &pt, sizeof(pt), false,
                                             0.0),
                     0);
    net_buf_t* frame = net_buf_alloc(&l.pool, 0);
    assert_non_null(frame);
    assert_int_equal(dlms_driver.req_encode(l.master_req, l.master.priv, frame), 0);

    port.resolve_raw = 2200.0;
    port.resolve_calls = 0;
    net_buf_t* resp = net_buf_alloc(&l.pool, 0);
    assert_non_null(resp);
    size_t consumed = 0;
    assert_int_equal(dlms_slave_exchange(&l, frame, &src, &port, resp, &consumed), 0);
    assert_true(resp->b.len > 0);
    assert_true(port.resolve_calls >= 1);
    net_buf_unref(frame);

    double val = -1.0;
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_decode(l.master_req, l.master.priv, resp->b.data, resp->b.len,
                                            &consumed, &val),
                     0);
    assert_int_equal((int)val, 2200);
    net_buf_unref(resp);

    /* SET：写 1234，从站 accept 收到 1234，主站解码成功 */
    dlms_point_t wpt = {.obis = {0, 0, 1, 0, 0, 255},
                        .class_id = 3,
                        .attribute_index = 2,
                        .data_type = DLMS_WRITE_LONG_UNSIGNED};
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_prepare(l.master_req, 1, 0, NULL, 0, &wpt, sizeof(wpt), true,
                                             1234.0),
                     0);
    frame = net_buf_alloc(&l.pool, 0);
    assert_non_null(frame);
    assert_int_equal(dlms_driver.req_encode(l.master_req, l.master.priv, frame), 0);

    port.accept_calls = 0;
    port.accepted_value = 0.0;
    resp = net_buf_alloc(&l.pool, 0);
    assert_non_null(resp);
    assert_int_equal(dlms_slave_exchange(&l, frame, &src, &port, resp, &consumed), 0);
    assert_int_equal(port.accept_calls, 1);
    assert_int_equal((int)port.accepted_value, 1234);
    net_buf_unref(frame);

    val = -1.0;
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_decode(l.master_req, l.master.priv, resp->b.data, resp->b.len,
                                            &consumed, &val),
                     0);
    net_buf_unref(resp);

    dlms_loop_fini(&l);
}

static void test_dlms_loopback_negative_cases(void** state) {
    (void)state;
    dlms_loop_t l;
    dlms_loop_init(&l);
    edge_slave_source_ops_t src;
    dlms_test_slave_src(&src);
    dlms_port_t port;
    memset(&port, 0, sizeof(port));
    dlms_test_handshake(&l, &src, &port);

    /* 1. GET 应答 FCS 位翻转 -> 主站拒绝，不解出值 */
    dlms_point_t pt = {.obis = {0, 0, 1, 0, 0, 255},
                       .class_id = 3,
                       .attribute_index = 2,
                       .data_type = 0};
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_prepare(l.master_req, 1, 0, NULL, 0, &pt, sizeof(pt), false,
                                             0.0),
                     0);
    net_buf_t* frame = net_buf_alloc(&l.pool, 0);
    assert_non_null(frame);
    assert_int_equal(dlms_driver.req_encode(l.master_req, l.master.priv, frame), 0);
    port.resolve_raw = 2200.0;
    net_buf_t* resp = net_buf_alloc(&l.pool, 0);
    assert_non_null(resp);
    size_t consumed = 0;
    assert_int_equal(dlms_slave_exchange(&l, frame, &src, &port, resp, &consumed), 0);
    net_buf_unref(frame);

    size_t fcs_idx = resp->b.len - 3;
    resp->b.data[fcs_idx] ^= 0x01;
    double val = 777.0;
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_decode(l.master_req, l.master.priv, resp->b.data, resp->b.len,
                                            &consumed, &val),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, 1);
    assert_int_equal((int)val, 777);

    /* 还原 FCS 后同一帧可正常解出 */
    resp->b.data[fcs_idx] ^= 0x01;
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_decode(l.master_req, l.master.priv, resp->b.data, resp->b.len,
                                            &consumed, &val),
                     0);
    assert_int_equal((int)val, 2200);
    net_buf_unref(resp);

    /* 2. 从站 SET 数据截断 -> SET-Response result != 0，不调用 accept、不崩 */
    uint8_t trunc_apdu[] = {
        DLMS_SERVICE_SET_REQUEST, 0x01, 0xC1, 0x00, 0x03,
        0, 0, 1, 0, 0, 255,
        0x02, /* attr */
        0x00, /* selector */
        (uint8_t)DLMS_TYPE_UINT16, 0x04 /* 缺第二个数据字节 */
    };
    dlms_hdlc_manager_t txmgr;
    memset(&txmgr, 0, sizeof(txmgr));
    dlms_hdlc_reset(&txmgr);
    txmgr.client_addr = 0x01;
    txmgr.server_addr = 0x03;
    net_buf_t* apdu = net_buf_alloc(&l.pool, 0);
    assert_non_null(apdu);
    net_buf_simple_add_mem(&apdu->b, trunc_apdu, sizeof(trunc_apdu));
    net_buf_t* wire = net_buf_alloc(&l.pool, 0);
    assert_non_null(wire);
    assert_true(dlms_hdlc_packetize(&txmgr, apdu, 0, 128, wire) > 0);
    net_buf_unref(apdu);

    port.accept_calls = 0;
    net_buf_t* out = net_buf_alloc(&l.pool, 0);
    assert_non_null(out);
    assert_int_equal(dlms_slave_exchange(&l, wire, &src, &port, out, &consumed), 0);
    assert_int_equal(port.accept_calls, 0);
    assert_true(out->b.len > 0);
    net_buf_unref(wire);

    dlms_hdlc_manager_t rh;
    memset(&rh, 0, sizeof(rh));
    dlms_hdlc_reset(&rh);
    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, out->b.data, out->b.len);
    nb.len = out->b.len;
    net_buf_t* rapdu = NULL;
    assert_int_equal(dlms_hdlc_depacketize(&rh, &nb, &l.pool, &rapdu), 0);
    assert_non_null(rapdu);
    assert_true(rapdu->b.len >= 4);
    assert_int_equal(rapdu->b.data[0], DLMS_SERVICE_SET_RESPONSE);
    assert_int_equal(rapdu->b.data[1], 0x01);
    assert_int_not_equal(rapdu->b.data[3], 0);
    net_buf_unref(rapdu);
    net_buf_unref(out);
    dlms_loop_fini(&l);

    /* 3. AARE result=1 -> 主站不进入 ASSOCIATED，重新从 SNRM 开始 */
    dlms_loop_t l2;
    dlms_loop_init(&l2);
    int rc = 0;
    net_buf_t* tx = NULL;

    /* SNRM/UA */
    dlms_master_tick(&l2, &rc, &tx);
    assert_int_equal(rc, 0);
    assert_non_null(tx);
    net_buf_t* ua = net_buf_alloc(&l2.pool, 0);
    assert_non_null(ua);
    assert_int_equal(dlms_slave_exchange(&l2, tx, &src, &port, ua, &consumed), 0);
    net_buf_unref(tx);
    memset(l2.master_req, 0, sizeof(l2.master_req));
    assert_int_equal(dlms_driver.req_decode(l2.master_req, l2.master.priv, ua->b.data, ua->b.len,
                                            &consumed, &val),
                     EDGE_ERR_INCOMPLETE);
    net_buf_unref(ua);

    /* 主站发 AARQ，进入 ASSOCIATING（不送给从站，改喂坏 AARE） */
    dlms_master_tick(&l2, &rc, &tx);
    assert_int_equal(rc, 0);
    assert_non_null(tx);
    net_buf_unref(tx);

    uint8_t bad_aare[] = {0x61, 0x10, 0xA1, 0x09, 0x06, 0x07, 0x60, 0x85, 0x74,
                          0x05, 0x08, 0x01, 0x01, 0xA2, 0x03, 0x02, 0x01, 0x01};
    dlms_hdlc_manager_t amgr;
    memset(&amgr, 0, sizeof(amgr));
    dlms_hdlc_reset(&amgr);
    amgr.client_addr = 0x01;
    amgr.server_addr = 0x03;
    apdu = net_buf_alloc(&l2.pool, 0);
    assert_non_null(apdu);
    net_buf_simple_add_mem(&apdu->b, bad_aare, sizeof(bad_aare));
    wire = net_buf_alloc(&l2.pool, 0);
    assert_non_null(wire);
    assert_true(dlms_hdlc_packetize(&amgr, apdu, 0, 128, wire) > 0);
    net_buf_unref(apdu);

    memset(l2.master_req, 0, sizeof(l2.master_req));
    assert_int_equal(dlms_driver.req_decode(l2.master_req, l2.master.priv, wire->b.data,
                                            wire->b.len, &consumed, &val),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, wire->b.len);
    net_buf_unref(wire);

    /* 未关联：请求编码失败；tick 回到 IDLE 重新发 SNRM */
    memset(l2.master_req, 0, sizeof(l2.master_req));
    assert_int_equal(dlms_driver.req_prepare(l2.master_req, 1, 0, NULL, 0, &pt, sizeof(pt), false,
                                             0.0),
                     0);
    frame = net_buf_alloc(&l2.pool, 0);
    assert_non_null(frame);
    assert_int_equal(dlms_driver.req_encode(l2.master_req, l2.master.priv, frame), -1);
    net_buf_unref(frame);

    tx = NULL;
    dlms_master_tick(&l2, &rc, &tx);
    assert_int_equal(rc, 0);
    assert_non_null(tx); /* 重新发 SNRM，而不是干等 10s 超时 */
    net_buf_unref(tx);
    dlms_loop_fini(&l2);
}

static void test_dlms_loopback_segmented_get(void** state) {
    (void)state;
    dlms_loop_t l;
    dlms_loop_init(&l);
    edge_slave_source_ops_t src;
    dlms_test_slave_src(&src);
    dlms_port_t port;
    memset(&port, 0, sizeof(port));
    dlms_test_handshake(&l, &src, &port);

    /* GET 请求 APDU（C0 | 01 | invoke | class 3 | OBIS 0.0.1.0.0.255 | attr 2 | sel 0） */
    const uint8_t get_apdu[] = {
        DLMS_SERVICE_GET_REQUEST, 0x01, 0xC1, 0x00, 0x03,
        0, 0, 1, 0, 0, 255, 2, 0,
    };
    net_buf_t* apdu = net_buf_alloc(&l.pool, 0);
    assert_non_null(apdu);
    net_buf_simple_add_mem(&apdu->b, get_apdu, sizeof(get_apdu));

    /* 用较小 MTU 拆成两个 HDLC 分帧：5 字节 + 8 字节 */
    dlms_hdlc_manager_t tmgr;
    memset(&tmgr, 0, sizeof(tmgr));
    dlms_hdlc_reset(&tmgr);
    tmgr.client_addr = 0x01;
    tmgr.server_addr = 0x03;
    net_buf_t* seg1 = net_buf_alloc(&l.pool, 0);
    net_buf_t* seg2 = net_buf_alloc(&l.pool, 0);
    assert_non_null(seg1);
    assert_non_null(seg2);
    assert_int_equal(dlms_hdlc_packetize(&tmgr, apdu, 0, 18, seg1), 5);
    assert_int_equal(dlms_hdlc_packetize(&tmgr, apdu, 5, 128, seg2), 8);
    net_buf_unref(apdu);

    /* 第一分帧：从站入库但未齐，返回 INCOMPLETE 且恰好消费第一分帧 */
    port.resolve_raw = 2200.0;
    port.resolve_calls = 0;
    size_t consumed = 0;
    net_buf_t* out = net_buf_alloc(&l.pool, 0);
    assert_non_null(out);
    assert_int_equal(dlms_slave_exchange(&l, seg1, &src, &port, out, &consumed),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, seg1->b.len);
    assert_int_equal(out->b.len, 0);
    assert_int_equal(port.resolve_calls, 0);
    net_buf_unref(out);

    /* 第二分帧：拼出完整 GET，回 GET 应答 */
    out = net_buf_alloc(&l.pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(dlms_slave_exchange(&l, seg2, &src, &port, out, &consumed), 0);
    assert_int_equal(consumed, seg2->b.len);
    assert_true(out->b.len > 0);
    assert_int_equal(port.resolve_calls, 1);

    double val = -1.0;
    memset(l.master_req, 0, sizeof(l.master_req));
    assert_int_equal(dlms_driver.req_decode(l.master_req, l.master.priv, out->b.data, out->b.len,
                                            &consumed, &val),
                     0);
    assert_int_equal((int)val, 2200);

    net_buf_unref(out);
    net_buf_unref(seg1);
    net_buf_unref(seg2);
    dlms_loop_fini(&l);
}

/* ==================== DLT698 loopback ==================== */

static size_t test_build_acl(uint8_t* buf, const uint16_t* ois, size_t n) {
    size_t o = 0;
    buf[o++] = 0x01;
    if (n < 0x80) {
        buf[o++] = (uint8_t)n;
    } else {
        buf[o++] = 0x81;
        buf[o++] = (uint8_t)n;
    }
    for (size_t i = 0; i < n; i++) {
        buf[o++] = 0x02;
        buf[o++] = 0x02;
        buf[o++] = 0x50;
        buf[o++] = (uint8_t)(ois[i] >> 8);
        buf[o++] = (uint8_t)ois[i];
        buf[o++] = 0x02;
        buf[o++] = 0x02;
        buf[o++] = 0x01;
        buf[o++] = 1;
        buf[o++] = 0x02;
        buf[o++] = 0x02;
        buf[o++] = 0x11;
        buf[o++] = 2;
        buf[o++] = 0x16;
        buf[o++] = 1; /* 只读 */
        buf[o++] = 0x01;
        buf[o++] = 0;
    }
    return o;
}

typedef struct {
    uint8_t acl[64];
    size_t acl_len;
    int resolve_calls;
    int32_t raw;
} dlt698_port_t;

static int dlt698_test_object_list(void* ctx, uint32_t oad, uint8_t* buf, size_t cap, size_t* len) {
    dlt698_port_t* p = (dlt698_port_t*)ctx;
    if (oad != 0x44000200u) return EDGE_SLAVE_SRC_NOT_FOUND;
    if (p->acl_len > cap) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    memcpy(buf, p->acl, p->acl_len);
    *len = p->acl_len;
    return 0;
}

static int dlt698_test_resolve(void* ctx, uint32_t oad, const void* desc, size_t desc_len,
                               edge_point_value_t* out) {
    (void)oad;
    (void)desc;
    (void)desc_len;
    dlt698_port_t* p = (dlt698_port_t*)ctx;
    p->resolve_calls++;
    memset(out, 0, sizeof(*out));
    out->raw = p->raw;
    out->value = (double)p->raw;
    out->width = 2;
    out->type = DLT698_TAG_LONG_UNSIGNED;
    return 0;
}

static void test_dlt698_loopback_and_address_filter(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 32, 512, 0, NULL, NULL), 0);

    uint8_t* master_sess = calloc(1, dlt698_driver.ctx_size);
    uint8_t* slave_sess = calloc(1, dlt698_driver.ctx_size);
    assert_non_null(master_sess);
    assert_non_null(slave_sess);
    edge_driver_ctx_t master = {.driver = &dlt698_driver,
                                .priv = master_sess,
                                .role = PROTOCOL_ROLE_MASTER,
                                .pool = &pool};
    edge_driver_ctx_t slave = {.driver = &dlt698_driver,
                               .priv = slave_sess,
                               .role = PROTOCOL_ROLE_SLAVE,
                               .pool = &pool};
    assert_int_equal(dlt698_driver.on_init(&master), 0);
    assert_int_equal(dlt698_driver.on_init(&slave), 0);

    /* 配置从站本机 SA（1 号表的 BCD 地址），并验证错误长度被拒绝 */
    uint8_t sa1[6];
    dlt645_u64_to_bcd_addr(1, sa1);
    uint8_t bad_sa[7] = {0};
    assert_int_equal(dlt698_driver.req_slave_set_address(slave_sess, bad_sa, sizeof(bad_sa)), -1);
    assert_int_equal(dlt698_driver.req_slave_set_address(slave_sess, sa1, sizeof(sa1)), 0);
    /* on_init 重跑不能把配置的 SA 冲掉 */
    assert_int_equal(dlt698_driver.on_init(&slave), 0);

    dlt698_port_t port;
    memset(&port, 0, sizeof(port));
    const uint16_t ois[] = {0x2000};
    port.acl_len = test_build_acl(port.acl, ois, 1);
    port.raw = 4321;
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));
    src.resolve = dlt698_test_resolve;
    src.object_list = dlt698_test_object_list;
    src.object_list_oad = 0x44000200u;

    alignas(max_align_t) uint8_t master_req[REQ_DRV_PRIV_MAX];
    alignas(max_align_t) uint8_t slave_req[REQ_DRV_PRIV_MAX];
    const uint32_t oad = 0x20000200u;

    /* 正常 GET：主站 prepare/encode -> 从站 exchange（resolve 4321）-> 主站 decode */
    memset(master_req, 0, sizeof(master_req));
    assert_int_equal(dlt698_driver.req_prepare(master_req, 1, oad, NULL, 0, NULL, 0, false, 0.0),
                     0);
    net_buf_t* req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(dlt698_driver.req_encode(master_req, master_sess, req), 0);

    memset(slave_req, 0, sizeof(slave_req));
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    size_t consumed = 0;
    assert_int_equal(dlt698_driver.req_slave_exchange(slave_req, slave_sess, req->b.data,
                                                      req->b.len, &src, &port, out, &consumed),
                     0);
    assert_true(out->b.len > 0);
    assert_int_equal(consumed, req->b.len);
    assert_true(port.resolve_calls >= 1);

    double val = -1.0;
    /* req_decode 用同一请求 scratch 里的 OAD/SA 匹配应答，不能再清零 */
    assert_int_equal(dlt698_driver.req_decode(master_req, master_sess, out->b.data, out->b.len,
                                              &consumed, &val),
                     0);
    assert_int_equal((int)val, 4321);
    net_buf_unref(out);
    net_buf_unref(req);

    /* 发到别的 SA（2 号表）：从站跳过，返回 1，输出为空，consumed 已记账 */
    memset(master_req, 0, sizeof(master_req));
    assert_int_equal(dlt698_driver.req_prepare(master_req, 2, oad, NULL, 0, NULL, 0, false, 0.0),
                     0);
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(dlt698_driver.req_encode(master_req, master_sess, req), 0);
    memset(slave_req, 0, sizeof(slave_req));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(dlt698_driver.req_slave_exchange(slave_req, slave_sess, req->b.data,
                                                      req->b.len, &src, &port, out, &consumed),
                     1);
    assert_int_equal(out->b.len, 0);
    assert_int_equal(consumed, req->b.len);
    net_buf_unref(out);
    net_buf_unref(req);

    /* 再发配置的本机 SA：仍能应答 */
    memset(master_req, 0, sizeof(master_req));
    assert_int_equal(dlt698_driver.req_prepare(master_req, 1, oad, NULL, 0, NULL, 0, false, 0.0),
                     0);
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(dlt698_driver.req_encode(master_req, master_sess, req), 0);
    memset(slave_req, 0, sizeof(slave_req));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    assert_int_equal(dlt698_driver.req_slave_exchange(slave_req, slave_sess, req->b.data,
                                                      req->b.len, &src, &port, out, &consumed),
                     0);
    assert_true(out->b.len > 0);
    net_buf_unref(out);
    net_buf_unref(req);

    free(master_sess);
    free(slave_sess);
    net_buf_pool_destroy(&pool);
}

/* ==================== Modbus slave filter ==================== */

typedef struct {
    int resolve_calls;
    int accept_calls;
    uint32_t accepted_pid;
    double accepted_value;
} mb_port_t;

static int mb_test_resolve(void* ctx, uint32_t pid, const void* desc, size_t desc_len,
                           edge_point_value_t* out) {
    (void)pid;
    (void)desc;
    (void)desc_len;
    mb_port_t* p = (mb_port_t*)ctx;
    p->resolve_calls++;
    memset(out, 0, sizeof(*out));
    out->raw = 77;
    out->value = 77.0;
    out->width = 1;
    return 0;
}

static int mb_test_accept(void* ctx, uint32_t pid, double value) {
    mb_port_t* p = (mb_port_t*)ctx;
    p->accept_calls++;
    p->accepted_pid = pid;
    p->accepted_value = value;
    return 0;
}

static void test_modbus_rtu_slave_filter_and_broadcast(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 32, 256, 0, NULL, NULL), 0);
    const edge_driver_t* drv = &modbus_rtu_driver;
    assert_true(drv->ctx_size > 0);

    uint8_t* sess = calloc(1, drv->ctx_size);
    assert_non_null(sess);
    edge_driver_ctx_t sctx = {.driver = drv, .priv = sess, .pool = &pool};
    assert_int_equal(drv->on_init(&sctx), 0);
    uint8_t unit = 5;
    assert_int_equal(drv->req_slave_set_address(sess, &unit, 1), 0);
    /* 重跑 on_init 保留配置 */
    assert_int_equal(drv->on_init(&sctx), 0);

    mb_port_t port;
    memset(&port, 0, sizeof(port));
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));
    src.resolve = mb_test_resolve;
    src.accept = mb_test_accept;
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];

    /* 发给 5：应答 */
    net_buf_t* req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_read_ex(5, MODBUS_FC_READ_HOLDING_REGS, 0, 1, false, req),
                     0);
    memset(priv, 0, sizeof(priv));
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    size_t consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     0);
    assert_true(out->b.len > 0);
    assert_int_equal(out->b.data[0], 5);
    assert_int_equal(out->b.data[1], MODBUS_FC_READ_HOLDING_REGS);
    assert_int_equal(consumed, req->b.len);
    net_buf_unref(out);
    net_buf_unref(req);

    /* 发给 6：跳过，输出为空 */
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_read_ex(6, MODBUS_FC_READ_HOLDING_REGS, 0, 1, false, req),
                     0);
    memset(priv, 0, sizeof(priv));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     1);
    assert_int_equal(out->b.len, 0);
    assert_int_equal(consumed, req->b.len);
    net_buf_unref(out);
    net_buf_unref(req);

    /* 广播写（unit 0）：accept 收到值，不回帧 */
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_write_single_ex(0, 10, 123, false, req), 0);
    memset(priv, 0, sizeof(priv));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     0);
    assert_int_equal(port.accept_calls, 1);
    assert_int_equal(port.accepted_pid, MODBUS_NATIVE(10, 1));
    assert_int_equal((int)port.accepted_value, 123);
    assert_int_equal(out->b.len, 0);
    assert_int_equal(consumed, req->b.len);
    net_buf_unref(out);
    net_buf_unref(req);

    free(sess);
    net_buf_pool_destroy(&pool);
}

static void test_modbus_rtu_set_address_bounds(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 32, 256, 0, NULL, NULL), 0);
    const edge_driver_t* drv = &modbus_rtu_driver;
    uint8_t* sess = calloc(1, drv->ctx_size);
    assert_non_null(sess);
    edge_driver_ctx_t sctx = {.driver = drv, .priv = sess, .pool = &pool};
    assert_int_equal(drv->on_init(&sctx), 0);

    /* 非法长度 / 空指针 */
    uint8_t one = 1;
    uint8_t two[2] = {1, 2};
    assert_int_equal(drv->req_slave_set_address(sess, NULL, 1), -1);
    assert_int_equal(drv->req_slave_set_address(sess, &one, 0), -1);
    assert_int_equal(drv->req_slave_set_address(sess, two, 2), -1);

    /* 0（广播）与 >247（保留）拒绝且不留下配置 */
    uint8_t addr0 = 0, addr247 = 247, addr248 = 248, addr255 = 255;
    assert_int_equal(drv->req_slave_set_address(sess, &addr0, 1), -1);
    assert_int_equal(drv->req_slave_set_address(sess, &addr248, 1), -1);
    assert_int_equal(drv->req_slave_set_address(sess, &addr255, 1), -1);

    mb_port_t port;
    memset(&port, 0, sizeof(port));
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));
    src.resolve = mb_test_resolve;
    src.accept = mb_test_accept;
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];

    /* 被拒的 248 没有生效：未配置会话仍接受任意地址（5 → 应答） */
    net_buf_t* req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_read_ex(5, MODBUS_FC_READ_HOLDING_REGS, 0, 1, false, req),
                     0);
    memset(priv, 0, sizeof(priv));
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    size_t consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     0);
    assert_true(out->b.len > 0);
    net_buf_unref(out);
    net_buf_unref(req);

    /* 边界 247 可配置：命中 247，跳过其它地址 */
    assert_int_equal(drv->req_slave_set_address(sess, &addr247, 1), 0);
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_read_ex(5, MODBUS_FC_READ_HOLDING_REGS, 0, 1, false, req),
                     0);
    memset(priv, 0, sizeof(priv));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     1);
    assert_int_equal(out->b.len, 0);
    net_buf_unref(out);
    net_buf_unref(req);

    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_read_ex(247, MODBUS_FC_READ_HOLDING_REGS, 0, 1, false, req),
                     0);
    memset(priv, 0, sizeof(priv));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     0);
    assert_true(out->b.len > 0);
    assert_int_equal(out->b.data[0], 247);
    net_buf_unref(out);
    net_buf_unref(req);

    /* 已有配置 247 时再传非法值 0/248：返回错误且不覆盖原配置 */
    assert_int_equal(drv->req_slave_set_address(sess, &addr0, 1), -1);
    assert_int_equal(drv->req_slave_set_address(sess, &addr248, 1), -1);
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_read_ex(247, MODBUS_FC_READ_HOLDING_REGS, 0, 1, false, req),
                     0);
    memset(priv, 0, sizeof(priv));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     0);
    assert_true(out->b.len > 0);
    assert_int_equal(out->b.data[0], 247);
    net_buf_unref(out);
    net_buf_unref(req);

    /* 下边界 1 可配置 */
    assert_int_equal(drv->req_slave_set_address(sess, &one, 1), 0);
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_rtu_encode_read_ex(1, MODBUS_FC_READ_HOLDING_REGS, 0, 1, false, req),
                     0);
    memset(priv, 0, sizeof(priv));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     0);
    assert_true(out->b.len > 0);
    assert_int_equal(out->b.data[0], 1);
    net_buf_unref(out);
    net_buf_unref(req);

    free(sess);
    net_buf_pool_destroy(&pool);
}

static void test_modbus_tcp_slave_filter(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 32, 256, 0, NULL, NULL), 0);
    const edge_driver_t* drv = &modbus_tcp_driver;
    assert_true(drv->ctx_size > 0);

    uint8_t* sess = calloc(1, drv->ctx_size);
    assert_non_null(sess);
    edge_driver_ctx_t sctx = {.driver = drv, .priv = sess, .pool = &pool};
    if (drv->on_init) assert_int_equal(drv->on_init(&sctx), 0);
    uint8_t unit = 5;
    assert_int_equal(drv->req_slave_set_address(sess, &unit, 1), 0);
    if (drv->on_init) assert_int_equal(drv->on_init(&sctx), 0);

    mb_port_t port;
    memset(&port, 0, sizeof(port));
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));
    src.resolve = mb_test_resolve;
    src.accept = mb_test_accept;
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];

    /* MBAP unit 6：跳过 */
    net_buf_t* req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_tcp_encode_read(1, 6, MODBUS_FC_READ_HOLDING_REGS, 0, 1, req), 0);
    memset(priv, 0, sizeof(priv));
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    size_t consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     1);
    assert_int_equal(out->b.len, 0);
    assert_int_equal(consumed, req->b.len);
    net_buf_unref(out);
    net_buf_unref(req);

    /* MBAP unit 5：应答 */
    req = net_buf_alloc(&pool, 0);
    assert_non_null(req);
    assert_int_equal(modbus_tcp_encode_read(2, 5, MODBUS_FC_READ_HOLDING_REGS, 0, 1, req), 0);
    memset(priv, 0, sizeof(priv));
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    consumed = 0;
    assert_int_equal(drv->req_slave_exchange(priv, sess, req->b.data, req->b.len, &src, &port, out,
                                             &consumed),
                     0);
    assert_true(out->b.len > 0);
    assert_int_equal(out->b.data[6], 5);
    assert_int_equal(consumed, req->b.len);
    net_buf_unref(out);
    net_buf_unref(req);

    free(sess);
    net_buf_pool_destroy(&pool);
}

/* ==================== session_manager_set_slave_address ==================== */

typedef struct {
    uint8_t id;
    bool configured;
    int exchange_calls;
    int incomplete_consumed;
} fake_sm_sess_t;

static const edge_driver_t fake_sm_driver;

static edge_driver_ctx_t* fake_sm_create(void* ctx, const char* protocol, uint32_t device_id) {
    (void)ctx;
    (void)protocol;
    edge_driver_ctx_t* c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->priv = calloc(1, sizeof(fake_sm_sess_t));
    if (!c->priv) {
        free(c);
        return NULL;
    }
    c->driver = &fake_sm_driver;
    c->device_id = device_id;
    return c;
}

static void fake_sm_destroy(edge_driver_ctx_t* ctx) {
    if (!ctx) return;
    free(ctx->priv);
    free(ctx);
}

static int fake_sm_on_init(edge_driver_ctx_t* ctx) {
    if (!ctx || !ctx->priv) return -1;
    fake_sm_sess_t* s = (fake_sm_sess_t*)ctx->priv;
    uint8_t id = s->id;
    bool configured = s->configured;
    memset(s, 0, sizeof(*s));
    s->id = id;
    s->configured = configured;
    return 0;
}

static int fake_sm_set_addr(void* session, const uint8_t* addr, size_t len) {
    if (!session || !addr || len != 1) return -1;
    fake_sm_sess_t* s = (fake_sm_sess_t*)session;
    s->id = addr[0];
    s->configured = true;
    return 0;
}

static int fake_sm_exchange(void* priv, void* session, const uint8_t* in, size_t in_len,
                            const edge_slave_source_ops_t* src, void* src_ctx, net_buf_t* out,
                            size_t* consumed) {
    (void)priv;
    (void)in;
    (void)in_len;
    (void)src;
    (void)src_ctx;
    (void)out;
    fake_sm_sess_t* s = (fake_sm_sess_t*)session;
    s->exchange_calls++;
    if (s->incomplete_consumed > 0) {
        if (consumed) *consumed = (size_t)s->incomplete_consumed;
        return EDGE_ERR_INCOMPLETE;
    }
    if (consumed) *consumed = 0;
    return EDGE_ERR_INCOMPLETE;
}

static const edge_driver_t fake_sm_driver = {
    .name = "FakeSlaveAddr",
    .ctx_size = sizeof(fake_sm_sess_t),
    .on_init = fake_sm_on_init,
    .req_slave_exchange = fake_sm_exchange,
    .req_slave_set_address = fake_sm_set_addr,
};

typedef struct {
    int handle_calls;
    size_t incomplete_consumed;
} fake_sm_legacy_sess_t;

static const edge_driver_t fake_sm_legacy_driver;

static edge_driver_ctx_t* fake_sm_legacy_create(void* ctx, const char* protocol,
                                                uint32_t device_id) {
    (void)ctx;
    (void)protocol;
    edge_driver_ctx_t* c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->priv = calloc(1, sizeof(fake_sm_legacy_sess_t));
    if (!c->priv) {
        free(c);
        return NULL;
    }
    c->driver = &fake_sm_legacy_driver;
    c->device_id = device_id;
    return c;
}

static int fake_sm_legacy_handle_rx(edge_driver_ctx_t* ctx, net_buf_t* in, net_buf_t* resp_out,
                                    pipe_msg_t* async_msgs, int* async_count, size_t* consumed) {
    (void)in;
    (void)resp_out;
    (void)async_msgs;
    (void)async_count;
    fake_sm_legacy_sess_t* s = (fake_sm_legacy_sess_t*)ctx->priv;
    s->handle_calls++;
    if (s->incomplete_consumed > 0) {
        if (consumed) *consumed = s->incomplete_consumed;
        return EDGE_ERR_INCOMPLETE;
    }
    if (consumed) *consumed = 0;
    return EDGE_ERR_INCOMPLETE;
}

static const edge_driver_t fake_sm_legacy_driver = {
    .name = "FakeLegacy",
    .ctx_size = sizeof(fake_sm_legacy_sess_t),
    .handle_rx = fake_sm_legacy_handle_rx,
};

static void test_session_manager_set_slave_address(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 256, 0, NULL, NULL), 0);
    edge_driver_session_port_t port = {.create = fake_sm_create, .destroy = fake_sm_destroy};
    session_manager_t* sm = session_manager_create(&port, 2, &pool);
    assert_non_null(sm);
    assert_int_equal(session_manager_add_session(sm, "FakeSlaveAddr", 7, NULL), 0);

    uint8_t id = 9;
    assert_int_equal(session_manager_set_slave_address(sm, "FakeSlaveAddr", 7, &id, 1), 0);
    edge_driver_ctx_t* ctx = session_manager_get(sm, "FakeSlaveAddr", 7);
    assert_non_null(ctx);
    fake_sm_sess_t* s = (fake_sm_sess_t*)ctx->priv;
    assert_int_equal(s->id, 9);
    assert_true(s->configured);

    /* on_init 重跑保留配置 */
    assert_int_equal(session_manager_reset_sessions(sm), 0);
    assert_int_equal(s->id, 9);
    assert_true(s->configured);

    /* 会话不存在 / 地址长度非法 -> -1 */
    assert_int_equal(session_manager_set_slave_address(sm, "FakeSlaveAddr", 8, &id, 1), -1);
    assert_int_equal(session_manager_set_slave_address(sm, "FakeSlaveAddr", 7, &id, 2), -1);

    session_manager_destroy(sm);
    net_buf_pool_destroy(&pool);
}

static void test_session_manager_incomplete_consumed_stops_dispatch(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 8, 256, 0, NULL, NULL), 0);

    /* request-native 路径：第一个会话消费了字节就停止派发 */
    edge_driver_session_port_t port = {.create = fake_sm_create, .destroy = fake_sm_destroy};
    session_manager_t* sm = session_manager_create(&port, 2, &pool);
    assert_non_null(sm);
    assert_int_equal(session_manager_add_session(sm, "FakeSlaveAddr", 1, NULL), 0);
    assert_int_equal(session_manager_add_session(sm, "FakeSlaveAddr", 2, NULL), 0);
    edge_driver_ctx_t* c1 = session_manager_get(sm, "FakeSlaveAddr", 1);
    edge_driver_ctx_t* c2 = session_manager_get(sm, "FakeSlaveAddr", 2);
    assert_non_null(c1);
    assert_non_null(c2);
    fake_sm_sess_t* s1 = (fake_sm_sess_t*)c1->priv;
    fake_sm_sess_t* s2 = (fake_sm_sess_t*)c2->priv;

    net_buf_t* rx = net_buf_alloc(&pool, 0);
    assert_non_null(rx);
    const uint8_t bytes[5] = {1, 2, 3, 4, 5};
    net_buf_simple_add_mem(&rx->b, bytes, sizeof(bytes));
    net_buf_t* resp = net_buf_alloc(&pool, 0);
    assert_non_null(resp);
    pipe_msg_t msgs[2];
    int n = 0;
    size_t consumed = 0;

    s1->incomplete_consumed = 3;
    assert_int_equal(session_manager_handle_rx(sm, rx, resp, msgs, &n, &consumed),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, 3);
    assert_int_equal(s1->exchange_calls, 1);
    assert_int_equal(s2->exchange_calls, 0);

    /* 未消费任何字节的 INCOMPLETE 仍继续派发给后续会话 */
    s1->incomplete_consumed = 0;
    consumed = 0;
    assert_int_equal(session_manager_handle_rx(sm, rx, resp, msgs, &n, &consumed),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, 0);
    assert_int_equal(s1->exchange_calls, 2);
    assert_int_equal(s2->exchange_calls, 1);
    net_buf_unref(resp);
    net_buf_unref(rx);

    session_manager_destroy(sm);

    /* legacy handle_rx 路径同样：消费字节后不再给后续会话 */
    edge_driver_session_port_t lport = {.create = fake_sm_legacy_create,
                                        .destroy = fake_sm_destroy};
    session_manager_t* lsm = session_manager_create(&lport, 2, &pool);
    assert_non_null(lsm);
    assert_int_equal(session_manager_add_session(lsm, "FakeLegacy", 1, NULL), 0);
    assert_int_equal(session_manager_add_session(lsm, "FakeLegacy", 2, NULL), 0);
    edge_driver_ctx_t* lc1 = session_manager_get(lsm, "FakeLegacy", 1);
    edge_driver_ctx_t* lc2 = session_manager_get(lsm, "FakeLegacy", 2);
    assert_non_null(lc1);
    assert_non_null(lc2);
    fake_sm_legacy_sess_t* ls1 = (fake_sm_legacy_sess_t*)lc1->priv;
    fake_sm_legacy_sess_t* ls2 = (fake_sm_legacy_sess_t*)lc2->priv;

    rx = net_buf_alloc(&pool, 0);
    assert_non_null(rx);
    net_buf_simple_add_mem(&rx->b, bytes, sizeof(bytes));
    resp = net_buf_alloc(&pool, 0);
    assert_non_null(resp);
    n = 0;
    consumed = 0;
    ls1->incomplete_consumed = 2;
    assert_int_equal(session_manager_handle_rx(lsm, rx, resp, msgs, &n, &consumed),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, 2);
    assert_int_equal(ls1->handle_calls, 1);
    assert_int_equal(ls2->handle_calls, 0);

    ls1->incomplete_consumed = 0;
    consumed = 0;
    assert_int_equal(session_manager_handle_rx(lsm, rx, resp, msgs, &n, &consumed),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, 0);
    assert_int_equal(ls1->handle_calls, 2);
    assert_int_equal(ls2->handle_calls, 1);
    net_buf_unref(resp);
    net_buf_unref(rx);
    session_manager_destroy(lsm);

    net_buf_pool_destroy(&pool);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_dlms_loopback_handshake_get_set),
        cmocka_unit_test(test_dlms_loopback_segmented_get),
        cmocka_unit_test(test_dlms_loopback_negative_cases),
        cmocka_unit_test(test_dlt698_loopback_and_address_filter),
        cmocka_unit_test(test_modbus_rtu_slave_filter_and_broadcast),
        cmocka_unit_test(test_modbus_rtu_set_address_bounds),
        cmocka_unit_test(test_modbus_tcp_slave_filter),
        cmocka_unit_test(test_session_manager_set_slave_address),
        cmocka_unit_test(test_session_manager_incomplete_consumed_stops_dispatch),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
