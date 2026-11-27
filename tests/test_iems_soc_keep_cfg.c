/**
 * @file test_iems_soc_keep_cfg.c
 * @brief Behavior tests for the typed EMS to strategy cfg SOC-keep mapper.
 *
 * Expected values come from the c10a five-column spec: v3
 * Strategy_SocKeep_cfg_update (strategy_sockeep.c:55-73) for the thresholds
 * and the ticket's mapping rules. They are not derived from a run of the
 * implementation.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_soc_keep_cfg.h"

#define EPS 1e-9
#define PREFILL 0xA5

static iems_ems_settings_t ems_settings(double active, double margin, double charge,
                                        int32_t enable) {
    iems_ems_settings_t ems = {0};
    ems.SocKeepActiveSOC = active;
    ems.SocKeepMargin = margin;
    ems.SocKeepChargePower = charge;
    ems.SocKeepModeEnable = enable;
    return ems;
}

static iems_strategy_config_t prefilled_cfg(void) {
    iems_strategy_config_t cfg;
    memset(&cfg, PREFILL, sizeof cfg);
    return cfg;
}

static void expect_other_families_unchanged(const iems_strategy_config_t *before,
                                            const iems_strategy_config_t *after) {
    assert_memory_equal(&before->u.tou, &after->u.tou, sizeof before->u.tou);
    assert_memory_equal(&before->u.demand, &after->u.demand, sizeof before->u.demand);
    assert_memory_equal(&before->u.pf, &after->u.pf, sizeof before->u.pf);
    assert_memory_equal(&before->u.ev, &after->u.ev, sizeof before->u.ev);
    assert_memory_equal(&before->u.pv, &after->u.pv, sizeof before->u.pv);
}

static void print_soc_keep(const char *tag, const iems_ems_settings_t *ems, bool present,
                           iems_soc_cfg_status_t status, const iems_strategy_config_t *cfg) {
    if (ems == NULL) {
        printf("%s ems=NULL present=%d -> status=%d\n", tag, present ? 1 : 0, status);
        return;
    }
    printf("%s active=%f margin=%f charge=%f enable=%d present=%d -> status=%d", tag,
           ems->SocKeepActiveSOC, ems->SocKeepMargin, ems->SocKeepChargePower,
           (int)ems->SocKeepModeEnable, present ? 1 : 0, status);
    if (status == IEMS_SOC_CFG_OK) {
        printf(" | enable=%d active=%f inactive=%f charge=%f debounce=%u\n",
               cfg->u.soc_keep.enable ? 1 : 0, cfg->u.soc_keep.active_soc,
               cfg->u.soc_keep.inactive_soc, cfg->u.soc_keep.charge_kw,
               (unsigned)cfg->u.soc_keep.debounce_ms);
    } else {
        printf(" | cfg unchanged\n");
    }
}

static void test_a1_normal(void **state) {
    (void)state;
    iems_ems_settings_t ems = ems_settings(20.0, 5.0, 10.0, 1);
    iems_strategy_config_t cfg = prefilled_cfg();
    iems_strategy_config_t before = cfg;

    iems_soc_cfg_status_t status = iems_soc_keep_cfg_apply(&ems, true, &cfg);
    print_soc_keep("A1", &ems, true, status, &cfg);

    assert_int_equal(status, IEMS_SOC_CFG_OK);
    assert_true(cfg.u.soc_keep.enable);
    assert_float_equal(cfg.u.soc_keep.active_soc, 20.0, EPS);
    assert_float_equal(cfg.u.soc_keep.inactive_soc, 25.0, EPS);
    assert_float_equal(cfg.u.soc_keep.charge_kw, 10.0, EPS);
    assert_int_equal(cfg.u.soc_keep.debounce_ms, 0);
    expect_other_families_unchanged(&before, &cfg);
}

static void test_a2_margin_default(void **state) {
    (void)state;
    const struct {
        double margin;
        double inactive;
    } cases[] = {
        {0.0, 25.0},  /* v3: margin <= 0 uses +5 */
        {-1.0, 25.0}, /* v3: margin <= 0 uses +5 */
        {10.0, 30.0}, /* positive margin is used as given */
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        iems_ems_settings_t ems = ems_settings(20.0, cases[i].margin, 10.0, 1);
        iems_strategy_config_t cfg = prefilled_cfg();
        iems_soc_cfg_status_t status = iems_soc_keep_cfg_apply(&ems, true, &cfg);
        print_soc_keep("A2", &ems, true, status, &cfg);
        assert_int_equal(status, IEMS_SOC_CFG_OK);
        assert_float_equal(cfg.u.soc_keep.active_soc, 20.0, EPS);
        assert_float_equal(cfg.u.soc_keep.inactive_soc, cases[i].inactive, EPS);
    }
}

static void test_a3_clamp(void **state) {
    (void)state;
    const struct {
        double active;
        double margin;
        double expect_active;
        double expect_inactive;
    } cases[] = {
        {101.0, 5.0, 100.0, 100.0}, /* both clamp to 100 */
        {0.0, 0.0, 0.0, 5.0},       /* default margin still applies at 0 */
        {99.0, 10.0, 99.0, 100.0},  /* only inactive clamps */
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        iems_ems_settings_t ems = ems_settings(cases[i].active, cases[i].margin, 10.0, 1);
        iems_strategy_config_t cfg = prefilled_cfg();
        iems_soc_cfg_status_t status = iems_soc_keep_cfg_apply(&ems, true, &cfg);
        print_soc_keep("A3", &ems, true, status, &cfg);
        assert_int_equal(status, IEMS_SOC_CFG_OK);
        assert_float_equal(cfg.u.soc_keep.active_soc, cases[i].expect_active, EPS);
        assert_float_equal(cfg.u.soc_keep.inactive_soc, cases[i].expect_inactive, EPS);
    }
}

static void test_a4_enable_only_exact_one(void **state) {
    (void)state;
    const int32_t values[] = {0, 1, 2, -1};
    const bool expected[] = {false, true, false, false};

    for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) {
        iems_ems_settings_t ems = ems_settings(20.0, 5.0, 10.0, values[i]);
        iems_strategy_config_t cfg = prefilled_cfg();
        iems_soc_cfg_status_t status = iems_soc_keep_cfg_apply(&ems, true, &cfg);
        print_soc_keep("A4", &ems, true, status, &cfg);
        assert_int_equal(status, IEMS_SOC_CFG_OK);
        assert_int_equal(cfg.u.soc_keep.enable, expected[i]);
    }
}

static void test_a5_absent_leaves_cfg_byte_identical(void **state) {
    (void)state;
    iems_ems_settings_t ems = ems_settings(20.0, 5.0, 10.0, 1);
    const iems_ems_settings_t *pointers[] = {NULL, &ems};

    for (size_t i = 0; i < sizeof pointers / sizeof pointers[0]; i++) {
        iems_strategy_config_t cfg = prefilled_cfg();
        iems_strategy_config_t before = cfg;
        iems_soc_cfg_status_t status = iems_soc_keep_cfg_apply(pointers[i], false, &cfg);
        print_soc_keep("A5", pointers[i], false, status, &cfg);
        assert_int_equal(status, IEMS_SOC_CFG_ABSENT);
        assert_memory_equal(&before, &cfg, sizeof cfg);
    }
}

static void test_a6_bad_input_leaves_cfg_byte_identical(void **state) {
    (void)state;
    const struct {
        const char *name;
        double active;
        double margin;
        double charge;
        int32_t enable;
        bool null_ems;
    } cases[] = {
        {"active NaN", NAN, 5.0, 10.0, 1, false},
        {"margin NaN", 20.0, NAN, 10.0, 1, false},
        {"charge NaN", 20.0, 5.0, NAN, 1, false},
        {"charge Inf", 20.0, 5.0, INFINITY, 1, false},
        {"active -1", -1.0, 5.0, 10.0, 1, false},
        {"ems NULL while present", 0.0, 0.0, 0.0, 0, true},
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        iems_ems_settings_t ems =
            ems_settings(cases[i].active, cases[i].margin, cases[i].charge, cases[i].enable);
        iems_strategy_config_t cfg = prefilled_cfg();
        iems_strategy_config_t before = cfg;
        iems_soc_cfg_status_t status =
            iems_soc_keep_cfg_apply(cases[i].null_ems ? NULL : &ems, true, &cfg);
        print_soc_keep("A6", cases[i].null_ems ? NULL : &ems, true, status, &cfg);
        printf("A6 case=%s\n", cases[i].name);
        assert_int_equal(status, IEMS_SOC_CFG_BAD_INPUT);
        assert_memory_equal(&before, &cfg, sizeof cfg);
    }

    assert_int_equal(iems_soc_keep_cfg_apply(NULL, false, NULL), IEMS_SOC_CFG_BAD_INPUT);
    printf("A6 case=cfg NULL -> status=BAD_INPUT\n");
}

static void test_a7_only_soc_keep_written(void **state) {
    (void)state;
    iems_ems_settings_t ems = ems_settings(20.0, 5.0, 10.0, 1);
    iems_strategy_config_t cfg = prefilled_cfg();

    cfg.u.tou.target_kw = 12.5;
    cfg.u.demand.target_kw = 3.5;
    cfg.u.demand.margin_kw = 1.0;
    cfg.u.demand.charge_threshold_kw = 0.5;
    cfg.u.demand.window_min = 15;
    cfg.u.demand.charge_enable = true;
    cfg.u.pf.pf_target = 0.95;
    cfg.u.pf.deadband = 0.02;
    cfg.u.pf.p_min_kw = 2.0;
    cfg.u.pf.cycle_s = 2;
    cfg.u.pf.start_delay_s = 1;
    cfg.u.pf.hold_s = 3;
    cfg.u.pf.reactive_mode = 1;
    cfg.u.ev.enable = true;
    cfg.u.ev.max_load_kw = 1000.0;
    cfg.u.ev.overload_start_kw = 800.0;
    cfg.u.pv.max_kw = 50.0;

    iems_strategy_config_t before = cfg;
    iems_soc_cfg_status_t status = iems_soc_keep_cfg_apply(&ems, true, &cfg);
    print_soc_keep("A7", &ems, true, status, &cfg);

    assert_int_equal(status, IEMS_SOC_CFG_OK);
    assert_true(cfg.u.soc_keep.enable);
    assert_float_equal(cfg.u.soc_keep.active_soc, 20.0, EPS);
    assert_float_equal(cfg.u.soc_keep.inactive_soc, 25.0, EPS);
    assert_float_equal(cfg.u.soc_keep.charge_kw, 10.0, EPS);
    assert_int_equal(cfg.u.soc_keep.debounce_ms, 0);
    expect_other_families_unchanged(&before, &cfg);
}

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;

static uint64_t next_random(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

/* Values on both sides of every rejection rule: finite in range, negative,
 * zero, NaN and both infinities. */
static double random_field(uint64_t r) {
    switch (r % 16u) {
        case 0:
            return NAN;
        case 1:
            return INFINITY;
        case 2:
            return -INFINITY;
        case 3:
            return -1.0;
        case 4:
            return 0.0;
        case 5:
            return 100.0 + (double)(r % 500u);
        default:
            return (double)((int64_t)(r % 2001u) - 1000) / 10.0;
    }
}

static void test_a8_property_10k(void **state) {
    (void)state;
    uint32_t ok_count = 0, absent_count = 0, bad_count = 0, violations = 0;

    for (uint32_t i = 0; i < 10000u; i++) {
        uint64_t r = next_random();
        uint64_t r_active = next_random();
        uint64_t r_margin = next_random();
        uint64_t r_charge = next_random();

        bool present = (r % 4u) != 0u;
        double active = random_field(r_active);
        double margin = random_field(r_margin);
        double charge = random_field(r_charge);
        int32_t enable = (int32_t)((r >> 8) % 7u) - 3;
        iems_ems_settings_t ems = ems_settings(active, margin, charge, enable);

        iems_strategy_config_t cfg = prefilled_cfg();
        iems_strategy_config_t before = cfg;
        const iems_ems_settings_t *ems_ptr = present ? &ems : ((r & 1u) ? NULL : &ems);

        iems_soc_cfg_status_t status = iems_soc_keep_cfg_apply(ems_ptr, present, &cfg);
        bool bad_source =
            !isfinite(active) || !isfinite(margin) || active < 0.0 || !isfinite(charge);
        iems_soc_cfg_status_t expected =
            !present ? IEMS_SOC_CFG_ABSENT
                     : (bad_source ? IEMS_SOC_CFG_BAD_INPUT : IEMS_SOC_CFG_OK);

        if (status != expected) violations++;
        if (status != IEMS_SOC_CFG_OK) {
            if (memcmp(&before, &cfg, sizeof cfg) != 0) violations++;
            if (status == IEMS_SOC_CFG_ABSENT) {
                absent_count++;
            } else {
                bad_count++;
            }
            continue;
        }

        ok_count++;
        const iems_strategy_config_t *b = &before;
        const iems_strategy_config_t *a = &cfg;
        if (memcmp(&b->u.tou, &a->u.tou, sizeof a->u.tou) != 0 ||
            memcmp(&b->u.demand, &a->u.demand, sizeof a->u.demand) != 0 ||
            memcmp(&b->u.pf, &a->u.pf, sizeof a->u.pf) != 0 ||
            memcmp(&b->u.ev, &a->u.ev, sizeof a->u.ev) != 0 ||
            memcmp(&b->u.pv, &a->u.pv, sizeof a->u.pv) != 0) {
            violations++;
        }
        if (a->u.soc_keep.enable != (enable == 1)) violations++;
        if (!(a->u.soc_keep.active_soc >= 0.0 && a->u.soc_keep.active_soc <= 100.0)) violations++;
        if (!(a->u.soc_keep.inactive_soc >= a->u.soc_keep.active_soc &&
              a->u.soc_keep.inactive_soc <= 100.0)) {
            violations++;
        }
        if (!isfinite(a->u.soc_keep.charge_kw) || a->u.soc_keep.charge_kw != charge) violations++;
        if (a->u.soc_keep.debounce_ms != 0u) violations++;
    }

    printf("A8 property: 10000 cases, ok=%u absent=%u bad=%u violations=%u\n", ok_count,
           absent_count, bad_count, violations);
    assert_int_equal(violations, 0);
    assert_true(ok_count > 0);
    assert_true(absent_count > 0);
    assert_true(bad_count > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_normal),
        cmocka_unit_test(test_a2_margin_default),
        cmocka_unit_test(test_a3_clamp),
        cmocka_unit_test(test_a4_enable_only_exact_one),
        cmocka_unit_test(test_a5_absent_leaves_cfg_byte_identical),
        cmocka_unit_test(test_a6_bad_input_leaves_cfg_byte_identical),
        cmocka_unit_test(test_a7_only_soc_keep_written),
        cmocka_unit_test(test_a8_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
