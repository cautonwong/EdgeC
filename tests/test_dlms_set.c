/**
 * @file test_dlms_set.c
 * @brief DLMS 写路径：SET-Request 组帧与驱动的入参校验（ADR-002 §S5）
 *
 * 覆盖两层：
 *   1. codec —— SET-Request 的 APDU 布局、SET-Response 的解析
 *   2. 驱动 —— `req_prepare` 对 Data 类型与值域的校验
 *
 * 主站完整握手（AARQ/AARE）没有对端模拟器，不在本用例范围；驱动 encode 要求
 * 会话处于 READY，那属于端到端测试。
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dlms_codec.h"
#include "dlms_cosem.h"
#include "dlms_hdlc.h"
#include "driver_dlms.h"
#include "edge_driver.h"
#include "net_buf.h"

extern const edge_driver_t dlms_driver;

/* SET-Request：193 | 01 | invoke-id-and-priority | class(2) | OBIS(6) | attr | 00 | value */
static void test_set_request_layout(void** state) {
    (void)state;

    dlms_cosem_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    dlms_cosem_reset(&ctx);
    ctx.state = COSEM_STATE_ASSOCIATED; /* codec 只要求"已关联" */

    /* Data: long-unsigned 2200 = 12 08 98 */
    const uint8_t data[] = {DLMS_TYPE_LONG_UNSIGNED, 0x08, 0x98};

    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 512, 0, NULL, NULL), 0);
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);

    assert_int_equal(dlms_cosem_build_set_request(&ctx, 3, "1.0.32.7.0.255", 2, data,
                                                  sizeof(data), out),
                     0);

    const uint8_t* b = out->b.data;
    /* 5(头) + 6(OBIS) + 1(attr) + 1(selector) + data */
    assert_int_equal(out->b.len, 13 + sizeof(data));
    assert_int_equal(b[0], DLMS_SERVICE_SET_REQUEST); /* 193 */
    assert_int_equal(b[1], 0x01);                     /* Normal choice */
    assert_int_equal(b[2], 0xC1);                     /* invoke-id=1, confirmed */
    assert_int_equal(b[3], 0x00);                     /* class-id 高字节 */
    assert_int_equal(b[4], 0x03);                     /* class-id = 3 */
    /* OBIS 1.0.32.7.0.255 */
    const uint8_t obis[6] = {1, 0, 32, 7, 0, 255};
    assert_memory_equal(b + 5, obis, 6);
    assert_int_equal(b[11], 2);  /* attribute index */
    assert_int_equal(b[12], 0x00); /* 无选择访问 */
    assert_memory_equal(b + 13, data, sizeof(data));

    /* 下一次请求 invoke 递增 */
    net_buf_unref(out);
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    assert_int_equal(dlms_cosem_build_set_request(&ctx, 3, "1.0.32.7.0.255", 2, data,
                                                  sizeof(data), out),
                     0);
    assert_int_equal(out->b.data[1], 0x01);
    assert_int_equal(out->b.data[2], 0xC2);

    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

/* SET-Response-Normal：197 | 01 | invoke | result(0=成功) —— 4 字节，没有值 */
static void test_set_response_decodes(void** state) {
    (void)state;

    dlms_cosem_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.state = COSEM_STATE_ASSOCIATED;

    uint8_t rsp[] = {DLMS_SERVICE_SET_RESPONSE, 0x01, 0xC1, 0x00};
    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, rsp, sizeof(rsp));
    nb.len = sizeof(rsp);

    dlms_variant_t var;
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), 0);

    /* 失败结果必须报错，而不是当成功 */
    uint8_t bad[] = {DLMS_SERVICE_SET_RESPONSE, 0x01, 0xC1, 0x03};
    net_buf_simple_init_with_data(&nb, bad, sizeof(bad));
    nb.len = sizeof(bad);
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), -2);

    /* 非 Normal choice 拒绝 */
    uint8_t bad_choice[] = {DLMS_SERVICE_SET_RESPONSE, 0x02, 0xC1, 0x00};
    net_buf_simple_init_with_data(&nb, bad_choice, sizeof(bad_choice));
    nb.len = sizeof(bad_choice);
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), -1);

    /* 截断（不足 4 字节）拒绝 */
    uint8_t short_rsp[] = {DLMS_SERVICE_SET_RESPONSE, 0x01, 0xC1};
    net_buf_simple_init_with_data(&nb, short_rsp, sizeof(short_rsp));
    nb.len = sizeof(short_rsp);
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), -1);

    /* 构建 SET-Response：回显解析到的 invoke，否则默认 0xC1 */
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 512, 0, NULL, NULL), 0);
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    assert_int_equal(dlms_cosem_build_set_response(&ctx, 0, out), 0);
    assert_int_equal(out->b.len, 4);
    assert_int_equal(out->b.data[0], DLMS_SERVICE_SET_RESPONSE);
    assert_int_equal(out->b.data[1], 0x01);
    assert_int_equal(out->b.data[2], 0xC1);
    assert_int_equal(out->b.data[3], 0x00);
    net_buf_unref(out);
    out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    ctx.last_invoke = 0xC7;
    assert_int_equal(dlms_cosem_build_set_response(&ctx, 3, out), 0);
    assert_int_equal(out->b.len, 4);
    assert_int_equal(out->b.data[1], 0x01);
    assert_int_equal(out->b.data[2], 0xC7);
    assert_int_equal(out->b.data[3], 3);
    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

static void test_cosem_wire_layouts(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 8, 512, 0, NULL, NULL), 0);

    /* build_aare：61 | 10 | A1 09 06 07 OID sec | A2 03 02 01 00 */
    dlms_cosem_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    dlms_cosem_reset(&ctx);
    ctx.security_level = DLMS_SEC_NONE;
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    assert_int_equal(dlms_cosem_build_aare(&ctx, out), 0);
    const uint8_t want_aare[] = {0x61, 0x10, 0xA1, 0x09, 0x06, 0x07, 0x60, 0x85, 0x74,
                                 0x05, 0x08, 0x01, 0x01, 0xA2, 0x03, 0x02, 0x01, 0x00};
    assert_int_equal(out->b.len, sizeof(want_aare));
    assert_memory_equal(out->b.data, want_aare, sizeof(want_aare));

    /* 认证等级 -> security byte 02 */
    ctx.security_level = DLMS_SEC_AUTHENTICATED;
    out->b.len = 0;
    assert_int_equal(dlms_cosem_build_aare(&ctx, out), 0);
    assert_int_equal(out->b.data[12], 0x02);

    /* parse_aare：接受自己的 AARE，旧自造 61 02 01 00 必须拒绝 */
    ctx.state = COSEM_STATE_ASSOCIATING;
    out->b.len = 0;
    ctx.security_level = DLMS_SEC_NONE;
    assert_int_equal(dlms_cosem_build_aare(&ctx, out), 0);
    assert_int_equal(dlms_cosem_parse_aare(&ctx, &out->b), 0);
    assert_int_equal(ctx.state, COSEM_STATE_ASSOCIATED);
    assert_int_equal(ctx.max_pdu_send, 1024);

    uint8_t old_aare[] = {0x61, 0x02, 0x01, 0x00};
    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, old_aare, sizeof(old_aare));
    nb.len = sizeof(old_aare);
    ctx.state = COSEM_STATE_ASSOCIATING;
    assert_int_equal(dlms_cosem_parse_aare(&ctx, &nb), -1);
    assert_int_not_equal(ctx.state, COSEM_STATE_ASSOCIATED);

    uint8_t bad_result[] = {0x61, 0x10, 0xA1, 0x09, 0x06, 0x07, 0x60, 0x85, 0x74,
                            0x05, 0x08, 0x01, 0x01, 0xA2, 0x03, 0x02, 0x01, 0x01};
    net_buf_simple_init_with_data(&nb, bad_result, sizeof(bad_result));
    nb.len = sizeof(bad_result);
    ctx.state = COSEM_STATE_ASSOCIATING;
    assert_int_equal(dlms_cosem_parse_aare(&ctx, &nb), -1);
    assert_int_not_equal(ctx.state, COSEM_STATE_ASSOCIATED);

    /* parse_aarq：未知 xx / 缺 OID -> -1 且不置 ASSOCIATED */
    uint8_t aarq_bad_xx[] = {96, 0x60, 0x85, 0x74, 0x05, 0x08, 0x01, 0x03};
    net_buf_simple_init_with_data(&nb, aarq_bad_xx, sizeof(aarq_bad_xx));
    nb.len = sizeof(aarq_bad_xx);
    ctx.state = COSEM_STATE_IDLE;
    assert_int_equal(dlms_cosem_parse_aarq(&ctx, &nb), -1);
    assert_int_not_equal(ctx.state, COSEM_STATE_ASSOCIATED);

    uint8_t aarq_no_oid[] = {96, 0x09, 0x07, 1, 2, 3, 4, 5, 6, 7};
    net_buf_simple_init_with_data(&nb, aarq_no_oid, sizeof(aarq_no_oid));
    nb.len = sizeof(aarq_no_oid);
    ctx.state = COSEM_STATE_IDLE;
    assert_int_equal(dlms_cosem_parse_aarq(&ctx, &nb), -1);
    assert_int_not_equal(ctx.state, COSEM_STATE_ASSOCIATED);

    /* GET-Request：192 | 01 | invoke | class(2) | OBIS(6) | attr | selector */
    memset(&ctx, 0, sizeof(ctx));
    dlms_cosem_reset(&ctx);
    ctx.state = COSEM_STATE_ASSOCIATED;
    out->b.len = 0;
    assert_int_equal(dlms_cosem_build_get_request(&ctx, 3, "1.0.32.7.0.255", 2, NULL, out), 0);
    const uint8_t want_get[] = {192, 0x01, 0xC1, 0x00, 0x03, 1, 0, 32, 7, 0, 255, 2, 0x00};
    assert_int_equal(out->b.len, sizeof(want_get));
    assert_memory_equal(out->b.data, want_get, sizeof(want_get));

    /* IEC 62056-5-3 GET-Request-Normal 标准向量：C0 01 C1 00 08 00 00 01 00 00 FF 02 00 */
    memset(&ctx, 0, sizeof(ctx));
    dlms_cosem_reset(&ctx);
    ctx.state = COSEM_STATE_ASSOCIATED;
    out->b.len = 0;
    assert_int_equal(dlms_cosem_build_get_request(&ctx, 8, "0.0.1.0.0.255", 2, NULL, out), 0);
    const uint8_t want_std_get[] = {0xC0, 0x01, 0xC1, 0x00, 0x08, 0x00, 0x00,
                                    0x01, 0x00, 0x00, 0xFF, 0x02, 0x00};
    assert_int_equal(out->b.len, sizeof(want_std_get));
    assert_memory_equal(out->b.data, want_std_get, sizeof(want_std_get));

    /* parse_request：解析 GET/SET，保留末尾 selector，并记录 last_invoke */
    uint8_t req_get[] = {192, 0x01, 0xC5, 0x00, 0x03, 1, 0, 32, 7, 0, 255, 2, 0x00};
    net_buf_simple_init_with_data(&nb, req_get, sizeof(req_get));
    nb.len = sizeof(req_get);
    uint8_t tag = 0, attr = 0, obis[6] = {0};
    uint16_t cid = 0;
    assert_int_equal(dlms_cosem_parse_request(&ctx, &nb, &tag, &cid, obis, &attr), 0);
    assert_int_equal(tag, 192);
    assert_int_equal(cid, 3);
    assert_int_equal(attr, 2);
    assert_int_equal(obis[2], 32);
    assert_int_equal(ctx.last_invoke, 0xC5);
    assert_int_equal(nb.len, 1);

    /* parse_get_request 只接受 GET 标签：SET 必须拒绝 */
    uint8_t req_set[] = {193, 0x01, 0xC7, 0x00, 0x03, 1, 0, 32, 7, 0, 255, 2, 0x00};
    net_buf_simple_init_with_data(&nb, req_set, sizeof(req_set));
    nb.len = sizeof(req_set);
    ctx.last_invoke = 0;
    assert_int_equal(dlms_cosem_parse_get_request(&nb, &cid, obis, &attr), -1);

    /* GET 标签的 parse_get_request 仍成功 */
    net_buf_simple_init_with_data(&nb, req_get, sizeof(req_get));
    nb.len = sizeof(req_get);
    assert_int_equal(dlms_cosem_parse_get_request(&nb, &cid, obis, &attr), 0);
    assert_int_equal(cid, 3);

    uint8_t req_bad_type[] = {192, 0x03, 0xC5, 0x00, 0x03, 1, 0, 32, 7, 0, 255, 2, 0x00};
    net_buf_simple_init_with_data(&nb, req_bad_type, sizeof(req_bad_type));
    nb.len = sizeof(req_bad_type);
    assert_int_equal(dlms_cosem_parse_request(&ctx, &nb, &tag, &cid, obis, &attr), -1);

    /* build_get_next：192 | 02 | invoke | block_number(4) */
    ctx.classic_block.current_block = 4;
    out->b.len = 0;
    assert_int_equal(dlms_cosem_build_get_next(&ctx, out), 0);
    const uint8_t want_next[] = {192, 0x02, 0xC2, 0, 0, 0, 5};
    assert_int_equal(out->b.len, sizeof(want_next));
    assert_memory_equal(out->b.data, want_next, sizeof(want_next));

    /* build_get_response：校验参数，布局 C4 | 01 | invoke | 00 | data */
    ctx.last_invoke = 0;
    out->b.len = 0;
    assert_int_equal(dlms_cosem_build_get_response(&ctx, DLMS_TYPE_UINT16, NULL, 2, out), -1);
    assert_int_equal(out->b.len, 0);
    assert_int_equal(dlms_cosem_build_get_response(&ctx, (dlms_data_type_t)0x63, NULL, 0, out),
                     -1);
    assert_int_equal(out->b.len, 0);
    uint16_t v = 2200;
    assert_int_equal(dlms_cosem_build_get_response(&ctx, DLMS_TYPE_UINT16, &v, 2, out), 0);
    const uint8_t want_get_resp[] = {196, 0x01, 0xC1, 0x00, 0x12, 0x08, 0x98};
    assert_int_equal(out->b.len, sizeof(want_get_resp));
    assert_memory_equal(out->b.data, want_get_resp, sizeof(want_get_resp));

    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

/* 驱动：写请求的类型与值域校验 */
static void test_driver_write_validation(void** state) {
    (void)state;
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];

    dlms_point_t pt = {.obis = {1, 0, 32, 7, 0, 255}, .class_id = 3, .attribute_index = 2,
                            .data_type = DLMS_WRITE_LONG_UNSIGNED};

    /* 1. 缺类型 → 拒绝 */
    memset(priv, 0, sizeof(priv));
    dlms_point_t no_type = pt;
    no_type.data_type = 0;
    assert_int_not_equal(dlms_driver.req_prepare(priv, 1, 0, NULL, 0, &no_type, sizeof(no_type),
                                                 true, 1.0),
                         0);

    /* 2. 类型不支持 → 拒绝 */
    memset(priv, 0, sizeof(priv));
    dlms_point_t bad_type = pt;
    bad_type.data_type = 0x09; /* octet-string 没有编码器 */
    assert_int_not_equal(dlms_driver.req_prepare(priv, 1, 0, NULL, 0, &bad_type, sizeof(bad_type),
                                                 true, 1.0),
                         0);

    /* 3. long-unsigned 值域 0..65535 */
    memset(priv, 0, sizeof(priv));
    assert_int_not_equal(dlms_driver.req_prepare(priv, 1, 0, NULL, 0, &pt, sizeof(pt), true,
                                                 70000.0),
                         0);
    memset(priv, 0, sizeof(priv));
    assert_int_not_equal(dlms_driver.req_prepare(priv, 1, 0, NULL, 0, &pt, sizeof(pt), true,
                                                 -1.0),
                         0);
    memset(priv, 0, sizeof(priv));
    assert_int_equal(dlms_driver.req_prepare(priv, 1, 0, NULL, 0, &pt, sizeof(pt), true, 65535.0),
                     0);

    /* 4. 读请求不看 data_type，也不受值域限制 */
    memset(priv, 0, sizeof(priv));
    assert_int_equal(dlms_driver.req_prepare(priv, 1, 0, NULL, 0, &no_type, sizeof(no_type), false,
                                             0.0),
                     0);

    /* 5. 点位描述尺寸不对 → 拒绝（void* 不校验长度就是隐患） */
    memset(priv, 0, sizeof(priv));
    assert_int_not_equal(dlms_driver.req_prepare(priv, 1, 0, NULL, 0, &pt, sizeof(pt) - 1, true,
                                                 1.0),
                         0);
}

static void test_response_rejects_short_and_block(void** state) {
    (void)state;

    dlms_cosem_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.state = COSEM_STATE_ASSOCIATED;

    dlms_variant_t var;
    struct net_buf_simple nb;

    // GET-Response 缺少 invoke id
    uint8_t short_get[] = {DLMS_SERVICE_GET_RESPONSE, 0x01};
    net_buf_simple_init_with_data(&nb, short_get, sizeof(short_get));
    nb.len = sizeof(short_get);
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), -1);

    // with-datablock 明确返回不支持，而不是解引用空重组缓冲
    uint8_t block[] = {DLMS_SERVICE_GET_RESPONSE, 0x02, 0xC1, 0x00, 0x00, 0x00, 0x01, 0x00};
    net_buf_simple_init_with_data(&nb, block, sizeof(block));
    nb.len = sizeof(block);
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), -4);

    // GET-Normal CHOICE [1] DAR -> -2（需要带 DAR 字节）
    uint8_t get_dar[] = {DLMS_SERVICE_GET_RESPONSE, 0x01, 0xC1, 0x01, 0x03};
    net_buf_simple_init_with_data(&nb, get_dar, sizeof(get_dar));
    nb.len = sizeof(get_dar);
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), -2);

    // GET-Normal CHOICE [0] Data 正常解码
    uint8_t get_data[] = {DLMS_SERVICE_GET_RESPONSE, 0x01, 0xC1, 0x00, 0x12, 0x08, 0x98};
    net_buf_simple_init_with_data(&nb, get_data, sizeof(get_data));
    nb.len = sizeof(get_data);
    assert_int_equal(dlms_cosem_decode_response(&ctx, &nb, &var), 0);
    assert_int_equal(var.type, DLMS_TYPE_UINT16);
    assert_int_equal(var.payload[0], 0x08);
    assert_int_equal(var.payload[1], 0x98);
}

static int _decode_apdu_with_driver(edge_driver_ctx_t* ctx, net_buf_pool_t* pool,
                                    const uint8_t* apdu, size_t len, double* out) {
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    mgr.client_addr = 0x01;
    mgr.server_addr = 0x03;
    net_buf_t* apdu_buf = net_buf_alloc(pool, 0);
    assert_non_null(apdu_buf);
    net_buf_simple_add_mem(&apdu_buf->b, apdu, len);
    net_buf_t* wire = net_buf_alloc(pool, 0);
    assert_non_null(wire);
    assert_true(dlms_hdlc_packetize(&mgr, apdu_buf, 0, 128, wire) > 0);
    net_buf_unref(apdu_buf);

    alignas(max_align_t) uint8_t req[REQ_DRV_PRIV_MAX];
    memset(req, 0, sizeof(req));
    size_t consumed = 0;
    int rc = dlms_driver.req_decode(req, ctx->priv, wire->b.data, wire->b.len, &consumed, out);
    net_buf_unref(wire);
    return rc;
}

/* 主站应答解码：常见整型按大端/符号扩展解出；不支持的类型必须报错而非静默 0 */
static void test_driver_response_scalar_types(void** state) {
    (void)state;
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 8, 512, 0, NULL, NULL), 0);
    edge_driver_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.pool = &pool;
    ctx.priv = calloc(1, dlms_driver.ctx_size);
    assert_non_null(ctx.priv);
    assert_int_equal(dlms_driver.on_init(&ctx), 0);

    double out = 0.0;
    const uint8_t get_u8[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_UINT8, 0x7F};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_u8, sizeof(get_u8), &out), 0);
    assert_true(out == 127.0);

    const uint8_t get_i8_neg[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_INT8, 0xFF};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_i8_neg, sizeof(get_i8_neg), &out),
                     0);
    assert_true(out == -1.0);

    const uint8_t get_i8_min[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_INT8, 0x80};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_i8_min, sizeof(get_i8_min), &out),
                     0);
    assert_true(out == -128.0);

    const uint8_t get_u16[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_UINT16, 0x08, 0x98};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_u16, sizeof(get_u16), &out), 0);
    assert_true(out == 2200.0);

    const uint8_t get_i16_neg[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_INT16, 0xFF, 0xFE};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_i16_neg, sizeof(get_i16_neg), &out),
                     0);
    assert_true(out == -2.0);

    const uint8_t get_i16_min[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_INT16, 0x80, 0x00};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_i16_min, sizeof(get_i16_min), &out),
                     0);
    assert_true(out == -32768.0);

    const uint8_t get_u32[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_UINT32, 0x00, 0x00, 0x01, 0x00};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_u32, sizeof(get_u32), &out), 0);
    assert_true(out == 256.0);

    const uint8_t get_i32_neg[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_INT32,
                                   0xFF, 0xFF, 0xFF, 0xFF};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_i32_neg, sizeof(get_i32_neg), &out),
                     0);
    assert_true(out == -1.0);

    const uint8_t get_i32_min[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_INT32,
                                   0x80, 0x00, 0x00, 0x00};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_i32_min, sizeof(get_i32_min), &out),
                     0);
    assert_true(out == -2147483648.0);

    const uint8_t get_enum[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_ENUM, 0x03};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_enum, sizeof(get_enum), &out), 0);
    assert_true(out == 3.0);

    /* 不支持类型（OctetString）返回错误，不静默产出 0 */
    out = 42.0;
    const uint8_t get_octets[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_OCTET_STRING,
                                  0x02, 0xAA, 0xBB};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_octets, sizeof(get_octets), &out),
                     -1);
    assert_true(out == 42.0);

    const uint8_t get_bool[] = {196, 0x01, 0xC1, 0x00, DLMS_TYPE_BOOLEAN, 0x01};
    assert_int_equal(_decode_apdu_with_driver(&ctx, &pool, get_bool, sizeof(get_bool), &out), -1);
    assert_true(out == 42.0);

    free(ctx.priv);
    net_buf_pool_destroy(&pool);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_set_request_layout),
        cmocka_unit_test(test_set_response_decodes),
        cmocka_unit_test(test_cosem_wire_layouts),
        cmocka_unit_test(test_response_rejects_short_and_block),
        cmocka_unit_test(test_driver_write_validation),
        cmocka_unit_test(test_driver_response_scalar_types),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
