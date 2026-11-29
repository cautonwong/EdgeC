/**
 * @file test_iems_coordinator_settings.c
 * @brief P5-03b/c3 behavior tests: EMS tou[] -> period conversion and the
 * coordinator's settable SOC bounds.
 *
 * Expected values come from the P5-03b-c3 five-column spec (A1-A4, A6) and v3
 * get_current_plan (jsonct.c:572-628), not from a run of the implementation.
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

#include "iems_coordinator_settings.h"
#include "iems_microgrid_coordinator.h"

#define EPS 1e-9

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

static double periods_target(iems_microgrid_coordinator_t *coord, double soc, uint8_t hour,
                             uint8_t minute, const iems_td_period_t *periods, size_t count) {
    int rc = iems_coordinator_evaluate_cycle_periods(coord, 100.0, 0.0, 10.0, 0.0, soc, hour,
                                                     minute, periods, count);
    assert_int_equal(rc, 0);
    return coord->target_pcs_power_kw;
}

/* A1: two tou rows map field by field; SOCUpperLimit -1 becomes 100. */
static void test_plan_from_ems_a1(void **state) {
    (void)state;

    iems_ems_settings_t ems = {0};
    ems.tou_count = 2;
    ems.tou[0] = make_tou(0, 0, 8, 0, -100, 5, 90);
    ems.tou[1] = make_tou(8, 0, 11, 30, 100, 10, -1);

    iems_td_period_t periods[IEMS_EMS_TOU_MAX] = {0};
    size_t count = 99;
    char err[128] = "stale";
    int rc = iems_coordinator_plan_from_ems(&ems, periods, IEMS_EMS_TOU_MAX, &count, err,
                                            sizeof(err));
    printf("A1 rc=%d count=%zu err='%s' p0={%u,%u,%.1f,%.1f,%.1f,%d} p1={%u,%u,%.1f,%.1f,%.1f,%d}\n",
           rc, count, err, periods[0].start_sec, periods[0].end_sec, periods[0].target_power_kw,
           periods[0].soc_min_pct, periods[0].soc_max_pct, (int)periods[0].price_class,
           periods[1].start_sec, periods[1].end_sec, periods[1].target_power_kw,
           periods[1].soc_min_pct, periods[1].soc_max_pct, (int)periods[1].price_class);

    assert_int_equal(rc, 0);
    assert_int_equal(count, 2);
    assert_int_equal(err[0], '\0');

    /* 00:00-08:00 = 0..28800; 08:00-11:30 = 28800..41400. */
    assert_int_equal(periods[0].start_sec, 0u);
    assert_int_equal(periods[0].end_sec, 28800u);
    assert_float_equal(periods[0].target_power_kw, -100.0, EPS);
    assert_float_equal(periods[0].soc_min_pct, 5.0, EPS);
    assert_float_equal(periods[0].soc_max_pct, 90.0, EPS);
    assert_int_equal(periods[0].price_class, IEMS_TD_PRICE_NONE);

    assert_int_equal(periods[1].start_sec, 28800u);
    assert_int_equal(periods[1].end_sec, 41400u);
    assert_float_equal(periods[1].target_power_kw, 100.0, EPS);
    assert_float_equal(periods[1].soc_min_pct, 10.0, EPS);
    assert_float_equal(periods[1].soc_max_pct, 100.0, EPS);
    assert_int_equal(periods[1].price_class, IEMS_TD_PRICE_NONE);
}

/* A2: zero-length slots are skipped; EnHour 24 / EnMin 0 is a legal 24:00 end. */
static void test_plan_from_ems_a2_zero_length_and_end_of_day(void **state) {
    (void)state;

    iems_ems_settings_t ems = {0};
    ems.tou_count = 3;
    ems.tou[0] = make_tou(0, 0, 0, 0, 50, 0, 100);
    ems.tou[1] = make_tou(8, 0, 8, 0, 50, 0, 100);
    ems.tou[2] = make_tou(8, 0, 24, 0, -100, 0, 100);

    iems_td_period_t periods[IEMS_EMS_TOU_MAX] = {0};
    size_t count = 99;
    char err[128] = {0};
    int rc = iems_coordinator_plan_from_ems(&ems, periods, IEMS_EMS_TOU_MAX, &count, err,
                                            sizeof(err));
    printf("A2 zero-length+24:00 rc=%d count=%zu err='%s' p0={%u,%u,%.1f}\n", rc, count, err,
           periods[0].start_sec, periods[0].end_sec, periods[0].target_power_kw);

    assert_int_equal(rc, 0);
    assert_int_equal(count, 1);
    assert_int_equal(periods[0].start_sec, 28800u);
    assert_int_equal(periods[0].end_sec, 86400u);
    assert_float_equal(periods[0].target_power_kw, -100.0, EPS);
}

/* A2: out-of-range fields fail closed and name the slot; nothing is written. */
static void test_plan_from_ems_a2_invalid_times(void **state) {
    (void)state;

    const struct {
        iems_ems_tou_t tou;
    } cases[] = {
        {make_tou(24, 0, 8, 0, 50, 0, 100)},
        {make_tou(0, 0, 24, 30, 50, 0, 100)},
        {make_tou(0, 60, 8, 0, 50, 0, 100)},
        {make_tou(0, 0, 8, 60, 50, 0, 100)},
        {make_tou(0, 0, 25, 0, 50, 0, 100)},
        {make_tou(-1, 0, 8, 0, 50, 0, 100)},
        {make_tou(0, 0, -1, 0, 50, 0, 100)},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_ems_settings_t ems = {0};
        ems.tou_count = 1;
        ems.tou[0] = cases[i].tou;
        iems_td_period_t periods[IEMS_EMS_TOU_MAX] = {0};
        size_t count = 99;
        char err[128] = {0};
        int rc = iems_coordinator_plan_from_ems(&ems, periods, IEMS_EMS_TOU_MAX, &count, err,
                                                sizeof(err));
        printf("A2 invalid[%zu] St=%d:%d En=%d:%d rc=%d count=%zu err='%s'\n", i,
               (int)cases[i].tou.StHour, (int)cases[i].tou.StMin, (int)cases[i].tou.EnHour,
               (int)cases[i].tou.EnMin, rc, count, err);
        assert_int_equal(rc, -1);
        assert_int_equal(count, 0);
        assert_non_null(strstr(err, "tou[0]"));
    }

    /* A bad later slot rejects the whole table: the valid prefix is not written. */
    iems_ems_settings_t ems = {0};
    ems.tou_count = 2;
    ems.tou[0] = make_tou(0, 0, 8, 0, -100, 5, 90);
    ems.tou[1] = make_tou(24, 0, 8, 0, 50, 0, 100);
    iems_td_period_t periods[IEMS_EMS_TOU_MAX];
    for (size_t i = 0; i < IEMS_EMS_TOU_MAX; i++) {
        periods[i] = (iems_td_period_t){.start_sec = 111u, .end_sec = 222u, .target_power_kw = 333.0};
    }
    size_t count = 99;
    char err[128] = {0};
    int rc = iems_coordinator_plan_from_ems(&ems, periods, IEMS_EMS_TOU_MAX, &count, err,
                                            sizeof(err));
    printf("A2 invalid prefix rc=%d count=%zu err='%s' untouched=%u/%.1f\n", rc, count, err,
           periods[0].start_sec, periods[0].target_power_kw);
    assert_int_equal(rc, -1);
    assert_int_equal(count, 0);
    assert_non_null(strstr(err, "tou[1]"));
    assert_int_equal(periods[0].start_sec, 111u);
    assert_float_equal(periods[0].target_power_kw, 333.0, EPS);
}

/* A3: tou_count over the schema max / over cap, and cap 0, fail with count 0. */
static void test_plan_from_ems_a3_count_and_cap(void **state) {
    (void)state;

    iems_ems_settings_t ems = {0};
    ems.tou_count = IEMS_EMS_TOU_MAX + 1u; /* 7 > schema maxItems 6 */
    iems_td_period_t periods[IEMS_EMS_TOU_MAX + 1u] = {0};
    size_t count = 99;
    char err[128] = {0};
    int rc = iems_coordinator_plan_from_ems(&ems, periods, IEMS_EMS_TOU_MAX + 1u, &count, err,
                                            sizeof(err));
    printf("A3 tou_count=7 rc=%d count=%zu err='%s'\n", rc, count, err);
    assert_int_equal(rc, -1);
    assert_int_equal(count, 0);
    assert_true(err[0] != '\0');

    ems = (iems_ems_settings_t){0};
    ems.tou_count = 1;
    ems.tou[0] = make_tou(0, 0, 8, 0, -100, 0, 100);
    count = 99;
    err[0] = '\0';
    iems_td_period_t one[1] = {0};
    rc = iems_coordinator_plan_from_ems(&ems, one, 0, &count, err, sizeof(err));
    printf("A3 cap=0 rc=%d count=%zu err='%s'\n", rc, count, err);
    assert_int_equal(rc, -1);
    assert_int_equal(count, 0);
    assert_true(err[0] != '\0');

    ems.tou_count = 2;
    ems.tou[1] = make_tou(8, 0, 11, 30, 100, 0, 100);
    count = 99;
    err[0] = '\0';
    rc = iems_coordinator_plan_from_ems(&ems, one, 1, &count, err, sizeof(err));
    printf("A3 tou_count>cap rc=%d count=%zu err='%s'\n", rc, count, err);
    assert_int_equal(rc, -1);
    assert_int_equal(count, 0);
    assert_true(err[0] != '\0');
}

static void test_plan_from_ems_null_args(void **state) {
    (void)state;

    iems_ems_settings_t ems = {0};
    iems_td_period_t periods[1] = {0};
    size_t count = 99;
    char err[128] = {0};

    assert_int_equal(iems_coordinator_plan_from_ems(NULL, periods, 1, &count, err, sizeof(err)),
                     -1);
    assert_int_equal(count, 0);

    count = 99;
    assert_int_equal(iems_coordinator_plan_from_ems(&ems, NULL, 1, &count, err, sizeof(err)), -1);
    assert_int_equal(count, 0);

    assert_int_equal(iems_coordinator_plan_from_ems(&ems, periods, 1, NULL, err, sizeof(err)),
                     -1);
    assert_non_null(strstr(err, "count"));
}

/* A4 (first reading): ems.SOCmin/SOCmax reach the setter as the global floor
 * and ceiling; the period table itself does not narrow them. Charge is limited
 * by the ceiling only, discharge by the floor only (v3 get_current_plan). */
static void test_plan_from_ems_a4_global_bounds(void **state) {
    (void)state;

    iems_ems_settings_t ems = {0};
    ems.SOCmin = 15;
    ems.SOCmax = 85;
    ems.tou_count = 1;
    ems.tou[0] = make_tou(0, 0, 24, 0, -100, 0, 100);

    iems_td_period_t periods[1] = {0};
    size_t count = 0;
    char err[128] = {0};
    int rc = iems_coordinator_plan_from_ems(&ems, periods, 1, &count, err, sizeof(err));
    assert_int_equal(rc, 0);
    assert_int_equal(count, 1);

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, (double)ems.SOCmin,
                                                     (double)ems.SOCmax),
                     0);

    double charge_low = periods_target(&coord, 12.0, 12, 0, periods, count);
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_coordinator_set_soc_bounds(&coord, (double)ems.SOCmin, (double)ems.SOCmax);
    double charge_high = periods_target(&coord, 86.0, 12, 0, periods, count);
    printf("A4 global charge soc12=%.1f soc86=%.1f\n", charge_low, charge_high);
    assert_float_equal(charge_low, -100.0, EPS);
    assert_float_equal(charge_high, 0.0, EPS);

    ems.tou[0].Power = 100;
    rc = iems_coordinator_plan_from_ems(&ems, periods, 1, &count, err, sizeof(err));
    assert_int_equal(rc, 0);
    assert_int_equal(count, 1);

    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_coordinator_set_soc_bounds(&coord, (double)ems.SOCmin, (double)ems.SOCmax);
    double discharge_at_14 = periods_target(&coord, 14.0, 12, 0, periods, count);
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_coordinator_set_soc_bounds(&coord, (double)ems.SOCmin, (double)ems.SOCmax);
    double discharge_at_15 = periods_target(&coord, 15.0, 12, 0, periods, count);
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_coordinator_set_soc_bounds(&coord, (double)ems.SOCmin, (double)ems.SOCmax);
    double discharge_at_16 = periods_target(&coord, 16.0, 12, 0, periods, count);
    printf("A4 global discharge soc14=%.1f soc15=%.1f soc16=%.1f\n", discharge_at_14,
           discharge_at_15, discharge_at_16);
    assert_float_equal(discharge_at_14, 0.0, EPS);
    assert_float_equal(discharge_at_15, 0.0, EPS);
    assert_float_equal(discharge_at_16, 100.0, EPS);
}

/* A4 (second reading): the tou row's per-slot SOCLowerLimit/SOCUpperLimit
 * narrow the default 10/95 coordinator bounds; same expected decisions. */
static void test_plan_from_ems_a4_per_slot_bounds(void **state) {
    (void)state;

    iems_ems_settings_t ems = {0};
    ems.tou_count = 1;
    ems.tou[0] = make_tou(0, 0, 24, 0, -100, 15, 85);

    iems_td_period_t periods[1] = {0};
    size_t count = 0;
    char err[128] = {0};
    int rc = iems_coordinator_plan_from_ems(&ems, periods, 1, &count, err, sizeof(err));
    assert_int_equal(rc, 0);
    assert_int_equal(count, 1);
    assert_float_equal(periods[0].soc_min_pct, 15.0, EPS);
    assert_float_equal(periods[0].soc_max_pct, 85.0, EPS);

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    double charge_low = periods_target(&coord, 12.0, 12, 0, periods, count);
    iems_coordinator_init(&coord, 630.0, 500.0);
    double charge_high = periods_target(&coord, 86.0, 12, 0, periods, count);
    printf("A4 per-slot charge soc12=%.1f soc86=%.1f\n", charge_low, charge_high);
    assert_float_equal(charge_low, -100.0, EPS);
    assert_float_equal(charge_high, 0.0, EPS);

    ems.tou[0].Power = 100;
    rc = iems_coordinator_plan_from_ems(&ems, periods, 1, &count, err, sizeof(err));
    assert_int_equal(rc, 0);
    assert_int_equal(count, 1);

    iems_coordinator_init(&coord, 630.0, 500.0);
    double discharge_at_14 = periods_target(&coord, 14.0, 12, 0, periods, count);
    iems_coordinator_init(&coord, 630.0, 500.0);
    double discharge_at_16 = periods_target(&coord, 16.0, 12, 0, periods, count);
    printf("A4 per-slot discharge soc14=%.1f soc16=%.1f\n", discharge_at_14, discharge_at_16);
    assert_float_equal(discharge_at_14, 0.0, EPS);
    assert_float_equal(discharge_at_16, 100.0, EPS);
}

/* A6: legal bounds are written, everything else is rejected without change. */
static void test_set_soc_bounds(void **state) {
    (void)state;

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    printf("defaults soc_min=%.1f soc_max=%.1f\n", coord.soc_min_pct, coord.soc_max_pct);
    assert_float_equal(coord.soc_min_pct, 10.0, EPS);
    assert_float_equal(coord.soc_max_pct, 95.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, 15.0, 85.0), 0);
    assert_float_equal(coord.soc_min_pct, 15.0, EPS);
    assert_float_equal(coord.soc_max_pct, 85.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, -1.0, 100.0), -1);
    assert_float_equal(coord.soc_min_pct, 15.0, EPS);
    assert_float_equal(coord.soc_max_pct, 85.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, 15.0, 15.0), -1);
    assert_float_equal(coord.soc_min_pct, 15.0, EPS);
    assert_float_equal(coord.soc_max_pct, 85.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, 20.0, 10.0), -1);
    assert_float_equal(coord.soc_min_pct, 15.0, EPS);
    assert_float_equal(coord.soc_max_pct, 85.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, NAN, 85.0), -1);
    assert_float_equal(coord.soc_min_pct, 15.0, EPS);
    assert_float_equal(coord.soc_max_pct, 85.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, 15.0, INFINITY), -1);
    assert_float_equal(coord.soc_min_pct, 15.0, EPS);
    assert_float_equal(coord.soc_max_pct, 85.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, 0.0, 100.0), 0);
    assert_float_equal(coord.soc_min_pct, 0.0, EPS);
    assert_float_equal(coord.soc_max_pct, 100.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(NULL, 15.0, 85.0), -1);
}

/* P5-03b c14: the getter is the only read side for the opaque coordinator. */
static void test_get_soc_bounds(void **state) {
    (void)state;

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    double min = -123.0;
    double max = -456.0;
    assert_int_equal(iems_coordinator_get_soc_bounds(&coord, &min, &max), 0);
    assert_float_equal(min, 10.0, EPS);
    assert_float_equal(max, 95.0, EPS);

    assert_int_equal(iems_coordinator_get_soc_bounds(NULL, &min, &max), -1);
    assert_float_equal(min, 10.0, EPS);
    assert_float_equal(max, 95.0, EPS);
    assert_int_equal(iems_coordinator_get_soc_bounds(&coord, NULL, &max), -1);
    assert_float_equal(max, 95.0, EPS);
    assert_int_equal(iems_coordinator_get_soc_bounds(&coord, &min, NULL), -1);
    assert_float_equal(min, 10.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, 20.0, 80.0), 0);
    assert_int_equal(iems_coordinator_get_soc_bounds(&coord, &min, &max), 0);
    assert_float_equal(min, 20.0, EPS);
    assert_float_equal(max, 80.0, EPS);

    assert_int_equal(iems_coordinator_set_soc_bounds(&coord, 0.0, 100.0), 0);
    assert_int_equal(iems_coordinator_get_soc_bounds(&coord, &min, &max), 0);
    assert_float_equal(min, 0.0, EPS);
    assert_float_equal(max, 100.0, EPS);
    printf("c14 getter: default 10/95, null args rejected, round-trip 20/80 and 0/100\n");
}

static iems_pcs_settings_t make_pcs_settings(bool ems_present, bool min_present, int32_t min,
                                             bool max_present, int32_t max) {
    iems_pcs_settings_t s;
    memset(&s, 0, sizeof(s));
    s.ems_present = ems_present;
    s.ems.SOCmin_present = min_present;
    s.ems.SOCmin = min;
    s.ems.SOCmax_present = max_present;
    s.ems.SOCmax = max;
    return s;
}

/* P5-03b c14 A1-A5: a present key overwrites only its direction; an absent key
 * keeps the coordinator's current bound. Expected values from the ticket. */
static void test_apply_soc_bounds_present_directions(void **state) {
    (void)state;

    const struct {
        bool ems_present;
        bool min_present;
        int32_t min;
        bool max_present;
        int32_t max;
        double want_min;
        double want_max;
    } cases[] = {
        {true, true, 20, true, 80, 20.0, 80.0},  /* A1 both keys */
        {true, false, 0, false, 0, 10.0, 95.0},  /* A2 both absent */
        {true, true, 5, false, 0, 5.0, 95.0},    /* A3 min only */
        {true, false, 0, true, 90, 10.0, 90.0},  /* A4 max only */
        {true, true, 0, true, 100, 0.0, 100.0},  /* A5 explicit 0 is present */
        {false, true, 1, true, 99, 10.0, 95.0},  /* ems file absent: no wiring */
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        iems_microgrid_coordinator_t coord;
        iems_coordinator_init(&coord, 630.0, 500.0);
        iems_pcs_settings_t s =
            make_pcs_settings(cases[i].ems_present, cases[i].min_present, cases[i].min,
                              cases[i].max_present, cases[i].max);
        char err[128] = "stale";
        assert_int_equal(iems_coordinator_apply_soc_bounds(&coord, &s, err, sizeof(err)), 0);
        assert_string_equal(err, "");
        double min = -1.0;
        double max = -1.0;
        assert_int_equal(iems_coordinator_get_soc_bounds(&coord, &min, &max), 0);
        printf("c14 apply[%zu] ems=%d present={%d:%d,%d:%d} -> %.1f/%.1f\n", i,
               (int)cases[i].ems_present, (int)cases[i].min_present, (int)cases[i].min,
               (int)cases[i].max_present, (int)cases[i].max, min, max);
        assert_float_equal(min, cases[i].want_min, EPS);
        assert_float_equal(max, cases[i].want_max, EPS);
    }
}

/* P5-03b c14 A6: the setter is the only validator. A rejected pair leaves the
 * coordinator unchanged; the snapshot uses the getter as the app's read side. */
static void test_apply_soc_bounds_rejects_invalid(void **state) {
    (void)state;

    const struct {
        bool min_present;
        int32_t min;
        bool max_present;
        int32_t max;
    } cases[] = {
        {true, 90, true, 10},  /* min >= max */
        {true, -1, false, 0},  /* min < 0 */
        {false, 0, true, 101}, /* max > 100 */
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        iems_microgrid_coordinator_t coord;
        iems_coordinator_init(&coord, 630.0, 500.0);
        double before_min = 0.0;
        double before_max = 0.0;
        assert_int_equal(iems_coordinator_get_soc_bounds(&coord, &before_min, &before_max), 0);
        iems_pcs_settings_t s =
            make_pcs_settings(true, cases[i].min_present, cases[i].min, cases[i].max_present,
                              cases[i].max);
        char err[128] = {0};
        assert_int_equal(iems_coordinator_apply_soc_bounds(&coord, &s, err, sizeof(err)), -1);
        assert_true(err[0] != '\0');
        double after_min = 0.0;
        double after_max = 0.0;
        assert_int_equal(iems_coordinator_get_soc_bounds(&coord, &after_min, &after_max), 0);
        printf("c14 A6 reject[%zu] min=%d/%d max=%d/%d -> %s (bounds %.1f/%.1f -> %.1f/%.1f)\n",
               i, (int)cases[i].min_present, (int)cases[i].min, (int)cases[i].max_present,
               (int)cases[i].max, err, before_min, before_max, after_min, after_max);
        assert_float_equal(after_min, before_min, EPS);
        assert_float_equal(after_max, before_max, EPS);
    }

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_pcs_settings_t s = make_pcs_settings(true, true, 20, true, 80);
    char err[128] = {0};
    assert_int_equal(iems_coordinator_apply_soc_bounds(NULL, &s, err, sizeof(err)), -1);
    assert_true(err[0] != '\0');
    assert_int_equal(iems_coordinator_apply_soc_bounds(&coord, NULL, err, sizeof(err)), -1);
    assert_true(err[0] != '\0');
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_plan_from_ems_a1),
        cmocka_unit_test(test_plan_from_ems_a2_zero_length_and_end_of_day),
        cmocka_unit_test(test_plan_from_ems_a2_invalid_times),
        cmocka_unit_test(test_plan_from_ems_a3_count_and_cap),
        cmocka_unit_test(test_plan_from_ems_null_args),
        cmocka_unit_test(test_plan_from_ems_a4_global_bounds),
        cmocka_unit_test(test_plan_from_ems_a4_per_slot_bounds),
        cmocka_unit_test(test_set_soc_bounds),
        cmocka_unit_test(test_get_soc_bounds),
        cmocka_unit_test(test_apply_soc_bounds_present_directions),
        cmocka_unit_test(test_apply_soc_bounds_rejects_invalid),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
