/* P5-03b c18b：Modbus 读描述（FC + int16 符号扩展）的帧与解码向量。
 *
 * 期望帧按 Modbus 规范手写：读请求 = slave | fc | addr | qty | crc；
 * 读应答 = slave | fc | byte_count | data | crc。没有描述时必须仍是
 * FC3 + unsigned，与旧行为逐字节一致。
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "edge_driver.h"
#include "modbus_codec.h"
#include "net_buf.h"

extern const edge_driver_t modbus_rtu_driver;
extern const edge_driver_t modbus_tcp_driver;

static void _prepare_read(const edge_driver_t *drv, uint8_t *priv, uint16_t quantity,
                          const modbus_read_desc_t *desc, size_t desc_len, int expect) {
    memset(priv, 0, REQ_DRV_PRIV_MAX);
    assert_int_equal(drv->req_prepare(priv, 1, MODBUS_NATIVE(5, quantity), NULL, 0, desc, desc_len,
                                      false, 0.0),
                     expect);
}

static void _check_rtu_request_fc(const modbus_read_desc_t *desc, uint8_t want_fc) {
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 256, 0, NULL, NULL), 0);
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    _prepare_read(&modbus_rtu_driver, priv, 1, desc, desc ? sizeof(*desc) : 0, 0);

    net_buf_t *out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    assert_int_equal(modbus_rtu_driver.req_encode(priv, NULL, out), 0);
    assert_int_equal(out->b.len, 8);
    static const uint8_t expect_addr_qty[4] = {0x00, 5, 0x00, 1};
    assert_int_equal(out->b.data[1], want_fc);
    assert_memory_equal(out->b.data + 2, expect_addr_qty, sizeof(expect_addr_qty));
    const uint16_t crc = modbus_calculate_crc(out->b.data, 6);
    assert_int_equal(out->b.data[6], (uint8_t)(crc & 0xFF));
    assert_int_equal(out->b.data[7], (uint8_t)(crc >> 8));
    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

static void _check_tcp_request_fc(const modbus_read_desc_t *desc, uint8_t want_fc) {
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 256, 0, NULL, NULL), 0);
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    _prepare_read(&modbus_tcp_driver, priv, 1, desc, desc ? sizeof(*desc) : 0, 0);

    net_buf_t *out = net_buf_alloc(&pool, 0);
    assert_non_null(out);
    assert_int_equal(modbus_tcp_driver.req_encode(priv, NULL, out), 0);
    assert_int_equal(out->b.len, 12); /* MBAP 7 + FC 1 + addr 2 + qty 2 */
    assert_int_equal(out->b.data[7], want_fc);
    assert_int_equal(out->b.data[8], 0);
    assert_int_equal(out->b.data[9], 5);
    assert_int_equal(out->b.data[10], 0);
    assert_int_equal(out->b.data[11], 1);
    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

/* FC4 请求：RTU 与 TCP 都必须按描述发 0x04，而不是固定 FC3。 */
static void test_read_desc_fc4_request_frames(void **state) {
    (void)state;
    const modbus_read_desc_t fc4_signed = {.fc = MODBUS_FC_READ_INPUT_REGS, .signed_value = true};
    const modbus_read_desc_t fc4_unsigned = {.fc = MODBUS_FC_READ_INPUT_REGS,
                                             .signed_value = false};
    _check_rtu_request_fc(&fc4_signed, MODBUS_FC_READ_INPUT_REGS);
    _check_rtu_request_fc(&fc4_unsigned, MODBUS_FC_READ_INPUT_REGS);
    _check_tcp_request_fc(&fc4_signed, MODBUS_FC_READ_INPUT_REGS);
    _check_tcp_request_fc(&fc4_unsigned, MODBUS_FC_READ_INPUT_REGS);
}

/* 无描述保持 FC3；显式 FC3 描述也一样。 */
static void test_read_desc_default_fc3(void **state) {
    (void)state;
    const modbus_read_desc_t fc3 = {.fc = MODBUS_FC_READ_HOLDING_REGS, .signed_value = false};
    _check_rtu_request_fc(NULL, MODBUS_FC_READ_HOLDING_REGS);
    _check_rtu_request_fc(&fc3, MODBUS_FC_READ_HOLDING_REGS);
    _check_tcp_request_fc(NULL, MODBUS_FC_READ_HOLDING_REGS);
    _check_tcp_request_fc(&fc3, MODBUS_FC_READ_HOLDING_REGS);
}

/* 0xFFFF 单寄存器：signed 描述回 -1，unsigned/缺省回 65535。 */
static void test_rtu_signed_decode(void **state) {
    (void)state;
    const modbus_read_desc_t fc4_signed = {.fc = MODBUS_FC_READ_INPUT_REGS, .signed_value = true};
    const modbus_read_desc_t fc4_unsigned = {.fc = MODBUS_FC_READ_INPUT_REGS,
                                             .signed_value = false};
    const struct {
        const modbus_read_desc_t *desc;
        double want;
    } cases[] = {
        {&fc4_signed, -1.0},
        {&fc4_unsigned, 65535.0},
        {NULL, 65535.0},
    };

    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 256, 0, NULL, NULL), 0);
    uint8_t resp[7] = {1, MODBUS_FC_READ_INPUT_REGS, 2, 0xFF, 0xFF, 0, 0};
    const uint16_t crc = modbus_calculate_crc(resp, 5);
    resp[5] = (uint8_t)(crc & 0xFF);
    resp[6] = (uint8_t)(crc >> 8);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
        _prepare_read(&modbus_rtu_driver, priv, 1, cases[i].desc,
                      cases[i].desc ? sizeof(*cases[i].desc) : 0, 0);
        size_t consumed = 0;
        double value = 0.0;
        assert_int_equal(modbus_rtu_driver.req_decode(priv, NULL, resp, sizeof(resp), &consumed,
                                                      &value),
                         0);
        assert_int_equal(consumed, sizeof(resp));
        assert_true(value == cases[i].want);
    }
    net_buf_pool_destroy(&pool);
}

static void test_tcp_signed_decode(void **state) {
    (void)state;
    const modbus_read_desc_t fc4_signed = {.fc = MODBUS_FC_READ_INPUT_REGS, .signed_value = true};
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 256, 0, NULL, NULL), 0);

    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    _prepare_read(&modbus_tcp_driver, priv, 1, &fc4_signed, sizeof(fc4_signed), 0);
    net_buf_t *out = net_buf_alloc(&pool, 0);
    assert_int_equal(modbus_tcp_driver.req_encode(priv, NULL, out), 0);
    uint8_t resp[] = {out->b.data[0], out->b.data[1], 0, 0, 0, 5, 1,
                      MODBUS_FC_READ_INPUT_REGS, 2, 0xFF, 0xFF};
    size_t consumed = 0;
    double value = 0.0;
    assert_int_equal(modbus_tcp_driver.req_decode(priv, NULL, resp, sizeof(resp), &consumed,
                                                  &value),
                     0);
    assert_true(value == -1.0);
    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

/* 多寄存器保持旧的 u32/ABCD unsigned 行为，signed 标志不声明 signed32。 */
static void test_signed_flag_ignored_for_two_regs(void **state) {
    (void)state;
    const modbus_read_desc_t fc4_signed = {.fc = MODBUS_FC_READ_INPUT_REGS, .signed_value = true};
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 4, 256, 0, NULL, NULL), 0);

    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    _prepare_read(&modbus_tcp_driver, priv, 2, &fc4_signed, sizeof(fc4_signed), 0);
    net_buf_t *out = net_buf_alloc(&pool, 0);
    assert_int_equal(modbus_tcp_driver.req_encode(priv, NULL, out), 0);
    uint8_t resp[] = {out->b.data[0], out->b.data[1], 0, 0, 0, 7, 1,
                      MODBUS_FC_READ_INPUT_REGS, 4, 0xFF, 0xFF, 0xFF, 0xFF};
    size_t consumed = 0;
    double value = 0.0;
    assert_int_equal(modbus_tcp_driver.req_decode(priv, NULL, resp, sizeof(resp), &consumed,
                                                  &value),
                     0);
    assert_true(value == 4294967295.0);
    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

/* 描述长度必须精确；半截、超长、NULL 带长度、非 NULL 带零长都拒绝。 */
static void test_read_desc_rejects_bad_length(void **state) {
    (void)state;
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    const modbus_read_desc_t desc = {.fc = MODBUS_FC_READ_INPUT_REGS, .signed_value = false};

    memset(priv, 0, sizeof(priv));
    assert_int_equal(modbus_rtu_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, 1), NULL, 0, &desc,
                                                   sizeof(desc) - 1, false, 0.0),
                     -1);
    memset(priv, 0, sizeof(priv));
    assert_int_equal(modbus_rtu_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, 1), NULL, 0, &desc,
                                                   sizeof(desc) + 1, false, 0.0),
                     -1);
    memset(priv, 0, sizeof(priv));
    assert_int_equal(modbus_rtu_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, 1), NULL, 0, NULL,
                                                   sizeof(desc), false, 0.0),
                     -1);
    memset(priv, 0, sizeof(priv));
    assert_int_equal(modbus_rtu_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, 1), NULL, 0, &desc, 0,
                                                   false, 0.0),
                     -1);

    memset(priv, 0, sizeof(priv));
    assert_int_equal(modbus_tcp_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, 1), NULL, 0, &desc,
                                                   sizeof(desc) - 1, false, 0.0),
                     -1);
}

/* fc 只允许 3/4；读描述不能借 fc 发出写线圈或其它功能码。 */
static void test_read_desc_rejects_bad_fc(void **state) {
    (void)state;
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    const uint8_t bad[] = {0, MODBUS_FC_READ_COILS, MODBUS_FC_WRITE_SINGLE_REG,
                           MODBUS_FC_WRITE_MULTIPLE_REGS, (uint8_t)(MODBUS_FC_READ_INPUT_REGS | 0x80)};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const modbus_read_desc_t desc = {.fc = bad[i], .signed_value = false};
        memset(priv, 0, sizeof(priv));
        assert_int_equal(modbus_rtu_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, 1), NULL, 0,
                                                       &desc, sizeof(desc), false, 0.0),
                         -1);
        memset(priv, 0, sizeof(priv));
        assert_int_equal(modbus_tcp_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, 1), NULL, 0,
                                                       &desc, sizeof(desc), false, 0.0),
                         -1);
    }
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_read_desc_fc4_request_frames),
        cmocka_unit_test(test_read_desc_default_fc3),
        cmocka_unit_test(test_rtu_signed_decode),
        cmocka_unit_test(test_tcp_signed_decode),
        cmocka_unit_test(test_signed_flag_ignored_for_two_regs),
        cmocka_unit_test(test_read_desc_rejects_bad_length),
        cmocka_unit_test(test_read_desc_rejects_bad_fc),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
