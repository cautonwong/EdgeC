/**
 * @file test_iems_strategy_exec.c
 * @brief Behavior tests for the pure strategy-execution bridge (P2-04a-s1).
 *
 * Expected values come from the ticket's five-column spec (P2-04a-s1), not
 * from a run of the implementation:
 *   - decision order: read ok -> fresh -> !have_last -> deadband > -> heartbeat >=
 *   - deadband is strict: |value - last| > deadband writes.
 *     last 50, deadband 0.4: 50.4 - 50 = 0.3999999999999986 -> no write;
 *     50.41 - 50 = 0.4099999999999966 -> write.
 *   - stale is strict: now - ts > stale_after_ms is stale; == is fresh.
 *   - heartbeat is inclusive: now - last_write >= heartbeat_ms writes;
 *     one millisecond earlier does not.
 * A1 originally said "50.5 with deadband 0.4 does not write", which contradicts
 * the rule above (50.5 - 50 = 0.5 > 0.4). The ticket was corrected during the
 * night to the exact boundary 50.5 with deadband 0.5 (no write); the boundary
 * cases below follow that corrected rule.
 *
 * The write port sees bus_id/slave_id/device_id/dest/proto/value exactly as
 * configured, so the assertions check what a real device command gets.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_strategy_exec.h"

#define APP_BASE 1000u
#define EPS 1e-12

typedef struct {
    int bus_id;
    uint32_t slave_id;
    uint32_t device_id;
    uint32_t tag;
    double value;
    char proto[IEMS_STRATEGY_EXEC_PROTO_MAX];
} write_record_t;

typedef struct {
    iems_strategy_exec_io_status_t read_rc;
    iems_strategy_exec_io_status_t write_rc;
    double read_value;
    uint64_t read_ts;
    int reads;
    int writes;
    write_record_t rec[IEMS_STRATEGY_EXEC_MAX_MAPS];
} fake_io_t;

static iems_strategy_exec_io_status_t fake_read(void *ctx, iems_app_point_handle_t source,
                                                double *value, uint64_t *sample_ts_ms) {
    fake_io_t *fake = (fake_io_t *)ctx;
    (void)source;
    fake->reads++;
    *value = fake->read_value;
    *sample_ts_ms = fake->read_ts;
    return fake->read_rc;
}

static iems_strategy_exec_io_status_t fake_write(void *ctx,
                                                 const iems_strategy_exec_map_t *map,
                                                 double value) {
    fake_io_t *fake = (fake_io_t *)ctx;
    write_record_t *rec = &fake->rec[fake->writes % IEMS_STRATEGY_EXEC_MAX_MAPS];
    memset(rec, 0, sizeof(*rec));
    rec->bus_id = map->bus_id;
    rec->slave_id = map->slave_id;
    rec->device_id = map->device_id;
    rec->tag = map->dest.value;
    rec->value = value;
    snprintf(rec->proto, sizeof(rec->proto), "%s", map->proto);
    fake->writes++;
    return fake->write_rc;
}

static iems_strategy_exec_map_t map_at(uint32_t source, uint32_t dest, double deadband,
                                       uint64_t heartbeat_ms) {
    return (iems_strategy_exec_map_t){
        .source = {.value = source},
        .dest = {.value = dest},
        .bus_id = 1,
        .slave_id = 2,
        .device_id = 3,
        .proto = "modbus",
        .deadband = deadband,
        .heartbeat_ms = heartbeat_ms,
    };
}

static iems_strategy_exec_config_t make_cfg(fake_io_t *fake, iems_strategy_exec_map_t *maps,
                                            size_t map_count, uint64_t stale_after_ms) {
    iems_strategy_exec_config_t cfg = {0};
    cfg.app_base = APP_BASE;
    cfg.stale_after_ms = stale_after_ms;
    cfg.io.ctx = fake;
    cfg.io.read_app_point = fake_read;
    cfg.io.write_product = fake_write;
    cfg.maps = maps;
    cfg.map_count = map_count;
    return cfg;
}

static iems_strategy_exec_t *must_create(iems_strategy_exec_storage_t *storage,
                                         iems_strategy_exec_config_t *cfg) {
    const char *error = NULL;
    iems_strategy_exec_t *exec = iems_strategy_exec_create_in(storage, cfg, &error);
    assert_non_null(exec);
    assert_null(error);
    return exec;
}

static const char *status_name(iems_strategy_exec_status_t status) {
    switch (status) {
    case IEMS_STRATEGY_EXEC_WROTE: return "WROTE";
    case IEMS_STRATEGY_EXEC_SKIPPED_STALE: return "SKIPPED_STALE";
    case IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND: return "SKIPPED_DEADBAND";
    case IEMS_STRATEGY_EXEC_DENIED: return "DENIED";
    case IEMS_STRATEGY_EXEC_FAILED: return "FAILED";
    }
    return "?";
}

/* One tick plus the per-tick log the ticket asks for: (now, source value,
 * decision, value handed to the port / port return). */
static int tick_log(iems_strategy_exec_t *exec, fake_io_t *fake, uint64_t now_ms,
                    iems_strategy_exec_result_t *out) {
    int writes_before = fake->writes;
    int rc = iems_strategy_exec_tick(exec, now_ms, out);
    printf("tick now=%llu src=%.6f -> %s value=%.6f wrote=%d port_rc=%d\n",
           (unsigned long long)now_ms, fake->read_value,
           rc == 0 ? status_name(out->map[0].status) : "RC_ERROR", out->map[0].value,
           fake->writes - writes_before, (int)fake->write_rc);
    return rc;
}

static const write_record_t *last_write(const fake_io_t *fake) {
    return &fake->rec[(fake->writes - 1) % IEMS_STRATEGY_EXEC_MAX_MAPS];
}

/* A1: one map, source 100, dest 7; write field passthrough and the strict
 * deadband boundaries from the rule. */
static void test_a1_basic_write_and_deadband_boundary(void **state) {
    (void)state;
    fake_io_t fake = {.read_rc = IEMS_STRATEGY_EXEC_IO_OK,
                      .write_rc = IEMS_STRATEGY_EXEC_IO_OK};
    iems_strategy_exec_map_t maps[1] = {map_at(APP_BASE + 100, 7, 0.4, 0)};
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 0);
    iems_strategy_exec_storage_t storage;
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);
    iems_strategy_exec_result_t out;

    fake.read_value = 50.0;
    fake.read_ts = 1000;
    assert_int_equal(tick_log(exec, &fake, 1000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_float_equal(out.map[0].value, 50.0, EPS);
    assert_int_equal(out.wrote, 1);
    assert_int_equal(fake.writes, 1);
    assert_int_equal(last_write(&fake)->bus_id, 1);
    assert_int_equal(last_write(&fake)->slave_id, 2);
    assert_int_equal(last_write(&fake)->device_id, 3);
    assert_int_equal(last_write(&fake)->tag, 7);
    assert_float_equal(last_write(&fake)->value, 50.0, EPS);
    assert_string_equal(last_write(&fake)->proto, "modbus");

    /* Same value again: no write. */
    assert_int_equal(tick_log(exec, &fake, 1001, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(out.deadband, 1);
    assert_int_equal(fake.writes, 1);

    /* Difference exactly the deadband (in double: slightly below 0.4): no write. */
    fake.read_value = 50.4;
    assert_int_equal(tick_log(exec, &fake, 1002, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, 1);

    /* One step beyond the deadband: write the new sample. */
    fake.read_value = 50.41;
    assert_int_equal(tick_log(exec, &fake, 1003, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_float_equal(out.map[0].value, 50.41, EPS);
    assert_int_equal(fake.writes, 2);
    assert_float_equal(last_write(&fake)->value, 50.41, EPS);

    /* The band is absolute: a negative move of the same size writes as well. */
    fake.read_value = 50.0;
    assert_int_equal(tick_log(exec, &fake, 1004, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, 3);

    /* Repeated sample after the write: filtered again. */
    assert_int_equal(tick_log(exec, &fake, 1005, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, 3);

    /* Exact-representable equality (deadband 0.5, last 50.0, value 50.5):
     * |diff| == deadband, so the strict > must not write. One ulp above writes.
     * This is the boundary that separates > from >= without float rounding. */
    iems_strategy_exec_map_t exact_maps[1] = {map_at(APP_BASE + 100, 8, 0.5, 0)};
    iems_strategy_exec_config_t exact_cfg = make_cfg(&fake, exact_maps, 1, 0);
    iems_strategy_exec_storage_t exact_storage;
    iems_strategy_exec_t *exact = must_create(&exact_storage, &exact_cfg);
    fake.read_value = 50.0;
    assert_int_equal(tick_log(exact, &fake, 2000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    fake.read_value = 50.5;
    assert_int_equal(tick_log(exact, &fake, 2001, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    int writes_before_exact = fake.writes;
    fake.read_value = nextafter(50.5, 51.0);
    assert_int_equal(tick_log(exact, &fake, 2002, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, writes_before_exact + 1);
    iems_strategy_exec_destroy(exact);

    iems_strategy_exec_destroy(exec);
}

/* A2: non-OK reads and timestamp freshness, including the exact boundary and
 * the stale_after_ms == 0 "trust the port" mode. */
static void test_a2_stale_missing_and_timestamp_bounds(void **state) {
    (void)state;
    fake_io_t fake = {.write_rc = IEMS_STRATEGY_EXEC_IO_OK};
    iems_strategy_exec_map_t maps[1] = {map_at(APP_BASE + 100, 7, 0.0, 0)};
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 1000);
    iems_strategy_exec_storage_t storage;
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);
    iems_strategy_exec_result_t out;

    /* Missing sample: never synthesise a value. */
    fake.read_rc = IEMS_STRATEGY_EXEC_IO_FAILED;
    fake.read_value = 123.0;
    fake.read_ts = 5000;
    assert_int_equal(tick_log(exec, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_STALE);
    assert_float_equal(out.map[0].value, 0.0, EPS);
    assert_int_equal(out.stale, 1);
    assert_int_equal(fake.writes, 0);

    fake.read_rc = IEMS_STRATEGY_EXEC_IO_DENIED;
    assert_int_equal(tick_log(exec, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_STALE);
    assert_int_equal(out.stale, 1);
    assert_int_equal(fake.writes, 0);

    /* Too old: now - ts = 1001 > 1000. */
    fake.read_rc = IEMS_STRATEGY_EXEC_IO_OK;
    fake.read_value = 10.0;
    fake.read_ts = 3999;
    assert_int_equal(tick_log(exec, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_STALE);
    assert_float_equal(out.map[0].value, 10.0, EPS);
    assert_int_equal(fake.writes, 0);

    /* Future timestamp: now < ts. */
    fake.read_ts = 5001;
    assert_int_equal(tick_log(exec, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_STALE);
    assert_int_equal(fake.writes, 0);

    /* Exact boundary: now - ts == 1000 is still fresh. */
    fake.read_ts = 4000;
    assert_int_equal(tick_log(exec, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_float_equal(out.map[0].value, 10.0, EPS);
    assert_int_equal(fake.writes, 1);

    /* A changed value is still rejected while the sample is stale. */
    fake.read_value = 20.0;
    fake.read_ts = 3999;
    assert_int_equal(tick_log(exec, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_STALE);
    assert_int_equal(fake.writes, 1);

    fake.read_ts = 4000;
    assert_int_equal(tick_log(exec, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, 2);

    /* stale_after_ms == 0: timestamps are trusted as-is. */
    iems_strategy_exec_map_t trust_maps[1] = {map_at(APP_BASE + 100, 8, 0.0, 0)};
    iems_strategy_exec_config_t trust_cfg = make_cfg(&fake, trust_maps, 1, 0);
    iems_strategy_exec_storage_t trust_storage;
    iems_strategy_exec_t *trust = must_create(&trust_storage, &trust_cfg);

    fake.read_value = 30.0;
    fake.read_ts = 1; /* far in the past */
    assert_int_equal(tick_log(trust, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);

    fake.read_value = 31.0;
    fake.read_ts = 9999999999ULL; /* far in the future */
    assert_int_equal(tick_log(trust, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);

    /* Trusted-sample dedupe still applies. */
    fake.read_ts = 0;
    assert_int_equal(tick_log(trust, &fake, 5000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);

    iems_strategy_exec_destroy(trust);
    iems_strategy_exec_destroy(exec);
}

/* A3: an explicit 0 from the app is a command, not missing data. */
static void test_a3_first_tick_explicit_zero(void **state) {
    (void)state;
    fake_io_t fake = {.read_rc = IEMS_STRATEGY_EXEC_IO_OK,
                      .write_rc = IEMS_STRATEGY_EXEC_IO_OK};
    iems_strategy_exec_map_t maps[1] = {map_at(APP_BASE + 100, 7, 0.4, 0)};
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 0);
    iems_strategy_exec_storage_t storage;
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);
    iems_strategy_exec_result_t out;

    fake.read_value = 0.0;
    fake.read_ts = 100;
    assert_int_equal(tick_log(exec, &fake, 100, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_float_equal(out.map[0].value, 0.0, EPS);
    assert_int_equal(fake.writes, 1);
    assert_float_equal(last_write(&fake)->value, 0.0, EPS);
    assert_int_equal(last_write(&fake)->tag, 7);

    /* Same zero again is filtered by the deadband. */
    assert_int_equal(tick_log(exec, &fake, 101, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, 1);

    iems_strategy_exec_destroy(exec);
}

/* A4: heartbeat is inclusive at the boundary and restarts after each write. */
static void test_a4_heartbeat_boundary(void **state) {
    (void)state;
    fake_io_t fake = {.read_rc = IEMS_STRATEGY_EXEC_IO_OK,
                      .write_rc = IEMS_STRATEGY_EXEC_IO_OK};
    iems_strategy_exec_map_t maps[1] = {map_at(APP_BASE + 100, 7, 0.0, 5000)};
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 0);
    iems_strategy_exec_storage_t storage;
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);
    iems_strategy_exec_result_t out;

    fake.read_value = 42.0;
    fake.read_ts = 1000;
    assert_int_equal(tick_log(exec, &fake, 1000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, 1);

    /* A backward caller clock must not underflow the heartbeat subtraction
     * into a spurious write. */
    fake.read_ts = 500;
    assert_int_equal(tick_log(exec, &fake, 500, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, 1);

    /* 4999 ms after the write: not yet. */
    fake.read_ts = 5999;
    assert_int_equal(tick_log(exec, &fake, 5999, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, 1);

    /* Exactly 5000 ms: heartbeat write, same value. */
    fake.read_ts = 6000;
    assert_int_equal(tick_log(exec, &fake, 6000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_float_equal(out.map[0].value, 42.0, EPS);
    assert_int_equal(fake.writes, 2);

    /* Timer restarted at 6000: 4999 ms later still skips, 5000 writes. */
    fake.read_ts = 10999;
    assert_int_equal(tick_log(exec, &fake, 10999, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, 2);

    fake.read_ts = 11000;
    assert_int_equal(tick_log(exec, &fake, 11000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, 3);

    iems_strategy_exec_destroy(exec);
}

static void expect_create_fails(iems_strategy_exec_config_t *cfg, const char *code) {
    iems_strategy_exec_storage_t storage;
    const char *error = NULL;
    assert_null(iems_strategy_exec_create_in(&storage, cfg, &error));
    assert_non_null(error);
    assert_string_equal(error, code);
    /* The code is stable across calls on the same config. */
    const char *again = NULL;
    assert_null(iems_strategy_exec_create_in(&storage, cfg, &again));
    assert_string_equal(again, code);
}

/* A5: every rejected field fails create with NULL, a stable error string and
 * no instance; a valid multi-map config that reuses one source still works. */
static void test_a5_create_rejects_invalid_configs(void **state) {
    (void)state;
    fake_io_t fake = {.read_rc = IEMS_STRATEGY_EXEC_IO_OK,
                      .write_rc = IEMS_STRATEGY_EXEC_IO_OK};
    iems_strategy_exec_storage_t storage;
    const char *error = NULL;

    iems_strategy_exec_map_t maps[9];
    for (size_t i = 0; i < 9; i++) {
        maps[i] = map_at(APP_BASE + 100, (uint32_t)(7 + i), 0.0, 0);
    }
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 0);

    /* Sanity: the base config is valid. */
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);
    iems_strategy_exec_destroy(exec);
    exec = must_create(&storage, &cfg); /* storage is reusable after destroy */
    iems_strategy_exec_destroy(exec);

    assert_null(iems_strategy_exec_create_in(NULL, &cfg, &error));
    assert_string_equal(error, "config");

    error = NULL;
    assert_null(iems_strategy_exec_create_in(&storage, NULL, &error));
    assert_string_equal(error, "config");

    iems_strategy_exec_config_t bad = cfg;
    bad.maps = NULL;
    expect_create_fails(&bad, "maps");

    bad = cfg;
    bad.map_count = 0;
    expect_create_fails(&bad, "map_count");

    bad = cfg;
    bad.map_count = 9;
    expect_create_fails(&bad, "map_count");

    bad = cfg;
    bad.io.read_app_point = NULL;
    expect_create_fails(&bad, "io");

    bad = cfg;
    bad.io.write_product = NULL;
    expect_create_fails(&bad, "io");

    /* Source must be an app point (>= app_base). */
    iems_strategy_exec_map_t one[1] = {map_at(APP_BASE - 1, 7, 0.0, 0)};
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "source");

    /* Dest must be a product tag: 0 < dest < app_base. */
    one[0] = map_at(APP_BASE + 100, 0, 0.0, 0);
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "dest");

    one[0] = map_at(APP_BASE + 100, APP_BASE, 0.0, 0);
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "dest");

    /* One dest cannot have two command sources. */
    iems_strategy_exec_map_t dup[2] = {map_at(APP_BASE + 100, 7, 0.0, 0),
                                       map_at(APP_BASE + 101, 7, 0.0, 0)};
    bad = make_cfg(&fake, dup, 2, 0);
    expect_create_fails(&bad, "dest_duplicate");

    /* proto NULL, empty, or 16 chars (max is 15). */
    one[0] = map_at(APP_BASE + 100, 7, 0.0, 0);
    one[0].proto = NULL;
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "proto");

    one[0] = map_at(APP_BASE + 100, 7, 0.0, 0);
    one[0].proto = "";
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "proto");

    one[0] = map_at(APP_BASE + 100, 7, 0.0, 0);
    one[0].proto = "0123456789abcdef"; /* 16 chars */
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "proto");

    /* deadband negative, NaN or infinite. */
    one[0] = map_at(APP_BASE + 100, 7, -0.1, 0);
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "deadband");

    one[0] = map_at(APP_BASE + 100, 7, NAN, 0);
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "deadband");

    one[0] = map_at(APP_BASE + 100, 7, INFINITY, 0);
    bad = make_cfg(&fake, one, 1, 0);
    expect_create_fails(&bad, "deadband");

    /* out_error is optional. */
    assert_null(iems_strategy_exec_create_in(&storage, &bad, NULL));

    /* Valid edge values: 15-char proto, dest app_base-1, one source reused
     * by two maps with distinct dests. */
    iems_strategy_exec_map_t ok[2] = {map_at(APP_BASE + 100, APP_BASE - 1, 0.0, 0),
                                      map_at(APP_BASE + 100, 8, 0.0, 0)};
    ok[0].proto = "0123456789abcde"; /* 15 chars */
    iems_strategy_exec_config_t ok_cfg = make_cfg(&fake, ok, 2, 0);
    error = "sentinel";
    exec = iems_strategy_exec_create_in(&storage, &ok_cfg, &error);
    assert_non_null(exec);
    assert_null(error);

    iems_strategy_exec_result_t out;
    fake.read_value = 12.0;
    fake.read_ts = 1;
    assert_int_equal(iems_strategy_exec_tick(exec, 1, &out), 0);
    assert_int_equal(out.wrote, 2);
    assert_int_equal(fake.writes, 2);
    assert_int_equal(fake.rec[0].tag, APP_BASE - 1);
    assert_int_equal(fake.rec[1].tag, 8);
    assert_string_equal(fake.rec[0].proto, "0123456789abcde");
    iems_strategy_exec_destroy(exec);
}

/* A6: DENIED suppresses the same-value retry until the value changes or the
 * heartbeat elapses; FAILED retries on the next tick; success updates last. */
static void test_a6_denied_vs_failed_retry(void **state) {
    (void)state;
    fake_io_t fake = {.read_rc = IEMS_STRATEGY_EXEC_IO_OK};
    iems_strategy_exec_map_t maps[1] = {map_at(APP_BASE + 100, 7, 0.0, 0)};
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 0);
    iems_strategy_exec_storage_t storage;
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);
    iems_strategy_exec_result_t out;

    fake.read_value = 60.0;
    fake.read_ts = 100;
    fake.write_rc = IEMS_STRATEGY_EXEC_IO_DENIED;
    assert_int_equal(tick_log(exec, &fake, 100, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_DENIED);
    assert_int_equal(out.denied, 1);
    assert_int_equal(fake.writes, 1);

    /* Same value, no heartbeat: DENIED held it, so no retry. */
    fake.write_rc = IEMS_STRATEGY_EXEC_IO_OK;
    fake.read_ts = 101;
    assert_int_equal(tick_log(exec, &fake, 101, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, 1);

    /* A changed value retries and succeeds; last updates. */
    fake.read_value = 61.0;
    fake.read_ts = 102;
    assert_int_equal(tick_log(exec, &fake, 102, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, 2);
    assert_float_equal(last_write(&fake)->value, 61.0, EPS);

    fake.read_ts = 103;
    assert_int_equal(tick_log(exec, &fake, 103, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);

    /* FAILED leaves the last state alone: the same value retries next tick. */
    fake.read_value = 62.0;
    fake.read_ts = 104;
    fake.write_rc = IEMS_STRATEGY_EXEC_IO_FAILED;
    assert_int_equal(tick_log(exec, &fake, 104, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_FAILED);
    assert_int_equal(out.failed, 1);
    assert_int_equal(fake.writes, 3);

    fake.write_rc = IEMS_STRATEGY_EXEC_IO_OK;
    fake.read_ts = 105;
    assert_int_equal(tick_log(exec, &fake, 105, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, 4);
    assert_float_equal(last_write(&fake)->value, 62.0, EPS);

    /* Heartbeat restarts from a DENIED attempt too: at 499 ms the same value
     * still skips, at 500 ms it is retried. If DENIED had not updated
     * last_write_ms, 1499 - 0 >= 500 would have written at 1499. */
    iems_strategy_exec_map_t hb_maps[1] = {map_at(APP_BASE + 100, 9, 0.0, 500)};
    iems_strategy_exec_config_t hb_cfg = make_cfg(&fake, hb_maps, 1, 0);
    iems_strategy_exec_storage_t hb_storage;
    iems_strategy_exec_t *hb = must_create(&hb_storage, &hb_cfg);

    fake.read_value = 55.0;
    fake.read_ts = 1000;
    fake.write_rc = IEMS_STRATEGY_EXEC_IO_DENIED;
    assert_int_equal(tick_log(hb, &fake, 1000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_DENIED);

    int writes_before = fake.writes;
    fake.write_rc = IEMS_STRATEGY_EXEC_IO_OK;
    fake.read_ts = 1499;
    assert_int_equal(tick_log(hb, &fake, 1499, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(fake.writes, writes_before);

    fake.read_ts = 1500;
    assert_int_equal(tick_log(hb, &fake, 1500, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, writes_before + 1);

    iems_strategy_exec_destroy(hb);
    iems_strategy_exec_destroy(exec);
}

/* A7: 10k random ticks against an oracle written from the spec's decision
 * table. The oracle keeps its own last_value/last_write_ms/have_last and is
 * never fed from the bridge's internals, only from the same inputs. */
typedef struct {
    double last_value;
    uint64_t last_write_ms;
    bool have_last;
} oracle_state_t;

typedef struct {
    double deadband;
    uint64_t heartbeat_ms;
    uint64_t stale_after_ms;
} oracle_cfg_t;

static iems_strategy_exec_status_t oracle_step(const oracle_cfg_t *cfg, oracle_state_t *state,
                                               uint64_t now_ms, double value,
                                               uint64_t sample_ts_ms, bool read_ok,
                                               iems_strategy_exec_io_status_t write_rc) {
    if (!read_ok) return IEMS_STRATEGY_EXEC_SKIPPED_STALE;
    if (cfg->stale_after_ms > 0 &&
        (now_ms < sample_ts_ms || now_ms - sample_ts_ms > cfg->stale_after_ms)) {
        return IEMS_STRATEGY_EXEC_SKIPPED_STALE;
    }
    bool write;
    if (!state->have_last) {
        write = true;
    } else if (fabs(value - state->last_value) > cfg->deadband) {
        write = true;
    } else if (cfg->heartbeat_ms > 0 && now_ms - state->last_write_ms >= cfg->heartbeat_ms) {
        write = true;
    } else {
        write = false;
    }
    if (!write) return IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND;
    if (write_rc == IEMS_STRATEGY_EXEC_IO_OK) {
        state->last_value = value;
        state->last_write_ms = now_ms;
        state->have_last = true;
        return IEMS_STRATEGY_EXEC_WROTE;
    }
    if (write_rc == IEMS_STRATEGY_EXEC_IO_DENIED) {
        state->last_value = value;
        state->last_write_ms = now_ms;
        state->have_last = true;
        return IEMS_STRATEGY_EXEC_DENIED;
    }
    return IEMS_STRATEGY_EXEC_FAILED;
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

static void test_a7_property_oracle(void **state) {
    (void)state;
    static const oracle_cfg_t oracle_cfgs[3] = {
        {.deadband = 0.0, .heartbeat_ms = 0, .stale_after_ms = 0},
        {.deadband = 0.1, .heartbeat_ms = 500, .stale_after_ms = 1000},
        {.deadband = 0.5, .heartbeat_ms = 0, .stale_after_ms = 500},
    };
    fake_io_t fake = {0};
    iems_strategy_exec_storage_t storages[3];
    iems_strategy_exec_map_t maps[3][1];
    iems_strategy_exec_config_t cfgs[3];
    iems_strategy_exec_t *execs[3];
    oracle_state_t oracle_states[3] = {0};
    for (size_t i = 0; i < 3; i++) {
        maps[i][0] = map_at(APP_BASE + 200, (uint32_t)(1 + i), oracle_cfgs[i].deadband,
                            oracle_cfgs[i].heartbeat_ms);
        cfgs[i] = make_cfg(&fake, maps[i], 1, oracle_cfgs[i].stale_after_ms);
        execs[i] = must_create(&storages[i], &cfgs[i]);
    }

    uint64_t now = 0;
    for (int i = 0; i < 10000; i++) {
        size_t b = rng_next() % 3;
        now += rng_next() % 2000;

        /* 0.01 grid over [-100, 100]. */
        double value = (double)((int64_t)(rng_next() % 20001) - 10000) / 100.0;

        uint64_t pick = rng_next() % 10;
        uint64_t ts;
        if (pick < 7) {
            ts = now;
        } else if (pick < 9) {
            uint64_t delta = rng_next() % 1500;
            ts = now > delta ? now - delta : 0;
        } else {
            ts = now + (rng_next() % 50);
        }

        bool read_ok = rng_next() % 10 != 0;
        iems_strategy_exec_io_status_t read_rc = IEMS_STRATEGY_EXEC_IO_OK;
        if (!read_ok) {
            read_rc = (rng_next() % 2) ? IEMS_STRATEGY_EXEC_IO_DENIED
                                       : IEMS_STRATEGY_EXEC_IO_FAILED;
        }
        uint64_t w = rng_next() % 10;
        iems_strategy_exec_io_status_t write_rc = w < 7   ? IEMS_STRATEGY_EXEC_IO_OK
                                                  : w < 9 ? IEMS_STRATEGY_EXEC_IO_DENIED
                                                          : IEMS_STRATEGY_EXEC_IO_FAILED;

        fake.read_rc = read_rc;
        fake.read_value = value;
        fake.read_ts = ts;
        fake.write_rc = write_rc;
        int writes_before = fake.writes;

        iems_strategy_exec_result_t out;
        assert_int_equal(iems_strategy_exec_tick(execs[b], now, &out), 0);

        iems_strategy_exec_status_t expected =
            oracle_step(&oracle_cfgs[b], &oracle_states[b], now, value, ts, read_ok, write_rc);
        assert_int_equal(out.map[0].status, expected);
        assert_int_equal(out.wrote, expected == IEMS_STRATEGY_EXEC_WROTE);
        assert_int_equal(out.denied, expected == IEMS_STRATEGY_EXEC_DENIED);
        assert_int_equal(out.failed, expected == IEMS_STRATEGY_EXEC_FAILED);
        assert_int_equal(out.stale, expected == IEMS_STRATEGY_EXEC_SKIPPED_STALE);
        assert_int_equal(out.deadband, expected == IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
        assert_int_equal(out.wrote + out.denied + out.failed + out.stale + out.deadband, 1);

        bool attempted = expected == IEMS_STRATEGY_EXEC_WROTE ||
                         expected == IEMS_STRATEGY_EXEC_DENIED ||
                         expected == IEMS_STRATEGY_EXEC_FAILED;
        assert_int_equal(fake.writes - writes_before, attempted ? 1 : 0);
        if (attempted) {
            assert_float_equal(last_write(&fake)->value, value, EPS);
        }
        if (read_ok) {
            assert_float_equal(out.map[0].value, value, EPS);
        } else {
            assert_float_equal(out.map[0].value, 0.0, EPS);
        }
    }

    printf("property oracle: 10000 ticks, 0 counterexamples\n");
    for (size_t i = 0; i < 3; i++) iems_strategy_exec_destroy(execs[i]);
}

static void test_tick_argument_errors(void **state) {
    (void)state;
    fake_io_t fake = {.read_rc = IEMS_STRATEGY_EXEC_IO_OK,
                      .write_rc = IEMS_STRATEGY_EXEC_IO_OK};
    iems_strategy_exec_map_t maps[1] = {map_at(APP_BASE + 100, 7, 0.0, 0)};
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 0);
    iems_strategy_exec_storage_t storage;
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);
    iems_strategy_exec_result_t out;

    assert_int_equal(iems_strategy_exec_tick(NULL, 0, &out), -1);
    assert_int_equal(iems_strategy_exec_tick(exec, 0, NULL), -1);

    iems_strategy_exec_destroy(NULL);
    iems_strategy_exec_destroy(exec);
}

static void test_create_copies_maps_and_proto(void **state) {
    (void)state;
    fake_io_t fake = {.read_rc = IEMS_STRATEGY_EXEC_IO_OK,
                      .write_rc = IEMS_STRATEGY_EXEC_IO_OK};
    char proto[] = "modbus";
    iems_strategy_exec_map_t maps[1] = {map_at(APP_BASE + 100, 7, 0.0, 0)};
    maps[0].proto = proto;
    iems_strategy_exec_config_t cfg = make_cfg(&fake, maps, 1, 0);
    iems_strategy_exec_storage_t storage;
    iems_strategy_exec_t *exec = must_create(&storage, &cfg);

    /* The caller's map and proto buffer are mutable after create; the bridge
     * must keep its own copy, not the caller's pointers. */
    maps[0] = map_at(APP_BASE + 200, 8, 0.0, 0);
    memset(proto, 'x', sizeof(proto) - 1);

    fake.read_value = 42.5;
    fake.read_ts = 1000;
    iems_strategy_exec_result_t out;
    assert_int_equal(iems_strategy_exec_tick(exec, 1000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(fake.writes, 1);
    assert_int_equal(fake.rec[0].bus_id, 1);
    assert_int_equal(fake.rec[0].slave_id, 2);
    assert_int_equal(fake.rec[0].device_id, 3);
    assert_int_equal(fake.rec[0].tag, 7);
    assert_string_equal(fake.rec[0].proto, "modbus");
    assert_float_equal(fake.rec[0].value, 42.5, EPS);

    iems_strategy_exec_destroy(exec);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_basic_write_and_deadband_boundary),
        cmocka_unit_test(test_a2_stale_missing_and_timestamp_bounds),
        cmocka_unit_test(test_a3_first_tick_explicit_zero),
        cmocka_unit_test(test_a4_heartbeat_boundary),
        cmocka_unit_test(test_a5_create_rejects_invalid_configs),
        cmocka_unit_test(test_a6_denied_vs_failed_retry),
        cmocka_unit_test(test_a7_property_oracle),
        cmocka_unit_test(test_create_copies_maps_and_proto),
        cmocka_unit_test(test_tick_argument_errors),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
