/**
 * @file test_driver_can.c
 * @brief CAN 驱动的 mock 最小闭环（G3：DLT645/RS485/CAN 最小闭环）
 *
 * 没有 vcan/真实总线时，用驱动自己的编码输出当总线上的一帧再解回来：
 * prepare → encode → decode → 值。另钉住三件事：
 *   - 短帧（<16 字节）返回 EDGE_ERR_INCOMPLETE，不越界；
 *   - 总线上别的 CAN ID 不认，不拿错值；
 *   - 写路径未实现时必须拒绝，不能把写请求当读发出去。
 *
 * 真实 SocketCAN/vcan 与 RS485 设备另立台架任务（见 docs/evidence/IEMS-G3/gate.md）。
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "driver_manager.h"
#include "edge_driver.h"

extern const edge_driver_t can_driver;

#define TEST_CAN_ID 0x123u

static uint32_t _le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* 驱动 encode 出来的 16 字节归一化帧 = Linux struct can_frame 的布局：
 * id(4 LE) + dlc(1) + pad(3) + data(8)。 */
static void test_roundtrip_through_driver(void **state) {
    (void)state;
    alignas(max_align_t) uint8_t req[REQ_DRV_PRIV_MAX];
    memset(req, 0, sizeof(req));
    assert_int_equal(can_driver.req_prepare(req, 0, TEST_CAN_ID, NULL, 0, NULL, 0, false, 0.0), 0);

    uint8_t mem[64];
    net_buf_t out;
    net_buf_simple_init_with_data(&out.b, mem, sizeof(mem));
    assert_int_equal(can_driver.req_encode(req, NULL, &out), 0);
    assert_int_equal(out.b.len, 16);
    assert_int_equal(_le32(out.b.data) & 0x1FFFFFFFu, TEST_CAN_ID);
    /* 读请求是 RTR 帧：dlc=0，数据区全零。 */
    assert_int_equal(out.b.data[4], 0);
    assert_true((_le32(out.b.data) & 0x40000000u) != 0);

    /* 从站应答：同一 CAN ID，前 4 字节 float（本驱动只回原始值）。 */
    uint8_t rsp[16];
    memset(rsp, 0, sizeof(rsp));
    rsp[0] = (uint8_t)(TEST_CAN_ID & 0xFF);
    rsp[1] = (uint8_t)((TEST_CAN_ID >> 8) & 0xFF);
    rsp[4] = 8;
    float raw = 231.5f;
    memcpy(&rsp[8], &raw, sizeof(raw));

    size_t consumed = 0;
    double value = 0.0;
    assert_int_equal(can_driver.req_decode(req, NULL, rsp, sizeof(rsp), &consumed, &value), 0);
    assert_int_equal(consumed, 16);
    assert_true(value > 231.49 && value < 231.51);
}

/* 总线上其它 ID 的帧：不认，也不把它的数据当成本次请求的值。 */
static void test_other_can_id_is_ignored(void **state) {
    (void)state;
    alignas(max_align_t) uint8_t req[REQ_DRV_PRIV_MAX];
    memset(req, 0, sizeof(req));
    assert_int_equal(can_driver.req_prepare(req, 0, TEST_CAN_ID, NULL, 0, NULL, 0, false, 0.0), 0);

    uint8_t rsp[16];
    memset(rsp, 0, sizeof(rsp));
    uint32_t other = TEST_CAN_ID + 1;
    rsp[0] = (uint8_t)(other & 0xFF);
    rsp[1] = (uint8_t)((other >> 8) & 0xFF);
    rsp[4] = 8;
    float raw = 999.0f;
    memcpy(&rsp[8], &raw, sizeof(raw));

    size_t consumed = 0;
    double value = -1.0;
    assert_int_equal(can_driver.req_decode(req, NULL, rsp, sizeof(rsp), &consumed, &value),
                     EDGE_ERR_INCOMPLETE);
    assert_true(value < 0.0);
}

/* 短帧：缓冲区不够一帧时返回 EDGE_ERR_INCOMPLETE，且不消费、不写值。 */
static void test_short_frame_is_incomplete(void **state) {
    (void)state;
    alignas(max_align_t) uint8_t req[REQ_DRV_PRIV_MAX];
    memset(req, 0, sizeof(req));
    assert_int_equal(can_driver.req_prepare(req, 0, TEST_CAN_ID, NULL, 0, NULL, 0, false, 0.0), 0);

    uint8_t part[15] = {0};
    size_t consumed = 123;
    double value = -1.0;
    assert_int_equal(can_driver.req_decode(req, NULL, part, sizeof(part), &consumed, &value),
                     EDGE_ERR_INCOMPLETE);
    assert_int_equal(consumed, 0);
    assert_true(value < 0.0);
}

/* 写路径未实现：prepare 必须拒绝，不能落成一次读。 */
static void test_write_is_rejected(void **state) {
    (void)state;
    alignas(max_align_t) uint8_t req[REQ_DRV_PRIV_MAX];
    memset(req, 0, sizeof(req));
    assert_int_not_equal(can_driver.req_prepare(req, 0, TEST_CAN_ID, NULL, 0, NULL, 0, true, 1.0), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_roundtrip_through_driver),
        cmocka_unit_test(test_other_can_id_is_ignored),
        cmocka_unit_test(test_short_frame_is_incomplete),
        cmocka_unit_test(test_write_is_rejected),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
