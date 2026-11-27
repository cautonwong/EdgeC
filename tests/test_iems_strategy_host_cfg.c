/**
 * @file test_iems_strategy_host_cfg.c
 * @brief P5-03b c10b behavior tests: EMS settings -> host config assembly.
 *
 * Expected values come from the c10b five-column spec and the two mapped
 * families' own specs (c10a SOC-keep, c3 TOU periods), not from a run of the
 * implementation.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_strategy_host_cfg.h"

#define EPS 1e-9
#define PREFILL 0xA5

static iems_ems_tou_t make_tou(int32_t st_hour, int32_t st_min, int32_t en_hour, int32_t en_min,
                               int32_t power, int32_t soc_lower, int32_t soc_upper) {
    return (iems_ems_tou_t){.StHour = st_hour,
                            .StMin = st_min,
                            .EnHour = en_hour,
                            .EnMin = en_min,
                            .Power = power,
                            .RePower = 0,
                            .SOCUpperLimit = soc_upper,
                            .SOCLowerLimit = soc_lower};
}

/* Golden EMS: SOC-keep enabled at 20% with margin 5 and 10 kW; 08:00-12:00
 * -50 kW and 18:00-22:00 +80 kW. */
static iems_ems_settings_t golden_ems(void) {
    iems_ems_settings_t ems = {0};
    ems.SocKeepModeEnable = 1;
    ems.SocKeepActiveSOC = 20.0;
    ems.SocKeepMargin = 5.0;
    ems.SocKeepChargePower = 10.0;
    ems.tou_count = 2;
    ems.tou[0] = make_tou(8, 0, 12, 0, -50, 10, 90);
    ems.tou[1] = make_tou(18, 0, 22, 0, 80, 5, -1);
    return ems;
}

static iems_strategy_host_config_t prefilled_out(void) {
    iems_strategy_host_config_t out;
    memset(&out, PREFILL, sizeof out);
    return out;
}

/* Everything the c10b contract fixes outside SOC-keep and the period table. */
static void expect_zero_host_extras(const iems_strategy_host_config_t *out) {
    const iems_strategy_host_config_t zero = {0};
    assert_memory_equal(&out->cfg.u.tou, &zero.cfg.u.tou, sizeof out->cfg.u.tou);
    assert_memory_equal(&out->cfg.u.demand, &zero.cfg.u.demand, sizeof out->cfg.u.demand);
    assert_memory_equal(&out->cfg.u.pf, &zero.cfg.u.pf, sizeof out->cfg.u.pf);
    assert_memory_equal(&out->cfg.u.ev, &zero.cfg.u.ev, sizeof out->cfg.u.ev);
    assert_memory_equal(&out->cfg.u.pv, &zero.cfg.u.pv, sizeof out->cfg.u.pv);
    assert_memory_equal(&out->ev_phase, &zero.ev_phase, sizeof out->ev_phase);
    assert_false(out->pf_enabled);
    assert_true(out->ev_grid_threshold_kw == 0.0);
    assert_true(out->ev_cp_max_kw == 0.0);
    assert_int_equal(out->beat_ms, 100u);
}

static void print_assembly(const char *tag, const iems_ems_settings_t *ems, size_t count,
                           const iems_strategy_host_config_t *out) {
    printf("%s ems: SocKeepModeEnable=%d ActiveSOC=%f Margin=%f ChargePower=%f tou_count=%u\n",
           tag, (int)ems->SocKeepModeEnable, ems->SocKeepActiveSOC, ems->SocKeepMargin,
           ems->SocKeepChargePower, (unsigned)ems->tou_count);
    printf("%s out: soc_keep enable=%d active=%f inactive=%f charge=%f debounce=%u "
           "period_count=%zu pf_enabled=%d ev_threshold=%f ev_cp_max=%f beat_ms=%u\n",
           tag, out->cfg.u.soc_keep.enable ? 1 : 0, out->cfg.u.soc_keep.active_soc,
           out->cfg.u.soc_keep.inactive_soc, out->cfg.u.soc_keep.charge_kw,
           (unsigned)out->cfg.u.soc_keep.debounce_ms, out->period_count,
           out->pf_enabled ? 1 : 0, out->ev_grid_threshold_kw, out->ev_cp_max_kw,
           (unsigned)out->beat_ms);
    for (size_t i = 0; i < count; i++) {
        printf("%s periods[%zu]: start=%u end=%u power=%f soc=(%f,%f) price=%d\n", tag, i,
               out->periods[i].start_sec, out->periods[i].end_sec,
               out->periods[i].target_power_kw, out->periods[i].soc_min_pct,
               out->periods[i].soc_max_pct, (int)out->periods[i].price_class);
    }
}

static void init_coord(iems_microgrid_coordinator_t *coord) {
    memset(coord, PREFILL, sizeof *coord);
    iems_coordinator_init(coord, 630.0, 500.0);
}

/* A1: golden values. SOC 20 + 5 -> active 20, inactive 25; TOU seconds of day;
 * PF/EV off, ev_phase zero, beat 100, coord borrowed as given. */
static void test_a1_golden(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_ems_settings_t ems = golden_ems();

    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    memset(periods, PREFILL, sizeof periods);
    size_t count = 99;
    iems_strategy_host_config_t out = prefilled_out();

    iems_host_cfg_status_t status = iems_strategy_host_cfg_from_ems(
        &coord, &ems, true, periods, IEMS_EMS_TOU_MAX, &count, &out);
    print_assembly("A1", &ems, count, &out);

    assert_int_equal(status, IEMS_HOST_CFG_OK);
    assert_ptr_equal(out.coord, &coord);
    assert_ptr_equal(out.periods, periods);
    assert_int_equal(out.period_count, 2);
    assert_int_equal(count, 2);

    assert_true(out.cfg.u.soc_keep.enable);
    assert_float_equal(out.cfg.u.soc_keep.active_soc, 20.0, EPS);
    assert_float_equal(out.cfg.u.soc_keep.inactive_soc, 25.0, EPS);
    assert_float_equal(out.cfg.u.soc_keep.charge_kw, 10.0, EPS);
    assert_int_equal(out.cfg.u.soc_keep.debounce_ms, 0);

    /* 08:00-12:00 = 28800..43200; 18:00-22:00 = 64800..79200. */
    assert_int_equal(out.periods[0].start_sec, 28800u);
    assert_int_equal(out.periods[0].end_sec, 43200u);
    assert_float_equal(out.periods[0].target_power_kw, -50.0, EPS);
    assert_float_equal(out.periods[0].soc_min_pct, 10.0, EPS);
    assert_float_equal(out.periods[0].soc_max_pct, 90.0, EPS);
    assert_int_equal(out.periods[0].price_class, IEMS_TD_PRICE_NONE);

    assert_int_equal(out.periods[1].start_sec, 64800u);
    assert_int_equal(out.periods[1].end_sec, 79200u);
    assert_float_equal(out.periods[1].target_power_kw, 80.0, EPS);
    assert_float_equal(out.periods[1].soc_min_pct, 5.0, EPS);
    assert_float_equal(out.periods[1].soc_max_pct, 100.0, EPS);
    assert_int_equal(out.periods[1].price_class, IEMS_TD_PRICE_NONE);

    expect_zero_host_extras(&out);
}

/* A2: ABSENT leaves out byte-identical; ems may be NULL. */
static void test_a2_absent(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_ems_settings_t ems = golden_ems();
    const iems_ems_settings_t *pointers[] = {&ems, NULL};

    for (size_t i = 0; i < sizeof pointers / sizeof pointers[0]; i++) {
        iems_td_period_t periods[IEMS_EMS_TOU_MAX];
        size_t count = 8;
        iems_strategy_host_config_t out = prefilled_out();
        iems_strategy_host_config_t before = out;
        iems_host_cfg_status_t status = iems_strategy_host_cfg_from_ems(
            &coord, pointers[i], false, periods, IEMS_EMS_TOU_MAX, &count, &out);
        printf("A2 ems=%s -> status=%d\n", pointers[i] ? "set" : "NULL", (int)status);
        assert_int_equal(status, IEMS_HOST_CFG_ABSENT);
        assert_memory_equal(&before, &out, sizeof out);
    }
}

/* A3: mapper rejects and NULL/cap arguments give BAD_INPUT with out intact. */
static void test_a3_bad_input(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    const struct {
        const char *name;
        double active, margin, charge;
        int32_t tou_min;
        bool null_ems;
    } cases[] = {
        {"soc active NaN", NAN, 5.0, 10.0, 0, false},
        {"soc margin NaN", 20.0, NAN, 10.0, 0, false},
        {"soc charge Inf", 20.0, 5.0, INFINITY, 0, false},
        {"tou start minute 60", 20.0, 5.0, 10.0, 60, false},
        {"ems NULL while present", 0.0, 0.0, 0.0, 0, true},
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        iems_ems_settings_t ems = golden_ems();
        ems.SocKeepActiveSOC = cases[i].active;
        ems.SocKeepMargin = cases[i].margin;
        ems.SocKeepChargePower = cases[i].charge;
        ems.tou[0].StMin = cases[i].tou_min;

        iems_td_period_t periods[IEMS_EMS_TOU_MAX];
        size_t count = 8;
        iems_strategy_host_config_t out = prefilled_out();
        iems_strategy_host_config_t before = out;
        iems_host_cfg_status_t status = iems_strategy_host_cfg_from_ems(
            &coord, cases[i].null_ems ? NULL : &ems, true, periods, IEMS_EMS_TOU_MAX, &count,
            &out);
        printf("A3 case=%s -> status=%d\n", cases[i].name, (int)status);
        assert_int_equal(status, IEMS_HOST_CFG_BAD_INPUT);
        assert_memory_equal(&before, &out, sizeof out);
    }

    iems_ems_settings_t ems = golden_ems();
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    size_t count = 0;
    iems_strategy_host_config_t out = prefilled_out();
    iems_strategy_host_config_t before = out;
    assert_int_equal(iems_strategy_host_cfg_from_ems(NULL, &ems, true, periods,
                                                     IEMS_EMS_TOU_MAX, &count, &out),
                     IEMS_HOST_CFG_BAD_INPUT);
    assert_int_equal(iems_strategy_host_cfg_from_ems(&coord, &ems, true, NULL, IEMS_EMS_TOU_MAX,
                                                     &count, &out),
                     IEMS_HOST_CFG_BAD_INPUT);
    assert_int_equal(
        iems_strategy_host_cfg_from_ems(&coord, &ems, true, periods, IEMS_EMS_TOU_MAX, NULL, &out),
        IEMS_HOST_CFG_BAD_INPUT);
    assert_int_equal(iems_strategy_host_cfg_from_ems(&coord, &ems, true, periods,
                                                     IEMS_EMS_TOU_MAX, &count, NULL),
                     IEMS_HOST_CFG_BAD_INPUT);
    assert_int_equal(
        iems_strategy_host_cfg_from_ems(&coord, &ems, true, periods, 0, &count, &out),
        IEMS_HOST_CFG_BAD_INPUT);
    /* NULL checks outrank ABSENT: the argument contract applies either way. */
    assert_int_equal(iems_strategy_host_cfg_from_ems(NULL, NULL, false, periods,
                                                     IEMS_EMS_TOU_MAX, &count, &out),
                     IEMS_HOST_CFG_BAD_INPUT);
    printf("A3 NULL args and cap=0 -> status=BAD_INPUT, out intact\n");
    assert_memory_equal(&before, &out, sizeof out);
}

/* A4: capacity is enforced by the period mapper; cap 6 accepts two slots. */
static void test_a4_capacity(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_ems_settings_t ems = golden_ems();
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_strategy_host_config_t out = prefilled_out();
    iems_strategy_host_config_t before = out;
    size_t count = 9;

    iems_host_cfg_status_t status = iems_strategy_host_cfg_from_ems(&coord, &ems, true, periods, 1,
                                                                    &count, &out);
    printf("A4 cap=1 tou_count=2 -> status=%d\n", (int)status);
    assert_int_equal(status, IEMS_HOST_CFG_BAD_INPUT);
    assert_memory_equal(&before, &out, sizeof out);

    count = 9;
    status = iems_strategy_host_cfg_from_ems(&coord, &ems, true, periods, IEMS_EMS_TOU_MAX, &count,
                                             &out);
    printf("A4 cap=6 tou_count=2 -> status=%d count=%zu\n", (int)status, count);
    assert_int_equal(status, IEMS_HOST_CFG_OK);
    assert_int_equal(count, 2);
    assert_int_equal(out.period_count, 2);
    assert_ptr_equal(out.periods, periods);
}

/* A5: SocKeepModeEnable 0 disables the family but keeps its other fields;
 * PF/EV stay off. */
static void test_a5_disabled(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_ems_settings_t ems = golden_ems();
    ems.SocKeepModeEnable = 0;

    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    size_t count = 0;
    iems_strategy_host_config_t out = prefilled_out();
    iems_host_cfg_status_t status = iems_strategy_host_cfg_from_ems(
        &coord, &ems, true, periods, IEMS_EMS_TOU_MAX, &count, &out);
    print_assembly("A5", &ems, count, &out);

    assert_int_equal(status, IEMS_HOST_CFG_OK);
    assert_false(out.cfg.u.soc_keep.enable);
    assert_float_equal(out.cfg.u.soc_keep.active_soc, 20.0, EPS);
    assert_float_equal(out.cfg.u.soc_keep.inactive_soc, 25.0, EPS);
    assert_float_equal(out.cfg.u.soc_keep.charge_kw, 10.0, EPS);
    assert_int_equal(out.cfg.u.soc_keep.debounce_ms, 0);
    expect_zero_host_extras(&out);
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

static int32_t pick(const int32_t *table, size_t n, uint64_t r) {
    return table[r % n];
}

static bool tou_time_valid(const iems_ems_tou_t *tou) {
    return tou->StHour >= 0 && tou->StHour <= 23 && tou->StMin >= 0 && tou->StMin <= 59 &&
           tou->EnHour >= 0 && tou->EnHour <= 24 && tou->EnMin >= 0 && tou->EnMin <= 59 &&
           (tou->EnHour != 24 || tou->EnMin == 0);
}

static uint32_t start_sec_of(const iems_ems_tou_t *tou) {
    return (uint32_t)tou->StHour * 3600u + (uint32_t)tou->StMin * 60u;
}

static uint32_t end_sec_of(const iems_ems_tou_t *tou) {
    return (uint32_t)tou->EnHour * 3600u + (uint32_t)tou->EnMin * 60u;
}

static double clamp_pct(double value) {
    if (value < 0.0) return 0.0;
    if (value > 100.0) return 100.0;
    return value;
}

/* A6: 10k deterministic combinations. OK iff both mappers accept; every OK
 * out field and every failure's untouched out is checked against the spec. */
static void test_a6_property_10k(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    static const int32_t st_hours[] = {0, 5, 8, 12, 18, 23, 24, -1};
    static const int32_t st_mins[] = {0, 30, 59, 60, -1};
    static const int32_t en_hours[] = {0, 8, 12, 18, 22, 24, 25, -1};
    static const int32_t en_mins[] = {0, 15, 59, 60, -1};
    static const int32_t powers[] = {-100, -50, 0, 80, 100, 197};
    static const int32_t soc_lowers[] = {0, 5, 50, 100, 101, -1};
    static const int32_t soc_uppers[] = {-1, 0, 50, 90, 100, 101};
    const iems_strategy_host_config_t zero = {0};

    uint32_t ok_count = 0, absent_count = 0, bad_count = 0, violations = 0;

    for (uint32_t i = 0; i < 10000u; i++) {
        uint64_t r = next_random();
        bool present = (r % 4u) != 0u;

        iems_ems_settings_t ems = {0};
        ems.SocKeepModeEnable = (int32_t)((r >> 8) % 7u) - 3;
        ems.SocKeepActiveSOC = random_field(next_random());
        ems.SocKeepMargin = random_field(next_random());
        ems.SocKeepChargePower = random_field(next_random());
        ems.tou_count = (uint32_t)(next_random() % 7u);
        for (uint32_t t = 0; t < ems.tou_count; t++) {
            uint64_t rt = next_random();
            ems.tou[t] = make_tou(pick(st_hours, sizeof st_hours / sizeof st_hours[0], rt),
                                  pick(st_mins, sizeof st_mins / sizeof st_mins[0], next_random()),
                                  pick(en_hours, sizeof en_hours / sizeof en_hours[0], next_random()),
                                  pick(en_mins, sizeof en_mins / sizeof en_mins[0], next_random()),
                                  pick(powers, sizeof powers / sizeof powers[0], next_random()),
                                  pick(soc_lowers, sizeof soc_lowers / sizeof soc_lowers[0],
                                       next_random()),
                                  pick(soc_uppers, sizeof soc_uppers / sizeof soc_uppers[0],
                                       next_random()));
        }

        bool soc_ok = isfinite(ems.SocKeepActiveSOC) && isfinite(ems.SocKeepMargin) &&
                      ems.SocKeepActiveSOC >= 0.0 && isfinite(ems.SocKeepChargePower);
        bool tou_ok = true;
        size_t expect_count = 0;
        for (uint32_t t = 0; t < ems.tou_count; t++) {
            if (!tou_time_valid(&ems.tou[t])) tou_ok = false;
            if (start_sec_of(&ems.tou[t]) != end_sec_of(&ems.tou[t])) expect_count++;
        }
        iems_host_cfg_status_t expected =
            !present ? IEMS_HOST_CFG_ABSENT
                     : ((soc_ok && tou_ok) ? IEMS_HOST_CFG_OK : IEMS_HOST_CFG_BAD_INPUT);

        iems_td_period_t periods[IEMS_EMS_TOU_MAX];
        memset(periods, PREFILL, sizeof periods);
        size_t count = 99;
        iems_strategy_host_config_t out = prefilled_out();
        iems_strategy_host_config_t before = out;
        iems_host_cfg_status_t status = iems_strategy_host_cfg_from_ems(
            &coord, present ? &ems : NULL, present, periods, IEMS_EMS_TOU_MAX, &count, &out);

        if (status != expected) violations++;
        if (status != IEMS_HOST_CFG_OK) {
            if (memcmp(&before, &out, sizeof out) != 0) violations++;
            if (status == IEMS_HOST_CFG_ABSENT) {
                absent_count++;
            } else {
                bad_count++;
            }
            continue;
        }

        ok_count++;
        if (out.coord != &coord || out.periods != periods) violations++;
        if (out.period_count != count || count != expect_count) violations++;
        double margin = ems.SocKeepMargin > 0.0 ? ems.SocKeepMargin : 5.0;
        if (out.cfg.u.soc_keep.enable != (ems.SocKeepModeEnable == 1)) violations++;
        if (out.cfg.u.soc_keep.active_soc != clamp_pct(ems.SocKeepActiveSOC)) violations++;
        if (out.cfg.u.soc_keep.inactive_soc !=
            clamp_pct(ems.SocKeepActiveSOC + margin)) {
            violations++;
        }
        if (out.cfg.u.soc_keep.charge_kw != ems.SocKeepChargePower) violations++;
        if (out.cfg.u.soc_keep.debounce_ms != 0u) violations++;
        if (out.pf_enabled || out.ev_grid_threshold_kw != 0.0 || out.ev_cp_max_kw != 0.0 ||
            out.beat_ms != 100u) {
            violations++;
        }
        if (memcmp(&out.ev_phase, &zero.ev_phase, sizeof zero.ev_phase) != 0) violations++;
        if (memcmp(&out.cfg.u.tou, &zero.cfg.u.tou, sizeof zero.cfg.u.tou) != 0 ||
            memcmp(&out.cfg.u.demand, &zero.cfg.u.demand, sizeof zero.cfg.u.demand) != 0 ||
            memcmp(&out.cfg.u.pf, &zero.cfg.u.pf, sizeof zero.cfg.u.pf) != 0 ||
            memcmp(&out.cfg.u.ev, &zero.cfg.u.ev, sizeof zero.cfg.u.ev) != 0 ||
            memcmp(&out.cfg.u.pv, &zero.cfg.u.pv, sizeof zero.cfg.u.pv) != 0) {
            violations++;
        }

        size_t written = 0;
        for (uint32_t t = 0; t < ems.tou_count; t++) {
            uint32_t start = start_sec_of(&ems.tou[t]);
            uint32_t end = end_sec_of(&ems.tou[t]);
            if (start == end) continue;
            if (periods[written].start_sec != start || periods[written].end_sec != end ||
                periods[written].target_power_kw != (double)ems.tou[t].Power ||
                periods[written].soc_min_pct != (double)ems.tou[t].SOCLowerLimit ||
                periods[written].soc_max_pct !=
                    (ems.tou[t].SOCUpperLimit == -1 ? 100.0 : (double)ems.tou[t].SOCUpperLimit) ||
                periods[written].price_class != IEMS_TD_PRICE_NONE) {
                violations++;
            }
            written++;
        }
        if (written != expect_count) violations++;
    }

    printf("A6 property: 10000 cases, ok=%u absent=%u bad=%u violations=%u\n", ok_count,
           absent_count, bad_count, violations);
    assert_int_equal(violations, 0);
    assert_true(ok_count > 0);
    assert_true(absent_count > 0);
    assert_true(bad_count > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_golden),
        cmocka_unit_test(test_a2_absent),
        cmocka_unit_test(test_a3_bad_input),
        cmocka_unit_test(test_a4_capacity),
        cmocka_unit_test(test_a5_disabled),
        cmocka_unit_test(test_a6_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
