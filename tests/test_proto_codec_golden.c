/**
 * @file test_proto_codec_golden.c
 * @brief Stage 9 协议 CBB 黄金向量 + 畸形包 fuzz。
 *
 * 期望值来自协议规格独立推导（CRC 目录校验值、帧格式逐字节手算），
 * 不是从实现输出反推：
 * - CRC-16/X.25 对 "123456789" 的校验值 0x906E，Modbus CRC 0x4B37；
 * - 698 GET-Request 帧与 DLMS SNRM 帧的 HCS/FCS 用独立 CRC 实现算出；
 * - Modbus RTU 读请求 01 03 0000 000A 的线缆 CRC 为 C5 CD（低字节先发）。
 * 畸形包部分对黄金帧做截断扫描、校验域翻转与确定性伪随机变异，
 * 断言解码器拒绝或安全返回（sanitizer 构建下同时证明不越界）。
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dlms_cosem.h"
#include "dlms_hdlc.h"
#include "dlms_scaler_unit.h"
#include "dlt698_codec.h"
#include "modbus_codec.h"
#include "net_buf.h"

/* 698 GET-Request-Normal：SA=11 22 33 44 55 66，PIID=02，OAD=20000200。
 * L=0x17（帧长 25 - 2），HCS=0xE844，FCS=0xB6B3，均小端上线。 */
static const uint8_t k_698_get_frame[] = {
    0x68, 0x17, 0x00, 0x43, 0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x10, 0x44,
    0xE8, 0x05, 0x01, 0x02, 0x20, 0x00, 0x02, 0x00, 0x00, 0xB3, 0xB6, 0x16,
};

/* DLMS HDLC SNRM：server=0x03，client=0x01，format=A007，HCS=0x72ED 小端。 */
static const uint8_t k_dlms_snrm_frame[] = {0x7E, 0xA0, 0x07, 0x07, 0x03,
                                            0x93, 0xED, 0x72, 0x7E};

/* Modbus RTU 读保持寄存器：slave=1，addr=0，qty=10，CRC=C5 CD。 */
static const uint8_t k_modbus_rtu_read[] = {0x01, 0x03, 0x00, 0x00,
                                            0x00, 0x0A, 0xC5, 0xCD};

static net_buf_pool_t *make_pool(void) {
    net_buf_pool_t *pool = malloc(sizeof(net_buf_pool_t));
    assert_non_null(pool);
    assert_int_equal(net_buf_pool_init(pool, 4, 512, 0, NULL, NULL), 0);
    return pool;
}

static void free_pool(net_buf_pool_t *pool) {
    net_buf_pool_destroy(pool);
    free(pool);
}

static void test_crc_catalog_check_values(void **state) {
    (void)state;
    assert_int_equal(dlt698_calculate_fcs((const uint8_t *)"123456789", 9), 0x906E);
    assert_int_equal(modbus_calculate_crc((const uint8_t *)"123456789", 9), 0x4B37);
}

static void test_dlt698_golden_frame(void **state) {
    (void)state;
    net_buf_pool_t *pool = make_pool();
    net_buf_t *out = net_buf_alloc(pool, 0);
    assert_non_null(out);

    dlt698_addr_t sa;
    memset(&sa, 0, sizeof(sa));
    sa.len = 6;
    sa.type = 0;
    memcpy(sa.addr, "\x11\x22\x33\x44\x55\x66", 6);
    assert_int_equal(dlt698_encode_get_request(&sa, 0x02, 0x20000200u, out), 0);
    assert_int_equal(out->b.len, sizeof(k_698_get_frame));
    assert_memory_equal(out->b.data, k_698_get_frame, sizeof(k_698_get_frame));

    /* 黄金帧回解：服务/PIID/OAD 载荷逐项对齐。 */
    uint8_t copy[sizeof(k_698_get_frame)];
    memcpy(copy, k_698_get_frame, sizeof(copy));
    struct net_buf_simple in;
    net_buf_simple_init_with_data(&in, copy, sizeof(copy));
    in.len = (uint16_t)sizeof(copy);
    dlt698_addr_t sa_out;
    uint8_t svc = 0;
    uint8_t choice = 0;
    uint8_t piid = 0;
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    assert_int_equal(
        dlt698_decode_frame_ex(&in, &sa_out, &svc, &choice, &piid, &payload, &payload_len), 0);
    assert_int_equal(svc, DLT698_SVC_GET_REQ);
    assert_int_equal(choice, 0x01);
    assert_int_equal(piid, 0x02);
    assert_int_equal(sa_out.len, 6);
    assert_memory_equal(sa_out.addr, sa.addr, 6);
    assert_int_equal(payload_len, 5);
    assert_memory_equal(payload, "\x20\x00\x02\x00\x00", 5);

    net_buf_unref(out);
    free_pool(pool);
}

static void test_dlms_golden_snrm_and_scaler_unit(void **state) {
    (void)state;
    net_buf_pool_t *pool = make_pool();
    net_buf_t *out = net_buf_alloc(pool, 0);
    assert_non_null(out);

    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    mgr.server_addr = 0x03;
    mgr.client_addr = 0x01;
    assert_int_equal(dlms_hdlc_build_snrm(&mgr, out), 0);
    assert_int_equal(out->b.len, sizeof(k_dlms_snrm_frame));
    assert_memory_equal(out->b.data, k_dlms_snrm_frame, sizeof(k_dlms_snrm_frame));
    net_buf_unref(out);

    /* scaler_unit A-XDR：structure{integer -1, enum 35(V)}。 */
    const uint8_t axdr[] = {0x02, 0x02, 0x0F, 0xFF, 0x16, 0x23};
    dlms_scaler_unit_t su;
    size_t consumed = 0;
    assert_int_equal(dlms_scaler_unit_decode(axdr, sizeof(axdr), &consumed, &su), 0);
    assert_int_equal(consumed, sizeof(axdr));
    assert_int_equal(su.scaler, -1);
    assert_int_equal(su.unit, 35);
    uint8_t enc[DLMS_SCALER_UNIT_AXDR_LEN];
    assert_int_equal(dlms_scaler_unit_encode(&su, enc, sizeof(enc)), 0);
    assert_memory_equal(enc, axdr, sizeof(axdr));

    /* 定点换算：raw 2317 × 10^-1 = 231.7 V → 231700000 micro。 */
    int64_t micro = 0;
    int64_t raw = 0;
    assert_int_equal(dlms_scaler_apply_fixed(2317, -1, &micro), 0);
    assert_int_equal(micro, 231700000LL);
    assert_int_equal(dlms_scaler_unapply_fixed(micro, -1, &raw), 0);
    assert_int_equal(raw, 2317);
    /* 四舍五入 half away from zero 与溢出拒绝。 */
    assert_int_equal(dlms_scaler_apply_fixed(15, -7, &micro), 0);
    assert_int_equal(micro, 2);
    assert_int_equal(dlms_scaler_apply_fixed(-15, -7, &micro), 0);
    assert_int_equal(micro, -2);
    assert_int_equal(dlms_scaler_apply_fixed(INT64_MAX, 1, &micro), -1);
    assert_int_equal(dlms_scaler_apply_fixed(10, 12, &micro), -1);
    assert_int_equal(dlms_scaler_apply_fixed(0, 127, &micro), 0);
    assert_int_equal(micro, 0);
    /* exp==19 边界：scaler=-25 -> 除 10^19，half=5e18。 */
    assert_int_equal(dlms_scaler_apply_fixed(5000000000000000000LL, -25, &micro), 0);
    assert_int_equal(micro, 1);
    assert_int_equal(dlms_scaler_apply_fixed(-5000000000000000000LL, -25, &micro), 0);
    assert_int_equal(micro, -1);
    assert_int_equal(dlms_scaler_apply_fixed(4999999999999999999LL, -25, &micro), 0);
    assert_int_equal(micro, 0);
    /* exp>=20 恒归零；逆换算 scaler=13 同边界。 */
    assert_int_equal(dlms_scaler_apply_fixed(INT64_MAX, -26, &micro), 0);
    assert_int_equal(micro, 0);
    assert_int_equal(dlms_scaler_unapply_fixed(5000000000000000000LL, 13, &raw), 0);
    assert_int_equal(raw, 1);

    free_pool(pool);
}

static void test_modbus_golden_rtu_tcp_and_fixed_decode(void **state) {
    (void)state;
    net_buf_pool_t *pool = make_pool();
    net_buf_t *out = net_buf_alloc(pool, 0);
    assert_non_null(out);
    assert_int_equal(modbus_rtu_encode_read(1, MODBUS_FC_READ_HOLDING_REGS, 0, 10, out), 0);
    assert_int_equal(out->b.len, sizeof(k_modbus_rtu_read));
    assert_memory_equal(out->b.data, k_modbus_rtu_read, sizeof(k_modbus_rtu_read));
    net_buf_unref(out);

    /* TCP/MBAP：tid=0x0001，unit=1，PDU=03 0000 000A，length=6。 */
    out = net_buf_alloc(pool, 0);
    assert_non_null(out);
    assert_int_equal(modbus_tcp_encode_read(0x0001, 1, MODBUS_FC_READ_HOLDING_REGS, 0, 10, out),
                     0);
    const uint8_t tcp_golden[] = {0x00, 0x01, 0x00, 0x00, 0x00, 0x06, 0x01,
                                  0x03, 0x00, 0x00, 0x00, 0x0A};
    assert_int_equal(out->b.len, sizeof(tcp_golden));
    assert_memory_equal(out->b.data, tcp_golden, sizeof(tcp_golden));
    net_buf_unref(out);

    /* 定点解码：字序与写编码互逆（黄金寄存器序列同 test_modbus_write_desc）。 */
    int64_t micro = 0;
    const uint16_t u32_cdab[] = {0x5678, 0x1234};
    modbus_write_desc_t desc = {.type = MODBUS_WRITE_U32, .order = MODBUS_WORD_ORDER_CDAB};
    assert_int_equal(modbus_decode_regs_fixed(u32_cdab, &desc, 2, -6, &micro), 0);
    assert_int_equal(micro, 0x12345678LL);
    const uint16_t i16_badc[] = {0xFEFF};
    desc.type = MODBUS_WRITE_I16;
    desc.order = MODBUS_WORD_ORDER_BADC;
    assert_int_equal(modbus_decode_regs_fixed(i16_badc, &desc, 1, 0, &micro), 0);
    assert_int_equal(micro, -2000000LL);
    /* 点表倍率：2317 × 10^-1 = 231.7 → micro。 */
    const uint16_t volt[] = {2317};
    assert_int_equal(modbus_decode_regs_fixed(volt, NULL, 1, -1, &micro), 0);
    assert_int_equal(micro, 231700000LL);
    /* 浮点类型不冒充定点；u64 超 int64 拒绝。 */
    desc.type = MODBUS_WRITE_F32;
    desc.order = MODBUS_WORD_ORDER_ABCD;
    assert_int_equal(modbus_decode_regs_fixed(u32_cdab, &desc, 2, 0, &micro), -1);
    const uint16_t u64_big[] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    desc.type = MODBUS_WRITE_U64;
    assert_int_equal(modbus_decode_regs_fixed(u64_big, &desc, 4, -6, &micro), -1);
    /* exp==19 边界：I64 raw=5e18，scale_exp=-25 -> micro=1；-26 -> 0。 */
    const uint16_t i64_5e18[] = {0x4563, 0x9182, 0x44F4, 0x0000};
    desc.type = MODBUS_WRITE_I64;
    desc.order = MODBUS_WORD_ORDER_ABCD;
    assert_int_equal(modbus_decode_regs_fixed(i64_5e18, &desc, 4, -25, &micro), 0);
    assert_int_equal(micro, 1);
    assert_int_equal(modbus_decode_regs_fixed(i64_5e18, &desc, 4, -26, &micro), 0);
    assert_int_equal(micro, 0);
    /* raw=5e18-1 未达 half，exp==19 时归零。 */
    const uint16_t i64_5e18_minus_1[] = {0x4563, 0x9182, 0x44F3, 0xFFFF};
    assert_int_equal(modbus_decode_regs_fixed(i64_5e18_minus_1, &desc, 4, -25, &micro), 0);
    assert_int_equal(micro, 0);

    free_pool(pool);
}

/* 畸形包：截断扫描必须被拒绝或判数据不足，绝不接受。 */
static void test_malformed_truncation_sweep(void **state) {
    (void)state;
    for (size_t n = 0; n < sizeof(k_698_get_frame); n++) {
        uint8_t copy[sizeof(k_698_get_frame)];
        memcpy(copy, k_698_get_frame, sizeof(copy));
        struct net_buf_simple in;
        net_buf_simple_init_with_data(&in, copy, n);
        in.len = (uint16_t)n;
        dlt698_addr_t sa;
        uint8_t svc = 0;
        uint8_t piid = 0;
        uint8_t *payload = NULL;
        size_t payload_len = 0;
        assert_int_not_equal(dlt698_decode_frame(&in, &sa, &svc, &piid, &payload, &payload_len),
                             0);
    }
    for (size_t n = 0; n < sizeof(k_modbus_rtu_read); n++) {
        uint8_t copy[sizeof(k_modbus_rtu_read)];
        memcpy(copy, k_modbus_rtu_read, sizeof(copy));
        struct net_buf_simple in;
        net_buf_simple_init_with_data(&in, copy, n);
        in.len = (uint16_t)n;
        uint8_t slave = 0;
        uint8_t fc = 0;
        uint8_t *data = NULL;
        size_t data_len = 0;
        assert_int_not_equal(modbus_rtu_decode_req_frame(&in, &slave, &fc, &data, &data_len), 0);
    }
    /* scaler_unit 标签翻转/截断一律拒绝。 */
    const uint8_t bad[][6] = {
        {0x01, 0x02, 0x0F, 0xFF, 0x16, 0x23}, /* 非 structure */
        {0x02, 0x03, 0x0F, 0xFF, 0x16, 0x23}, /* 元素数不符 */
        {0x02, 0x02, 0x10, 0xFF, 0x16, 0x23}, /* scaler 非 integer */
        {0x02, 0x02, 0x0F, 0xFF, 0x11, 0x23}, /* unit 非 enum */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        dlms_scaler_unit_t su;
        assert_int_equal(dlms_scaler_unit_decode(bad[i], sizeof(bad[i]), NULL, &su), -1);
        assert_int_equal(dlms_scaler_unit_decode(bad[i], 5, NULL, &su), -1);
    }
}

/* 畸形包：校验域（HCS/FCS/CRC）任一字节翻转必须被拒绝。 */
static void test_malformed_checksum_flip(void **state) {
    (void)state;
    const size_t flip_at[] = {12, 13, 22, 23}; /* 698 HCS 与 FCS 位置 */
    for (size_t i = 0; i < sizeof(flip_at) / sizeof(flip_at[0]); i++) {
        uint8_t copy[sizeof(k_698_get_frame)];
        memcpy(copy, k_698_get_frame, sizeof(copy));
        copy[flip_at[i]] ^= 0xFF;
        struct net_buf_simple in;
        net_buf_simple_init_with_data(&in, copy, sizeof(copy));
        in.len = (uint16_t)sizeof(copy);
        dlt698_addr_t sa;
        uint8_t svc = 0;
        uint8_t piid = 0;
        uint8_t *payload = NULL;
        size_t payload_len = 0;
        assert_int_not_equal(dlt698_decode_frame(&in, &sa, &svc, &piid, &payload, &payload_len),
                             0);
    }
    for (size_t at = 6; at < sizeof(k_modbus_rtu_read); at++) {
        uint8_t copy[sizeof(k_modbus_rtu_read)];
        memcpy(copy, k_modbus_rtu_read, sizeof(copy));
        copy[at] ^= 0xFF;
        struct net_buf_simple in;
        net_buf_simple_init_with_data(&in, copy, sizeof(copy));
        in.len = (uint16_t)sizeof(copy);
        uint8_t slave = 0;
        uint8_t fc = 0;
        uint8_t *data = NULL;
        size_t data_len = 0;
        assert_int_not_equal(modbus_rtu_decode_req_frame(&in, &slave, &fc, &data, &data_len), 0);
    }
}

/* 畸形包 fuzz：确定性 LCG 变异黄金帧，解码器不得崩溃/越界
 * （ASAN/UBSAN 构建下由 sanitizer 兜底断言）。 */
static uint32_t lcg_state = 0x69845001u;
static uint32_t lcg_next(void) {
    lcg_state = lcg_state * 1664525u + 1013904223u;
    return lcg_state >> 16;
}

static void test_malformed_mutation_fuzz(void **state) {
    (void)state;
    net_buf_pool_t *pool = make_pool();
    for (int iter = 0; iter < 4000; iter++) {
        uint8_t buf[64];
        size_t len;
        int which = iter % 3;
        if (which == 0) {
            len = sizeof(k_698_get_frame);
            memcpy(buf, k_698_get_frame, len);
        } else if (which == 1) {
            len = sizeof(k_modbus_rtu_read);
            memcpy(buf, k_modbus_rtu_read, len);
        } else {
            len = sizeof(k_dlms_snrm_frame);
            memcpy(buf, k_dlms_snrm_frame, len);
        }
        int mutations = 1 + (int)(lcg_next() % 4);
        for (int m = 0; m < mutations; m++) {
            buf[lcg_next() % len] = (uint8_t)lcg_next();
        }
        if ((lcg_next() & 3) == 0) len = lcg_next() % (len + 1);

        struct net_buf_simple in;
        net_buf_simple_init_with_data(&in, buf, len);
        in.len = (uint16_t)len;
        if (which == 0) {
            dlt698_addr_t sa;
            uint8_t svc = 0;
            uint8_t piid = 0;
            uint8_t *payload = NULL;
            size_t payload_len = 0;
            (void)dlt698_decode_frame(&in, &sa, &svc, &piid, &payload, &payload_len);
        } else if (which == 1) {
            uint8_t slave = 0;
            uint8_t fc = 0;
            uint8_t *data = NULL;
            size_t data_len = 0;
            (void)modbus_rtu_decode_frame(&in, &slave, &fc, &data, &data_len);
            (void)modbus_tcp_decode_mbap(&in, &(uint16_t){0}, &slave, &data_len);
        } else {
            dlms_hdlc_manager_t mgr;
            memset(&mgr, 0, sizeof(mgr));
            net_buf_t *out_apdu = NULL;
            (void)dlms_hdlc_depacketize(&mgr, &in, pool, &out_apdu);
            if (out_apdu) net_buf_unref(out_apdu);
            dlms_hdlc_reset(&mgr);
            dlms_scaler_unit_t su;
            (void)dlms_scaler_unit_decode(buf, len, NULL, &su);
        }
    }
    free_pool(pool);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_crc_catalog_check_values),
        cmocka_unit_test(test_dlt698_golden_frame),
        cmocka_unit_test(test_dlms_golden_snrm_and_scaler_unit),
        cmocka_unit_test(test_modbus_golden_rtu_tcp_and_fixed_decode),
        cmocka_unit_test(test_malformed_truncation_sweep),
        cmocka_unit_test(test_malformed_checksum_flip),
        cmocka_unit_test(test_malformed_mutation_fuzz),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
