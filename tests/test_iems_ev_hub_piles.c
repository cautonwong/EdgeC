/**
 * @file test_iems_ev_hub_piles.c
 * @brief P5-03c behavior tests for the pure EV hub pile assembly.
 *
 * Expected values come from the ticket five-column spec and v3
 * src/ems/evhub_management.c:598-699, never from a run of the implementation:
 *   A1 rated table: 1160 -> 160, 1240/2240 -> 240, 1001/3000 -> 160,
 *       999 and 2 -> 60, 6 with rated 55 -> 55, 6 without -> 0, 0 and -1 -> 0.
 *   A2 PowerAdjust: raw 0x7801 -> (120 - 128) * 1 = -8, need -8 without
 *       SET_POWER and 12 with SET_POWER 20; raw 0x8002 -> 0; raw 0x7F03 ->
 *       (127 - 128) * 3 = -3.
 *   A3 min floor: MIN_POWER_STR 0.5 -> 1.0, 5 -> 5, absent -> 1.0, 1.0 -> 1.0.
 *   A4 durations: A = 3 * 60 + 4 = 184, B = 5 * 60 + 6 = 306 (B uses the B
 *       seconds; v3 reused the A seconds). A negative second is BAD_CONFIG.
 *   A5 offline: read failure or STATE_ONLINE != 1 keeps valid, sets offline,
 *       keeps offline_power (present 3, absent 0) and zeroes everything else.
 *       An online pile still carries its offline_power.
 *   A6 non-enumerated: the whole entry is zero even with every input set.
 *   A7 invalid: NULL io/piles/out, count MAX+1, a non-finite or negative present
 *       value the run read path consumes, and negative times on a participating
 *       pile are BAD_CONFIG; out is zeroed over min(count, MAX), inputs are
 *       unchanged. Absent values are not inspected; count MAX is legal and
 *       count 0 writes nothing.
 *   A9-A11 read scope (EV-fix-1): an offline pile's rated is never read, a
 *       non-enumerated pile's fields are never inspected, and the fields the
 *       run reads stay strict (online rated for type 6, min, set, real, both
 *       times; offline offline_power). An online pile's offline_power is not
 *       read, and an online rated outside type 6 is decided by the table.
 *   A8 property: 10k generated groups against the spec invariants and a
 *       reference model, determinism, untouched input and untouched tail.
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

#include "iems_ev_hub_piles.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000
#define MAX_PILES IEMS_EV_RUN_MAX_PILES
#define OUT_MAX (MAX_PILES + 1)

static iems_ev_hub_pile_in_t in_make(void) {
    iems_ev_hub_pile_in_t in = {0};
    in.enumerated = true;
    in.read_ok = true;
    in.online = true;
    in.charger_type = 1;
    return in;
}

static void print_pile(const char *tag, size_t i, const iems_ev_hub_pile_in_t *in,
                       const iems_ev_run_pile_t *out) {
    printf(
        "  %s[%zu] in enum=%d read_ok=%d online=%d type=%d rated_present=%d rated=%.6g "
        "min_present=%d min=%.6g offline_present=%d offline=%.6g raw=0x%08x set_present=%d "
        "set=%.6g times=%d:%d/%d:%d -> out valid=%d offline=%d need=%.6g rated=%.6g "
        "min=%.6g real=%.6g offline=%.6g ta=%lld tb=%lld\n",
        tag, i, (int)in->enumerated, (int)in->read_ok, (int)in->online, in->charger_type,
        (int)in->rated_present, in->rated_power_kw, (int)in->min_present, in->min_set_power_kw,
        (int)in->offline_power_present, in->offline_power_kw, (unsigned)in->power_adjust_raw,
        (int)in->set_power_present, in->set_power_kw, in->charge_min_a, in->charge_sec_a,
        in->charge_min_b, in->charge_sec_b, (int)out->valid, (int)out->offline, out->need_kw,
        out->rated_kw, out->min_kw, out->real_power_kw, out->offline_power_kw,
        (long long)out->charge_time_a_s, (long long)out->charge_time_b_s);
}

static iems_ev_hub_piles_status_t build_piles(const char *tag, const iems_ev_hub_pile_in_t *piles,
                                              size_t count, iems_ev_run_pile_t *out) {
    iems_ev_hub_piles_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.out = out;
    const iems_ev_hub_piles_status_t status = iems_ev_hub_piles_build(&io);
    printf("%s count=%zu status=%d\n", tag, count, (int)status);
    for (size_t i = 0; i < count; i++) print_pile(tag, i, &piles[i], &out[i]);
    return status;
}

static void assert_close_msg(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

static bool close_rel(double actual, double expected) {
    return isfinite(actual) && fabs(actual - expected) <= EPS * fmax(1.0, fabs(expected));
}

static void out_fill_sentinel(iems_ev_run_pile_t *out, size_t count) {
    for (size_t i = 0; i < count; i++) {
        out[i] = (iems_ev_run_pile_t){.valid = true,
                                      .offline = true,
                                      .need_kw = 11.0,
                                      .rated_kw = 12.0,
                                      .min_kw = 13.0,
                                      .real_power_kw = 14.0,
                                      .offline_power_kw = 15.0,
                                      .charge_time_a_s = 16,
                                      .charge_time_b_s = 17};
    }
}

static void assert_out_zero(const iems_ev_run_pile_t *out, const char *what) {
    const iems_ev_run_pile_t zero = {0};
    assert_memory_equal(out, &zero, sizeof(zero));
    (void)what;
}

/* ---------------------------------------------------------------- A1 */

typedef struct {
    int32_t charger_type;
    bool rated_present;
    double rated_power_kw;
    double expected_rated_kw;
} rated_case_t;

static const rated_case_t kRated[] = {
    {1160, false, 0.0, 160.0}, {1240, false, 0.0, 240.0}, {2240, false, 0.0, 240.0},
    {1001, false, 0.0, 160.0}, {3000, false, 0.0, 160.0}, {999, false, 37.0, 60.0},
    {2, false, 0.0, 60.0},     {6, true, 55.0, 55.0},     {6, false, 55.0, 0.0},
    {0, false, 0.0, 0.0},      {-1, false, 0.0, 0.0},
};

static void test_a1_rated_table(void **state) {
    (void)state;
    for (size_t k = 0; k < sizeof(kRated) / sizeof(kRated[0]); k++) {
        iems_ev_hub_pile_in_t in = in_make();
        in.charger_type = kRated[k].charger_type;
        in.rated_present = kRated[k].rated_present;
        in.rated_power_kw = kRated[k].rated_power_kw;
        iems_ev_run_pile_t out = {0};

        assert_int_equal(build_piles("A1", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
        assert_true(out.valid);
        assert_false(out.offline);
        assert_close_msg(out.rated_kw, kRated[k].expected_rated_kw, "A1 rated");
    }
}

/* ---------------------------------------------------------------- A2 */

typedef struct {
    int32_t raw;
    bool set_present;
    double set_power_kw;
    double expected_need_kw;
} adjust_case_t;

static const adjust_case_t kAdjust[] = {
    {0x7801, false, 0.0, -8.0},
    {0x8002, false, 0.0, 0.0},
    {0x7F03, false, 0.0, -3.0},
    {0x7801, true, 20.0, 12.0},
};

static void test_a2_power_adjust(void **state) {
    (void)state;
    for (size_t k = 0; k < sizeof(kAdjust) / sizeof(kAdjust[0]); k++) {
        iems_ev_hub_pile_in_t in = in_make();
        in.power_adjust_raw = kAdjust[k].raw;
        in.set_power_present = kAdjust[k].set_present;
        in.set_power_kw = kAdjust[k].set_power_kw;
        iems_ev_run_pile_t out = {0};

        assert_int_equal(build_piles("A2", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
        assert_true(isfinite(out.need_kw));
        assert_close_msg(out.need_kw, kAdjust[k].expected_need_kw, "A2 need");
    }
}

/* ---------------------------------------------------------------- A3 */

typedef struct {
    bool min_present;
    double min_set_power_kw;
    double expected_min_kw;
} min_case_t;

static const min_case_t kMin[] = {
    {true, 0.5, 1.0},
    {true, 5.0, 5.0},
    {false, 0.0, 1.0},
    {true, 1.0, 1.0},
};

static void test_a3_min_floor(void **state) {
    (void)state;
    for (size_t k = 0; k < sizeof(kMin) / sizeof(kMin[0]); k++) {
        iems_ev_hub_pile_in_t in = in_make();
        in.min_present = kMin[k].min_present;
        in.min_set_power_kw = kMin[k].min_set_power_kw;
        iems_ev_run_pile_t out = {0};

        assert_int_equal(build_piles("A3", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
        assert_true(out.min_kw >= 1.0);
        assert_close_msg(out.min_kw, kMin[k].expected_min_kw, "A3 min");
    }
}

/* ---------------------------------------------------------------- A4 */

static void test_a4_durations(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t in = in_make();
    in.charge_min_a = 3;
    in.charge_sec_a = 4;
    in.charge_min_b = 5;
    in.charge_sec_b = 6;
    iems_ev_run_pile_t out = {0};

    assert_int_equal(build_piles("A4", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
    assert_int_equal(out.charge_time_a_s, 3 * 60 + 4);
    assert_int_equal(out.charge_time_b_s, 5 * 60 + 6);

    iems_ev_hub_pile_in_t bad = in;
    bad.charge_sec_a = -1;
    const iems_ev_hub_pile_in_t before = bad;
    iems_ev_run_pile_t out_bad[1];
    out_fill_sentinel(out_bad, 1);

    printf("A4 negative second is BAD_CONFIG\n");
    assert_int_equal(build_piles("A4bad", &bad, 1, out_bad), IEMS_EV_HUB_PILES_BAD_CONFIG);
    assert_out_zero(&out_bad[0], "A4bad out zeroed");
    assert_memory_equal(&bad, &before, sizeof(before));
}

/* ---------------------------------------------------------------- A5 */

static void offline_expect(const iems_ev_hub_pile_in_t *in, const iems_ev_run_pile_t *out,
                           const char *tag) {
    assert_true(out->valid);
    assert_true(out->offline);
    assert_close_msg(out->offline_power_kw, in->offline_power_present ? in->offline_power_kw : 0.0,
                     tag);
    assert_close_msg(out->need_kw, 0.0, "A5 offline need");
    assert_close_msg(out->rated_kw, 0.0, "A5 offline rated");
    assert_close_msg(out->min_kw, 0.0, "A5 offline min");
    assert_close_msg(out->real_power_kw, 0.0, "A5 offline real");
    assert_int_equal(out->charge_time_a_s, 0);
    assert_int_equal(out->charge_time_b_s, 0);
}

static void test_a5_offline(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t in = in_make();
    in.charger_type = 6;
    in.rated_present = true;
    in.rated_power_kw = 55.0;
    in.min_present = true;
    in.min_set_power_kw = 5.0;
    in.offline_power_present = true;
    in.offline_power_kw = 3.0;
    in.power_adjust_raw = 0x7801;
    in.set_power_present = true;
    in.set_power_kw = 10.0;
    in.real_power_kw = 7.0;
    in.charge_min_a = 3;
    in.charge_sec_a = 4;
    in.charge_min_b = 5;
    in.charge_sec_b = 6;

    iems_ev_run_pile_t out = {0};
    in.read_ok = false;
    in.online = true;
    assert_int_equal(build_piles("A5 read_fail", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
    offline_expect(&in, &out, "A5 read_fail offline_power");

    in.read_ok = true;
    in.online = false;
    assert_int_equal(build_piles("A5 online_false", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
    offline_expect(&in, &out, "A5 online_false offline_power");

    in.offline_power_present = false;
    in.offline_power_kw = 9.0;
    assert_int_equal(build_piles("A5 absent", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
    offline_expect(&in, &out, "A5 absent offline_power");

    iems_ev_hub_pile_in_t online = in_make();
    online.offline_power_present = true;
    online.offline_power_kw = 3.0;
    assert_int_equal(build_piles("A5 online", &online, 1, &out), IEMS_EV_HUB_PILES_OK);
    assert_false(out.offline);
    assert_close_msg(out.offline_power_kw, 3.0, "A5 online keeps offline_power");
}

/* ---------------------------------------------------------------- A6 */

static void test_a6_not_enumerated(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t in = in_make();
    in.enumerated = false;
    in.charger_type = 6;
    in.rated_present = true;
    in.rated_power_kw = 55.0;
    in.min_present = true;
    in.min_set_power_kw = 5.0;
    in.offline_power_present = true;
    in.offline_power_kw = 3.0;
    in.power_adjust_raw = 0x7801;
    in.set_power_present = true;
    in.set_power_kw = 10.0;
    in.real_power_kw = 7.0;
    in.charge_min_a = 3;
    in.charge_sec_a = 4;
    in.charge_min_b = 5;
    in.charge_sec_b = 6;

    iems_ev_run_pile_t out;
    out_fill_sentinel(&out, 1);
    assert_int_equal(build_piles("A6", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
    assert_out_zero(&out, "A6 non-enumerated");
}

/* ------------------------------------------------- A9-A11 read scope */

static void test_a9_offline_garbage_ignored(void **state) {
    (void)state;
    /* Ticket A3: the offline pile's rated (and min/set/real/times) is never
     * read, so a NaN there must not fail the group. */
    iems_ev_hub_pile_in_t piles[2] = {in_make(), in_make()};
    piles[0].set_power_present = true;
    piles[0].set_power_kw = 10.0;
    piles[0].min_present = true;
    piles[0].min_set_power_kw = 1.0;
    piles[0].real_power_kw = 5.0;
    piles[1].charger_type = 6;
    piles[1].online = false;
    piles[1].offline_power_present = true;
    piles[1].offline_power_kw = 3.0;
    piles[1].rated_present = true;
    piles[1].rated_power_kw = NAN;

    iems_ev_run_pile_t out[2];
    assert_int_equal(build_piles("A9 offline garbage", piles, 2, out), IEMS_EV_HUB_PILES_OK);
    assert_true(out[0].valid);
    assert_false(out[0].offline);
    assert_close_msg(out[0].rated_kw, 60.0, "A9 online rated");
    assert_close_msg(out[0].need_kw, 10.0, "A9 online need");
    assert_close_msg(out[0].min_kw, 1.0, "A9 online min");
    assert_close_msg(out[0].real_power_kw, 5.0, "A9 online real");
    assert_close_msg(out[0].offline_power_kw, 0.0, "A9 online offline_power");
    assert_int_equal(out[0].charge_time_a_s, 0);
    assert_int_equal(out[0].charge_time_b_s, 0);
    assert_true(out[1].valid);
    assert_true(out[1].offline);
    assert_close_msg(out[1].offline_power_kw, 3.0, "A9 offline power");
    assert_close_msg(out[1].need_kw, 0.0, "A9 offline need");
    assert_close_msg(out[1].rated_kw, 0.0, "A9 offline rated");
    assert_close_msg(out[1].min_kw, 0.0, "A9 offline min");
    assert_close_msg(out[1].real_power_kw, 0.0, "A9 offline real");
    assert_int_equal(out[1].charge_time_a_s, 0);
    assert_int_equal(out[1].charge_time_b_s, 0);
}

static void test_a10_non_enumerated_garbage_ignored(void **state) {
    (void)state;
    /* Ticket A4: a slot the device table lacks is not read at all. */
    iems_ev_hub_pile_in_t in = in_make();
    in.enumerated = false;
    in.charge_sec_a = -1;

    iems_ev_run_pile_t out;
    out_fill_sentinel(&out, 1);
    assert_int_equal(build_piles("A10 non-enumerated garbage", &in, 1, &out),
                     IEMS_EV_HUB_PILES_OK);
    assert_out_zero(&out, "A10 non-enumerated garbage");
}

static void test_a11_participating_fields_strict(void **state) {
    (void)state;
    iems_ev_run_pile_t out;

    /* Ticket A5: the fields the run reads stay BAD_CONFIG. */
    iems_ev_hub_pile_in_t bad = in_make();
    bad.charger_type = 6;
    bad.rated_present = true;
    bad.rated_power_kw = NAN;
    assert_int_equal(build_piles("A11 online type6 rated NaN", &bad, 1, &out),
                     IEMS_EV_HUB_PILES_BAD_CONFIG);

    bad = in_make();
    bad.charge_sec_a = -1;
    assert_int_equal(build_piles("A11 online negative second", &bad, 1, &out),
                     IEMS_EV_HUB_PILES_BAD_CONFIG);

    bad = in_make();
    bad.online = false;
    bad.offline_power_present = true;
    bad.offline_power_kw = NAN;
    assert_int_equal(build_piles("A11 offline NaN power", &bad, 1, &out),
                     IEMS_EV_HUB_PILES_BAD_CONFIG);

    /* Online rated is read only for type 6; any other type is table-driven and
     * its present value is never inspected. */
    iems_ev_hub_pile_in_t type1 = in_make();
    type1.rated_present = true;
    type1.rated_power_kw = NAN;
    assert_int_equal(build_piles("A11 online type1 rated NaN", &type1, 1, &out),
                     IEMS_EV_HUB_PILES_OK);
    assert_close_msg(out.rated_kw, 60.0, "A11 type1 table rated");
}

/* ---------------------------------------------------------------- A7 */

typedef enum {
    BAD_REAL_NAN,
    BAD_REAL_INF,
    BAD_RATED_NAN,
    BAD_RATED_INF,
    BAD_RATED_NEG,
    BAD_MIN_NAN,
    BAD_MIN_INF,
    BAD_MIN_NEG,
    BAD_OFFLINE_NAN,
    BAD_OFFLINE_INF,
    BAD_OFFLINE_NEG,
    BAD_SET_NAN,
    BAD_SET_INF,
    BAD_SEC_A_NEG,
    BAD_MIN_A_NEG,
    BAD_SEC_B_NEG,
    BAD_MIN_B_NEG,
    BAD_KIND_COUNT
} bad_kind_t;

static const char *bad_kind_name(bad_kind_t kind) {
    static const char *const names[BAD_KIND_COUNT] = {
        "real NaN",         "real +Inf",      "rated NaN",    "rated +Inf",     "rated negative",
        "min NaN",          "min +Inf",       "min negative", "offline NaN",    "offline +Inf",
        "offline negative", "set NaN",        "set +Inf",     "sec_a negative", "min_a negative",
        "sec_b negative",   "min_b negative",
    };
    return names[kind];
}

static bool offline_bad_kind(bad_kind_t kind) {
    return kind == BAD_OFFLINE_NAN || kind == BAD_OFFLINE_INF || kind == BAD_OFFLINE_NEG;
}

static void apply_bad(bad_kind_t kind, iems_ev_hub_pile_in_t *pile) {
    switch (kind) {
        case BAD_REAL_NAN:
            pile->real_power_kw = NAN;
            break;
        case BAD_REAL_INF:
            pile->real_power_kw = INFINITY;
            break;
        case BAD_RATED_NAN:
            pile->rated_present = true;
            pile->rated_power_kw = NAN;
            break;
        case BAD_RATED_INF:
            pile->rated_present = true;
            pile->rated_power_kw = INFINITY;
            break;
        case BAD_RATED_NEG:
            pile->rated_present = true;
            pile->rated_power_kw = -1.0;
            break;
        case BAD_MIN_NAN:
            pile->min_present = true;
            pile->min_set_power_kw = NAN;
            break;
        case BAD_MIN_INF:
            pile->min_present = true;
            pile->min_set_power_kw = INFINITY;
            break;
        case BAD_MIN_NEG:
            pile->min_present = true;
            pile->min_set_power_kw = -1.0;
            break;
        case BAD_OFFLINE_NAN:
            pile->offline_power_present = true;
            pile->offline_power_kw = NAN;
            break;
        case BAD_OFFLINE_INF:
            pile->offline_power_present = true;
            pile->offline_power_kw = INFINITY;
            break;
        case BAD_OFFLINE_NEG:
            pile->offline_power_present = true;
            pile->offline_power_kw = -1.0;
            break;
        case BAD_SET_NAN:
            pile->set_power_present = true;
            pile->set_power_kw = NAN;
            break;
        case BAD_SET_INF:
            pile->set_power_present = true;
            pile->set_power_kw = INFINITY;
            break;
        case BAD_SEC_A_NEG:
            pile->charge_sec_a = -1;
            break;
        case BAD_MIN_A_NEG:
            pile->charge_min_a = -1;
            break;
        case BAD_SEC_B_NEG:
            pile->charge_sec_b = -1;
            break;
        case BAD_MIN_B_NEG:
            pile->charge_min_b = -1;
            break;
        case BAD_KIND_COUNT:
            break;
    }
}

static void test_a7_bad_config(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t base[2] = {in_make(), in_make()};
    base[1].charger_type = 6;
    base[1].real_power_kw = 2.0;

    printf("A7 NULL io\n");
    assert_int_equal(iems_ev_hub_piles_build(NULL), IEMS_EV_HUB_PILES_BAD_CONFIG);

    for (int kind = 0; kind < BAD_KIND_COUNT; kind++) {
        iems_ev_hub_pile_in_t piles[2];
        memcpy(piles, base, sizeof(piles));
        apply_bad((bad_kind_t)kind, &piles[1]);
        /* offline_power is read only on an offline pile, so those bad values
         * sit on the class that reads them. */
        if (offline_bad_kind((bad_kind_t)kind)) piles[1].online = false;
        iems_ev_hub_pile_in_t before[2];
        memcpy(before, piles, sizeof(before));
        iems_ev_run_pile_t out[2];
        out_fill_sentinel(out, 2);
        iems_ev_hub_piles_io_t io = {.piles = piles, .count = 2, .out = out};

        printf("A7 %s\n", bad_kind_name((bad_kind_t)kind));
        assert_int_equal(iems_ev_hub_piles_build(&io), IEMS_EV_HUB_PILES_BAD_CONFIG);
        assert_out_zero(&out[0], "A7 bad out0");
        assert_out_zero(&out[1], "A7 bad out1");
        assert_memory_equal(piles, before, sizeof(before));
    }

    iems_ev_run_pile_t out1[1];
    out_fill_sentinel(out1, 1);
    iems_ev_hub_piles_io_t io = {.piles = base, .count = 1, .out = out1};

    printf("A7 NULL piles\n");
    io.piles = NULL;
    assert_int_equal(iems_ev_hub_piles_build(&io), IEMS_EV_HUB_PILES_BAD_CONFIG);
    assert_out_zero(&out1[0], "A7 NULL piles out");

    printf("A7 NULL out\n");
    io.piles = base;
    io.out = NULL;
    assert_int_equal(iems_ev_hub_piles_build(&io), IEMS_EV_HUB_PILES_BAD_CONFIG);

    printf("A7 count 32 over the 31-pile cap\n");
    iems_ev_hub_pile_in_t over[32];
    iems_ev_run_pile_t out_over[32];
    for (size_t i = 0; i < 32; i++) over[i] = in_make();
    out_fill_sentinel(out_over, 32);
    iems_ev_hub_pile_in_t before_over[32];
    memcpy(before_over, over, sizeof(before_over));
    io.piles = over;
    io.count = 32;
    io.out = out_over;
    assert_int_equal(iems_ev_hub_piles_build(&io), IEMS_EV_HUB_PILES_BAD_CONFIG);
    for (size_t i = 0; i < IEMS_EV_RUN_MAX_PILES; i++) {
        assert_out_zero(&out_over[i], "A7 count32 out zeroed");
    }
    {
        iems_ev_run_pile_t sentinel[1];
        out_fill_sentinel(sentinel, 1);
        assert_memory_equal(&out_over[IEMS_EV_RUN_MAX_PILES], sentinel, sizeof(sentinel));
    }
    assert_memory_equal(over, before_over, sizeof(before_over));
}

static void test_a7_legal_edges(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t piles30[30];
    iems_ev_run_pile_t out30[30];
    for (size_t i = 0; i < 30; i++) piles30[i] = in_make();
    out_fill_sentinel(out30, 30);
    iems_ev_hub_piles_io_t io = {.piles = piles30, .count = 30, .out = out30};

    printf("A7 count 30 is legal\n");
    assert_int_equal(build_piles("A7 count30", piles30, 30, out30), IEMS_EV_HUB_PILES_OK);
    for (size_t i = 0; i < 30; i++) {
        assert_true(out30[i].valid);
        assert_false(out30[i].offline);
        assert_close_msg(out30[i].rated_kw, 60.0, "A7 count30 rated");
        assert_close_msg(out30[i].min_kw, 1.0, "A7 count30 min");
    }

    iems_ev_hub_pile_in_t piles31[31];
    iems_ev_run_pile_t out31[31];
    for (size_t i = 0; i < 31; i++) piles31[i] = in_make();
    out_fill_sentinel(out31, 31);
    printf("A7 MAX=%d count=31 is legal\n", IEMS_EV_RUN_MAX_PILES);
    assert_int_equal(build_piles("A7 count31", piles31, 31, out31), IEMS_EV_HUB_PILES_OK);
    for (size_t i = 0; i < 31; i++) {
        assert_true(out31[i].valid);
        assert_false(out31[i].offline);
        assert_close_msg(out31[i].rated_kw, 60.0, "A7 count31 rated");
        assert_close_msg(out31[i].min_kw, 1.0, "A7 count31 min");
    }

    printf("A7 count 0 with NULL piles and out is OK\n");
    io = (iems_ev_hub_piles_io_t){.piles = NULL, .count = 0, .out = NULL};
    assert_int_equal(iems_ev_hub_piles_build(&io), IEMS_EV_HUB_PILES_OK);

    printf("A7 count 0 writes nothing\n");
    iems_ev_run_pile_t slot;
    out_fill_sentinel(&slot, 1);
    const iems_ev_run_pile_t slot_before = slot;
    io = (iems_ev_hub_piles_io_t){.piles = piles30, .count = 0, .out = &slot};
    assert_int_equal(iems_ev_hub_piles_build(&io), IEMS_EV_HUB_PILES_OK);
    assert_memory_equal(&slot, &slot_before, sizeof(slot_before));

    printf("A7 absent values are not inspected\n");
    iems_ev_hub_pile_in_t in = in_make();
    in.rated_present = false;
    in.rated_power_kw = NAN;
    in.min_present = false;
    in.min_set_power_kw = NAN;
    in.offline_power_present = false;
    in.offline_power_kw = NAN;
    in.set_power_present = false;
    in.set_power_kw = NAN;
    in.power_adjust_raw = 0x8000; /* high 128, low 0 -> adjust 0 */
    iems_ev_run_pile_t out = {0};
    assert_int_equal(build_piles("A7 absent", &in, 1, &out), IEMS_EV_HUB_PILES_OK);
    assert_close_msg(out.rated_kw, 60.0, "A7 absent rated ignored, type 1");
    assert_close_msg(out.min_kw, 1.0, "A7 absent min ignored");
    assert_close_msg(out.offline_power_kw, 0.0, "A7 absent offline_power ignored");
    assert_close_msg(out.need_kw, 0.0, "A7 absent set ignored");
}

/* ---------------------------------------------------------------- A8 */

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static uint64_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717ULL;
}

static double rand_range(double lo, double hi) {
    return lo + (hi - lo) * (double)(rng_next() % 1000001ULL) / 1000000.0;
}

static int32_t ref_adjust(int32_t raw) {
    const int32_t high = (int32_t)(((uint32_t)raw >> 8) & 0xFFu) - 128;
    const int32_t low = (int32_t)((uint32_t)raw & 0xFFu);
    return high * low;
}

static double ref_rated(const iems_ev_hub_pile_in_t *in) {
    if (in->charger_type > 1000) {
        if (in->charger_type == 1160) return 160.0;
        if (in->charger_type == 1240 || in->charger_type == 2240) return 240.0;
        return 160.0;
    }
    if (in->charger_type == 6) return in->rated_present ? in->rated_power_kw : 0.0;
    if (in->charger_type > 0) return 60.0;
    return 0.0;
}

static void generate_case(unsigned iter, iems_ev_hub_pile_in_t piles[MAX_PILES], size_t *count) {
    static const int32_t kTypes[] = {-1, 0, 1, 2, 3, 5, 6, 7, 999, 1000, 1001, 1160, 1240, 2240};
    const size_t type_count = sizeof(kTypes) / sizeof(kTypes[0]);

    size_t n;
    if (iter % 1000u == 0u) {
        n = MAX_PILES;
    } else if (iter % 997u == 0u) {
        n = 1;
    } else if (iter % 991u == 0u) {
        n = 0;
    } else {
        n = (size_t)(rng_next() % (MAX_PILES + 1u));
    }
    *count = n;

    for (size_t i = 0; i < n; i++) {
        iems_ev_hub_pile_in_t in = in_make();
        in.enumerated = (rng_next() % 10u) != 0u;
        in.read_ok = (rng_next() & 1u) != 0u;
        in.online = (rng_next() & 1u) != 0u;
        in.real_power_kw = rand_range(0.0, 100.0);
        in.charger_type = kTypes[rng_next() % type_count];
        in.rated_present = (rng_next() & 1u) != 0u;
        in.rated_power_kw = in.rated_present ? rand_range(0.0, 300.0) : rand_range(-300.0, 0.0);
        in.min_present = (rng_next() & 1u) != 0u;
        in.min_set_power_kw = in.min_present ? rand_range(0.0, 10.0) : rand_range(-10.0, 0.0);
        in.offline_power_present = (rng_next() & 1u) != 0u;
        in.offline_power_kw =
            in.offline_power_present ? rand_range(0.0, 10.0) : rand_range(-10.0, 0.0);
        in.power_adjust_raw = (int32_t)(uint32_t)rng_next();
        in.set_power_present = (rng_next() & 1u) != 0u;
        in.set_power_kw = rand_range(-50.0, 50.0);
        in.charge_min_a = (int32_t)(rng_next() % 600u);
        in.charge_sec_a = (int32_t)(rng_next() % 60u);
        in.charge_min_b = (int32_t)(rng_next() % 600u);
        in.charge_sec_b = (int32_t)(rng_next() % 60u);
        piles[i] = in;
    }
}

static int check_pile(unsigned iter, size_t i, const iems_ev_hub_pile_in_t *in,
                      const iems_ev_run_pile_t *out) {
    int violations = 0;
    const bool online_eff = in->read_ok && in->online;

    if (out->valid != in->enumerated) {
        violations++;
        printf("property iter=%u pile[%zu] valid=%d enumerated=%d\n", iter, i, (int)out->valid,
               (int)in->enumerated);
    }

    if (!in->enumerated) {
        const iems_ev_run_pile_t zero = {0};
        if (memcmp(out, &zero, sizeof(zero)) != 0) {
            violations++;
            printf("property iter=%u pile[%zu] non-enumerated entry not zero\n", iter, i);
        }
        return violations;
    }

    if (out->offline != !online_eff) {
        violations++;
        printf("property iter=%u pile[%zu] offline=%d online_eff=%d\n", iter, i, (int)out->offline,
               (int)online_eff);
    }

    const double expected_offline_power = in->offline_power_present ? in->offline_power_kw : 0.0;
    if (!close_rel(out->offline_power_kw, expected_offline_power)) {
        violations++;
        printf("property iter=%u pile[%zu] offline_power=%.12f expected=%.12f\n", iter, i,
               out->offline_power_kw, expected_offline_power);
    }

    if (!online_eff) {
        if (out->need_kw != 0.0 || out->rated_kw != 0.0 || out->min_kw != 0.0 ||
            out->real_power_kw != 0.0 || out->charge_time_a_s != 0 || out->charge_time_b_s != 0) {
            violations++;
            printf("property iter=%u pile[%zu] offline fields not zero\n", iter, i);
        }
        return violations;
    }

    if (!close_rel(out->rated_kw, ref_rated(in)) || out->rated_kw < 0.0) {
        violations++;
        printf("property iter=%u pile[%zu] rated=%.12f expected=%.12f\n", iter, i, out->rated_kw,
               ref_rated(in));
    }

    const double expected_min =
        in->min_present && in->min_set_power_kw > 1.0 ? in->min_set_power_kw : 1.0;
    if (out->min_kw < 1.0 || !close_rel(out->min_kw, expected_min)) {
        violations++;
        printf("property iter=%u pile[%zu] min=%.12f expected=%.12f\n", iter, i, out->min_kw,
               expected_min);
    }

    const double expected_need =
        (in->set_power_present ? in->set_power_kw : 0.0) + (double)ref_adjust(in->power_adjust_raw);
    if (!close_rel(out->need_kw, expected_need)) {
        violations++;
        printf("property iter=%u pile[%zu] need=%.12f expected=%.12f\n", iter, i, out->need_kw,
               expected_need);
    }

    if (out->real_power_kw != in->real_power_kw) {
        violations++;
        printf("property iter=%u pile[%zu] real=%.12f expected=%.12f\n", iter, i,
               out->real_power_kw, in->real_power_kw);
    }

    const int64_t expected_a = (int64_t)in->charge_min_a * 60 + in->charge_sec_a;
    const int64_t expected_b = (int64_t)in->charge_min_b * 60 + in->charge_sec_b;
    if (out->charge_time_a_s != expected_a || out->charge_time_b_s != expected_b) {
        violations++;
        printf("property iter=%u pile[%zu] times=%lld/%lld expected=%lld/%lld\n", iter, i,
               (long long)out->charge_time_a_s, (long long)out->charge_time_b_s,
               (long long)expected_a, (long long)expected_b);
    }
    return violations;
}

static int property_case(unsigned iter) {
    iems_ev_hub_pile_in_t piles[MAX_PILES] = {0};
    iems_ev_hub_pile_in_t before[MAX_PILES] = {0};
    iems_ev_run_pile_t out[OUT_MAX];
    iems_ev_run_pile_t out_again[OUT_MAX];
    iems_ev_run_pile_t tail[OUT_MAX];
    size_t count = 0;
    int violations = 0;

    generate_case(iter, piles, &count);
    memcpy(before, piles, sizeof(before));
    out_fill_sentinel(out, OUT_MAX);
    out_fill_sentinel(out_again, OUT_MAX);
    memcpy(tail, out, sizeof(tail));

    iems_ev_hub_piles_io_t io = {.piles = piles, .count = count, .out = out};
    const iems_ev_hub_piles_status_t status = iems_ev_hub_piles_build(&io);
    io.out = out_again;
    const iems_ev_hub_piles_status_t status_again = iems_ev_hub_piles_build(&io);

    if (status != IEMS_EV_HUB_PILES_OK || status_again != IEMS_EV_HUB_PILES_OK) {
        violations++;
        printf("property iter=%u status=%d/%d\n", iter, (int)status, (int)status_again);
    }
    if (memcmp(out, out_again, count * sizeof(out[0])) != 0) {
        violations++;
        printf("property iter=%u not deterministic\n", iter);
    }
    if (memcmp(piles, before, sizeof(before)) != 0) {
        violations++;
        printf("property iter=%u inputs mutated\n", iter);
    }
    if (memcmp(&out[count], &tail[count], (OUT_MAX - count) * sizeof(out[0])) != 0) {
        violations++;
        printf("property iter=%u wrote past count=%zu\n", iter, count);
    }

    for (size_t i = 0; i < count; i++) {
        violations += check_pile(iter, i, &piles[i], &out[i]);
    }
    return violations;
}

static void test_a8_property_10k(void **state) {
    (void)state;
    unsigned failing_cases = 0;
    unsigned failures = 0;
    for (unsigned iter = 0; iter < PROPERTY_CASES; iter++) {
        const int violations = property_case(iter);
        if (violations > 0) {
            failing_cases++;
            failures += (unsigned)violations;
        }
    }
    printf("A8 property cases=%d failing_cases=%u failures=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_rated_table),  cmocka_unit_test(test_a2_power_adjust),
        cmocka_unit_test(test_a3_min_floor),    cmocka_unit_test(test_a4_durations),
        cmocka_unit_test(test_a5_offline),      cmocka_unit_test(test_a6_not_enumerated),
        cmocka_unit_test(test_a9_offline_garbage_ignored),
        cmocka_unit_test(test_a10_non_enumerated_garbage_ignored),
        cmocka_unit_test(test_a11_participating_fields_strict),
        cmocka_unit_test(test_a7_bad_config),   cmocka_unit_test(test_a7_legal_edges),
        cmocka_unit_test(test_a8_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
