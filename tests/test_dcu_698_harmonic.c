#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dcu_698_axdr.h"
#include "dcu_698_harmonic.h"
#include "dcu_698_object_model.h"
#include "dcu_inventory.h"
#include "dcu_poller.h"
#include "dcu_power_quality.h"
#include "edge_slave_plane.h"

#define MK_OAD(oi, attr) (((uint32_t)(oi) << 16) | ((uint32_t)(attr) << 8))

#define HARMONIC_FIRST 2
#define HARMONIC_LAST 31
#define HARMONIC_PAYLOAD (2u + (HARMONIC_LAST - HARMONIC_FIRST + 1) * 3u)

static dcu_inventory_t g_inv;
static dcu_poller_t g_poller;

static void init_model(void) {
    assert_int_equal(dcu_inventory_init(&g_inv), 0);
    assert_int_equal(dcu_poller_init(&g_poller), 0);
    router_sink_ops_t sink = {0};
    router_bus_ops_t bus = {0};
    assert_int_equal(
        dcu_698_object_model_init(&g_inv, &g_poller, sink, NULL, NULL, NULL, NULL, bus), 0);
}

static int resolve(uint32_t oad, uint8_t *buf, size_t cap, size_t *len) {
    return dcu_north_resolve_axdr(NULL, oad, buf, cap, len);
}

static int16_t encoded_value(const uint8_t *buf, int harmonic) {
    size_t off = 2u + (size_t)(harmonic - HARMONIC_FIRST) * 3u;
    assert_int_equal(buf[off], 0x10);
    return (int16_t)((uint16_t)((uint16_t)buf[off + 1] << 8) | buf[off + 2]);
}

static void test_unsampled_phase_returns_dar5(void **state) {
    (void)state;
    init_model();
    uint8_t buf[HARMONIC_PAYLOAD];
    size_t len = 0;

    for (uint8_t attr = 2; attr <= 4; attr++) {
        assert_int_equal(resolve(MK_OAD(0x200D, attr), buf, sizeof(buf), &len),
                         EDGE_SLAVE_SRC_CLASS_MISMATCH);
        assert_int_equal(resolve(MK_OAD(0x200E, attr), buf, sizeof(buf), &len),
                         EDGE_SLAVE_SRC_CLASS_MISMATCH);
    }
    /* A1/A5/A6 已定义但未实现：DAR 5。A7+ 未定义：DAR 4。 */
    for (uint8_t attr = 1; attr <= 6; attr++) {
        assert_int_equal(resolve(MK_OAD(0x200D, attr), buf, sizeof(buf), &len),
                         EDGE_SLAVE_SRC_CLASS_MISMATCH);
    }
    assert_int_equal(resolve(MK_OAD(0x200D, 7), buf, sizeof(buf), &len), EDGE_SLAVE_SRC_UNDEFINED);
    assert_int_equal(resolve(MK_OAD(0x200D, 9), buf, sizeof(buf), &len), EDGE_SLAVE_SRC_UNDEFINED);

    dcu_698_object_model_reset();
}

static void test_encoding_2_to_31(void **state) {
    (void)state;
    init_model();

    double components[DCU_MAX_HARMONICS] = {0};
    for (int k = HARMONIC_FIRST; k <= HARMONIC_LAST; k++) components[k] = 0.22 * k;

    assert_int_equal(dcu_698_harmonic_update(0x200D, 0, 220.0, components), 0);

    uint8_t buf[HARMONIC_PAYLOAD];
    size_t len = 0;
    assert_int_equal(resolve(MK_OAD(0x200D, 2), buf, sizeof(buf), &len), 0);
    assert_int_equal(len, HARMONIC_PAYLOAD);
    assert_int_equal(buf[0], 0x01);
    assert_int_equal(buf[1], 0x1E);
    for (int k = HARMONIC_FIRST; k <= HARMONIC_LAST; k++) {
        /* 含有率 = 0.1k%，单位 0.01% → 10k。 */
        assert_int_equal(encoded_value(buf, k), 10 * k);
    }

    dcu_698_object_model_reset();
}

static void test_per_phase_isolation(void **state) {
    (void)state;
    init_model();

    double a[DCU_MAX_HARMONICS] = {0};
    double b[DCU_MAX_HARMONICS] = {0};
    a[2] = 2.2;  /* 1.0% → 100 */
    b[3] = 11.0; /* 5.0% → 500 */
    assert_int_equal(dcu_698_harmonic_update(0x200D, 0, 220.0, a), 0);
    assert_int_equal(dcu_698_harmonic_update(0x200D, 1, 220.0, b), 0);

    uint8_t buf[HARMONIC_PAYLOAD];
    size_t len = 0;
    assert_int_equal(resolve(MK_OAD(0x200D, 2), buf, sizeof(buf), &len), 0);
    assert_int_equal(encoded_value(buf, 2), 100);
    assert_int_equal(encoded_value(buf, 3), 0);

    assert_int_equal(resolve(MK_OAD(0x200D, 3), buf, sizeof(buf), &len), 0);
    assert_int_equal(encoded_value(buf, 2), 0);
    assert_int_equal(encoded_value(buf, 3), 500);

    /* C 相未采样、电流 OI 未采样：都不回零数组。 */
    assert_int_equal(resolve(MK_OAD(0x200D, 4), buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(resolve(MK_OAD(0x200E, 2), buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);

    dcu_698_object_model_reset();
}

static void test_clamp_to_int16(void **state) {
    (void)state;
    init_model();

    double components[DCU_MAX_HARMONICS] = {0};
    components[2] = 40000.0;  /* > INT16_MAX 上限 */
    components[3] = -40000.0; /* < INT16_MIN 下限 */
    assert_int_equal(dcu_698_harmonic_update(0x200D, 0, 220.0, components), 0);

    uint8_t buf[HARMONIC_PAYLOAD];
    size_t len = 0;
    assert_int_equal(resolve(MK_OAD(0x200D, 2), buf, sizeof(buf), &len), 0);
    assert_int_equal(encoded_value(buf, 2), INT16_MAX);
    assert_int_equal(encoded_value(buf, 3), INT16_MIN);

    dcu_698_object_model_reset();
}

static void test_update_rejects_bad_input(void **state) {
    (void)state;
    init_model();

    double components[DCU_MAX_HARMONICS] = {0};
    assert_int_equal(dcu_698_harmonic_update(0x200D, 3, 220.0, components), -1);
    assert_int_equal(dcu_698_harmonic_update(0x9999, 0, 220.0, components), -1);
    assert_int_equal(dcu_698_harmonic_update(0x200D, 0, 220.0, NULL), -1);

    uint8_t buf[HARMONIC_PAYLOAD];
    size_t len = 0;
    assert_int_equal(resolve(MK_OAD(0x200D, 2), buf, sizeof(buf), &len),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);

    dcu_698_object_model_reset();
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_unsampled_phase_returns_dar5),
        cmocka_unit_test(test_encoding_2_to_31),
        cmocka_unit_test(test_per_phase_isolation),
        cmocka_unit_test(test_clamp_to_int16),
        cmocka_unit_test(test_update_rejects_bad_input),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
