extern int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

#include <cmocka.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dcu_698_appconn.h"
#include "dcu_698_axdr.h"
#include "dcu_698_class_event.h"
#include "dcu_698_file.h"
#include "dcu_698_harmonic.h"
#include "dcu_698_object_model.h"
#include "dcu_698_stat.h"
#include "dcu_comm_info.h"
#include "dcu_inventory.h"
#include "dcu_north_adapter.h"
#include "dcu_poller.h"
#include "dcu_relay_map.h"
#include "dcu_router.h"
#include "dlt698_codec.h"
#include "edge_driver.h"
#include "edge_slave_plane.h"
#include "net_buf.h"

extern const edge_driver_t dlt698_driver;

#define MK_OAD(oi, attr) (((uint32_t)(oi) << 16) | ((uint32_t)(attr) << 8))
#define MK_OMD(oi, method) (((uint32_t)(oi) << 16) | ((uint32_t)(method) << 8))

static dcu_inventory_t g_inv;
static dcu_poller_t g_poller;

static int setup_model(void **state) {
    (void)state;
    dcu_relay_map_bind(NULL);
    dcu_comm_info_reset();
    assert_int_equal(dcu_inventory_init(&g_inv), 0);
    assert_int_equal(dcu_poller_init(&g_poller), 0);
    router_sink_ops_t sink = {0};
    router_bus_ops_t bus = {0};
    assert_int_equal(dcu_698_object_model_init(&g_inv, &g_poller, sink, NULL, NULL, NULL, NULL, bus),
                     0);
    return 0;
}

static int teardown_model(void **state) {
    (void)state;
    dcu_698_object_model_reset();
    dcu_poller_destroy(&g_poller);
    dcu_inventory_destroy(&g_inv);
    dcu_relay_map_bind(NULL);
    dcu_comm_info_reset();
    return 0;
}

static dcu_event_obj_t g_evt_3000;
static dcu_event_obj_t g_evt_3005;
static dcu_event_obj_t g_evt_3011;

static int setup_model_events(void **state) {
    (void)state;
    dcu_relay_map_bind(NULL);
    dcu_comm_info_reset();
    assert_int_equal(dcu_inventory_init(&g_inv), 0);
    assert_int_equal(dcu_poller_init(&g_poller), 0);
    memset(&g_evt_3000, 0, sizeof(g_evt_3000));
    g_evt_3000.oi = OI_VOLTAGE_DROP;
    g_evt_3000.report_flag = 2;
    g_evt_3000.is_enabled = true;
    g_evt_3000.snapshot_count = 2;
    g_evt_3000.snapshot_oads[0] = OAD_VOLTAGE;
    g_evt_3000.snapshot_oads[1] = OAD_ACTIVE_ENERGY;
    memset(&g_evt_3005, 0, sizeof(g_evt_3005));
    g_evt_3005.oi = OI_OVER_CURRENT;
    g_evt_3005.is_enabled = true;
    memset(&g_evt_3011, 0, sizeof(g_evt_3011));
    g_evt_3011.oi = 0x3011;
    g_evt_3011.is_enabled = true;
    router_sink_ops_t sink = {0};
    router_bus_ops_t bus = {0};
    assert_int_equal(dcu_698_object_model_init(&g_inv, &g_poller, sink, NULL, NULL, &g_evt_3000,
                                               &g_evt_3005, bus),
                     0);
    dcu_698_object_model_set_event_3011(&g_evt_3011);
    return 0;
}

/* date_time_s 是设备本地民用时间：固定东八区，期望字节才能确定。 */
static char g_saved_tz[128];
static bool g_had_tz;

static int setup_event(void **state) {
    const char *tz = getenv("TZ");
    g_had_tz = tz != NULL;
    if (g_had_tz) snprintf(g_saved_tz, sizeof(g_saved_tz), "%s", tz);
    setenv("TZ", "CST-8", 1);
    (void)dcu_config_load(0, NULL, NULL, 0);
    tzset();
    return setup_model(state);
}

static int teardown_event(void **state) {
    int rc = teardown_model(state);
    if (g_had_tz) {
        setenv("TZ", g_saved_tz, 1);
    (void)dcu_config_load(0, NULL, NULL, 0);
    } else {
        unsetenv("TZ");
    (void)dcu_config_load(0, NULL, NULL, 0);
    }
    tzset();
    return rc;
}

static int _object_list(void *ctx, uint32_t oad, uint8_t *buf, size_t cap, size_t *len) {
    (void)ctx;
    (void)oad;
    return dcu_698_appconn_object_list(buf, cap, len) == 0 ? 0 : EDGE_SLAVE_SRC_TEMPORARY;
}

static size_t _build_frame(uint8_t *out, const uint8_t *apdu, size_t apdu_len) {
    size_t n = 0;
    out[n++] = DLT698_HEAD;
    size_t len_off = n;
    n += 2;
    out[n++] = 0x43;
    out[n++] = 0x00;
    out[n++] = 0x01;
    out[n++] = 0x10;
    uint16_t l = (uint16_t)(9 + apdu_len + 3 - 2);
    out[len_off] = (uint8_t)(l & 0xFF);
    out[len_off + 1] = (uint8_t)(l >> 8);
    uint16_t hcs = dlt698_calculate_fcs(out + 1, n - 1);
    out[n++] = (uint8_t)(hcs & 0xFF);
    out[n++] = (uint8_t)(hcs >> 8);
    memcpy(out + n, apdu, apdu_len);
    n += apdu_len;
    uint16_t fcs = dlt698_calculate_fcs(out + 1, n - 1);
    out[n++] = (uint8_t)(fcs & 0xFF);
    out[n++] = (uint8_t)(fcs >> 8);
    out[n++] = DLT698_END;
    return n;
}

static void _exchange(const uint8_t *apdu, size_t apdu_len, uint8_t *backing, size_t backing_cap,
                      uint8_t *svc_out, uint8_t **payload_out, size_t *payload_len_out,
                      size_t *frame_len_out) {
    uint8_t frame[512];
    assert_true(apdu_len + 16 <= sizeof(frame));
    size_t flen = _build_frame(frame, apdu, apdu_len);

    edge_slave_source_ops_t src = {0};
    src.object_list_oad = 0x44000200u;
    src.object_list = _object_list;
    src.resolve = dcu_north_resolve_scalar;
    src.resolve_axdr = dcu_north_resolve_axdr;
    src.accept_axdr = dcu_north_accept_axdr;
    src.accept_action = dcu_north_accept_action;
    src.action_result = dcu_698_axdr_action_result;

    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    memset(priv, 0, sizeof(priv));
    static uint8_t session[DRIVER_PRIV_SIZE];
    memset(session, 0, sizeof(session));

    net_buf_t out;
    memset(&out, 0, sizeof(out));
    net_buf_simple_init_with_data(&out.b, backing, backing_cap);
    size_t consumed = 0;
    assert_int_equal(
        dlt698_driver.req_slave_exchange(priv, session, frame, flen, &src, NULL, &out, &consumed),
        0);
    if (frame_len_out) *frame_len_out = out.b.len;

    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, out.b.data, out.b.len);
    nb.len = out.b.len;
    dlt698_addr_t sa;
    uint8_t choice = 0, piid = 0;
    assert_int_equal(
        dlt698_decode_frame_ex(&nb, &sa, svc_out, &choice, &piid, payload_out, payload_len_out),
        0);
}

static void _assert_get_data(uint32_t oad) {
    uint8_t apdu[8] = {
        DLT698_SVC_GET_REQ,
        0x01,
        0x01,
        (uint8_t)(oad >> 24),
        (uint8_t)(oad >> 16),
        (uint8_t)(oad >> 8),
        (uint8_t)oad,
        0x00,
    };
    uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    _exchange(apdu, sizeof(apdu), backing, sizeof(backing), &svc, &payload, &plen, NULL);
    assert_int_equal(svc, DLT698_SVC_GET_RES);
    assert_true(plen >= 6);
    assert_int_equal(payload[4], 0x01); /* GetResult ::= Data */
}

#define GET_DATA 0xFFu

static uint8_t _get_dar(uint32_t oad) {
    uint8_t apdu[8] = {
        DLT698_SVC_GET_REQ,
        0x01,
        0x01,
        (uint8_t)(oad >> 24),
        (uint8_t)(oad >> 16),
        (uint8_t)(oad >> 8),
        (uint8_t)oad,
        0x00,
    };
    uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    _exchange(apdu, sizeof(apdu), backing, sizeof(backing), &svc, &payload, &plen, NULL);
    assert_int_equal(svc, DLT698_SVC_GET_RES);
    assert_true(plen >= 6);
    if (payload[4] == 0x01) return 0xFF; /* GetResult ::= Data */
    assert_int_equal(payload[4], 0x00); /* GetResult ::= DAR */
    return payload[5];
}

/* GET 成功帧的 Data 字节（含类型标签），供整段载荷断言。 */
static void _get_data(uint32_t oad, uint8_t *buf, size_t cap, size_t *len) {
    uint8_t apdu[8] = {
        DLT698_SVC_GET_REQ,  0x01,         0x01, (uint8_t)(oad >> 24), (uint8_t)(oad >> 16),
        (uint8_t)(oad >> 8), (uint8_t)oad, 0x00,
    };
    uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    _exchange(apdu, sizeof(apdu), backing, sizeof(backing), &svc, &payload, &plen, NULL);
    assert_int_equal(svc, DLT698_SVC_GET_RES);
    assert_true(plen >= 7);
    assert_int_equal(payload[4], 0x01); /* GetResult ::= Data */
    size_t dlen = plen - 7;             /* OAD|choice|Data|follow|时间标签 */
    assert_true(dlen <= cap);
    memcpy(buf, payload + 5, dlen);
    *len = dlen;
}

static uint8_t _set_dar(uint32_t oad, const uint8_t *val, size_t val_len) {
    uint8_t apdu[64];
    size_t n = 0;
    apdu[n++] = DLT698_SVC_SET_REQ;
    apdu[n++] = 0x01;
    apdu[n++] = 0x02;
    apdu[n++] = (uint8_t)(oad >> 24);
    apdu[n++] = (uint8_t)(oad >> 16);
    apdu[n++] = (uint8_t)(oad >> 8);
    apdu[n++] = (uint8_t)oad;
    memcpy(apdu + n, val, val_len);
    n += val_len;
    apdu[n++] = 0x00;

    uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    _exchange(apdu, n, backing, sizeof(backing), &svc, &payload, &plen, NULL);
    assert_int_equal(svc, DLT698_SVC_SET_RES);
    assert_true(plen >= 5);
    return payload[4];
}

static uint8_t _action_dar(uint32_t omd, const uint8_t *param, size_t param_len) {
    uint8_t apdu[64];
    size_t n = 0;
    apdu[n++] = DLT698_SVC_ACTION_REQ;
    apdu[n++] = 0x01;
    apdu[n++] = 0x03;
    apdu[n++] = (uint8_t)(omd >> 24);
    apdu[n++] = (uint8_t)(omd >> 16);
    apdu[n++] = (uint8_t)(omd >> 8);
    apdu[n++] = (uint8_t)omd;
    if (param && param_len > 0) {
        memcpy(apdu + n, param, param_len);
        n += param_len;
    } else {
        apdu[n++] = DLT698_TAG_NULL;
    }
    apdu[n++] = 0x00;

    uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    _exchange(apdu, n, backing, sizeof(backing), &svc, &payload, &plen, NULL);
    assert_int_equal(svc, DLT698_SVC_ACTION_RES);
    assert_true(plen >= 5);
    return payload[4];
}

/* 发送 ACTION 并取回应答 Data（Data OPTIONAL=1）。返回 Data 长度；*dar_out 为 DAR。 */
static size_t _action_data(uint32_t omd, const uint8_t *param, size_t param_len, uint8_t *out,
                           size_t cap, uint8_t *dar_out) {
    uint8_t apdu[320];
    size_t n = 0;
    apdu[n++] = DLT698_SVC_ACTION_REQ;
    apdu[n++] = 0x01;
    apdu[n++] = 0x03;
    apdu[n++] = (uint8_t)(omd >> 24);
    apdu[n++] = (uint8_t)(omd >> 16);
    apdu[n++] = (uint8_t)(omd >> 8);
    apdu[n++] = (uint8_t)omd;
    assert_true(param_len == 0 || param != NULL);
    assert_true(n + param_len + 1 <= sizeof(apdu));
    if (param_len > 0) {
        memcpy(apdu + n, param, param_len);
        n += param_len;
    } else {
        apdu[n++] = DLT698_TAG_NULL;
    }
    apdu[n++] = 0x00;

    uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    _exchange(apdu, n, backing, sizeof(backing), &svc, &payload, &plen, NULL);
    assert_int_equal(svc, DLT698_SVC_ACTION_RES);
    assert_true(plen >= 6);
    *dar_out = payload[4];
    if (payload[4] != DLT698_DAR_SUCCESS || payload[5] != 0x01 || plen < 8) return 0;
    size_t dlen = plen - 8;
    assert_true(dlen <= cap);
    memcpy(out, payload + 6, dlen);
    return dlen;
}

static void test_p4_class13_control(void **state) {
    (void)state;
    static const uint8_t k_8000_attrs[] = {2, 4, 5};
    for (size_t i = 0; i < sizeof(k_8000_attrs); i++) {
        assert_int_equal(_get_dar(MK_OAD(0x8000, k_8000_attrs[i])), DLT698_DAR_TEMPORARY_FAILURE);
    }
    for (uint8_t attr = 2; attr <= 5; attr++) {
        assert_int_equal(_get_dar(MK_OAD(0x8001, attr)), DLT698_DAR_TEMPORARY_FAILURE);
    }
    for (uint16_t oi = 0x8100; oi <= 0x8103; oi++) {
        assert_int_equal(_get_dar(MK_OAD(oi, 2)), DLT698_DAR_TEMPORARY_FAILURE);
    }

    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 1};
    assert_int_equal(_set_dar(MK_OAD(0x8000, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    assert_int_equal(_set_dar(MK_OAD(0x8001, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    assert_int_equal(_set_dar(MK_OAD(0x8100, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    assert_int_equal(dcu_north_accept_axdr(NULL, MK_OAD(0x8000, 2), u8_val, sizeof(u8_val)),
                     EDGE_SLAVE_SRC_DENIED);

    /* 8000 ACTION 129/130/131 with empty relay map -> DAR 2 */
    const uint8_t p129[] = {
        DLT698_TAG_ARRAY, 1, DLT698_TAG_STRUCTURE, 4,
        DLT698_TAG_OAD, 0xF2, 0x05, 0x02, 0x01,
        DLT698_TAG_UNSIGNED, 5,
        DLT698_TAG_LONG_UNSIGNED, 0x00, 0x0A,
        DLT698_TAG_BOOLEAN, 0x00,
    };
    const uint8_t p130[] = {
        DLT698_TAG_ARRAY, 1, DLT698_TAG_STRUCTURE, 2,
        DLT698_TAG_OAD, 0xF2, 0x05, 0x02, 0x01,
        DLT698_TAG_ENUM, 0x01,
    };
    const uint8_t p131[] = {
        DLT698_TAG_ARRAY, 1, DLT698_TAG_STRUCTURE, 3,
        DLT698_TAG_OAD, 0xF2, 0x05, 0x02, 0x01,
        DLT698_TAG_ENUM, 0x00,
        DLT698_TAG_VISIBLE_STRING, 0x01, '0',
    };
    assert_int_equal(_action_dar(MK_OMD(0x8000, 129), p129, sizeof(p129)),
                     DLT698_DAR_TEMPORARY_FAILURE);
    assert_int_equal(_action_dar(MK_OMD(0x8000, 130), p130, sizeof(p130)),
                     DLT698_DAR_TEMPORARY_FAILURE);
    assert_int_equal(_action_dar(MK_OMD(0x8000, 131), p131, sizeof(p131)),
                     DLT698_DAR_TEMPORARY_FAILURE);

    /* Undefined attr -> DAR 4 */
    uint8_t tmp[64];
    size_t tlen = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x8000, 99), tmp, sizeof(tmp), &tlen),
                     EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x8001, 99), tmp, sizeof(tmp), &tlen),
                     EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x8103, 99), tmp, sizeof(tmp), &tlen),
                     EDGE_SLAVE_SRC_UNDEFINED);
}

static void test_p4_class18_file_transfer(void **state) {
    (void)state;
    static const uint16_t ois[] = {0xF000, 0xF001, 0xF002};
    static const uint8_t max_attr[] = {5, 4, 4};
    for (size_t i = 0; i < 3; i++) {
        for (uint8_t a = 1; a <= max_attr[i]; a++) {
            assert_int_equal(_get_dar(MK_OAD(ois[i], a)),
                             (ois[i] == 0xF001 && (a == 2 || a == 3 || a == 4))
                                 ? GET_DATA
                                 : DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
    }

    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    for (size_t i = 0; i < 3; i++) {
        assert_int_equal(_set_dar(MK_OAD(ois[i], 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    }

    /* F001 方法 1..6 无处理器 → DAR 5；M7..M10 标准参数都是结构，NULL → DAR 7。 */
    for (uint8_t m = 1; m <= 10; m++) {
        uint8_t want = (m >= 7) ? DLT698_DAR_TYPE_MISMATCH : DLT698_DAR_OBJECT_CLASS_MISMATCH;
        assert_int_equal(_action_dar(MK_OMD(0xF001, m), NULL, 0), want);
    }

    assert_int_equal(dcu_698_call(MK_OMD(0xF001, 11), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_698_call(MK_OMD(0xF000, 9), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0xF002, 9), NULL, 0),
                     EDGE_SLAVE_SRC_UNDEFINED);
    uint8_t rbuf[32];
    size_t rlen = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0xF001, 1), rbuf, sizeof(rbuf), &rlen),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x4300, 1), rbuf, sizeof(rbuf), &rlen),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x2301, 1), rbuf, sizeof(rbuf), &rlen),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_north_accept_action(NULL, MK_OMD(0x4300, 3), u8_val, sizeof(u8_val)),
                     EDGE_SLAVE_SRC_TYPE_MISMATCH);
    assert_int_equal(dcu_north_accept_axdr(NULL, 0x45100500u, u8_val, sizeof(u8_val)),
                     EDGE_SLAVE_SRC_DENIED);

    /* Scalar obj->read on Class 23 group (0x2301 A2..A10)；A3..A10 无 producer 回 DAR 5。 */
    const dcu_698_object_t *gobj = dcu_698_find(0x2301);
    assert_non_null(gobj);
    assert_non_null(gobj->read);
    uint32_t gcnt = 99;
    assert_int_equal(gobj->read(gobj, 2, 0, &gcnt), 0);
    assert_int_equal(gobj->read(gobj, 1, 0, &gcnt), EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(gobj->read(gobj, 99, 0, &gcnt), EDGE_SLAVE_SRC_UNDEFINED);
    int64_t gval = 0;
    for (uint8_t a = 3; a <= 10; a++) {
        assert_int_equal(gobj->read(gobj, a, 0, &gval), EDGE_SLAVE_SRC_CLASS_MISMATCH);
    }
}

/* DCU-AUDIT-02：F001 标准帧端到端（A3 enum / A4 bit-string / M9 应答块数据 / M10 DAR 5）。 */
static void test_p4_class18_f001_standard_frames(void **state) {
    (void)state;
    uint8_t file[300];
    for (size_t i = 0; i < sizeof(file); i++) file[i] = (uint8_t)(i * 7u + 3u);
    uint32_t crc = dcu_698_file_crc32(file, sizeof(file));
    uint8_t crc_be[4] = {(uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8),
                         (uint8_t)crc};

    uint8_t data[512];
    uint8_t dar = 0xFF;
    size_t dlen = 0;

    /* 无会话 M9 → DAR 5（缺源）。 */
    static const uint8_t m9_std[] = {DLT698_TAG_STRUCTURE, 1, DLT698_TAG_LONG_UNSIGNED, 0, 0};
    dlen = _action_data(MK_OMD(0xF001, 9), m9_std, sizeof(m9_std), data, sizeof(data), &dar);
    assert_int_equal(dar, DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(dlen, 0u);

    /* M7 标准 structure(3){文件信息(6), 传输块大小, 校验(2)}。 */
    uint8_t m7[128];
    size_t n = 0;
    m7[n++] = DLT698_TAG_STRUCTURE;
    m7[n++] = 3;
    m7[n++] = DLT698_TAG_STRUCTURE;
    m7[n++] = 6;
    m7[n++] = DLT698_TAG_VISIBLE_STRING;
    m7[n++] = 3;
    memcpy(m7 + n, "fw1", 3);
    n += 3;
    m7[n++] = DLT698_TAG_VISIBLE_STRING;
    m7[n++] = 3;
    memcpy(m7 + n, "fw1", 3);
    n += 3;
    m7[n++] = DLT698_TAG_DOUBLE_LONG_UNSIGNED;
    m7[n++] = 0x00;
    m7[n++] = 0x00;
    m7[n++] = 0x01;
    m7[n++] = 0x2C;
    m7[n++] = 0x04;
    m7[n++] = 3;
    m7[n++] = 0xC0;
    m7[n++] = DLT698_TAG_VISIBLE_STRING;
    m7[n++] = 4;
    memcpy(m7 + n, "V1.0", 4);
    n += 4;
    m7[n++] = DLT698_TAG_ENUM;
    m7[n++] = 0;
    m7[n++] = DLT698_TAG_LONG_UNSIGNED;
    m7[n++] = 0x01;
    m7[n++] = 0x00;
    m7[n++] = DLT698_TAG_STRUCTURE;
    m7[n++] = 2;
    m7[n++] = DLT698_TAG_ENUM;
    m7[n++] = 0;
    m7[n++] = DLT698_TAG_OCTET_STRING;
    m7[n++] = 4;
    memcpy(m7 + n, crc_be, 4);
    n += 4;
    dlen = _action_data(MK_OMD(0xF001, 7), m7, n, data, sizeof(data), &dar);
    assert_int_equal(dar, DLT698_DAR_SUCCESS);
    assert_int_equal(dlen, 0u);

    uint8_t got[64];
    size_t glen = 0;
    _get_data(MK_OAD(0xF001, 3), got, sizeof(got), &glen);
    static const uint8_t a3_start[] = {DLT698_TAG_ENUM, 0};
    assert_int_equal(glen, sizeof(a3_start));
    assert_memory_equal(got, a3_start, sizeof(a3_start));
    _get_data(MK_OAD(0xF001, 4), got, sizeof(got), &glen);
    static const uint8_t a4_start[] = {0x04, 2, 0};
    assert_int_equal(glen, sizeof(a4_start));
    assert_memory_equal(got, a4_start, sizeof(a4_start));

    /* 未写块 → DAR 2。 */
    dlen = _action_data(MK_OMD(0xF001, 9), m9_std, sizeof(m9_std), data, sizeof(data), &dar);
    assert_int_equal(dar, DLT698_DAR_TEMPORARY_FAILURE);
    assert_int_equal(dlen, 0u);

    for (uint16_t blk = 0; blk < 2; blk++) {
        uint8_t m8[300];
        size_t dl = blk == 0 ? 256 : 44;
        size_t k = 0;
        m8[k++] = DLT698_TAG_STRUCTURE;
        m8[k++] = 2;
        m8[k++] = DLT698_TAG_LONG_UNSIGNED;
        m8[k++] = 0;
        m8[k++] = (uint8_t)blk;
        m8[k++] = DLT698_TAG_OCTET_STRING;
        if (dl >= 0x100) {
            m8[k++] = 0x82;
            m8[k++] = (uint8_t)(dl >> 8);
            m8[k++] = (uint8_t)dl;
        } else {
            m8[k++] = (uint8_t)dl;
        }
        memcpy(m8 + k, file + blk * 256, dl);
        k += dl;
        dlen = _action_data(MK_OMD(0xF001, 8), m8, k, data, sizeof(data), &dar);
        assert_int_equal(dar, DLT698_DAR_SUCCESS);
        assert_int_equal(dlen, 0u);
    }

    _get_data(MK_OAD(0xF001, 3), got, sizeof(got), &glen);
    static const uint8_t a3_done[] = {DLT698_TAG_ENUM, 100};
    assert_int_equal(glen, sizeof(a3_done));
    assert_memory_equal(got, a3_done, sizeof(a3_done));
    _get_data(MK_OAD(0xF001, 4), got, sizeof(got), &glen);
    static const uint8_t a4_done[] = {0x04, 2, 0xC0};
    assert_int_equal(glen, sizeof(a4_done));
    assert_memory_equal(got, a4_done, sizeof(a4_done));

    /* M9 块 0 → structure(1){octet-string 256}（长度 0x82 0x01 0x00）。 */
    dlen = _action_data(MK_OMD(0xF001, 9), m9_std, sizeof(m9_std), data, sizeof(data), &dar);
    assert_int_equal(dar, DLT698_DAR_SUCCESS);
    assert_int_equal(dlen, 262u);
    assert_int_equal(data[0], DLT698_TAG_STRUCTURE);
    assert_int_equal(data[1], 1u);
    assert_int_equal(data[2], DLT698_TAG_OCTET_STRING);
    assert_int_equal(data[3], 0x82u);
    assert_int_equal(data[4], 0x01u);
    assert_int_equal(data[5], 0x00u);
    assert_memory_equal(data + 6, file, 256u);

    static const uint8_t m9_blk1[] = {DLT698_TAG_STRUCTURE, 1, DLT698_TAG_LONG_UNSIGNED, 0, 1};
    dlen = _action_data(MK_OMD(0xF001, 9), m9_blk1, sizeof(m9_blk1), data, sizeof(data), &dar);
    assert_int_equal(dar, DLT698_DAR_SUCCESS);
    assert_int_equal(dlen, 2u + 1u + 1u + 44u);
    assert_int_equal(data[3], 44u);
    assert_memory_equal(data + 4, file + 256, 44u);

    /* M10 标准 structure(5) → DAR 5（无 ESAM/软件镜像来源）。 */
    uint8_t m10[32];
    size_t mn = 0;
    m10[mn++] = DLT698_TAG_STRUCTURE;
    m10[mn++] = 5;
    m10[mn++] = DLT698_TAG_UNSIGNED;
    m10[mn++] = 0;
    m10[mn++] = DLT698_TAG_UNSIGNED;
    m10[mn++] = 0;
    m10[mn++] = DLT698_TAG_DOUBLE_LONG_UNSIGNED;
    memset(m10 + mn, 0, 4);
    mn += 4;
    m10[mn++] = DLT698_TAG_DOUBLE_LONG_UNSIGNED;
    memset(m10 + mn, 0, 4);
    mn += 4;
    m10[mn++] = DLT698_TAG_LONG_UNSIGNED;
    m10[mn++] = 0;
    m10[mn++] = 0;
    dlen = _action_data(MK_OMD(0xF001, 10), m10, mn, data, sizeof(data), &dar);
    assert_int_equal(dar, DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(dlen, 0u);

    /* 旧非标帧：M9 裸 long-unsigned → DAR 7。 */
    static const uint8_t m9_bare[] = {DLT698_TAG_LONG_UNSIGNED, 0, 0};
    dlen = _action_data(MK_OMD(0xF001, 9), m9_bare, sizeof(m9_bare), data, sizeof(data), &dar);
    assert_int_equal(dar, DLT698_DAR_TYPE_MISMATCH);
    assert_int_equal(dlen, 0u);
}

static void test_p4_class19_a5_a6_standard_types(void **state) {
    (void)state;
    /* 表178：A5 子设备列表 array OI（无来源 -> DAR 5，不返回空数组）；
     * A6 支持规约列表 array visible-string。A1/A7..A10 类定义但无来源 -> DAR 5。 */
    assert_int_equal(_get_dar(MK_OAD(0x4300, 1)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_get_dar(MK_OAD(0x4300, 5)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    for (uint8_t a = 7; a <= 10; a++) {
        assert_int_equal(_get_dar(MK_OAD(0x4300, a)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    }

    static const uint8_t expected[] = {
        0x01, 0x02, 0x0A, 0x0A, 'D', 'L', '/', 'T', '6', '9', '8', '.', '4', '5',
        0x0A, 0x0C, 'D', 'L', '/', 'T', '6', '4', '5', '-', '2', '0', '0', '7',
    };
    uint8_t data[64];
    size_t dlen = 0;
    _get_data(MK_OAD(0x4300, 6), data, sizeof(data), &dlen);
    assert_int_equal(dlen, sizeof(expected));
    assert_memory_equal(data, expected, sizeof(expected));
}

static void test_p4_class19_device_mgmt(void **state) {
    (void)state;
    for (uint8_t a = 2; a <= 4; a++) {
        _assert_get_data(MK_OAD(0x4300, a));
    }
    assert_int_equal(_get_dar(MK_OAD(0x4300, 11)), DLT698_DAR_DENIED);

    static const uint16_t sub_ois[] = {0x4307, 0x4308, 0x4309};
    for (size_t i = 0; i < 3; i++) {
        for (uint8_t a = 1; a <= 10; a++) {
            assert_int_equal(_get_dar(MK_OAD(sub_ois[i], a)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
    }

    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    assert_int_equal(_set_dar(MK_OAD(0x4300, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    assert_int_equal(_set_dar(MK_OAD(0x4300, 6), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    for (size_t i = 0; i < 3; i++) {
        assert_int_equal(_set_dar(MK_OAD(sub_ois[i], 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    }

    const uint8_t null_arg[] = {DLT698_TAG_NULL};
    assert_int_equal(_action_dar(MK_OMD(0x4300, 1), null_arg, sizeof(null_arg)),
                     DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x4300, 2), null_arg, sizeof(null_arg)),
                     DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x4300, 4), null_arg, sizeof(null_arg)),
                     DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x4300, 3), null_arg, sizeof(null_arg)), DLT698_DAR_SUCCESS);
    /* setup_model 没有绑定事件实例：M5 无源回 DAR 5，不得空成功。 */
    assert_int_equal(_action_dar(MK_OMD(0x4300, 5), null_arg, sizeof(null_arg)),
                     DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x4300, 6), null_arg, sizeof(null_arg)), DLT698_DAR_SUCCESS);

    /* M3/M5/M6 参数非 NULL -> DAR 7，且不产生副作用。 */
    assert_int_equal(_action_dar(MK_OMD(0x4300, 3), u8_val, sizeof(u8_val)),
                     DLT698_DAR_TYPE_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x4300, 5), u8_val, sizeof(u8_val)),
                     DLT698_DAR_TYPE_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x4300, 6), u8_val, sizeof(u8_val)),
                     DLT698_DAR_TYPE_MISMATCH);

    for (size_t i = 0; i < 3; i++) {
        for (uint8_t m = 1; m <= 6; m++) {
            assert_int_equal(_action_dar(MK_OMD(sub_ois[i], m), NULL, 0),
                             DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
        for (uint8_t m = 127; m <= 129; m++) {
            assert_int_equal(_action_dar(MK_OMD(sub_ois[i], m), NULL, 0),
                             DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
    }

    assert_int_equal(dcu_698_call(MK_OMD(0x4300, 5), NULL, NULL),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_698_call(MK_OMD(0x4300, 127), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_698_call(MK_OMD(0x4307, 130), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_698_call(MK_OMD(0x4309, 7), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
}

static void test_p4_class19_m5_clears_event_storage(void **state) {
    (void)state;
    assert_int_equal(dcu_698_event_append(&g_evt_3000, 1, 123, 1700000000, false), 0);
    assert_int_equal(dcu_698_event_append(&g_evt_3005, 2, 456, 1700000000, false), 0);
    assert_int_equal(dcu_698_event_append(&g_evt_3011, 0, 789, 1700000000, false), 0);

    uint8_t data[256];
    size_t dlen = 0;
    _get_data(MK_OAD(0x3000, 3), data, sizeof(data), &dlen);
    static const uint8_t one_record[] = {0x02, 0x04, 0x12, 0x00, 0x01, 0x12, 0x00, 0x00,
                                         0x12, 0x00, 0x00, 0x12, 0x00, 0x00};
    assert_int_equal(dlen, sizeof(one_record));
    assert_memory_equal(data, one_record, sizeof(one_record));

    const uint8_t null_arg[] = {DLT698_TAG_NULL};
    assert_int_equal(_action_dar(MK_OMD(0x4300, 5), null_arg, sizeof(null_arg)),
                     DLT698_DAR_SUCCESS);

    static const uint8_t no_records[] = {0x02, 0x04, 0x12, 0x00, 0x00, 0x12, 0x00, 0x00,
                                         0x12, 0x00, 0x00, 0x12, 0x00, 0x00};
    _get_data(MK_OAD(0x3000, 3), data, sizeof(data), &dlen);
    assert_int_equal(dlen, sizeof(no_records));
    assert_memory_equal(data, no_records, sizeof(no_records));

    _get_data(MK_OAD(0x3000, 6), data, sizeof(data), &dlen);
    assert_int_equal(dlen, 2);
    assert_int_equal(data[0], 0x01);
    assert_int_equal(data[1], 0x00);

    _get_data(MK_OAD(0x3005, 3), data, sizeof(data), &dlen);
    assert_int_equal(dlen, sizeof(no_records));
    assert_memory_equal(data, no_records, sizeof(no_records));

    _get_data(MK_OAD(0x3011, 2), data, sizeof(data), &dlen);
    assert_int_equal(dlen, 2);
    assert_int_equal(data[0], 0x01);
    assert_int_equal(data[1], 0x00);

    /* 配置字段保留：A11 enum(2)、A12 bool(true)、A2 关联对象表不变。 */
    _get_data(MK_OAD(0x3000, 11), data, sizeof(data), &dlen);
    assert_int_equal(dlen, 2);
    assert_int_equal(data[0], DLT698_TAG_ENUM);
    assert_int_equal(data[1], 2);
    _get_data(MK_OAD(0x3000, 12), data, sizeof(data), &dlen);
    assert_int_equal(dlen, 2);
    assert_int_equal(data[0], DLT698_TAG_BOOLEAN);
    assert_int_equal(data[1], 1);
    _get_data(MK_OAD(0x3000, 2), data, sizeof(data), &dlen);
    assert_int_equal(dlen, 2 + 2 * 5);
    assert_int_equal(data[0], DLT698_TAG_ARRAY);
    assert_int_equal(data[1], 2);
}

static void test_p4_class19_m5_without_event_storage_dar5(void **state) {
    (void)state;
    const uint8_t null_arg[] = {DLT698_TAG_NULL};
    assert_int_equal(_action_dar(MK_OMD(0x4300, 5), null_arg, sizeof(null_arg)),
                     DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(dcu_698_call(MK_OMD(0x4300, 5), NULL, NULL),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
}

static void test_p4_class19_m3_preserves_group_config(void **state) {
    (void)state;
    /* Class 23 A2 是静态配置：2301 M3 添加一个成员。 */
    static const uint8_t member[] = {0x02, 0x03, 0x55, 0x06, 0x05, 0x00, 0x00,
                                     0x00, 0x00, 0x01, 0x16, 0x00, 0x16, 0x00};
    assert_int_equal(_action_dar(MK_OMD(0x2301, 3), member, sizeof(member)),
                     DLT698_DAR_SUCCESS);

    uint8_t before[128];
    size_t before_len = 0;
    _get_data(MK_OAD(0x2301, 2), before, sizeof(before), &before_len);
    assert_true(before_len > 2);

    /* 统计数据先配置一条条目；M3 只清统计，不清 Class 23 成员配置。 */
    dcu_stat_op_t op = {.method = 3, .src_oad = OAD_VOLTAGE, .period_s = 60};
    assert_int_equal(dcu_698_call(MK_OMD(0x2100, 3), &op, NULL), 0);
    const dcu_stat_entry_t *entries = NULL;
    size_t entry_count = 0;
    assert_int_equal(dcu_698_stat_get_entries(0x2100, &entries, &entry_count), 0);
    assert_int_equal(entry_count, 1);

    const uint8_t null_arg[] = {DLT698_TAG_NULL};
    assert_int_equal(_action_dar(MK_OMD(0x4300, 3), null_arg, sizeof(null_arg)),
                     DLT698_DAR_SUCCESS);

    uint8_t after[128];
    size_t after_len = 0;
    _get_data(MK_OAD(0x2301, 2), after, sizeof(after), &after_len);
    assert_int_equal(after_len, before_len);
    assert_memory_equal(after, before, before_len);

    assert_int_equal(dcu_698_stat_get_entries(0x2100, &entries, &entry_count), 0);
    assert_int_equal(entry_count, 0);
}

static void test_p4_class20_appconn_and_acl(void **state) {
    (void)state;
    uint8_t list_buf[EDGE_SLAVE_AXDR_MAX];
    size_t list_len = 0;
    assert_int_equal(dcu_698_appconn_object_list(list_buf, sizeof(list_buf), &list_len), 0);
    assert_true(list_len > 3);
    assert_int_equal(list_buf[0], 0x01);
    assert_int_equal(list_buf[1], 0x81);
    assert_int_equal(list_buf[2], 0x96);

    /* Full 698 GET 4400 A2 frame -> 7843 B response */
    const uint8_t get_4400[] = {DLT698_SVC_GET_REQ, 0x01, 0x01, 0x44, 0x00, 0x02, 0x00, 0x00};
    static uint8_t backing[8192];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    size_t frame_len = 0;
    _exchange(get_4400, sizeof(get_4400), backing, sizeof(backing), &svc, &payload, &plen,
              &frame_len);
    assert_int_equal(svc, DLT698_SVC_GET_RES);
    assert_int_equal(frame_len, 7843);
    assert_true(plen > 8);
    assert_int_equal(payload[4], 0x01); /* GetResult ::= Data */
    assert_int_equal(payload[5], 0x01);
    assert_int_equal(payload[6], 0x81);
    assert_int_equal(payload[7], 0x96);

    /* ACL enforcement: authorized GET passes ACL vs unauthorized SET -> DAR 3 */
    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    assert_int_equal(_set_dar(MK_OAD(0x4400, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    assert_int_equal(_set_dar(MK_OAD(0x4300, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);

    /* Unknown OI: DAR 3 at ACL layer, DAR 6 at resolver */
    assert_int_equal(_get_dar(MK_OAD(0x1234, 2)), DLT698_DAR_DENIED);
    uint8_t tmp[64];
    size_t tlen = 0;
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x1234, 2), tmp, sizeof(tmp), &tlen),
                     EDGE_SLAVE_SRC_NOT_FOUND);
}

static void test_p4_class21_esam(void **state) {
    (void)state;
    for (uint8_t a = 1; a <= 15; a++) {
        assert_int_equal(_get_dar(MK_OAD(0xF100, a)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    }

    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    assert_int_equal(_set_dar(MK_OAD(0xF100, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);

    for (uint8_t m = 1; m <= 12; m++) {
        assert_int_equal(_action_dar(MK_OMD(0xF100, m), NULL, 0), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    }

    assert_int_equal(dcu_698_call(MK_OMD(0xF100, 13), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(dcu_698_call(MK_OMD(0xF100, 99), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
}

static void test_p4_class22_peripheral(void **state) {
    (void)state;
    /* F200 existing product behavior: A2 -> DAR 2, A3/A4 -> DAR 5 */
    assert_int_equal(_get_dar(MK_OAD(0xF200, 2)), DLT698_DAR_TEMPORARY_FAILURE);
    assert_int_equal(_get_dar(MK_OAD(0xF200, 3)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_get_dar(MK_OAD(0xF200, 4)), DLT698_DAR_OBJECT_CLASS_MISMATCH);

    /* F201..F20C honest DAR 2/5 */
    for (uint16_t oi = 0xF201; oi <= 0xF20C; oi++) {
        assert_int_equal(_get_dar(MK_OAD(oi, 2)), DLT698_DAR_TEMPORARY_FAILURE);
        uint8_t tmp[64];
        size_t tlen = 0;
        assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(oi, 3), tmp, sizeof(tmp), &tlen),
                         EDGE_SLAVE_SRC_CLASS_MISMATCH);
        assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(oi, 99), tmp, sizeof(tmp), &tlen),
                         EDGE_SLAVE_SRC_UNDEFINED);
    }
    assert_int_equal(_get_dar(MK_OAD(0xF203, 4)), DLT698_DAR_TEMPORARY_FAILURE);
    assert_int_equal(_get_dar(MK_OAD(0xF209, 5)), DLT698_DAR_TEMPORARY_FAILURE);
    assert_int_equal(_get_dar(MK_OAD(0xF20C, 5)), DLT698_DAR_TEMPORARY_FAILURE);

    /* SET on read-only F201 -> DAR 3 */
    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    assert_int_equal(_set_dar(MK_OAD(0xF201, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
    assert_int_equal(dcu_north_accept_axdr(NULL, MK_OAD(0xF201, 2), u8_val, sizeof(u8_val)),
                     EDGE_SLAVE_SRC_DENIED);
}

static void test_p4_class23_group(void **state) {
    (void)state;
    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    const uint8_t null_arg[] = {DLT698_TAG_NULL};
    uint8_t tmp[64];
    size_t tlen = 0;

    for (uint16_t oi = 0x2301; oi <= 0x2308; oi++) {
        _assert_get_data(MK_OAD(oi, 2));
        /* A3..A10 没有总加值 producer，按拍板回 DAR 5。 */
        for (uint8_t a = 3; a <= 10; a++) {
            assert_int_equal(_get_dar(MK_OAD(oi, a)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
        assert_int_equal(_get_dar(MK_OAD(oi, 1)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
        for (uint8_t a = 11; a <= 18; a++) {
            assert_int_equal(_get_dar(MK_OAD(oi, a)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
        assert_int_equal(_set_dar(MK_OAD(oi, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
        /* M1 清空标准帧成功；M2 可选执行无产品语义回 DAR 5；M5 参数必须是 TSA。 */
        assert_int_equal(_action_dar(MK_OMD(oi, 1), null_arg, sizeof(null_arg)),
                         DLT698_DAR_SUCCESS);
        assert_int_equal(_action_dar(MK_OMD(oi, 2), null_arg, sizeof(null_arg)),
                         DLT698_DAR_OBJECT_CLASS_MISMATCH);
        assert_int_equal(_action_dar(MK_OMD(oi, 5), null_arg, sizeof(null_arg)),
                         DLT698_DAR_TYPE_MISMATCH);
        assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(oi, 19), tmp, sizeof(tmp), &tlen),
                         EDGE_SLAVE_SRC_UNDEFINED);
        assert_int_equal(dcu_698_call(MK_OMD(oi, 6), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    }
}

/* 表192 标准配置单元：structure(3){TSA, 总加标志, 运算符}。 */
static void _group_unit_bytes(uint8_t out[14], uint8_t id) {
    static const uint8_t head[] = {2, 3, 85, 6, 0x05, 0, 0, 0, 0};
    memcpy(out, head, sizeof(head));
    out[9] = id;
    out[10] = 0x16;
    out[11] = 0;
    out[12] = 0x16;
    out[13] = 0;
}

static void _group_tsa_bytes(uint8_t out[8], uint8_t id) {
    static const uint8_t head[] = {85, 6, 0x05, 0, 0, 0, 0};
    memcpy(out, head, sizeof(head));
    out[7] = id;
}

static void test_p4_class23_standard_frames(void **state) {
    (void)state;
    const uint8_t null_arg[] = {DLT698_TAG_NULL};
    static const uint8_t u1[] = {2, 3, 85, 6, 0x05, 0, 0, 0, 0, 1, 0x16, 0, 0x16, 0};
    static const uint8_t u2[] = {2, 3, 85, 6, 0x05, 0, 0, 0, 0, 2, 0x16, 1, 0x16, 1};
    static const uint8_t u3[] = {2, 3, 85, 6, 0x05, 0, 0, 0, 0, 3, 0x16, 0, 0x16, 0};
    static const uint8_t u2_forward_add[] = {2, 3, 85, 6, 0x05, 0, 0, 0, 0, 2, 0x16, 0, 0x16, 0};
    static const uint8_t m5_u2[] = {85, 6, 0x05, 0, 0, 0, 0, 2};
    static const uint8_t empty_a2[] = {1, 0};
    uint8_t one_a2[2 + sizeof(u1)];
    uint8_t three_a2[2 + sizeof(u1) + sizeof(u2) + sizeof(u3)];
    uint8_t updated_a2[sizeof(three_a2)];
    uint8_t two_a2[2 + sizeof(u1) + sizeof(u3)];
    uint8_t m4[2 + sizeof(u2) + sizeof(u3)];
    uint8_t got[256];
    size_t glen = 0;

    one_a2[0] = 1;
    one_a2[1] = 1;
    memcpy(one_a2 + 2, u1, sizeof(u1));

    three_a2[0] = 1;
    three_a2[1] = 3;
    memcpy(three_a2 + 2, u1, sizeof(u1));
    memcpy(three_a2 + 2 + sizeof(u1), u2, sizeof(u2));
    memcpy(three_a2 + 2 + sizeof(u1) + sizeof(u2), u3, sizeof(u3));

    memcpy(updated_a2, three_a2, sizeof(three_a2));
    memcpy(updated_a2 + 2 + sizeof(u1), u2_forward_add, sizeof(u2_forward_add));

    two_a2[0] = 1;
    two_a2[1] = 2;
    memcpy(two_a2 + 2, u1, sizeof(u1));
    memcpy(two_a2 + 2 + sizeof(u1), u3, sizeof(u3));

    m4[0] = DLT698_TAG_ARRAY;
    m4[1] = 2;
    memcpy(m4 + 2, u2, sizeof(u2));
    memcpy(m4 + 2 + sizeof(u2), u3, sizeof(u3));

    /* M1 清空标准帧：NULL 参数，空组仍成功。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 1), null_arg, sizeof(null_arg)),
                     DLT698_DAR_SUCCESS);
    _get_data(MK_OAD(0x2301, 2), got, sizeof(got), &glen);
    assert_int_equal(glen, sizeof(empty_a2));
    assert_memory_equal(got, empty_a2, sizeof(empty_a2));

    /* M3 添加一个标准配置单元，A2 精确回读。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 3), u1, sizeof(u1)), DLT698_DAR_SUCCESS);
    _get_data(MK_OAD(0x2301, 2), got, sizeof(got), &glen);
    assert_int_equal(glen, sizeof(one_a2));
    assert_memory_equal(got, one_a2, sizeof(one_a2));

    /* M4 原子批量添加两个单元。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 4), m4, sizeof(m4)), DLT698_DAR_SUCCESS);
    _get_data(MK_OAD(0x2301, 2), got, sizeof(got), &glen);
    assert_int_equal(glen, sizeof(three_a2));
    assert_memory_equal(got, three_a2, sizeof(three_a2));

    /* M3 同 TSA 原地更新方向与运算符，顺序不变。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 3), u2_forward_add, sizeof(u2_forward_add)),
                     DLT698_DAR_SUCCESS);
    _get_data(MK_OAD(0x2301, 2), got, sizeof(got), &glen);
    assert_int_equal(glen, sizeof(updated_a2));
    assert_memory_equal(got, updated_a2, sizeof(updated_a2));

    /* M5 删除一个 TSA，A2 只去掉该单元。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 5), m5_u2, sizeof(m5_u2)), DLT698_DAR_SUCCESS);
    _get_data(MK_OAD(0x2301, 2), got, sizeof(got), &glen);
    assert_int_equal(glen, sizeof(two_a2));
    assert_memory_equal(got, two_a2, sizeof(two_a2));

    /* 再删同一个 TSA：DAR 6，表不变。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 5), m5_u2, sizeof(m5_u2)),
                     DLT698_DAR_OBJECT_NOT_FOUND);

    /* M2 无产品语义回 DAR 5；M1 参数非 NULL 回 DAR 7。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 2), null_arg, sizeof(null_arg)),
                     DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x2301, 1), u1, sizeof(u1)),
                     DLT698_DAR_TYPE_MISMATCH);

    /* M3 畸形参数：结构个数、枚举、TSA 长度。 */
    static const uint8_t bad_struct[] = {2, 2, 85, 6, 0x05, 0, 0, 0, 0, 1};
    static const uint8_t bad_enum[] = {2, 3, 85, 6, 0x05, 0, 0, 0, 0, 1, 0x16, 2, 0x16, 0};
    static const uint8_t bad_tsa[] = {2, 3, 85, 1, 0x05, 0x16, 0, 0x16, 0};
    assert_int_equal(_action_dar(MK_OMD(0x2301, 3), bad_struct, sizeof(bad_struct)),
                     DLT698_DAR_TYPE_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x2301, 3), bad_enum, sizeof(bad_enum)),
                     DLT698_DAR_TYPE_MISMATCH);
    assert_int_equal(_action_dar(MK_OMD(0x2301, 3), bad_tsa, sizeof(bad_tsa)),
                     DLT698_DAR_TYPE_MISMATCH);

    /* M4 空数组：成功空操作。 */
    static const uint8_t empty_batch[] = {1, 0};
    assert_int_equal(_action_dar(MK_OMD(0x2301, 4), empty_batch, sizeof(empty_batch)),
                     DLT698_DAR_SUCCESS);

    /* 容量：16 个后第 17 个 M3 新 TSA 回 DAR 2，表不变。 */
    assert_int_equal(_action_dar(MK_OMD(0x2301, 1), null_arg, sizeof(null_arg)),
                     DLT698_DAR_SUCCESS);
    for (uint8_t i = 0; i < 16; i++) {
        uint8_t unit[14];
        _group_unit_bytes(unit, i);
        assert_int_equal(_action_dar(MK_OMD(0x2301, 3), unit, sizeof(unit)), DLT698_DAR_SUCCESS);
    }
    uint8_t unit17[14];
    _group_unit_bytes(unit17, 16);
    assert_int_equal(_action_dar(MK_OMD(0x2301, 3), unit17, sizeof(unit17)),
                     DLT698_DAR_TEMPORARY_FAILURE);
    _get_data(MK_OAD(0x2301, 2), got, sizeof(got), &glen);
    assert_int_equal(got[1], 16);

    /* M4 批量溢出：删一个到 15，再批量加两个新 TSA 回 DAR 2，表保持 15。 */
    uint8_t m5_u0[8];
    _group_tsa_bytes(m5_u0, 0);
    assert_int_equal(_action_dar(MK_OMD(0x2301, 5), m5_u0, sizeof(m5_u0)), DLT698_DAR_SUCCESS);
    uint8_t batch2[2 + 14 + 14];
    batch2[0] = DLT698_TAG_ARRAY;
    batch2[1] = 2;
    _group_unit_bytes(batch2 + 2, 100);
    _group_unit_bytes(batch2 + 2 + 14, 101);
    assert_int_equal(_action_dar(MK_OMD(0x2301, 4), batch2, sizeof(batch2)),
                     DLT698_DAR_TEMPORARY_FAILURE);
    _get_data(MK_OAD(0x2301, 2), got, sizeof(got), &glen);
    assert_int_equal(got[1], 15);
}

static void test_p4_class25_wireless_public(void **state) {
    (void)state;
    static const uint16_t ois[] = {0x4500, 0x4501};
    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    uint8_t tmp[64];
    size_t tlen = 0;

    for (size_t i = 0; i < 2; i++) {
        for (uint8_t a = 1; a <= 11; a++) {
            assert_int_equal(_get_dar(MK_OAD(ois[i], a)),
                             a <= 3 ? GET_DATA : DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
        assert_int_equal(_set_dar(MK_OAD(ois[i], 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
        assert_int_equal(_action_dar(MK_OMD(ois[i], 1), NULL, 0), DLT698_DAR_OBJECT_CLASS_MISMATCH);
        assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(ois[i], 12), tmp, sizeof(tmp), &tlen),
                         EDGE_SLAVE_SRC_UNDEFINED);
        assert_int_equal(dcu_698_call(MK_OMD(ois[i], 2), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    }
}

static void test_p4_class26_ethernet(void **state) {
    (void)state;
    dcu_comm_info_t info = {
        .mac_present = true,
        .mac = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55},
    };
    dcu_comm_info_install(&info);

    /* 4510 A5 MAC valid octet-string on axdr path, DAR 5 on scalar path */
    const uint8_t get_4510_a5[] = {DLT698_SVC_GET_REQ, 0x01, 0x01, 0x45, 0x10, 0x05, 0x00, 0x00};
    uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    _exchange(get_4510_a5, sizeof(get_4510_a5), backing, sizeof(backing), &svc, &payload, &plen,
              NULL);
    assert_int_equal(svc, DLT698_SVC_GET_RES);
    assert_true(plen >= 13);
    assert_int_equal(payload[4], 0x01); /* GetResult ::= Data */
    assert_int_equal(payload[5], DLT698_TAG_OCTET_STRING);
    assert_int_equal(payload[6], 6);
    assert_memory_equal(payload + 7, info.mac, 6);

    edge_point_value_t pv;
    assert_int_equal(dcu_north_resolve_scalar(NULL, MK_OAD(0x4510, 5), NULL, 0, &pv),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);

    dcu_comm_info_reset();
    assert_int_equal(_get_dar(MK_OAD(0x4510, 5)), DLT698_DAR_OBJECT_CLASS_MISMATCH);

    const uint8_t u8_val[] = {DLT698_TAG_UNSIGNED, 0};
    uint8_t tmp[64];
    size_t tlen = 0;
    for (uint16_t oi = 0x4510; oi <= 0x4517; oi++) {
        for (uint8_t a = 1; a <= 4; a++) {
            assert_int_equal(_get_dar(MK_OAD(oi, a)), GET_DATA);
        }
        if (oi != 0x4510) {
            assert_int_equal(_get_dar(MK_OAD(oi, 5)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
        }
        assert_int_equal(_set_dar(MK_OAD(oi, 2), u8_val, sizeof(u8_val)), DLT698_DAR_DENIED);
        assert_int_equal(_action_dar(MK_OMD(oi, 1), NULL, 0), DLT698_DAR_OBJECT_CLASS_MISMATCH);
        assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(oi, 6), tmp, sizeof(tmp), &tlen),
                         EDGE_SLAVE_SRC_UNDEFINED);
        assert_int_equal(dcu_698_call(MK_OMD(oi, 2), NULL, NULL), EDGE_SLAVE_SRC_UNDEFINED);
    }
}

/* Batch 7 新接线对象（Class 2 0x1010 / Class 5 0x200D）的驱动帧级 DAR/ACL 矩阵。
 * 期望值由 edge_slave_plane.h 的 EDGE_SLAVE_SRC_* 与 driver_dlt698.c 的 DAR 映射推导。 */
static void test_p4_batch7_demand_harmonic(void **state) {
    (void)state;
    static uint8_t backing[512];
    uint8_t svc = 0;
    uint8_t *payload = NULL;
    size_t plen = 0;
    uint8_t tmp[64];
    size_t tlen = 0;

    /* 0x1010 A2：ACL 放行（k_attrs_demand 广告 A1..A3），无样本 → 42 字节
     * `01 05` + 5 组空需量（struct{ double-long-unsigned 0, NULL }）。 */
    const uint8_t get_1010_a2[] = {DLT698_SVC_GET_REQ, 0x01, 0x01, 0x10, 0x10, 0x02, 0x00, 0x00};
    _exchange(get_1010_a2, sizeof(get_1010_a2), backing, sizeof(backing), &svc, &payload, &plen,
              NULL);
    assert_int_equal(svc, DLT698_SVC_GET_RES);
    assert_int_equal(payload[4], 0x01);         /* GetResult ::= Data */
    assert_int_equal(plen, 4 + 1 + 42 + 1 + 1); /* OAD|Data|data|follow|时间标签 */
    assert_int_equal(payload[5], 0x01);         /* array */
    assert_int_equal(payload[6], 5);
    const uint8_t empty_entry[8] = {0x02, 0x02, 0x06, 0, 0, 0, 0, 0x00};
    for (int i = 0; i < 5; i++) assert_memory_equal(&payload[7 + i * 8], empty_entry, 8);

    /* 0x1010 A3：类定义未实现 → DAR 5；A9：未定义 → DAR 4。
     * A9 不在 ACL 广告范围，DAR 4 由解析器 EDGE_SLAVE_SRC_UNDEFINED 映射得出。 */
    assert_int_equal(_get_dar(MK_OAD(0x1010, 3)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x1010, 9), tmp, sizeof(tmp), &tlen),
                     EDGE_SLAVE_SRC_UNDEFINED);

    /* 0x200D：ACL 广告 A1..A6（GET 越过 ACL 到对象表 → DAR 5），A7 不广告 → DAR 3。 */
    for (uint8_t a = 1; a <= 6; a++) {
        assert_int_equal(_get_dar(MK_OAD(0x200D, a)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    }
    assert_int_equal(_get_dar(MK_OAD(0x200D, 7)), DLT698_DAR_DENIED);

    /* 注入 A 相：2.2% 的 2 次谐波 / 220 V 基波 → 1.00% = 100（0.01%），92 字节数组。 */
    double components[32] = {0};
    components[2] = 2.2;
    assert_int_equal(dcu_698_harmonic_update(0x200D, 0, 220.0, components), 0);

    const uint8_t get_200d_a2[] = {DLT698_SVC_GET_REQ, 0x01, 0x01, 0x20, 0x0D, 0x02, 0x00, 0x00};
    _exchange(get_200d_a2, sizeof(get_200d_a2), backing, sizeof(backing), &svc, &payload, &plen,
              NULL);
    assert_int_equal(svc, DLT698_SVC_GET_RES);
    assert_int_equal(payload[4], 0x01);
    assert_int_equal(plen, 4 + 1 + 92 + 1 + 1);
    assert_int_equal(payload[5], 0x01); /* array */
    assert_int_equal(payload[6], 0x1E); /* 30 次谐波（2..31） */
    assert_int_equal(payload[7], 0x10); /* long */
    assert_int_equal(payload[8], 0x00);
    assert_int_equal(payload[9], 0x64); /* 100 */

    /* 0x200D A9：未定义 → DAR 4（同 0x1010，只有解析器可达）。 */
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x200D, 9), tmp, sizeof(tmp), &tlen),
                     EDGE_SLAVE_SRC_UNDEFINED);
}

/* 3011 停电事件 A2：表3301 标准事件记录单元，驱动帧级 GET。 */
static void test_p4_class7_event_3011(void **state) {
    (void)state;
    uint8_t tmp[64];
    size_t tlen = 0;

    /* A3/A9 在 ACL 广告（A1..A10）且类定义存在、产品未实现 → DAR 5。
     * A11 不广告：驱动层先拒为 DAR 3；解析器层类定义无 A11 → DAR 4。 */
    assert_int_equal(_get_dar(MK_OAD(0x3011, 3)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_get_dar(MK_OAD(0x3011, 9)), DLT698_DAR_OBJECT_CLASS_MISMATCH);
    assert_int_equal(_get_dar(MK_OAD(0x3011, 0x0B)), DLT698_DAR_DENIED);
    assert_int_equal(dcu_north_resolve_axdr(NULL, MK_OAD(0x3011, 0x0B), tmp, sizeof(tmp), &tlen),
                     EDGE_SLAVE_SRC_UNDEFINED);

    static dcu_event_obj_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.oi = 0x3011;
    evt.is_enabled = true;
    dcu_698_object_model_set_event_3011(&evt);

    /* 空表：array(0) = `01 00`。 */
    const uint8_t empty[] = {0x01, 0x00};
    uint8_t data[64];
    size_t dlen = 0;
    _get_data(MK_OAD(0x3011, 2), data, sizeof(data), &dlen);
    assert_int_equal(dlen, sizeof(empty));
    assert_memory_equal(data, empty, sizeof(empty));

    /* 发生记录，T0 = 2024-01-02 03:04:05 CST：结束时间未恢复 → 表49 非法时标。 */
    const uint64_t t0 = 1704135845ULL; /* 2024-01-02T03:04:05+08:00 */
    const uint64_t t1 = 1704143167ULL; /* 2024-01-02T05:06:07+08:00 */
    assert_int_equal(dcu_698_event_append(&evt, 0, 1000000000ULL, t0, false), 0);
    const uint8_t occurrence[] = {
        0x01, 0x01,                                     /* array(1) */
        0x02, 0x05,                                     /* structure(5) */
        0x06, 0x00, 0x00, 0x00, 0x01,                   /* 序号 1 */
        0x1C, 0x07, 0xE8, 0x01, 0x02, 0x03, 0x04, 0x05, /* 发生时间 T0 */
        0x1C, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* 表49 非法结束时间 */
        0x00,                                           /* 事件发生源 NULL */
        0x01, 0x00,                                     /* 上报状态 array(0) */
    };
    _get_data(MK_OAD(0x3011, 2), data, sizeof(data), &dlen);
    assert_int_equal(dlen, sizeof(occurrence));
    assert_memory_equal(data, occurrence, sizeof(occurrence));

    /* 恢复记录，T1：结束时间变成真实 date_time_s。 */
    assert_int_equal(dcu_698_event_append(&evt, 0, 2000000000ULL, t1, true), 0);
    const uint8_t recovered[] = {
        0x01, 0x01,                                     /* array(1) */
        0x02, 0x05,                                     /* structure(5) */
        0x06, 0x00, 0x00, 0x00, 0x01,                   /* 序号 1 */
        0x1C, 0x07, 0xE8, 0x01, 0x02, 0x03, 0x04, 0x05, /* 发生时间 T0 */
        0x1C, 0x07, 0xE8, 0x01, 0x02, 0x05, 0x06, 0x07, /* 结束时间 T1 */
        0x00,                                           /* 事件发生源 NULL */
        0x01, 0x00,                                     /* 上报状态 array(0) */
    };
    _get_data(MK_OAD(0x3011, 2), data, sizeof(data), &dlen);
    assert_int_equal(dlen, sizeof(recovered));
    assert_memory_equal(data, recovered, sizeof(recovered));
}

int main(void) {
    (void)dcu_config_load(0, NULL, NULL, 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_p4_class13_control, setup_model, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class18_file_transfer, setup_model, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class18_f001_standard_frames, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class19_a5_a6_standard_types, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class19_device_mgmt, setup_model, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class19_m5_clears_event_storage,
                                        setup_model_events, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class19_m5_without_event_storage_dar5, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class19_m3_preserves_group_config, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class20_appconn_and_acl, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class21_esam, setup_model, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class22_peripheral, setup_model, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class23_group, setup_model, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class23_standard_frames, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class25_wireless_public, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class26_ethernet, setup_model, teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_batch7_demand_harmonic, setup_model,
                                        teardown_model),
        cmocka_unit_test_setup_teardown(test_p4_class7_event_3011, setup_event, teardown_event),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
