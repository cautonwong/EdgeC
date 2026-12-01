/**
 * @file test_iems_ev_setpoints.c
 * @brief P5-03c behavior tests for the pure EV setpoint mapping.
 *
 * Expected values come from the ticket five-column spec and live v3
 * src/ems/evhub_management.c:700-735, never from a run of the implementation.
 * Every fixed vector prints each pile's valid/offline/assigned/rated/
 * offline_power inputs and its write/value outputs.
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

#include "iems_ev_setpoints.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000
#define MAX_OUT (IEMS_EV_SETPOINTS_MAX_PILES + 1)

static iems_ev_setpoint_pile_t pile_make(bool valid, bool offline, double assigned, double rated,
                                         double offline_power) {
    iems_ev_setpoint_pile_t pile = {0};
    pile.valid = valid;
    pile.offline = offline;
    pile.assigned_kw = assigned;
    pile.rated_kw = rated;
    pile.offline_power_kw = offline_power;
    return pile;
}

static void assert_close_msg(double actual, double expected, const char *what) {
    if (!(fabs(actual - expected) <= EPS)) {
        fail_msg("%s: actual %.12f expected %.12f", what, actual, expected);
    }
}

static void print_plan(const char *label, bool control, const iems_ev_setpoint_pile_t *piles,
                       size_t count, const bool *write, const double *value) {
    printf("%s control=%d count=%zu\n", label, (int)control, count);
    for (size_t i = 0; i < count; i++) {
        printf("  pile[%zu] valid=%d offline=%d assigned=%.3f rated=%.3f offline_power=%.3f"
               " -> write=%d value=%.3f\n",
               i, (int)piles[i].valid, (int)piles[i].offline, piles[i].assigned_kw,
               piles[i].rated_kw, piles[i].offline_power_kw, (int)write[i], value[i]);
    }
}

static void run_and_print(const char *label, bool control,
                          const iems_ev_setpoint_pile_t *piles, size_t count, bool *write,
                          double *value) {
    iems_ev_setpoints_io_t io = {0};
    io.control_enabled = control;
    io.piles = piles;
    io.count = count;
    io.write = write;
    io.value_kw = value;
    const iems_ev_setpoints_status_t status = iems_ev_setpoints_plan(&io);
    print_plan(label, control, piles, count, write, value);
    assert_int_equal((int)status, (int)IEMS_EV_SETPOINTS_OK);
}

/* A1: control on writes assigned for online, offline_power for offline, and
 * nothing for an invalid pile. */
static void test_a1_control_enabled_mapping(void **state) {
    (void)state;
    const iems_ev_setpoint_pile_t piles[] = {
        pile_make(true, false, 7.0, 22.0, 0.0),
        pile_make(true, true, 7.0, 22.0, 3.0),
        pile_make(false, false, 7.0, 22.0, 3.0),
    };
    bool write[3] = {false, false, false};
    double value[3] = {0.0, 0.0, 0.0};

    run_and_print("A1", true, piles, 3, write, value);
    assert_true(write[0]);
    assert_close_msg(value[0], 7.0, "A1 online valid writes assigned");
    assert_true(write[1]);
    assert_close_msg(value[1], 3.0, "A1 offline valid writes offline_power");
    assert_false(write[2]);
    assert_close_msg(value[2], 0.0, "A1 invalid is not written");
}

/* A2: with control off, a valid online pile goes to rated, not assigned; the
 * offline pile still gets offline_power. */
static void test_a2_control_disabled_mapping(void **state) {
    (void)state;
    const iems_ev_setpoint_pile_t piles[] = {
        pile_make(true, false, 7.0, 22.0, 0.0),
        pile_make(true, true, 7.0, 22.0, 3.0),
        pile_make(false, false, 7.0, 22.0, 3.0),
    };
    bool write[3] = {false, false, false};
    double value[3] = {0.0, 0.0, 0.0};

    run_and_print("A2", false, piles, 3, write, value);
    assert_true(write[0]);
    assert_close_msg(value[0], 22.0, "A2 online valid writes rated when control is off");
    assert_true(write[1]);
    assert_close_msg(value[1], 3.0, "A2 offline valid still writes offline_power");
    assert_false(write[2]);
    assert_close_msg(value[2], 0.0, "A2 invalid is not written");
}

/* A3: assigned 0 is a real setpoint, not a reason to skip the write. */
static void test_a3_zero_assigned_still_writes(void **state) {
    (void)state;
    const iems_ev_setpoint_pile_t piles[] = {pile_make(true, false, 0.0, 22.0, 0.0)};
    bool write[1] = {false};
    double value[1] = {-1.0};

    run_and_print("A3", true, piles, 1, write, value);
    assert_true(write[0]);
    assert_close_msg(value[0], 0.0, "A3 assigned 0 still written");
}

/* A4: an offline valid pile takes offline_power even when control is off; its
 * value does not come from rated. */
static void test_a4_offline_ignores_control(void **state) {
    (void)state;
    const iems_ev_setpoint_pile_t piles[] = {pile_make(true, true, 7.0, 22.0, 3.0)};
    bool write[1] = {false};
    double value[1] = {-1.0};

    run_and_print("A4", false, piles, 1, write, value);
    assert_true(write[0]);
    assert_close_msg(value[0], 3.0, "A4 offline writes offline_power, not rated");
}

static void expect_bad_vector(const char *tag, iems_ev_setpoint_pile_t *piles, size_t count) {
    iems_ev_setpoint_pile_t copy[MAX_OUT];
    bool write[MAX_OUT];
    double value[MAX_OUT];
    for (size_t i = 0; i < MAX_OUT; i++) {
        write[i] = true;
        value[i] = 7.0;
    }
    memcpy(copy, piles, count * sizeof(piles[0]));

    iems_ev_setpoints_io_t io = {0};
    io.control_enabled = true;
    io.piles = piles;
    io.count = count;
    io.write = write;
    io.value_kw = value;

    printf("A5 %s\n", tag);
    assert_int_equal((int)iems_ev_setpoints_plan(&io), (int)IEMS_EV_SETPOINTS_BAD_CONFIG);
    const size_t bounded = count > IEMS_EV_SETPOINTS_MAX_PILES ? IEMS_EV_SETPOINTS_MAX_PILES : count;
    for (size_t i = 0; i < bounded; i++) {
        assert_false(write[i]);
        assert_close_msg(value[i], 0.0, tag);
    }
    for (size_t i = bounded; i < count; i++) {
        assert_true(write[i]);
        assert_close_msg(value[i], 7.0, tag);
    }
    assert_memory_equal(copy, piles, count * sizeof(piles[0]));
}

/* A5: every bad-config trigger returns BAD_CONFIG, clears min(count, MAX)
 * outputs and leaves the piles unchanged. */
static void test_a5_bad_config(void **state) {
    (void)state;
    iems_ev_setpoint_pile_t piles[2] = {pile_make(true, false, 7.0, 22.0, 0.0),
                                        pile_make(true, true, 7.0, 22.0, 3.0)};
    bool write[2] = {true, true};
    double value[2] = {7.0, 3.0};

    printf("A5 NULL io\n");
    assert_int_equal((int)iems_ev_setpoints_plan(NULL), (int)IEMS_EV_SETPOINTS_BAD_CONFIG);

    iems_ev_setpoints_io_t io = {0};
    io.control_enabled = true;
    io.piles = piles;
    io.count = 2;
    io.write = write;
    io.value_kw = value;

    printf("A5 NULL piles\n");
    io.piles = NULL;
    assert_int_equal((int)iems_ev_setpoints_plan(&io), (int)IEMS_EV_SETPOINTS_BAD_CONFIG);
    for (size_t i = 0; i < 2; i++) {
        assert_false(write[i]);
        assert_close_msg(value[i], 0.0, "A5 NULL piles output cleared");
    }
    io.piles = piles;

    printf("A5 NULL write\n");
    io.write = NULL;
    assert_int_equal((int)iems_ev_setpoints_plan(&io), (int)IEMS_EV_SETPOINTS_BAD_CONFIG);
    for (size_t i = 0; i < 2; i++) assert_close_msg(value[i], 0.0, "A5 NULL write value cleared");
    io.write = write;

    printf("A5 NULL value\n");
    io.value_kw = NULL;
    assert_int_equal((int)iems_ev_setpoints_plan(&io), (int)IEMS_EV_SETPOINTS_BAD_CONFIG);
    for (size_t i = 0; i < 2; i++) assert_false(write[i]);
    io.value_kw = value;

    iems_ev_setpoint_pile_t over[MAX_OUT];
    for (size_t i = 0; i < MAX_OUT; i++) over[i] = pile_make(true, false, 7.0, 22.0, 0.0);
    expect_bad_vector("count MAX+1 keeps entry MAX untouched", over, MAX_OUT);

    static const double bad_values[] = {NAN, INFINITY, -INFINITY, -1.0};
    static const char *const fields[] = {"assigned", "rated", "offline_power"};
    for (size_t f = 0; f < 3; f++) {
        for (size_t b = 0; b < sizeof(bad_values) / sizeof(bad_values[0]); b++) {
            iems_ev_setpoint_pile_t bad[2] = {pile_make(true, false, 7.0, 22.0, 0.0),
                                              pile_make(true, true, 7.0, 22.0, 3.0)};
            if (f == 0) bad[0].assigned_kw = bad_values[b];
            if (f == 1) bad[0].rated_kw = bad_values[b];
            if (f == 2) bad[0].offline_power_kw = bad_values[b];
            char tag[96];
            snprintf(tag, sizeof(tag), "%s=%g", fields[f], bad_values[b]);
            expect_bad_vector(tag, bad, 2);
        }
    }

    iems_ev_setpoint_pile_t bad_offline[2] = {pile_make(true, false, 7.0, 22.0, 0.0),
                                              pile_make(true, true, 7.0, 22.0, NAN)};
    expect_bad_vector("offline pile offline_power=nan", bad_offline, 2);
    iems_ev_setpoint_pile_t bad_invalid[2] = {pile_make(false, false, NAN, 22.0, 0.0),
                                              pile_make(true, true, 7.0, 22.0, 3.0)};
    expect_bad_vector("invalid pile assigned=nan", bad_invalid, 2);

    iems_ev_setpoint_pile_t dummy = pile_make(false, false, 0.0, 0.0, 0.0);
    bool zero_write[1] = {true};
    double zero_value[1] = {9.0};
    iems_ev_setpoints_io_t zero_io = {0};
    zero_io.piles = &dummy;
    zero_io.count = 0;
    zero_io.write = zero_write;
    zero_io.value_kw = zero_value;
    printf("A5 count=0 is OK\n");
    assert_int_equal((int)iems_ev_setpoints_plan(&zero_io), (int)IEMS_EV_SETPOINTS_OK);
    assert_true(zero_write[0]);
    assert_close_msg(zero_value[0], 9.0, "A5 count=0 outputs untouched");

    zero_io.piles = NULL;
    printf("A5 NULL piles at count=0 is BAD_CONFIG\n");
    assert_int_equal((int)iems_ev_setpoints_plan(&zero_io), (int)IEMS_EV_SETPOINTS_BAD_CONFIG);
    assert_true(zero_write[0]);
}

/* A6c: v3 covers 31 charging-pile slots, so all 31 map to a setpoint. */
static void test_a6c_max_piles_accepts_31(void **state) {
    (void)state;
    iems_ev_setpoint_pile_t piles[31];
    bool write[31];
    double value[31];
    for (size_t i = 0; i < 31; i++) {
        piles[i] = pile_make(true, false, (double)i, 100.0, 0.0);
        write[i] = false;
        value[i] = -1.0;
    }
    iems_ev_setpoints_io_t io = {0};
    io.control_enabled = true;
    io.piles = piles;
    io.count = 31;
    io.write = write;
    io.value_kw = value;

    printf("A6c MAX=%d count=31\n", IEMS_EV_SETPOINTS_MAX_PILES);
    assert_int_equal((int)iems_ev_setpoints_plan(&io), (int)IEMS_EV_SETPOINTS_OK);
    for (size_t i = 0; i < 31; i++) {
        assert_true(write[i]);
        assert_close_msg(value[i], (double)i, "A6c count31 value");
    }
}

static uint32_t rng_state;

static uint32_t rng_next(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static void generate_case(unsigned iter, iems_ev_setpoint_pile_t *piles, size_t *count,
                          bool *control) {
    static const double boundary[] = {0.0, -0.0, 0.001, 0.5, 7.0, 22.0, 1e12, 3.0e38};
    const size_t boundary_count = sizeof(boundary) / sizeof(boundary[0]);
    const unsigned shape = iter % 3u;
    *count = shape == 0 ? 0 : (shape == 1 ? 1 : IEMS_EV_SETPOINTS_MAX_PILES);
    *control = (rng_next() & 1u) != 0;
    for (size_t i = 0; i < *count; i++) {
        piles[i] = pile_make((rng_next() & 1u) != 0, (rng_next() & 1u) != 0,
                             boundary[rng_next() % boundary_count],
                             boundary[rng_next() % boundary_count],
                             boundary[rng_next() % boundary_count]);
    }
}

/* Independent spec reading, written from the ticket rules. */
static void spec_setpoint(const iems_ev_setpoint_pile_t *pile, bool control, bool *write,
                          double *value) {
    if (!pile->valid) {
        *write = false;
        *value = 0.0;
    } else if (pile->offline) {
        *write = true;
        *value = pile->offline_power_kw;
    } else {
        *write = true;
        *value = control ? pile->assigned_kw : pile->rated_kw;
    }
}

static int property_case(unsigned iter) {
    iems_ev_setpoint_pile_t piles[IEMS_EV_SETPOINTS_MAX_PILES] = {0};
    iems_ev_setpoint_pile_t original[IEMS_EV_SETPOINTS_MAX_PILES];
    size_t count = 0;
    bool control = false;
    generate_case(iter, piles, &count, &control);
    memcpy(original, piles, sizeof(piles));

    bool write1[MAX_OUT];
    double value1[MAX_OUT];
    bool write2[MAX_OUT];
    double value2[MAX_OUT];
    bool write3[MAX_OUT];
    double value3[MAX_OUT];
    for (size_t i = 0; i < MAX_OUT; i++) {
        write1[i] = true;
        value1[i] = 123.0;
        write2[i] = false;
        value2[i] = -123.0;
        write3[i] = false;
        value3[i] = -123.0;
    }

    iems_ev_setpoints_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.write = write1;
    io.value_kw = value1;
    io.control_enabled = control;
    const iems_ev_setpoints_status_t status1 = iems_ev_setpoints_plan(&io);
    io.write = write2;
    io.value_kw = value2;
    const iems_ev_setpoints_status_t status2 = iems_ev_setpoints_plan(&io);
    io.write = write3;
    io.value_kw = value3;
    io.control_enabled = !control;
    const iems_ev_setpoints_status_t status3 = iems_ev_setpoints_plan(&io);

    int violations = 0;
    int reported = 0;
    if (status1 != IEMS_EV_SETPOINTS_OK || status2 != IEMS_EV_SETPOINTS_OK ||
        status3 != IEMS_EV_SETPOINTS_OK) {
        violations++;
        if (reported++ < 3) {
            printf("property iter=%u status=%d/%d/%d\n", iter, (int)status1, (int)status2,
                   (int)status3);
        }
    }
    for (size_t i = 0; i < count; i++) {
        bool expected_write;
        double expected_value;
        bool flipped_write;
        double flipped_value;
        spec_setpoint(&original[i], control, &expected_write, &expected_value);
        spec_setpoint(&original[i], !control, &flipped_write, &flipped_value);
        if (write1[i] != expected_write) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] write=%d expected=%d\n", iter, i, (int)write1[i],
                       (int)expected_write);
            }
        }
        if (value1[i] != expected_value) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] value=%.12f expected=%.12f\n", iter, i,
                       value1[i], expected_value);
            }
        }
        if (write1[i] != original[i].valid) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] write=%d valid=%d\n", iter, i, (int)write1[i],
                       (int)original[i].valid);
            }
        }
        if (!original[i].valid && value1[i] != 0.0) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] invalid value=%.12f\n", iter, i, value1[i]);
            }
        }
        if (write2[i] != write1[i] || value2[i] != value1[i]) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] not deterministic write=%d/%d value=%.12f/"
                       "%.12f\n",
                       iter, i, (int)write1[i], (int)write2[i], value1[i], value2[i]);
            }
        }
        if (write3[i] != flipped_write || value3[i] != flipped_value) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] flipped control write=%d expected=%d "
                       "value=%.12f expected=%.12f\n",
                       iter, i, (int)write3[i], (int)flipped_write, value3[i], flipped_value);
            }
        }
    }
    for (size_t i = count; i < MAX_OUT; i++) {
        if (!write1[i] || value1[i] != 123.0 || write2[i] || value2[i] != -123.0 || write3[i] ||
            value3[i] != -123.0) {
            violations++;
            if (reported++ < 3) printf("property iter=%u output[%zu] outside count changed\n", iter, i);
        }
    }
    if (memcmp(original, piles, sizeof(piles)) != 0) {
        violations++;
        if (reported++ < 3) printf("property iter=%u piles changed\n", iter);
    }
    return violations;
}

/* A6: 10k random cases over 0/1/MAX piles, both control modes and boundary
 * values; the mapping and every invariant must match the spec oracle. */
static void test_a6_property_10k(void **state) {
    (void)state;
    rng_state = 0x5E7B01C3u;
    unsigned failing_cases = 0;
    unsigned failures = 0;
    for (unsigned iter = 0; iter < PROPERTY_CASES; iter++) {
        const int violations = property_case(iter);
        if (violations > 0) {
            failing_cases++;
            failures += (unsigned)violations;
        }
    }
    printf("A6 property cases=%d failing_cases=%u failures=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_control_enabled_mapping),
        cmocka_unit_test(test_a2_control_disabled_mapping),
        cmocka_unit_test(test_a3_zero_assigned_still_writes),
        cmocka_unit_test(test_a4_offline_ignores_control),
        cmocka_unit_test(test_a5_bad_config),
        cmocka_unit_test(test_a6c_max_piles_accepts_31),
        cmocka_unit_test(test_a6_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
