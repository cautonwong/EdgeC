/**
 * @file test_failsafe_lattice_param_lock.c
 * @brief ADR-0022: failsafe lattice arbitration + param lock write guard.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "edge_failsafe_lattice.h"
#include "edge_param_lock.h"

static edge_failsafe_t *make_lattice(void **storage, const edge_failsafe_config_t *cfg) {
    *storage = malloc(edge_failsafe_storage_size());
    assert_non_null(*storage);
    edge_failsafe_t *fs = edge_failsafe_init_in(*storage, edge_failsafe_storage_size(), cfg);
    assert_non_null(fs);
    return fs;
}

/* ADR acceptance: normal operation + BMS timeout (RAMP_ZERO) + fire stage 2
 * (EMERGENCY_TRIP) deterministically wins EMERGENCY_TRIP; clearing fire
 * alone does not drop below the still-active comms vote. */
static void test_concurrent_votes_strict_order(void **state) {
    (void)state;
    void *storage = NULL;
    edge_failsafe_t *fs = make_lattice(&storage, NULL);
    edge_failsafe_result_t r = edge_failsafe_evaluate(fs, 1000);
    assert_int_equal(r.effective, EDGE_FS_NORMAL);
    assert_int_equal(edge_failsafe_vote_comms_lost(fs, true, 0, 1000), 0);
    assert_int_equal(edge_failsafe_vote_fire(fs, 2, false, 0, 1000), 0);
    r = edge_failsafe_evaluate(fs, 1000);
    assert_int_equal(r.requested, EDGE_FS_EMERGENCY_TRIP);
    assert_int_equal(r.effective, EDGE_FS_EMERGENCY_TRIP);
    assert_int_equal(r.winner_mask, 1u << EDGE_FS_SRC_FIRE);
    assert_false(r.fell_back);
    /* Fire recovers; BMS still lost -> RAMP_ZERO, not NORMAL. */
    assert_int_equal(edge_failsafe_vote_fire(fs, 0, false, 0, 2000), 0);
    r = edge_failsafe_evaluate(fs, 2000);
    assert_int_equal(r.effective, EDGE_FS_RAMP_ZERO);
    assert_int_equal(r.winner_mask, 1u << EDGE_FS_SRC_COMMS);
    assert_int_equal(edge_failsafe_vote_comms_lost(fs, false, 0, 3000), 0);
    r = edge_failsafe_evaluate(fs, 3000);
    assert_int_equal(r.effective, EDGE_FS_NORMAL);
    free(storage);
}

/* Debounce: downgrade/clear inside hold_ms is ignored; escalation is not. */
static void test_hold_debounce(void **state) {
    (void)state;
    void *storage = NULL;
    edge_failsafe_t *fs = make_lattice(&storage, NULL);
    assert_int_equal(edge_failsafe_vote_fire(fs, 1, false, 5000, 1000), 0);
    /* Escalation inside the hold window applies immediately. */
    assert_int_equal(edge_failsafe_vote_fire(fs, 2, false, 5000, 2000), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 2000).effective, EDGE_FS_EMERGENCY_TRIP);
    /* Recovery inside the hold window (until 7000) is debounced. */
    assert_int_equal(edge_failsafe_vote_fire(fs, 0, false, 0, 3000), 1);
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_FIRE, 6999), 1);
    assert_int_equal(edge_failsafe_evaluate(fs, 6999).effective, EDGE_FS_EMERGENCY_TRIP);
    /* After the window the clear lands. */
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_FIRE, 7000), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 7000).effective, EDGE_FS_NORMAL);
    /* Argument errors. */
    assert_int_equal(edge_failsafe_vote(fs, EDGE_FS_MAX_SOURCES, EDGE_FS_WARN, 0, 0), -1);
    assert_int_equal(edge_failsafe_vote(fs, 0, EDGE_FS_LEVEL_COUNT, 0, 0), -1);
    free(storage);
}

/* Same-level re-vote never shortens a running hold window; hold_ms == 0
 * is no dwell at all (downgrade/clear applies immediately, it does not
 * latch until an explicit clear). */
static void test_same_level_revote_never_shortens_hold(void **state) {
    (void)state;
    void *storage = NULL;
    edge_failsafe_t *fs = make_lattice(&storage, NULL);
    assert_int_equal(edge_failsafe_vote(fs, EDGE_FS_SRC_MANUAL, EDGE_FS_WARN, 5000, 1000),
                     0);
    /* Re-vote same level with a shorter (zero) hold: window stays to 6000. */
    assert_int_equal(edge_failsafe_vote(fs, EDGE_FS_SRC_MANUAL, EDGE_FS_WARN, 0, 2000), 0);
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_MANUAL, 3000), 1);
    assert_int_equal(edge_failsafe_evaluate(fs, 3000).effective, EDGE_FS_WARN);
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_MANUAL, 5999), 1);
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_MANUAL, 6000), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 6000).effective, EDGE_FS_NORMAL);
    /* A longer same-level re-vote extends the window. */
    assert_int_equal(edge_failsafe_vote(fs, EDGE_FS_SRC_MANUAL, EDGE_FS_WARN, 1000, 10000),
                     0);
    assert_int_equal(
        edge_failsafe_vote(fs, EDGE_FS_SRC_MANUAL, EDGE_FS_WARN, 5000, 10500), 0);
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_MANUAL, 11000), 1);
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_MANUAL, 15500), 0);
    /* hold_ms == 0: no dwell, same-millisecond clear applies. */
    assert_int_equal(edge_failsafe_vote(fs, EDGE_FS_SRC_MANUAL, EDGE_FS_WARN, 0, 20000), 0);
    assert_int_equal(edge_failsafe_clear(fs, EDGE_FS_SRC_MANUAL, 20000), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 20000).effective, EDGE_FS_NORMAL);
    free(storage);
}

/* Infeasible ISLAND_PROTECT (no black-start) falls back to RAMP_ZERO;
 * infeasible RAMP_ZERO falls back to the always-feasible EMERGENCY_TRIP. */
static void test_infeasible_fallback(void **state) {
    (void)state;
    void *storage = NULL;
    edge_failsafe_config_t cfg = {.feasible_mask = (1u << EDGE_FS_NORMAL) |
                                                   (1u << EDGE_FS_WARN) |
                                                   (1u << EDGE_FS_HOLD_POWER) |
                                                   (1u << EDGE_FS_RAMP_ZERO)};
    edge_failsafe_t *fs = make_lattice(&storage, &cfg);
    assert_int_equal(edge_failsafe_vote_island(fs, true, 0, 1000), 0);
    edge_failsafe_result_t r = edge_failsafe_evaluate(fs, 1000);
    assert_int_equal(r.requested, EDGE_FS_ISLAND_PROTECT);
    assert_int_equal(r.effective, EDGE_FS_RAMP_ZERO);
    assert_true(r.fell_back);
    free(storage);

    cfg.feasible_mask = (1u << EDGE_FS_NORMAL) | (1u << EDGE_FS_WARN);
    fs = make_lattice(&storage, &cfg);
    assert_int_equal(edge_failsafe_vote_island(fs, true, 0, 1000), 0);
    r = edge_failsafe_evaluate(fs, 1000);
    assert_int_equal(r.effective, EDGE_FS_EMERGENCY_TRIP);
    assert_true(r.fell_back);
    /* Fire trip outranks island and is feasible even with a bare mask. */
    assert_int_equal(edge_failsafe_vote_fire(fs, 3, true, 0, 1000), 0);
    r = edge_failsafe_evaluate(fs, 1000);
    assert_int_equal(r.effective, EDGE_FS_EMERGENCY_TRIP);
    assert_false(r.fell_back);
    free(storage);
}

/* All four fault adapters vote into the same lattice. */
static void test_all_source_adapters(void **state) {
    (void)state;
    void *storage = NULL;
    edge_failsafe_t *fs = make_lattice(&storage, NULL);
    assert_int_equal(edge_failsafe_vote_app_crash(fs, true, 0, 100), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 100).effective, EDGE_FS_HOLD_POWER);
    assert_int_equal(edge_failsafe_vote_island(fs, true, 0, 100), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 100).effective, EDGE_FS_ISLAND_PROTECT);
    assert_int_equal(edge_failsafe_vote_fire(fs, 1, false, 0, 100), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 100).effective, EDGE_FS_ISLAND_PROTECT);
    assert_int_equal(edge_failsafe_vote_island(fs, false, 0, 200), 0);
    assert_int_equal(edge_failsafe_vote_app_crash(fs, false, 0, 200), 0);
    assert_int_equal(edge_failsafe_evaluate(fs, 200).effective, EDGE_FS_WARN);
    free(storage);
}

static bool authorize_yes(void *ctx) {
    return *(bool *)ctx;
}

static void test_param_lock_commit_guards_writes(void **state) {
    (void)state;
    edge_param_desc_t descs[] = {
        {.name = "anti_backflow_kw", .unit = "kW", .min = 0.0, .max = 100.0,
         .increment = 0.5, .reboot_required = false, .locked = false, .value = 10.0},
        {.name = "overcurrent_a", .unit = "A", .min = 1.0, .max = 200.0,
         .increment = 1.0, .reboot_required = true, .locked = false, .value = 63.0},
        {.name = "fire_temp_c", .unit = "C", .min = 40.0, .max = 90.0,
         .increment = 0.0, .reboot_required = false, .locked = true, .value = 60.0},
    };
    void *storage = malloc(edge_param_lock_storage_size());
    assert_non_null(storage);
    bool authorized = false;
    edge_param_unlock_port_t port = {.authorize_unlock = authorize_yes, .ctx = &authorized};
    edge_param_lock_t *lock =
        edge_param_lock_init_in(storage, edge_param_lock_storage_size(), descs, 3, &port);
    assert_non_null(lock);

    bool reboot = true;
    assert_int_equal(edge_param_lock_set(lock, "anti_backflow_kw", 12.5, &reboot), 0);
    assert_false(reboot);
    assert_int_equal(edge_param_lock_set(lock, "overcurrent_a", 80.0, &reboot), 0);
    assert_true(reboot);
    /* Range, increment, unknown, pre-locked descriptor. */
    assert_int_equal(edge_param_lock_set(lock, "anti_backflow_kw", 100.5, NULL), -3);
    assert_int_equal(edge_param_lock_set(lock, "anti_backflow_kw", 12.3, NULL), -4);
    assert_int_equal(edge_param_lock_set(lock, "nope", 1.0, NULL), -1);
    assert_int_equal(edge_param_lock_set(lock, "fire_temp_c", 65.0, NULL), -2);

    /* Commissioning acceptance: commit locks the whole table. */
    assert_int_equal(param_lock_commit(lock), 0);
    assert_true(edge_param_lock_committed(lock));
    assert_true(descs[0].locked && descs[1].locked && descs[2].locked);
    assert_int_equal(edge_param_lock_set(lock, "anti_backflow_kw", 20.0, NULL), -2);
    double value = 0.0;
    assert_int_equal(edge_param_lock_get(lock, "anti_backflow_kw", &value), 0);
    assert_true(value == 12.5);

    /* Unlock needs authorization; denial leaves the lock latched. */
    assert_int_equal(edge_param_lock_unlock(lock), -2);
    assert_true(edge_param_lock_committed(lock));
    authorized = true;
    assert_int_equal(edge_param_lock_unlock(lock), 0);
    assert_false(edge_param_lock_committed(lock));
    assert_int_equal(edge_param_lock_set(lock, "anti_backflow_kw", 20.0, NULL), 0);
    free(storage);
}

static void test_param_lock_rejects_bad_table_and_no_port(void **state) {
    (void)state;
    edge_param_desc_t bad[] = {
        {.name = "x", .unit = "A", .min = 10.0, .max = 1.0, .increment = 0.0,
         .reboot_required = false, .locked = false, .value = 5.0},
    };
    void *storage = malloc(edge_param_lock_storage_size());
    assert_non_null(storage);
    assert_null(edge_param_lock_init_in(storage, edge_param_lock_storage_size(), bad, 1, NULL));

    edge_param_desc_t good[] = {
        {.name = "x", .unit = "A", .min = 0.0, .max = 10.0, .increment = 0.0,
         .reboot_required = false, .locked = false, .value = 5.0},
    };
    edge_param_lock_t *lock =
        edge_param_lock_init_in(storage, edge_param_lock_storage_size(), good, 1, NULL);
    assert_non_null(lock);
    assert_int_equal(param_lock_commit(lock), 0);
    /* No unlock port bound: the lock cannot be opened. */
    assert_int_equal(edge_param_lock_unlock(lock), -2);
    assert_int_equal(edge_param_lock_set(lock, "x", 6.0, NULL), -2);
    free(storage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_concurrent_votes_strict_order),
        cmocka_unit_test(test_hold_debounce),
        cmocka_unit_test(test_same_level_revote_never_shortens_hold),
        cmocka_unit_test(test_infeasible_fallback),
        cmocka_unit_test(test_all_source_adapters),
        cmocka_unit_test(test_param_lock_commit_guards_writes),
        cmocka_unit_test(test_param_lock_rejects_bad_table_and_no_port),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
