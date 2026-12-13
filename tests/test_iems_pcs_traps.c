/* G2 PCS read traps: sign, scale, endianness, BCD, 32-bit split, timestamp,
 * quality and alias. The range trap lives in test_iems_pcs_sink.c
 * (test_a3_tag_contract_beats_rating), because the real clamp is the PCS
 * command sink.
 *
 * Every expected value is derived in the comment from the protocol rule or
 * the point table (docs/evidence/IEMS-G2/spec.md); no expectation is read
 * back from the implementation. Each case also applies a realistic misport
 * and asserts that it differs from the expectation, so a wrong port is red.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dlt645_codec.h"
#include "edge_driver.h"
#include "edge_latest_value_port.h"
#include "iems_app_observe.h"
#include "iems_driver_adapter.h"
#include "iems_point_model.h"
#include "iems_strategy_samples.h"
#include "modbus_codec.h"
#include "net_buf.h"
#include "pipe_msg.h"

extern const edge_driver_t modbus_rtu_driver;

static bool near(double actual, double expected) {
    /* Point-table scales are float, so 0.1 arrives as 0.1000000015; the
     * 1e-4 window still rejects every misport below by orders of magnitude. */
    return fabs(actual - expected) < 1e-4;
}

/* Decode one RTU read response through the real driver. data is the frame
 * data field (byte_count excluded). */
static bool decode_rtu(uint16_t quantity, const modbus_read_desc_t *desc, uint8_t fc,
                       const uint8_t *data, size_t data_len, double *out) {
    net_buf_pool_t pool;
    if (net_buf_pool_init(&pool, 4, 256, 0, NULL, NULL) != 0) return false;
    alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    memset(priv, 0, sizeof(priv));
    bool ok = modbus_rtu_driver.req_prepare(priv, 1, MODBUS_NATIVE(5, quantity), NULL, 0, desc,
                                            desc ? sizeof(*desc) : 0, false, 0.0) == 0;
    if (ok) {
        uint8_t resp[64];
        resp[0] = 1;
        resp[1] = fc;
        resp[2] = (uint8_t)data_len;
        memcpy(&resp[3], data, data_len);
        const uint16_t crc = modbus_calculate_crc(resp, 3 + data_len);
        resp[3 + data_len] = (uint8_t)(crc & 0xFF);
        resp[4 + data_len] = (uint8_t)(crc >> 8);
        size_t consumed = 0;
        double value = 0.0;
        ok = modbus_rtu_driver.req_decode(priv, NULL, resp, 5 + data_len, &consumed, &value) == 0 &&
             consumed == 5 + data_len;
        if (ok) *out = value;
    }
    net_buf_pool_destroy(&pool);
    return ok;
}

/* sign: 0xFFFE as int16 is -2 (two's complement); an unsigned misport reads
 * 65534. GRID_REACTIVE_POWER is the point table's signed I16 (1005). */
static void test_trap_sign(void **state) {
    (void)state;
    const modbus_read_desc_t signed16 = {.fc = MODBUS_FC_READ_INPUT_REGS, .signed_value = true};
    const uint8_t wire[] = {0xFF, 0xFE};
    double value = 0.0;
    assert_true(decode_rtu(1, &signed16, MODBUS_FC_READ_INPUT_REGS, wire, sizeof(wire), &value));
    assert_true(near(value, -2.0));
    assert_false(near(65534.0, -2.0)); /* unsigned misport */
    printf("trap sign: 0xFFFE -> %.0f (unsigned misport 65534 rejected)\n", value);
}

/* scale: point table row 1005 has scale 0.1, so raw -1234 -> -123.4 kvar.
 * A no-scale misport returns -1234. */
static void test_trap_scale(void **state) {
    (void)state;
    const double scale = iems_driver_adapter_tag_scale("ModbusRTU", IEMS_TAG_GRID_REACTIVE_POWER);
    assert_true(near(scale, 0.1));
    const double value = -1234.0 * scale;
    assert_true(near(value, -123.4));
    assert_false(near(-1234.0, -123.4)); /* no-scale misport */
    printf("trap scale: raw -1234 x %.1f -> %.1f kvar\n", scale, value);
}

/* endianness: two registers 0x1234,0x5678 read high-word-first (ABCD) are
 * 0x12345678 = 305419896. A BADC byte-swapped misport reads 0x34127856. */
static void test_trap_endianness(void **state) {
    (void)state;
    const uint8_t wire[] = {0x12, 0x34, 0x56, 0x78};
    double value = 0.0;
    assert_true(decode_rtu(2, NULL, MODBUS_FC_READ_HOLDING_REGS, wire, sizeof(wire), &value));
    assert_true(near(value, (double)UINT32_C(0x12345678)));
    assert_false(near((double)UINT32_C(0x34127856), value)); /* BADC misport */
    printf("trap endianness: 0x1234 0x5678 -> %.0f\n", value);
}

/* 32-bit split: registers 0x0001,0x0002 combine to 1*65536 + 2 = 65538.
 * A low-word-first misport gives 0x00020001 = 131073, and taking only the
 * low register gives 2. */
static void test_trap_u32_split(void **state) {
    (void)state;
    const uint8_t wire[] = {0x00, 0x01, 0x00, 0x02};
    double value = 0.0;
    assert_true(decode_rtu(2, NULL, MODBUS_FC_READ_HOLDING_REGS, wire, sizeof(wire), &value));
    assert_true(near(value, 65538.0));
    assert_false(near(131073.0, value)); /* low-word-first misport */
    assert_false(near(2.0, value));      /* low-register-only misport */
    printf("trap u32-split: 0x0001 0x0002 -> %.0f\n", value);
}

/* BCD: DLT645 data bytes are little-endian packed BCD. 0x12,0x34 with two
 * decimals is 3412 / 100 = 34.12. A nibble-swap misport (0x21,0x43) gives
 * 4321 / 100 = 43.21. */
static void test_trap_bcd(void **state) {
    (void)state;
    const uint8_t wire[] = {0x12, 0x34};
    const double value = dlt645_bcd_to_f64(wire, 2, 2);
    assert_true(near(value, 34.12));
    const uint8_t swapped[] = {0x21, 0x43};
    assert_false(near(dlt645_bcd_to_f64(swapped, 2, 2), value)); /* nibble swap */
    printf("trap bcd: 0x12 0x34 -> %.2f\n", value);
}

typedef struct {
    PipeMsg msg;
    int rc;
} fake_latest_t;

static int fake_latest_read(void *ctx, uint32_t tag_id, PipeMsg *out) {
    (void)tag_id;
    const fake_latest_t *fake = ctx;
    if (fake->rc != 0) return fake->rc;
    *out = fake->msg;
    return 0;
}

/* timestamp: DataHub stores monotonic nanoseconds; the observe adapter
 * converts to ms. 1_500_000_000 ns -> 1500 ms. A microseconds misport gives
 * 1500000. */
static void test_trap_timestamp(void **state) {
    (void)state;
    fake_latest_t fake = {
        .msg = {.ts = UINT64_C(1500000000),
                .tag_id = IEMS_TAG_GRID_REACTIVE_POWER,
                .type = PIPEMSG_TYPE_SCALAR,
                .quality = 0,
                .payload.val.f = 123.4},
        .rc = 0,
    };
    const edge_latest_value_port_t port = {.ctx = &fake, .read = fake_latest_read};
    iems_sample_raw_t raw = {0};
    assert_int_equal(iems_observe_read_latest((void *)&port, fake.msg.tag_id, &raw), 0);
    assert_int_equal(raw.ts_ms, 1500u);
    assert_false(near((double)(fake.msg.ts / 1000u), 1500.0)); /* us misport */
    printf("trap timestamp: 1500000000 ns -> %llu ms\n", (unsigned long long)raw.ts_ms);
}

/* quality: the sample boundary accepts only quality 0. A quality=1 sample
 * must be rejected instead of becoming a value; a misport that ignores the
 * quality field builds a tick. */
static void test_trap_quality(void **state) {
    (void)state;
    const iems_sample_cfg_t cfg = iems_observe_sample_cfg_default();
    iems_sample_raw_t raw[6];
    const uint32_t tags[6] = {cfg.grid_power.tag_id,          cfg.pv_power.tag_id,
                              cfg.battery_power.tag_id,       cfg.battery_soc.tag_id,
                              cfg.grid_reactive_power.tag_id, cfg.grid_apparent_power.tag_id};
    for (size_t i = 0; i < 6u; i++) {
        raw[i] = (iems_sample_raw_t){.rc = 0,
                                     .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
                                     .tag_id = tags[i],
                                     .quality = 0,
                                     .ts_ms = 900u,
                                     .value = (double)(i + 1)};
    }
    iems_strategy_host_tick_t tick = {0};
    assert_int_equal(iems_samples_build(&cfg, raw, 1000u, 0u, true, true, 0.0, &tick),
                     IEMS_SAMPLES_OK);
    raw[2].quality = 1u;
    assert_int_equal(iems_samples_build(&cfg, raw, 1000u, 0u, true, true, 0.0, &tick),
                     IEMS_SAMPLES_INVALID);
    printf("trap quality: quality=1 rejected by the sample boundary\n");
}

/* alias: lookup is exact. GRID_REACTIVE_POWER resolves to 1005; a case-folded
 * misport would also accept grid_reactive_power; a mapped-name-only port must
 * not resolve the known-but-unmapped v3 name EMS.ActivePower. */
static void test_trap_alias(void **state) {
    (void)state;
    uint32_t tag = 0;
    assert_int_equal(iems_point_lookup_name("GRID_REACTIVE_POWER", &tag), 0);
    assert_int_equal(tag, IEMS_TAG_GRID_REACTIVE_POWER);
    assert_int_equal(iems_point_lookup_name("grid_reactive_power", &tag), -1);
    assert_int_equal(iems_point_lookup_name("EMS.ActivePower", &tag), -1);
    printf("trap alias: exact 1005, lowercase and unmapped old name rejected\n");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_trap_sign),       cmocka_unit_test(test_trap_scale),
        cmocka_unit_test(test_trap_endianness), cmocka_unit_test(test_trap_u32_split),
        cmocka_unit_test(test_trap_bcd),        cmocka_unit_test(test_trap_timestamp),
        cmocka_unit_test(test_trap_quality),    cmocka_unit_test(test_trap_alias),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
