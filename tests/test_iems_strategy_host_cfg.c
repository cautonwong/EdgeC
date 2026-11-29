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

/* PF fields fall back to the v3 pf_load_config values for a zero PF/EV
 * snapshot (family present, PF/EV fields unset); PF stays disabled. */
static void expect_pf_defaults(const iems_strategy_host_config_t *out) {
    assert_float_equal(out->cfg.u.pf.pf_target, 0.97, EPS);
    assert_float_equal(out->cfg.u.pf.deadband, 0.02, EPS);
    assert_float_equal(out->cfg.u.pf.p_min_kw, 2.5, EPS);
    assert_int_equal(out->cfg.u.pf.cycle_s, 1u);
    assert_int_equal(out->cfg.u.pf.start_delay_s, 0u);
    assert_int_equal(out->cfg.u.pf.hold_s, 3u);
    assert_int_equal(out->cfg.u.pf.reactive_mode, 0);
}

/* Everything the contract fixes outside SOC-keep and the period table for a
 * zero PF/EV snapshot. */
static void expect_zero_host_extras(const iems_strategy_host_config_t *out) {
    const iems_strategy_host_config_t zero = {0};
    assert_memory_equal(&out->cfg.u.tou, &zero.cfg.u.tou, sizeof out->cfg.u.tou);
    assert_memory_equal(&out->cfg.u.demand, &zero.cfg.u.demand, sizeof out->cfg.u.demand);
    assert_memory_equal(&out->cfg.u.ev, &zero.cfg.u.ev, sizeof out->cfg.u.ev);
    assert_memory_equal(&out->cfg.u.pv, &zero.cfg.u.pv, sizeof out->cfg.u.pv);
    assert_memory_equal(&out->ev_phase, &zero.ev_phase, sizeof out->ev_phase);
    expect_pf_defaults(out);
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

static iems_ems_pf_t explicit_pf(void) {
    return (iems_ems_pf_t){.ctrl_enable = 1,
                           .reactive_mode = 2,
                           .target_pf = 0.9,
                           .deadband = 0.05,
                           .low_power_limit = 6.0,
                           .adjust_period = 5,
                           .reactive_delay = 0,
                           .hold_time = 4};
}

static iems_host_cfg_status_t map_present(iems_microgrid_coordinator_t *coord,
                                          const iems_ems_settings_t *ems,
                                          iems_td_period_t *periods,
                                          iems_strategy_host_config_t *out) {
    size_t count = 0;
    return iems_strategy_host_cfg_from_ems(coord, ems, true, periods, IEMS_EMS_TOU_MAX, &count,
                                           out);
}

/* A2: explicit PF values map as-is; v3 enables PF only when ctrl_enable == 1. */
static void test_a2_pf_explicit(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_ems_settings_t ems = golden_ems();
    ems.pf = explicit_pf();

    iems_strategy_host_config_t out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    printf("A2 pf: enabled=%d mode=%d target=%f deadband=%f p_min=%f cycle=%u start=%u hold=%u\n",
           out.pf_enabled ? 1 : 0, (int)out.cfg.u.pf.reactive_mode, out.cfg.u.pf.pf_target,
           out.cfg.u.pf.deadband, out.cfg.u.pf.p_min_kw, (unsigned)out.cfg.u.pf.cycle_s,
           (unsigned)out.cfg.u.pf.start_delay_s, (unsigned)out.cfg.u.pf.hold_s);

    assert_true(out.pf_enabled);
    assert_int_equal(out.cfg.u.pf.reactive_mode, 2);
    assert_float_equal(out.cfg.u.pf.pf_target, 0.9, EPS);
    assert_float_equal(out.cfg.u.pf.deadband, 0.05, EPS);
    assert_float_equal(out.cfg.u.pf.p_min_kw, 6.0, EPS);
    assert_int_equal(out.cfg.u.pf.cycle_s, 5u);
    assert_int_equal(out.cfg.u.pf.start_delay_s, 0u);
    assert_int_equal(out.cfg.u.pf.hold_s, 4u);

    static const int32_t not_one[] = {0, 2, -1};
    for (size_t i = 0; i < sizeof not_one / sizeof not_one[0]; i++) {
        ems.pf.ctrl_enable = not_one[i];
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A2 ctrl_enable=%d -> pf_enabled=%d\n", (int)not_one[i],
               out.pf_enabled ? 1 : 0);
        assert_false(out.pf_enabled);
    }
}

/* A3: v3 strategy_pf_ctrl.c:82-120 fallbacks, including the 1e-6 deadband
 * epsilon and reactive_delay 0 staying legal. */
static void test_a3_pf_fallbacks(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_ems_settings_t ems;
    iems_strategy_host_config_t out;

    const struct {
        double in, want;
    } targets[] = {{0.5, 0.97},   {-0.5, -0.97}, {1.2, 0.97},
                   {-1.2, -0.97}, {0.8, 0.8},    {1.0, 1.0}};
    for (size_t i = 0; i < sizeof targets / sizeof targets[0]; i++) {
        ems = golden_ems();
        ems.pf = explicit_pf();
        ems.pf.target_pf = targets[i].in;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A3 target_pf=%f -> %f\n", targets[i].in, out.cfg.u.pf.pf_target);
        assert_float_equal(out.cfg.u.pf.pf_target, targets[i].want, EPS);
    }

    const struct {
        double in, want;
    } deadbands[] = {{0.01, 0.02},
                     {0.3, 0.02},
                     {0.02 - 1e-6, 0.02 - 1e-6},
                     {0.2 + 1e-6, 0.2 + 1e-6},
                     {0.02 - 2e-6, 0.02},
                     {0.2 + 2e-6, 0.02}};
    for (size_t i = 0; i < sizeof deadbands / sizeof deadbands[0]; i++) {
        ems = golden_ems();
        ems.pf = explicit_pf();
        ems.pf.deadband = deadbands[i].in;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A3 deadband=%f -> %f\n", deadbands[i].in, out.cfg.u.pf.deadband);
        assert_float_equal(out.cfg.u.pf.deadband, deadbands[i].want, EPS);
    }

    const struct {
        double in, want;
    } p_mins[] = {{0.0, 2.5}, {-1.0, 2.5}, {0.001, 0.001}, {5.0, 5.0}};
    for (size_t i = 0; i < sizeof p_mins / sizeof p_mins[0]; i++) {
        ems = golden_ems();
        ems.pf = explicit_pf();
        ems.pf.low_power_limit = p_mins[i].in;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A3 low_power_limit=%f -> %f\n", p_mins[i].in, out.cfg.u.pf.p_min_kw);
        assert_float_equal(out.cfg.u.pf.p_min_kw, p_mins[i].want, EPS);
    }

    const struct {
        int32_t in;
        uint32_t want;
    } cycles[] = {{0, 1u}, {11, 1u}, {1, 1u}, {10, 10u}};
    for (size_t i = 0; i < sizeof cycles / sizeof cycles[0]; i++) {
        ems = golden_ems();
        ems.pf = explicit_pf();
        ems.pf.adjust_period = cycles[i].in;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A3 adjust_period=%d -> %u\n", (int)cycles[i].in,
               (unsigned)out.cfg.u.pf.cycle_s);
        assert_int_equal(out.cfg.u.pf.cycle_s, cycles[i].want);
    }

    const struct {
        int32_t in;
        uint32_t want;
    } delays[] = {{-1, 2u}, {61, 2u}, {0, 0u}, {60, 60u}};
    for (size_t i = 0; i < sizeof delays / sizeof delays[0]; i++) {
        ems = golden_ems();
        ems.pf = explicit_pf();
        ems.pf.reactive_delay = delays[i].in;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A3 reactive_delay=%d -> %u\n", (int)delays[i].in,
               (unsigned)out.cfg.u.pf.start_delay_s);
        assert_int_equal(out.cfg.u.pf.start_delay_s, delays[i].want);
    }

    const struct {
        int32_t in;
        uint32_t want;
    } holds[] = {{0, 3u}, {31, 3u}, {1, 1u}, {30, 30u}};
    for (size_t i = 0; i < sizeof holds / sizeof holds[0]; i++) {
        ems = golden_ems();
        ems.pf = explicit_pf();
        ems.pf.hold_time = holds[i].in;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A3 hold_time=%d -> %u\n", (int)holds[i].in, (unsigned)out.cfg.u.pf.hold_s);
        assert_int_equal(out.cfg.u.pf.hold_s, holds[i].want);
    }

    const struct {
        int32_t in;
        int8_t want;
    } modes[] = {{0, 0}, {1, 1}, {2, 2}, {3, 0}, {-1, 0}};
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        ems = golden_ems();
        ems.pf = explicit_pf();
        ems.pf.reactive_mode = modes[i].in;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A3 reactive_mode=%d -> %d\n", (int)modes[i].in,
               (int)out.cfg.u.pf.reactive_mode);
        assert_int_equal(out.cfg.u.pf.reactive_mode, modes[i].want);
    }
}

/* c19 A5: the "ev_phase stays zero" contract becomes "zero while EV is off,
 * complete phase while EV is enabled". Enabled values come from ticket rule 2;
 * the delays are the module constants, and ratio is passed through unclamped. */
static void expect_enabled_ev_phase(const iems_ems_ev_t *ev,
                                    const iems_ev_phase_cfg_t *phase) {
    const iems_ev_trigger_cfg_t *trigger = &phase->trigger_cfg;
    const iems_ev_active_cfg_t *active = &phase->active_cfg;
    assert_float_equal(trigger->min_limit_kw, (double)ev->PileMinPower, EPS);
    assert_float_equal(trigger->max_limit_kw, (double)ev->PileMaxPower, EPS);
    assert_float_equal(trigger->ratio, ev->PileCtrlRatio, EPS);
    assert_int_equal(trigger->trigger_delay_ms, IEMS_EV_TRIGGER_DEFAULT_DELAY_MS);
    assert_float_equal(active->min_limit_kw, (double)ev->PileMinPower, EPS);
    assert_float_equal(active->max_limit_kw, (double)ev->PileMaxPower, EPS);
    assert_float_equal(active->add_threshold_kw, (double)ev->PileAddThreshold, EPS);
    assert_float_equal(active->reduce_threshold_kw, (double)ev->PileReduceThreshold, EPS);
    assert_float_equal(active->ratio, ev->PileCtrlRatio, EPS);
    assert_float_equal(active->expansion_start_kw, (double)ev->ExpansionStart, EPS);
    assert_int_equal(active->up_delay_ms, IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS);
    assert_int_equal(active->down_delay_ms, IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS);
    assert_int_equal(active->stable_delay_ms, IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS);
    assert_int_equal(active->exit_delay_ms, IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS);
    assert_int_equal(phase->overload_enter_delay_ms, IEMS_EV_OVERLOAD_ENTER_MS);
    assert_int_equal(phase->overload_recover_delay_ms, IEMS_EV_OVERLOAD_RECOVER_MS);
}

static void expect_ev_phase(const iems_ems_ev_t *ev, const iems_ev_phase_cfg_t *phase) {
    if (ev->PCUEnCtrl == 1) {
        expect_enabled_ev_phase(ev, phase);
        return;
    }
    const iems_ev_phase_cfg_t zero = {0};
    assert_memory_equal(phase, &zero, sizeof zero);
}

/* A4: EV keys map to the adapter cfg; Pile* build the complete phase while EV
 * is enabled and leave it zero while EV is off. */
static void test_a4_ev_mapping(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_ems_settings_t ems = golden_ems();
    ems.ev = (iems_ems_ev_t){.PCUEnCtrl = 1,
                             .MaxLoadLimit = 10,
                             .ExpansionStart = 5,
                             .PCUPowerLimit = 20.0,
                             .PileMinPower = 2,
                             .PileMaxPower = 10,
                             .PileAddThreshold = 3,
                             .PileReduceThreshold = 7,
                             .PileCtrlRatio = 1.0};

    iems_strategy_host_config_t out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    printf("A4 ev: enable=%d max_load=%f overload_start=%f cp_max=%f threshold=%f\n",
           out.cfg.u.ev.enable ? 1 : 0, out.cfg.u.ev.max_load_kw,
           out.cfg.u.ev.overload_start_kw, out.ev_cp_max_kw, out.ev_grid_threshold_kw);
    assert_true(out.cfg.u.ev.enable);
    assert_float_equal(out.cfg.u.ev.max_load_kw, 10.0, EPS);
    assert_float_equal(out.cfg.u.ev.overload_start_kw, 5.0, EPS);
    assert_float_equal(out.ev_cp_max_kw, 20.0, EPS);
    assert_float_equal(out.ev_grid_threshold_kw, 10.0, EPS);
    expect_enabled_ev_phase(&ems.ev, &out.ev_phase);

    ems.ev.MaxLoadLimit = 0;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    printf("A4 MaxLoadLimit=0 -> max_load=%f threshold=%f\n", out.cfg.u.ev.max_load_kw,
           out.ev_grid_threshold_kw);
    assert_float_equal(out.cfg.u.ev.max_load_kw, 0.0, EPS);
    assert_float_equal(out.ev_grid_threshold_kw, 0.0, EPS);

    static const int32_t not_one[] = {0, 2, -1};
    for (size_t i = 0; i < sizeof not_one / sizeof not_one[0]; i++) {
        ems.ev.PCUEnCtrl = not_one[i];
        ems.ev.MaxLoadLimit = 10;
        out = prefilled_out();
        assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
        printf("A4 PCUEnCtrl=%d -> ev_enable=%d phase_zero=%d\n", (int)not_one[i],
               out.cfg.u.ev.enable ? 1 : 0,
               memcmp(&out.ev_phase, &(const iems_ev_phase_cfg_t){0}, sizeof out.ev_phase) == 0);
        assert_false(out.cfg.u.ev.enable);
        assert_float_equal(out.cfg.u.ev.max_load_kw, 10.0, EPS);
        assert_float_equal(out.ev_grid_threshold_kw, 10.0, EPS);
        expect_ev_phase(&ems.ev, &out.ev_phase);
    }
}

/* A5/A6: host create accepts a mapped PF+EV config; a zero PCU limit or a
 * constructed NaN PF target is rejected by the host's own validate. */
static void test_a5_ev_host_create_guard(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_ems_settings_t ems = golden_ems();
    ems.pf = explicit_pf();
    ems.ev = (iems_ems_ev_t){.PCUEnCtrl = 1,
                             .MaxLoadLimit = 10,
                             .ExpansionStart = 5,
                             .PCUPowerLimit = 20.0,
                             .PileMinPower = 2,
                             .PileMaxPower = 10,
                             .PileAddThreshold = 3,
                             .PileReduceThreshold = 7,
                             .PileCtrlRatio = 1.0};

    iems_strategy_host_config_t out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);

    iems_strategy_host_storage_t storage;
    memset(&storage, 0, sizeof storage);
    const char *error = NULL;
    iems_strategy_host_t *host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A5 create: host=%s error=%s\n", host ? "set" : "NULL", error ? error : "none");
    assert_non_null(host);
    assert_null(error);
    iems_strategy_host_destroy(host);

    ems.ev.PCUPowerLimit = 0.0;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    assert_float_equal(out.ev_cp_max_kw, 0.0, EPS);
    memset(&storage, 0, sizeof storage);
    error = NULL;
    host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A5 ev_cp_max=0 -> host=%s error=%s\n", host ? "set" : "NULL",
           error ? error : "none");
    assert_null(host);
    assert_string_equal(error, "ev_cp_max");

    ems.ev.PCUPowerLimit = 20.0;
    ems.ev.PCUEnCtrl = 0;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    out.pf_enabled = true;
    out.cfg.u.pf.pf_target = NAN;
    memset(&storage, 0, sizeof storage);
    error = NULL;
    host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A5 pf_target=NaN -> host=%s error=%s\n", host ? "set" : "NULL",
           error ? error : "none");
    assert_null(host);
    assert_string_equal(error, "pf_target");
}

/* c19 A2: PCUEnCtrl=1 plus the five Pile* keys build the complete ev_phase.
 * Expected values come from ticket rule 2 and the v3 delay constants
 * (iems_ev_trigger.h:50; iems_ev_active.h:70-73; v3
 * strategy_chargingpile.c:736,760,774,791,583-606). Ratio 1.0 is v3's clamp
 * of the never-loaded PileCtrlRatio (v3:643-648). */
static void test_a10_ev_phase_golden(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_ems_settings_t ems = golden_ems();
    ems.ev = (iems_ems_ev_t){.PCUEnCtrl = 1,
                             .MaxLoadLimit = 10,
                             .ExpansionStart = 5,
                             .PCUPowerLimit = 20.0,
                             .PileMinPower = 2,
                             .PileMaxPower = 10,
                             .PileAddThreshold = 3,
                             .PileReduceThreshold = 7,
                             .PileCtrlRatio = 1.0};

    iems_strategy_host_config_t out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    const iems_ev_trigger_cfg_t *trigger = &out.ev_phase.trigger_cfg;
    const iems_ev_active_cfg_t *active = &out.ev_phase.active_cfg;
    printf("A2 phase: trigger={%.3f,%.3f,%.3f,%llu} "
           "active={%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%llu,%llu,%llu,%llu} "
           "overload={%llu,%llu}\n",
           trigger->min_limit_kw, trigger->max_limit_kw, trigger->ratio,
           (unsigned long long)trigger->trigger_delay_ms, active->min_limit_kw,
           active->max_limit_kw, active->add_threshold_kw, active->reduce_threshold_kw,
           active->ratio, active->expansion_start_kw,
           (unsigned long long)active->up_delay_ms,
           (unsigned long long)active->down_delay_ms,
           (unsigned long long)active->stable_delay_ms,
           (unsigned long long)active->exit_delay_ms,
           (unsigned long long)out.ev_phase.overload_enter_delay_ms,
           (unsigned long long)out.ev_phase.overload_recover_delay_ms);

    assert_float_equal(trigger->min_limit_kw, 2.0, EPS);
    assert_float_equal(trigger->max_limit_kw, 10.0, EPS);
    assert_float_equal(trigger->ratio, 1.0, EPS);
    assert_int_equal(trigger->trigger_delay_ms, 2000u);
    assert_float_equal(active->min_limit_kw, 2.0, EPS);
    assert_float_equal(active->max_limit_kw, 10.0, EPS);
    assert_float_equal(active->add_threshold_kw, 3.0, EPS);
    assert_float_equal(active->reduce_threshold_kw, 7.0, EPS);
    assert_float_equal(active->ratio, 1.0, EPS);
    assert_float_equal(active->expansion_start_kw, 5.0, EPS);
    assert_int_equal(active->up_delay_ms, 8000u);
    assert_int_equal(active->down_delay_ms, 60000u);
    assert_int_equal(active->stable_delay_ms, 10000u);
    assert_int_equal(active->exit_delay_ms, 10000u);
    assert_int_equal(out.ev_phase.overload_enter_delay_ms, 3000u);
    assert_int_equal(out.ev_phase.overload_recover_delay_ms, 5000u);

    /* Mutation d: a non-1 ratio must survive the mapper unclamped. */
    ems.ev.PileCtrlRatio = 0.5;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    printf("A2 ratio pass-through: trigger=%f active=%f\n", out.ev_phase.trigger_cfg.ratio,
           out.ev_phase.active_cfg.ratio);
    assert_float_equal(out.ev_phase.trigger_cfg.ratio, 0.5, EPS);
    assert_float_equal(out.ev_phase.active_cfg.ratio, 0.5, EPS);

    /* EV off leaves the phase zero; the host skips its validation. */
    ems.ev.PCUEnCtrl = 0;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    expect_ev_phase(&ems.ev, &out.ev_phase);
}

/* c19 A3: one mapped host, ticks across a full vehicle session. Hand
 * calculation from v3:663-794 with threshold 10, ratio 1, min 2, max 10,
 * add 3, reduce 7, cp max 20:
 *   t=1000 p_ev=0 -> IDLE, limit min 2
 *   t=1500 p_ev=3 -> trigger latches, WAITING limit 0
 *   t=3500        -> 2000 ms reached, floor((10-5)*1)=5, ACTIVE limit 5
 *   t=3600 p_ev=3 -> p_diff 17 > 7, DOWN latches, limit still 5
 *   t=63600       -> 60000 ms reached, mid=(3+7)/2=5, max(3+5,2)=8
 *   t=63700 p_ev=0 -> exit latches, limit still 8
 *   t=73700       -> 10000 ms reached, EXIT limit min 2
 * A second session pins the UP delay (v3:736): trigger again, then
 * p_ev=18 gives p_diff=2 < add 3:
 *   t=74000 p_ev=3 -> trigger latches, limit 0
 *   t=76000        -> 2000 ms reached, ACTIVE limit 5
 *   t=77000 p_ev=18 -> UP latches, limit still 5
 *   t=85000         -> 8000 ms reached, adjust=floor((10-5)*1)=5, target=18+5=23
 */
static void test_a11_ev_phase_host_ticks(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_ems_settings_t ems = golden_ems();
    ems.ev = (iems_ems_ev_t){.PCUEnCtrl = 1,
                             .MaxLoadLimit = 10,
                             .ExpansionStart = 5,
                             .PCUPowerLimit = 20.0,
                             .PileMinPower = 2,
                             .PileMaxPower = 10,
                             .PileAddThreshold = 3,
                             .PileReduceThreshold = 7,
                             .PileCtrlRatio = 1.0};
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_strategy_host_config_t out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);

    iems_strategy_host_storage_t storage;
    memset(&storage, 0, sizeof storage);
    const char *error = NULL;
    iems_strategy_host_t *host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A3 create: host=%s error=%s\n", host ? "set" : "NULL", error ? error : "none");
    assert_non_null(host);
    assert_null(error);

    static const struct {
        uint64_t now_ms;
        double p_ev_kw;
        double want_limit_kw;
    } steps[] = {
        {1000u, 0.0, 2.0},  {1500u, 3.0, 0.0},  {3500u, 3.0, 5.0},  {3600u, 3.0, 5.0},
        {63600u, 3.0, 8.0}, {63700u, 0.0, 8.0}, {73700u, 0.0, 2.0}, {74000u, 3.0, 0.0},
        {76000u, 3.0, 5.0}, {77000u, 18.0, 5.0}, {85000u, 18.0, 23.0},
    };
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        iems_strategy_host_tick_t tick = {0};
        tick.now_ms = steps[i].now_ms;
        tick.minute_of_day = 0;
        tick.p_grid_kw = 5.0;
        tick.p_ev_kw = steps[i].p_ev_kw;
        tick.soc_pct = 50.0;
        iems_strategy_host_output_t host_out;
        memset(&host_out, 0xA5, sizeof host_out);
        assert_int_equal(iems_strategy_host_step(host, &tick, &host_out), 0);
        printf("A3 t=%llu p_ev=%.0f grid=5 target=%.1f has=%d\n",
               (unsigned long long)steps[i].now_ms, steps[i].p_ev_kw, host_out.ev_limit_kw,
               host_out.has_ev_limit ? 1 : 0);
        assert_true(host_out.has_ev_limit);
        assert_float_equal(host_out.ev_limit_kw, steps[i].want_limit_kw, EPS);
    }
    iems_strategy_host_destroy(host);
}

/* c19 A4: an enabled EV with a zero or inverted phase ceiling is rejected at
 * host creation; a zero phase is legal only while EV is off. */
static void test_a5b_ev_phase_fail_closed(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    iems_ems_settings_t ems = golden_ems();
    ems.ev = (iems_ems_ev_t){.PCUEnCtrl = 1,
                             .MaxLoadLimit = 10,
                             .ExpansionStart = 5,
                             .PCUPowerLimit = 20.0,
                             .PileMinPower = 0,
                             .PileMaxPower = 0,
                             .PileAddThreshold = 3,
                             .PileReduceThreshold = 7,
                             .PileCtrlRatio = 1.0};
    iems_strategy_host_storage_t storage;
    const char *error = NULL;

    iems_strategy_host_config_t out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    memset(&storage, 0, sizeof storage);
    error = NULL;
    iems_strategy_host_t *host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A4 max=0 min=0 -> host=%s error=%s\n", host ? "set" : "NULL",
           error ? error : "none");
    assert_null(host);
    assert_string_equal(error, "ev_phase");

    ems.ev.PileMinPower = 5;
    ems.ev.PileMaxPower = 2;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    memset(&storage, 0, sizeof storage);
    error = NULL;
    host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A4 max=2 min=5 -> host=%s error=%s\n", host ? "set" : "NULL",
           error ? error : "none");
    assert_null(host);
    assert_string_equal(error, "ev_phase");

    /* EV off: the mapper leaves the phase zero and create succeeds. */
    ems.ev.PCUEnCtrl = 0;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    expect_ev_phase(&ems.ev, &out.ev_phase);
    memset(&storage, 0, sizeof storage);
    error = NULL;
    host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A4 ev off + zero phase -> host=%s error=%s\n", host ? "set" : "NULL",
           error ? error : "none");
    assert_non_null(host);
    assert_null(error);
    iems_strategy_host_destroy(host);

    /* A valid phase still lets the existing ev_cp_max guard speak first. */
    ems.ev.PCUEnCtrl = 1;
    ems.ev.PileMinPower = 2;
    ems.ev.PileMaxPower = 10;
    ems.ev.PCUPowerLimit = 0.0;
    out = prefilled_out();
    assert_int_equal(map_present(&coord, &ems, periods, &out), IEMS_HOST_CFG_OK);
    memset(&storage, 0, sizeof storage);
    error = NULL;
    host = iems_strategy_host_create_in(&storage, &out, &error);
    printf("A4 ev_cp_max=0 -> host=%s error=%s\n", host ? "set" : "NULL",
           error ? error : "none");
    assert_null(host);
    assert_string_equal(error, "ev_cp_max");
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
        if (out.cfg.u.pf.reactive_mode != 0 || out.cfg.u.pf.pf_target != 0.97 ||
            out.cfg.u.pf.deadband != 0.02 || out.cfg.u.pf.p_min_kw != 2.5 ||
            out.cfg.u.pf.cycle_s != 1u || out.cfg.u.pf.start_delay_s != 0u ||
            out.cfg.u.pf.hold_s != 3u) {
            violations++;
        }
        if (memcmp(&out.ev_phase, &zero.ev_phase, sizeof zero.ev_phase) != 0) violations++;
        if (memcmp(&out.cfg.u.tou, &zero.cfg.u.tou, sizeof zero.cfg.u.tou) != 0 ||
            memcmp(&out.cfg.u.demand, &zero.cfg.u.demand, sizeof zero.cfg.u.demand) != 0 ||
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

static double pick_double(const double *table, size_t n, uint64_t r) {
    return table[r % n];
}

static bool same_double(double a, double b) {
    if (isnan(a) || isnan(b)) return isnan(a) && isnan(b);
    return a == b;
}

/* Independent restatement of the mapper fallbacks from the ticket rules. */
static double ref_pf_target(double v) {
    return (fabs(v) < 0.8 || fabs(v) > 1.0) ? (v < 0.0 ? -0.97 : 0.97) : v;
}

static double ref_pf_deadband(double v) {
    return (v < 0.02 - 1e-6 || v > 0.2 + 1e-6) ? 0.02 : v;
}

static double ref_p_min(double v) {
    return v > 0.0 ? v : 2.5;
}

static int8_t ref_reactive_mode(int32_t v) {
    return (v >= 0 && v <= 2) ? (int8_t)v : 0;
}

static uint32_t ref_window(int32_t v, int32_t lo, int32_t hi, uint32_t fallback) {
    return (v < lo || v > hi) ? fallback : (uint32_t)v;
}

/* A9: 10k randomized PF/EV snapshots. Every OK output must match the reference
 * field by field; every absent call leaves out byte-identical. */
static void test_a9_pf_ev_property_10k(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    init_coord(&coord);
    static const int32_t en_ctrl[] = {-2, -1, 0, 1, 2, 7};
    static const int32_t modes[] = {-3, -1, 0, 1, 2, 3, 5};
    static const double targets[] = {0.0,   0.5,  -0.5, 0.8, -0.8, 0.97,
                                     1.0,   -1.0, 1.2,  -1.2, NAN, INFINITY};
    static const double deadbands[] = {0.0, 0.01, 0.02 - 1e-6, 0.02, 0.05,
                                       0.2, 0.2 + 1e-6, 0.3, NAN, INFINITY};
    static const double p_mins[] = {-1.0, 0.0, 0.001, 2.5, 5.0, 100.0, NAN};
    static const int32_t cycle_pool[] = {-1, 0, 1, 2, 5, 10, 11, 100};
    static const int32_t delay_pool[] = {-1, 0, 1, 2, 60, 61, 1000};
    static const int32_t hold_pool[] = {-1, 0, 1, 3, 30, 31};
    static const int32_t max_load_pool[] = {-5, 0, 1, 10, 5000};
    static const int32_t expansion_pool[] = {-5, 0, 5, 5000};
    static const double cp_pool[] = {-1.0, 0.0, 0.5, 20.0, NAN, INFINITY};
    static const int32_t pile_min_pool[] = {-5, 0, 2, 10};
    static const int32_t pile_max_pool[] = {-5, 0, 5, 10, 50};
    static const int32_t pile_add_pool[] = {-1, 0, 3, 100};
    static const int32_t pile_reduce_pool[] = {-1, 0, 7, 100};
    static const double pile_ratio_pool[] = {0.0, 0.5, 1.0, 1.5};
    const iems_strategy_host_config_t zero = {0};
    uint32_t ok = 0, absent = 0, violations = 0;

    for (uint32_t i = 0; i < 10000u; i++) {
        bool present = (next_random() % 5u) != 0u;
        iems_ems_settings_t ems = golden_ems();
        ems.pf.ctrl_enable = pick(en_ctrl, sizeof en_ctrl / sizeof en_ctrl[0], next_random());
        ems.pf.reactive_mode = pick(modes, sizeof modes / sizeof modes[0], next_random());
        ems.pf.target_pf =
            pick_double(targets, sizeof targets / sizeof targets[0], next_random());
        ems.pf.deadband =
            pick_double(deadbands, sizeof deadbands / sizeof deadbands[0], next_random());
        ems.pf.low_power_limit =
            pick_double(p_mins, sizeof p_mins / sizeof p_mins[0], next_random());
        ems.pf.adjust_period =
            pick(cycle_pool, sizeof cycle_pool / sizeof cycle_pool[0], next_random());
        ems.pf.reactive_delay =
            pick(delay_pool, sizeof delay_pool / sizeof delay_pool[0], next_random());
        ems.pf.hold_time = pick(hold_pool, sizeof hold_pool / sizeof hold_pool[0], next_random());
        ems.ev.PCUEnCtrl = pick(en_ctrl, sizeof en_ctrl / sizeof en_ctrl[0], next_random());
        ems.ev.MaxLoadLimit =
            pick(max_load_pool, sizeof max_load_pool / sizeof max_load_pool[0], next_random());
        ems.ev.ExpansionStart =
            pick(expansion_pool, sizeof expansion_pool / sizeof expansion_pool[0], next_random());
        ems.ev.PCUPowerLimit =
            pick_double(cp_pool, sizeof cp_pool / sizeof cp_pool[0], next_random());
        ems.ev.PileMinPower =
            pick(pile_min_pool, sizeof pile_min_pool / sizeof pile_min_pool[0], next_random());
        ems.ev.PileMaxPower =
            pick(pile_max_pool, sizeof pile_max_pool / sizeof pile_max_pool[0], next_random());
        ems.ev.PileAddThreshold =
            pick(pile_add_pool, sizeof pile_add_pool / sizeof pile_add_pool[0], next_random());
        ems.ev.PileReduceThreshold =
            pick(pile_reduce_pool, sizeof pile_reduce_pool / sizeof pile_reduce_pool[0],
                 next_random());
        ems.ev.PileCtrlRatio =
            pick_double(pile_ratio_pool, sizeof pile_ratio_pool / sizeof pile_ratio_pool[0],
                        next_random());

        iems_td_period_t periods[IEMS_EMS_TOU_MAX];
        memset(periods, PREFILL, sizeof periods);
        size_t count = 99;
        iems_strategy_host_config_t out = prefilled_out();
        iems_strategy_host_config_t before = out;
        iems_host_cfg_status_t status = iems_strategy_host_cfg_from_ems(
            &coord, present ? &ems : NULL, present, periods, IEMS_EMS_TOU_MAX, &count, &out);
        iems_host_cfg_status_t expected_status =
            present ? IEMS_HOST_CFG_OK : IEMS_HOST_CFG_ABSENT;
        if (status != expected_status) {
            violations++;
            printf("A9 status case %u: got %d want %d\n", (unsigned)i, (int)status,
                   (int)expected_status);
            continue;
        }
        if (!present) {
            if (memcmp(&before, &out, sizeof out) != 0) violations++;
            absent++;
            continue;
        }

        ok++;
        if (out.coord != &coord || out.periods != periods || out.period_count != count ||
            count != 2u) {
            violations++;
        }
        if (out.pf_enabled != (ems.pf.ctrl_enable == 1)) violations++;
        if (out.cfg.u.pf.reactive_mode != ref_reactive_mode(ems.pf.reactive_mode)) violations++;
        if (!same_double(out.cfg.u.pf.pf_target, ref_pf_target(ems.pf.target_pf))) violations++;
        if (!same_double(out.cfg.u.pf.deadband, ref_pf_deadband(ems.pf.deadband))) violations++;
        if (!same_double(out.cfg.u.pf.p_min_kw, ref_p_min(ems.pf.low_power_limit))) {
            violations++;
        }
        if (out.cfg.u.pf.cycle_s != ref_window(ems.pf.adjust_period, 1, 10, 1u)) violations++;
        if (out.cfg.u.pf.start_delay_s != ref_window(ems.pf.reactive_delay, 0, 60, 2u)) {
            violations++;
        }
        if (out.cfg.u.pf.hold_s != ref_window(ems.pf.hold_time, 1, 30, 3u)) violations++;
        if (out.cfg.u.ev.enable != (ems.ev.PCUEnCtrl == 1)) violations++;
        if (out.cfg.u.ev.max_load_kw != (double)ems.ev.MaxLoadLimit) violations++;
        if (out.cfg.u.ev.overload_start_kw != (double)ems.ev.ExpansionStart) violations++;
        if (!same_double(out.ev_cp_max_kw, ems.ev.PCUPowerLimit)) violations++;
        if (!same_double(out.ev_grid_threshold_kw,
                         ems.ev.MaxLoadLimit > 0 ? (double)ems.ev.MaxLoadLimit : 0.0)) {
            violations++;
        }
        if (ems.ev.PCUEnCtrl == 1) {
            const iems_ev_phase_cfg_t *phase = &out.ev_phase;
            if (phase->trigger_cfg.min_limit_kw != (double)ems.ev.PileMinPower ||
                phase->trigger_cfg.max_limit_kw != (double)ems.ev.PileMaxPower ||
                phase->trigger_cfg.ratio != ems.ev.PileCtrlRatio ||
                phase->trigger_cfg.trigger_delay_ms != IEMS_EV_TRIGGER_DEFAULT_DELAY_MS ||
                phase->active_cfg.min_limit_kw != (double)ems.ev.PileMinPower ||
                phase->active_cfg.max_limit_kw != (double)ems.ev.PileMaxPower ||
                phase->active_cfg.add_threshold_kw != (double)ems.ev.PileAddThreshold ||
                phase->active_cfg.reduce_threshold_kw != (double)ems.ev.PileReduceThreshold ||
                phase->active_cfg.ratio != ems.ev.PileCtrlRatio ||
                phase->active_cfg.expansion_start_kw != (double)ems.ev.ExpansionStart ||
                phase->active_cfg.up_delay_ms != IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS ||
                phase->active_cfg.down_delay_ms != IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS ||
                phase->active_cfg.stable_delay_ms != IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS ||
                phase->active_cfg.exit_delay_ms != IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS ||
                phase->overload_enter_delay_ms != IEMS_EV_OVERLOAD_ENTER_MS ||
                phase->overload_recover_delay_ms != IEMS_EV_OVERLOAD_RECOVER_MS) {
                violations++;
            }
        } else if (memcmp(&out.ev_phase, &zero.ev_phase, sizeof zero.ev_phase) != 0) {
            violations++;
        }
        if (memcmp(&out.cfg.u.tou, &zero.cfg.u.tou, sizeof zero.cfg.u.tou) != 0 ||
            memcmp(&out.cfg.u.demand, &zero.cfg.u.demand, sizeof zero.cfg.u.demand) != 0 ||
            memcmp(&out.cfg.u.pv, &zero.cfg.u.pv, sizeof zero.cfg.u.pv) != 0) {
            violations++;
        }
    }

    printf("A9 PF/EV property: 10000 cases, ok=%u absent=%u violations=%u\n", ok, absent,
           violations);
    assert_int_equal(violations, 0);
    assert_true(ok > 0);
    assert_true(absent > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_golden),
        cmocka_unit_test(test_a2_absent),
        cmocka_unit_test(test_a3_bad_input),
        cmocka_unit_test(test_a4_capacity),
        cmocka_unit_test(test_a5_disabled),
        cmocka_unit_test(test_a6_property_10k),
        cmocka_unit_test(test_a2_pf_explicit),
        cmocka_unit_test(test_a3_pf_fallbacks),
        cmocka_unit_test(test_a4_ev_mapping),
        cmocka_unit_test(test_a5_ev_host_create_guard),
        cmocka_unit_test(test_a10_ev_phase_golden),
        cmocka_unit_test(test_a11_ev_phase_host_ticks),
        cmocka_unit_test(test_a5b_ev_phase_fail_closed),
        cmocka_unit_test(test_a9_pf_ev_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
