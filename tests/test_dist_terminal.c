/**
 * @file test_dist_terminal.c
 * @brief FTU/DTU aggregate: role limits, SOE ordering, RT/MMS port binding.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dist_terminal.h"

typedef struct {
    int sbo_calls;
    int group_calls;
    uint32_t last_crc;
    int mms_soe;
    uint64_t last_seq;
} fake_rt_t;

static int fake_sbo(void *ctx, uint16_t switch_id, rt_sbo_op_t op, uint8_t target_state,
                    uint32_t token) {
    fake_rt_t *f = (fake_rt_t *)ctx;
    (void)switch_id;
    (void)op;
    (void)target_state;
    (void)token;
    f->sbo_calls++;
    return 0;
}

static int fake_group(void *ctx, uint16_t group_id, uint32_t crc32) {
    fake_rt_t *f = (fake_rt_t *)ctx;
    (void)group_id;
    f->group_calls++;
    f->last_crc = crc32;
    return 0;
}

static int fake_health(void *ctx, uint32_t *state_flags, uint64_t *last_hb) {
    fake_rt_t *f = (fake_rt_t *)ctx;
    (void)f;
    if (state_flags) *state_flags = 0x3u;
    if (last_hb) *last_hb = 42u;
    return 0;
}

static int fake_mms_soe(void *ctx, const rt_soe_record_t *record) {
    fake_rt_t *f = (fake_rt_t *)ctx;
    f->mms_soe++;
    f->last_seq = record->seq;
    return 0;
}

static const rt_terminal_port_ops_t k_rt_ops = {
    .sbo_command = fake_sbo,
    .activate_setting_group = fake_group,
    .get_health = fake_health,
};

static const mms_server_port_ops_t k_mms_ops = {
    .publish_soe = fake_mms_soe,
};

static void test_role_limits(void **state) {
    (void)state;
    dist_terminal_t *t = NULL;
    dist_terminal_config_t bad_ftu = {
        .role = DIST_ROLE_FTU, .max_bays = 0, .max_switches = 2};
    t = dist_terminal_init_in((void *)0x1, dist_terminal_storage_size(), &bad_ftu);
    assert_null(t);
    dist_terminal_config_t bad_dtu = {
        .role = DIST_ROLE_DTU, .max_bays = 0, .max_switches = 8};
    t = dist_terminal_init_in((void *)0x1, dist_terminal_storage_size(), &bad_dtu);
    assert_null(t);
    dist_terminal_config_t bad_role = {
        .role = (dist_terminal_role_t)7, .max_bays = 1, .max_switches = 1};
    t = dist_terminal_init_in((void *)0x1, dist_terminal_storage_size(), &bad_role);
    assert_null(t);
}

static void test_soe_ordering_and_ports(void **state) {
    (void)state;
    dist_terminal_config_t cfg = {.role = DIST_ROLE_DTU, .max_bays = 2, .max_switches = 2};
    fake_rt_t fake = {0};
    cfg.rt = (rt_terminal_port_t){.ops = &k_rt_ops, .ctx = &fake};
    cfg.mms = (mms_server_port_t){.ops = &k_mms_ops, .ctx = &fake};
    void *storage = malloc(dist_terminal_storage_size());
    assert_non_null(storage);
    dist_terminal_t *t = dist_terminal_init_in(storage, dist_terminal_storage_size(), &cfg);
    assert_non_null(t);

    rt_soe_record_t rec = {.seq = 10, .hw_ts_ns = 1, .point_id = 1,
                           .new_val = (uint8_t)DIST_SW_CLOSE};
    assert_int_equal(dist_terminal_apply_soe(t, &rec), 0);
    rt_soe_record_t replay = {.seq = 10, .hw_ts_ns = 2, .point_id = 1,
                              .new_val = (uint8_t)DIST_SW_OPEN};
    assert_int_equal(dist_terminal_apply_soe(t, &replay), -1);
    rt_soe_record_t older = {.seq = 5, .hw_ts_ns = 3, .point_id = 1,
                             .new_val = (uint8_t)DIST_SW_OPEN};
    assert_int_equal(dist_terminal_apply_soe(t, &older), -1);
    rt_soe_record_t unknown = {.seq = 11, .hw_ts_ns = 4, .point_id = 9,
                               .new_val = (uint8_t)DIST_SW_OPEN};
    assert_int_equal(dist_terminal_apply_soe(t, &unknown), -1);

    dist_switch_state_t st = DIST_SW_BAD;
    assert_int_equal(dist_terminal_switch_state(t, 1, &st), 0);
    assert_int_equal(st, DIST_SW_CLOSE);
    assert_int_equal(fake.mms_soe, 1);
    assert_int_equal(fake.last_seq, 10);

    assert_int_equal(dist_terminal_rt_command(t, 1, RT_SBO_OPERATE, 1, 7), 0);
    assert_int_equal(fake.sbo_calls, 1);
    assert_int_equal(dist_terminal_activate_setting_group(t, 2, 0xCAFEBABEu), 0);
    assert_int_equal(fake.group_calls, 1);
    assert_int_equal(fake.last_crc, 0xCAFEBABEu);
    uint32_t flags = 0;
    uint64_t hb = 0;
    assert_int_equal(dist_terminal_rt_health(t, &flags, &hb), 0);
    assert_int_equal(flags, 0x3u);
    assert_int_equal(hb, 42u);
    free(storage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_role_limits),
        cmocka_unit_test(test_soe_ordering_and_ports),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
