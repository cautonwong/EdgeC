/**
 * @file test_iems_app_observe.c
 * @brief P5-03b c10-observe: observe-only beat, read adapter and zero writes.
 *
 * Expected values come from the ticket five-column spec and the c10a sample
 * contract, never from a run of this implementation. Hand calculations:
 *
 * A1: grid 10000 W * 0.001 = 10 kW; pv 2000 W * 0.001 = 2 kW; batt -3.0 kW
 *   * 1.0 = -3 kW; soc 50 * 1.0 = 50; load = 10 + 2 - 3 - 0 = 9 kW. (The
 *   ticket's prose says "batt=-3000 kW"; with the 4003 scale 1.0 that cannot
 *   produce the ticket's own p_load 9.0, so the spec formula wins.)
 * A2: log at t=1000 (first) and t=2000 (2000-1000 >= 1000); t=1500 and 2500
 *   are 500 ms after the previous log.
 * A4: age 4000 > max_age 3000 fails; age 2999 passes.
 * A5: a direct host step at 5000 makes the later observe tick at 1000
 *   non-monotonic; 6000 is accepted again. Repeating 6000 is the observe
 *   BAD_INPUT guard (no counters, no host call).
 */

#include <cmocka.h>
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "datahub.h"
#include "datahub_priv.h"
#include "iems_app_observe.h"
#include "iems_microgrid_coordinator.h"
#include "iems_strategy_host.h"
#include "iems_strategy_samples.h"
#include "latest_value_fixture.h"
#include "iems_driver_adapter.h"
#include "pipe_msg.h"

#define EPS 1e-9
#define GRID_TAG 1003u
#define PV_TAG 8001u
#define BATT_TAG 4003u
#define SOC_TAG 4001u
#define GRID_Q_TAG 1005u
#define GRID_S_TAG 1006u
#define SENTINEL_TAG 8005u

typedef struct {
    double grid, pv, batt, soc, q, s;
    uint32_t fail_tag; /* 0 = no failure */
    uint8_t quality;
    uint64_t ts_ms;
    int reads;
} fake_port_t;

/* C2a: deterministic EV/PCS producer. No clock, allocation or randomness, so
 * equal state yields equal snapshots. One PCS row is served when pcs callbacks
 * are wired; ev_valid/pcs_valid model missing data without inventing a 0. */
typedef struct {
    double p_ev_kw;
    double pcs_p_kw;
    double pcs_p_max_kw;
    double pcs_weight;
    uint64_t ts_ms;
    bool ev_valid;
    int ev_rc;
    bool pcs_valid;
    bool pcs_online;
    int pcs_rc;
    int ev_reads;
    int pcs_reads;
} fake_ev_t;

static int fake_ev_read(void *ctx, iems_ev_power_snapshot_t *out) {
    fake_ev_t *f = (fake_ev_t *)ctx;
    f->ev_reads++;
    if (f->ev_rc != 0) return f->ev_rc;
    *out = (iems_ev_power_snapshot_t){
        .p_ev_kw = f->p_ev_kw, .ts_ms = f->ts_ms, .valid = f->ev_valid};
    return 0;
}

static int fake_ev_read_pcs(void *ctx, iems_pcs_snapshot_t *out, size_t cap, size_t *out_count) {
    fake_ev_t *f = (fake_ev_t *)ctx;
    f->pcs_reads++;
    if (f->pcs_rc != 0) return f->pcs_rc;
    if (cap < 1u) return -1;
    out[0] = (iems_pcs_snapshot_t){
        .pcs_id = 1u,
        .p_kw = f->pcs_p_kw,
        .p_max_kw = f->pcs_p_max_kw,
        .weight = f->pcs_weight,
        .online = f->pcs_online,
        .ts_ms = f->ts_ms,
        .valid = f->pcs_valid};
    *out_count = 1u;
    return 0;
}

static iems_ev_input_port_t fake_ev_port(fake_ev_t *f) {
    return (iems_ev_input_port_t){
        .ctx = f, .read_ev_power = fake_ev_read, .read_pcs = fake_ev_read_pcs};
}

static int fake_read(void *ctx, uint32_t tag_id, iems_sample_raw_t *out) {
    fake_port_t *f = (fake_port_t *)ctx;
    f->reads++;
    if (f->fail_tag != 0u && tag_id == f->fail_tag) return -1;
    double value = 0.0;
    if (tag_id == GRID_TAG) value = f->grid;
    else if (tag_id == PV_TAG) value = f->pv;
    else if (tag_id == BATT_TAG) value = f->batt;
    else if (tag_id == SOC_TAG) value = f->soc;
    else if (tag_id == GRID_Q_TAG) value = f->q;
    else if (tag_id == GRID_S_TAG) value = f->s;
    *out = (iems_sample_raw_t){
        .rc = 0,
        .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
        .tag_id = tag_id,
        .quality = f->quality,
        .ts_ms = f->ts_ms,
        .value = value,
    };
    return 0;
}

typedef struct {
    uv_loop_t loop;
    datahub_t hub;
    char shm_name[64];
    iems_microgrid_coordinator_t coord;
    iems_strategy_host_storage_t host_storage;
    iems_strategy_host_t *host;
    iems_observe_ctx_t obs;
    fake_port_t fake;
    fake_ev_t fake_ev;
    latest_value_fixture_t lv;
} obs_fixture_t;

static int _observe_port_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return iems_tag_map_fn(tag_id, device_id);
}

static int setup(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)calloc(1, sizeof(*f));
    assert_non_null(f);
    assert_int_equal(uv_loop_init(&f->loop), 0);
    snprintf(f->shm_name, sizeof(f->shm_name), "IEMS_OBSERVE_TEST_%d", (int)getpid());
    assert_int_equal(datahub_init(&f->hub, &f->loop, f->shm_name, 64, NULL, 0, NULL),
                     0);
    assert_int_equal(latest_value_fixture_init(&f->lv, 131072, 4096, _observe_port_map, NULL), 0);
    f->fake = (fake_port_t){
        .grid = 10000.0, .pv = 2000.0, .batt = -3.0, .soc = 50.0, .q = 3.0, .s = 10.44};
    iems_coordinator_init(&f->coord, 630.0, 500.0);
    iems_strategy_host_config_t hc = {.coord = &f->coord, .beat_ms = 100u};
    const char *err = NULL;
    f->host = iems_strategy_host_create_in(&f->host_storage, &hc, &err);
    assert_non_null(f->host);
    assert_null(err);
    iems_sample_cfg_t cfg = iems_observe_sample_cfg_default();
    iems_sample_read_port_t port = {.read = fake_read, .ctx = &f->fake};
    assert_int_equal(iems_observe_init(&f->obs, f->host, port, (iems_ev_input_port_t){0}, &cfg),
                     IEMS_OBSERVE_OK);
    *state = f;
    return 0;
}

static void init_with_ev(obs_fixture_t *f) {
    const iems_sample_cfg_t cfg = iems_observe_sample_cfg_default();
    const iems_sample_read_port_t port = {.read = fake_read, .ctx = &f->fake};
    assert_int_equal(iems_observe_init(&f->obs, f->host, port, fake_ev_port(&f->fake_ev), &cfg),
                     IEMS_OBSERVE_OK);
}

static int teardown(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    if (!f) return 0;
    iems_strategy_host_destroy(f->host);
    latest_value_fixture_destroy(&f->lv);
    datahub_destroy(&f->hub);
    while (uv_run(&f->loop, UV_RUN_NOWAIT) != 0) {
    }
    uv_loop_close(&f->loop);
    free(f);
    return 0;
}

static bool output_is_zero(const iems_strategy_host_output_t *out) {
    iems_strategy_host_output_t zero;
    memset(&zero, 0, sizeof(zero));
    return memcmp(out, &zero, sizeof(zero)) == 0;
}

static bool tick_is_zero(const iems_strategy_host_tick_t *tick) {
    iems_strategy_host_tick_t zero;
    memset(&zero, 0, sizeof(zero));
    return memcmp(tick, &zero, sizeof(zero)) == 0;
}

static void test_a1_normal_tick(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    f->fake.ts_ms = 900;
    iems_observe_result_t res;
    memset(&res, 0xAA, sizeof(res));
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res), IEMS_OBSERVE_OK);

    assert_true(res.log_now);
    assert_int_equal(res.sample_status, IEMS_SAMPLES_OK);
    assert_int_equal(res.host_rc, 0);
    assert_float_equal(res.tick.p_grid_kw, 10.0, EPS);
    assert_float_equal(res.tick.p_pv_kw, 2.0, EPS);
    assert_float_equal(res.tick.p_load_kw, 9.0, EPS);
    assert_float_equal(res.tick.soc_pct, 50.0, EPS);
    assert_float_equal(res.tick.p_ev_kw, 0.0, EPS);
    assert_double_equal(res.tick.grid_q_kvar, 3.0, EPS);
    assert_double_equal(res.tick.grid_s_kva, 10.44, EPS);
    assert_double_equal(res.tick.grid_pf, 10.0 / 10.44, EPS);
    assert_int_equal(f->fake.reads, 6);
    assert_true(res.tick.grid_online);
    assert_true(res.tick.all_online);
    assert_true(res.tick.any_pcs_online);
    assert_int_equal(res.tick.now_ms, 1000);
    assert_int_equal(res.tick.minute_of_day, 480);
    assert_int_equal(res.output.ts_ms, 1000);

    assert_int_equal(f->obs.counters.ticks, 1);
    assert_int_equal(f->obs.counters.sample_ok, 1);
    assert_int_equal(f->obs.counters.sample_invalid, 0);
    assert_int_equal(f->obs.counters.host_rejected, 0);
    assert_int_equal(f->obs.counters.logs, 1);
    printf("A1 tick grid=%.3f pv=%.3f load=%.3f soc=%.3f online=%d/%d/%d out_ts=%llu\n",
           res.tick.p_grid_kw, res.tick.p_pv_kw, res.tick.p_load_kw, res.tick.soc_pct,
           (int)res.tick.grid_online, (int)res.tick.all_online, (int)res.tick.any_pcs_online,
           (unsigned long long)res.output.ts_ms);
}

/* D4: the default cfg carries all six tags and the v3 q/s coefficient. */
static void test_default_cfg_six_channels(void **state) {
    (void)state;
    const iems_sample_cfg_t cfg = iems_observe_sample_cfg_default();
    assert_int_equal(cfg.grid_power.tag_id, GRID_TAG);
    assert_int_equal(cfg.pv_power.tag_id, PV_TAG);
    assert_int_equal(cfg.battery_power.tag_id, BATT_TAG);
    assert_int_equal(cfg.battery_soc.tag_id, SOC_TAG);
    assert_int_equal(cfg.grid_reactive_power.tag_id, GRID_Q_TAG);
    assert_int_equal(cfg.grid_apparent_power.tag_id, GRID_S_TAG);
    assert_float_equal(cfg.grid_reactive_power.scale, 1.0, EPS);
    assert_float_equal(cfg.grid_apparent_power.scale, 1.0, EPS);
    assert_false(cfg.grid_reactive_power.invert);
    assert_false(cfg.grid_apparent_power.invert);
    printf("default cfg tags 1003/8001/4003/4001/1005/1006 scales q=%.1f s=%.1f\n",
           cfg.grid_reactive_power.scale, cfg.grid_apparent_power.scale);
}

static void test_a2_log_cadence(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    const uint64_t nows[4] = {1000, 1500, 2000, 2500};
    const bool expect_log[4] = {true, false, true, false};
    iems_observe_result_t res;
    for (int i = 0; i < 4; i++) {
        f->fake.ts_ms = nows[i] - 100u;
        assert_int_equal(iems_observe_tick(&f->obs, nows[i], 480, &res), IEMS_OBSERVE_OK);
        assert_int_equal(res.log_now, expect_log[i]);
        printf("A2 t=%llu log_now=%d logs=%llu\n", (unsigned long long)nows[i], (int)res.log_now,
               (unsigned long long)f->obs.counters.logs);
    }
    assert_int_equal(f->obs.counters.logs, 2);
    assert_int_equal(f->obs.counters.ticks, 4);
    assert_int_equal(f->obs.counters.sample_ok, 4);
}

static void test_a3_sample_read_failure_skips_host(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    f->fake.ts_ms = 900;
    f->fake.fail_tag = BATT_TAG;
    iems_observe_result_t res;
    memset(&res, 0xAA, sizeof(res));
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_true(res.log_now);
    assert_int_equal(res.sample_status, IEMS_SAMPLES_INVALID);
    assert_int_equal(res.host_rc, 0);
    assert_true(tick_is_zero(&res.tick));
    assert_true(output_is_zero(&res.output));
    assert_int_equal(f->obs.counters.ticks, 1);
    assert_int_equal(f->obs.counters.sample_invalid, 1);
    assert_int_equal(f->obs.counters.sample_ok, 0);
    assert_int_equal(f->obs.counters.host_rejected, 0);
    printf("A3 invalid: ticks=%llu invalid=%llu logs=%llu\n",
           (unsigned long long)f->obs.counters.ticks,
           (unsigned long long)f->obs.counters.sample_invalid,
           (unsigned long long)f->obs.counters.logs);

    f->fake.fail_tag = 0;
    f->fake.ts_ms = 1000;
    assert_int_equal(iems_observe_tick(&f->obs, 1100, 480, &res), IEMS_OBSERVE_OK);
    assert_int_equal(f->obs.counters.ticks, 2);
    assert_int_equal(f->obs.counters.sample_invalid, 1);
    assert_int_equal(f->obs.counters.sample_ok, 1);
    assert_false(res.log_now);
}

static void test_a4_sample_validation(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    iems_observe_result_t res;

    f->fake.ts_ms = 1000; /* now 5000: age 4000 */
    assert_int_equal(iems_observe_tick(&f->obs, 5000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_true(tick_is_zero(&res.tick));
    assert_int_equal(f->obs.counters.sample_invalid, 1);

    f->fake.ts_ms = 5900; /* now 6000: age 100 */
    f->fake.quality = 1;
    assert_int_equal(iems_observe_tick(&f->obs, 6000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_int_equal(f->obs.counters.sample_invalid, 2);

    f->fake.quality = 0;
    f->fake.ts_ms = 7000 - 2999; /* age 2999 */
    assert_int_equal(iems_observe_tick(&f->obs, 7000, 480, &res), IEMS_OBSERVE_OK);
    assert_int_equal(f->obs.counters.ticks, 3);
    assert_int_equal(f->obs.counters.sample_invalid, 2);
    assert_int_equal(f->obs.counters.sample_ok, 1);
    assert_float_equal(res.tick.p_grid_kw, 10.0, EPS);
}

static void test_a5_host_rejection(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    iems_strategy_host_tick_t early = {.now_ms = 5000, .minute_of_day = 480};
    iems_strategy_host_output_t early_out;
    assert_int_equal(iems_strategy_host_step(f->host, &early, &early_out), 0);

    f->fake.ts_ms = 900;
    iems_observe_result_t res;
    memset(&res, 0xAA, sizeof(res));
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res), IEMS_OBSERVE_HOST_REJECTED);
    assert_true(res.log_now);
    assert_int_equal(res.sample_status, IEMS_SAMPLES_OK);
    assert_int_equal(res.host_rc, -1);
    assert_true(output_is_zero(&res.output));
    assert_float_equal(res.tick.p_grid_kw, 10.0, EPS);
    assert_int_equal(f->obs.counters.ticks, 1);
    assert_int_equal(f->obs.counters.sample_ok, 1);
    assert_int_equal(f->obs.counters.host_rejected, 1);
    printf("A5 rejected: host_rc=%d ticks=%llu host_rejected=%llu\n", res.host_rc,
           (unsigned long long)f->obs.counters.ticks,
           (unsigned long long)f->obs.counters.host_rejected);

    f->fake.ts_ms = 5900;
    assert_int_equal(iems_observe_tick(&f->obs, 6000, 480, &res), IEMS_OBSERVE_OK);
    assert_int_equal(res.host_rc, 0);
    assert_int_equal(res.output.ts_ms, 6000);
    assert_int_equal(f->obs.counters.ticks, 2);
    assert_int_equal(f->obs.counters.host_rejected, 1);

    iems_observe_result_t repeated;
    memset(&repeated, 0x5A, sizeof(repeated));
    assert_int_equal(iems_observe_tick(&f->obs, 6000, 480, &repeated), IEMS_OBSERVE_BAD_INPUT);
    assert_int_equal(f->obs.counters.ticks, 2);
}

static void test_a6_read_shadow_adapter(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    const uint64_t ts_ns = uv_hrtime();
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, GRID_TAG, 12345.0, ts_ns);
    assert_int_equal(latest_value_fixture_write(&f->lv, &msg), 0);

    iems_sample_raw_t raw;
    memset(&raw, 0xAA, sizeof(raw));
    assert_int_equal(iems_observe_read_latest(&f->lv.port, GRID_TAG, &raw), 0);
    assert_int_equal(raw.rc, 0);
    assert_int_equal(raw.type, (uint8_t)PIPEMSG_TYPE_SCALAR);
    assert_int_equal(raw.tag_id, GRID_TAG);
    assert_int_equal(raw.quality, 0);
    assert_int_equal(raw.ts_ms, ts_ns / 1000000u);
    assert_float_equal(raw.value, 12345.0, EPS);
    printf("A6 tag=%u type=%u quality=%u ts_ms=%llu value=%.3f\n", raw.tag_id, raw.type,
           raw.quality, (unsigned long long)raw.ts_ms, raw.value);

    iems_sample_raw_t missing = {
        .rc = 0, .type = 9, .tag_id = 77, .quality = 3, .ts_ms = 7, .value = 42.0};
    const int rc = iems_observe_read_latest(&f->lv.port, 1004, &missing);
    assert_true(rc != 0);
    assert_int_equal(missing.rc, rc);
    assert_int_equal(missing.type, 9);
    assert_int_equal(missing.tag_id, 77);
    assert_int_equal(missing.quality, 3);
    assert_int_equal(missing.ts_ms, 7);
    assert_float_equal(missing.value, 42.0, EPS);
    printf("A6 missing tag rc=%d (fields untouched)\n", rc);
}

static void publish_sample(obs_fixture_t *f, uint32_t tag, double value) {
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, tag, value, uv_hrtime());
    assert_int_equal(latest_value_fixture_write(&f->lv, &msg), 0);
}

static void test_a7_zero_writes(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    publish_sample(f, GRID_TAG, 10000.0);
    publish_sample(f, PV_TAG, 2000.0);
    publish_sample(f, BATT_TAG, -3000.0);
    publish_sample(f, SOC_TAG, 50.0);
    publish_sample(f, SENTINEL_TAG, 777.0);

    pipe_msg_t sentinel_before;
    assert_int_equal(latest_value_fixture_read(&f->lv, SENTINEL_TAG, &sentinel_before), 0);

    const uint32_t tags[4] = {GRID_TAG, PV_TAG, BATT_TAG, SOC_TAG};
    for (int round = 0; round < 10; round++) {
        for (size_t i = 0; i < 4u; i++) {
            iems_sample_raw_t raw;
            assert_int_equal(iems_observe_read_latest(&f->lv.port, tags[i], &raw), 0);
        }
    }
    pipe_msg_t sentinel_after;
    assert_int_equal(latest_value_fixture_read(&f->lv, SENTINEL_TAG, &sentinel_after), 0);
    assert_memory_equal(&sentinel_before, &sentinel_after, sizeof(sentinel_before));

    for (int i = 0; i < 10; i++) {
        const uint64_t now = 1000u + (uint64_t)i * 100u;
        f->fake.ts_ms = now - 100u;
        iems_observe_result_t res;
        assert_int_equal(iems_observe_tick(&f->obs, now, 480, &res), IEMS_OBSERVE_OK);
    }
    assert_int_equal(f->obs.counters.ticks, 10);
    assert_int_equal(f->obs.counters.sample_ok, 10);

    assert_int_equal(latest_value_fixture_read(&f->lv, SENTINEL_TAG, &sentinel_after), 0);
    assert_memory_equal(&sentinel_before, &sentinel_after, sizeof(sentinel_before));
    printf("A7 no writes observed ticks=%llu; 8005 bytes equal\n",
           (unsigned long long)f->obs.counters.ticks);
}

/* A9: init rejects every bad input without touching ctx; tick rejects NULL
 * ctx/out and now 0 without counting or touching out. The app cannot reach
 * observe-init failure (the default cfg is valid), so this module test is the
 * A9 observe-init half. */
static void test_a9_init_and_tick_guards(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    iems_observe_ctx_t probe;
    memset(&probe, 0xA5, sizeof(probe));
    iems_observe_ctx_t probe_sentinel;
    memcpy(&probe_sentinel, &probe, sizeof(probe));
    const iems_sample_cfg_t cfg = iems_observe_sample_cfg_default();
    const iems_sample_read_port_t port = {.read = fake_read, .ctx = &f->fake};
    const iems_ev_input_port_t no_ev = {0};

    assert_int_equal(iems_observe_init(NULL, f->host, port, no_ev, &cfg),
                     IEMS_OBSERVE_BAD_INPUT);
    assert_int_equal(iems_observe_init(&probe, NULL, port, no_ev, &cfg),
                     IEMS_OBSERVE_BAD_INPUT);
    assert_int_equal(
        iems_observe_init(&probe, f->host, (iems_sample_read_port_t){NULL, NULL}, no_ev, &cfg),
        IEMS_OBSERVE_BAD_INPUT);
    assert_int_equal(iems_observe_init(&probe, f->host, port, no_ev, NULL),
                     IEMS_OBSERVE_BAD_INPUT);
    iems_sample_cfg_t bad_age = cfg;
    bad_age.max_age_ms = 0;
    assert_int_equal(iems_observe_init(&probe, f->host, port, no_ev, &bad_age),
                     IEMS_OBSERVE_BAD_INPUT);
    iems_sample_cfg_t bad_tag = cfg;
    bad_tag.battery_soc.tag_id = 0;
    assert_int_equal(iems_observe_init(&probe, f->host, port, no_ev, &bad_tag),
                     IEMS_OBSERVE_BAD_INPUT);
    iems_sample_cfg_t bad_q = cfg;
    bad_q.grid_reactive_power.tag_id = 0;
    assert_int_equal(iems_observe_init(&probe, f->host, port, no_ev, &bad_q),
                     IEMS_OBSERVE_BAD_INPUT);
    iems_sample_cfg_t bad_s = cfg;
    bad_s.grid_apparent_power.tag_id = 0;
    assert_int_equal(iems_observe_init(&probe, f->host, port, no_ev, &bad_s),
                     IEMS_OBSERVE_BAD_INPUT);
    assert_memory_equal(&probe, &probe_sentinel, sizeof(probe));

    iems_observe_result_t out;
    memset(&out, 0xA5, sizeof(out));
    iems_observe_result_t out_sentinel;
    memcpy(&out_sentinel, &out, sizeof(out));
    const iems_observe_counters_t counters_before = f->obs.counters;
    assert_int_equal(iems_observe_tick(NULL, 1000, 480, &out), IEMS_OBSERVE_BAD_INPUT);
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, NULL), IEMS_OBSERVE_BAD_INPUT);
    assert_int_equal(iems_observe_tick(&f->obs, 0, 480, &out), IEMS_OBSERVE_BAD_INPUT);
    assert_memory_equal(&out, &out_sentinel, sizeof(out));
    assert_memory_equal(&f->obs.counters, &counters_before, sizeof(counters_before));
}

/* The host rejects a repeated now, so a direct step at the failed beat's now
 * succeeds only if the invalid beat never consumed the host slot. */
static void test_invalid_beat_does_not_step_host(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    iems_observe_result_t res;
    iems_strategy_host_tick_t probe = {.now_ms = 1000, .minute_of_day = 480};
    iems_strategy_host_output_t probe_out;

    f->fake.ts_ms = 900;
    f->fake.fail_tag = BATT_TAG;
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_int_equal(iems_strategy_host_step(f->host, &probe, &probe_out), 0);

    f->fake.fail_tag = 0;
    f->fake.ts_ms = 1999; /* now 5000: age 3001, stale */
    assert_int_equal(iems_observe_tick(&f->obs, 5000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    probe.now_ms = 5000;
    assert_int_equal(iems_strategy_host_step(f->host, &probe, &probe_out), 0);
    printf("invalid beats: direct host step accepted after read and build failures\n");
}

/* The first accepted beat logs at any now >= 1; the 1 s gate must not require
 * a full second since init. */
static void test_first_log_below_1000(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    f->fake.ts_ms = 400;
    iems_observe_result_t res;
    assert_int_equal(iems_observe_tick(&f->obs, 500, 480, &res), IEMS_OBSERVE_OK);
    assert_true(res.log_now);
    assert_int_equal(f->obs.counters.logs, 1);
    printf("first tick now=500 log_now=%d logs=%llu\n", (int)res.log_now,
           (unsigned long long)f->obs.counters.logs);
}

static void publish_at(obs_fixture_t *f, uint32_t tag, double value, uint64_t ts_ns) {
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, tag, value, ts_ns);
    assert_int_equal(latest_value_fixture_write(&f->lv, &msg), 0);
}

/* A full observe tick over the shadow adapter must reject the bad sample and
 * leave the host untouched. */
static void assert_shadow_tick_invalid_without_host_step(obs_fixture_t *f) {
    const iems_sample_cfg_t cfg = iems_observe_sample_cfg_default();
    const iems_sample_read_port_t port = {.read = iems_observe_read_latest, .ctx = &f->lv.port};
    iems_observe_ctx_t ctx;
    assert_int_equal(
        iems_observe_init(&ctx, f->host, port, (iems_ev_input_port_t){0}, &cfg),
        IEMS_OBSERVE_OK);
    const uint64_t now_ms = uv_hrtime() / 1000000u;
    iems_observe_result_t res;
    assert_int_equal(iems_observe_tick(&ctx, now_ms, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_int_equal(ctx.counters.sample_ok, 0);
    iems_strategy_host_tick_t probe = {.now_ms = now_ms, .minute_of_day = 480};
    iems_strategy_host_output_t probe_out;
    assert_int_equal(iems_strategy_host_step(f->host, &probe, &probe_out), 0);
}

static void test_adapter_quality(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    const uint64_t ts_ns = uv_hrtime();
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, GRID_TAG, 10000.0, ts_ns);
    msg.quality = 1;
    assert_int_equal(latest_value_fixture_write(&f->lv, &msg), 0);
    publish_at(f, PV_TAG, 2000.0, ts_ns);
    publish_at(f, BATT_TAG, -3.0, ts_ns);
    publish_at(f, SOC_TAG, 50.0, ts_ns);
    publish_at(f, GRID_Q_TAG, 3.0, ts_ns);
    publish_at(f, GRID_S_TAG, 10.44, ts_ns);

    iems_sample_raw_t raw;
    assert_int_equal(iems_observe_read_latest(&f->lv.port, GRID_TAG, &raw), 0);
    assert_int_equal(raw.quality, 1);
    assert_shadow_tick_invalid_without_host_step(f);
    printf("adapter quality=%u rejected without a host step\n", (unsigned)raw.quality);
}

static void test_adapter_type(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    const uint64_t ts_ns = uv_hrtime();
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, GRID_TAG, 10000.0, ts_ns);
    msg.type = PIPEMSG_TYPE_EVENT;
    assert_int_equal(latest_value_fixture_write_idx(
                         &f->lv, iems_tag_map_fn(GRID_TAG, 0), &msg),
                     -EINVAL);
    publish_at(f, PV_TAG, 2000.0, ts_ns);
    publish_at(f, BATT_TAG, -3.0, ts_ns);
    publish_at(f, SOC_TAG, 50.0, ts_ns);
    publish_at(f, GRID_Q_TAG, 3.0, ts_ns);
    publish_at(f, GRID_S_TAG, 10.44, ts_ns);

    iems_sample_raw_t raw;
    assert_int_not_equal(iems_observe_read_latest(&f->lv.port, GRID_TAG, &raw), 0);
    assert_shadow_tick_invalid_without_host_step(f);
    printf("adapter rejected a non-POD event payload\n");
}

static void test_adapter_tag(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    const uint64_t ts_ns = uv_hrtime();
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, 9999u, 10000.0, ts_ns);
    assert_int_equal(latest_value_fixture_write_idx(
                         &f->lv, iems_tag_map_fn(GRID_TAG, 0), &msg),
                     0);
    publish_at(f, PV_TAG, 2000.0, ts_ns);
    publish_at(f, BATT_TAG, -3.0, ts_ns);
    publish_at(f, SOC_TAG, 50.0, ts_ns);
    publish_at(f, GRID_Q_TAG, 3.0, ts_ns);
    publish_at(f, GRID_S_TAG, 10.44, ts_ns);

    iems_sample_raw_t raw;
    assert_int_equal(iems_observe_read_latest(&f->lv.port, GRID_TAG, &raw), 0);
    /* point_store slots hold a handle, not a caller-supplied tag: the read
     * cannot be corrupted into claiming another tag. */
    assert_int_equal(raw.tag_id, GRID_TAG);
    printf("adapter tag=%u comes from the store handle\n", raw.tag_id);
}

/* C2a: a wired producer feeds the tick. Expected values come from the spec,
 * not from a run: grid 10 + pv 2 + batt -3 - ev 12.5 = -3.5 kW load. */
static void test_c2a_ev_power_follows_fake(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    f->fake_ev = (fake_ev_t){
        .p_ev_kw = 12.5, .ts_ms = 900, .ev_valid = true, .pcs_valid = true, .pcs_online = true};
    init_with_ev(f);
    f->fake.ts_ms = 900;

    iems_observe_result_t res;
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res), IEMS_OBSERVE_OK);
    assert_float_equal(res.tick.p_ev_kw, 12.5, EPS);
    assert_float_equal(res.tick.p_load_kw, -3.5, EPS);
    assert_true(res.tick.all_online);
    assert_true(res.tick.any_pcs_online);
    assert_int_equal(f->fake_ev.ev_reads, 1);
    assert_int_equal(f->fake_ev.pcs_reads, 1);
    assert_int_equal(f->obs.counters.sample_ok, 1);
    assert_int_equal(f->obs.counters.sample_invalid, 0);
    assert_int_equal(res.output.ts_ms, 1000);
    printf("C2a ev=%.3f load=%.3f any_online=%d\n", res.tick.p_ev_kw, res.tick.p_load_kw,
           (int)res.tick.any_pcs_online);
}

/* Missing EV data is not 0: valid false, ts 0 and a producer error all take
 * the sample_invalid path, and the leftover 99.0 kW never reaches the tick. */
static void test_c2a_ev_missing_is_invalid_not_zero(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    const fake_ev_t missing[3] = {
        {.p_ev_kw = 99.0, .ts_ms = 900, .ev_valid = false, .pcs_valid = true, .pcs_online = true},
        {.p_ev_kw = 99.0, .ts_ms = 0, .ev_valid = true, .pcs_valid = true, .pcs_online = true},
        {.p_ev_kw = 0.0, .ev_rc = -1, .pcs_valid = true, .pcs_online = true},
    };
    for (size_t i = 0; i < sizeof missing / sizeof missing[0]; i++) {
        f->fake_ev = missing[i];
        init_with_ev(f);
        f->fake.ts_ms = 900;
        iems_observe_result_t res;
        memset(&res, 0xAA, sizeof(res));
        assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res),
                         IEMS_OBSERVE_SAMPLE_INVALID);
        assert_true(tick_is_zero(&res.tick));
        assert_true(output_is_zero(&res.output));
        assert_int_equal(f->obs.counters.sample_invalid, 1);
        assert_int_equal(f->obs.counters.sample_ok, 0);
        assert_int_equal(f->obs.counters.host_rejected, 0);
    }
    printf("C2a missing EV: 3 producer cases invalid, tick zero, host not stepped\n");
}

/* Age 3001 and a future ts are STALE; age exactly 3000 is fresh (<= rule). */
static void test_c2a_ev_stale_is_invalid(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    iems_observe_result_t res;

    f->fake_ev = (fake_ev_t){
        .p_ev_kw = 12.5, .ts_ms = 999, .ev_valid = true, .pcs_valid = true, .pcs_online = true};
    init_with_ev(f);
    f->fake.ts_ms = 3999;
    assert_int_equal(iems_observe_tick(&f->obs, 4000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_true(tick_is_zero(&res.tick));

    f->fake_ev.ts_ms = 2000; /* now 5000: age exactly 3000 */
    init_with_ev(f);
    f->fake.ts_ms = 4999;
    assert_int_equal(iems_observe_tick(&f->obs, 5000, 480, &res), IEMS_OBSERVE_OK);
    assert_float_equal(res.tick.p_ev_kw, 12.5, EPS);

    f->fake_ev.ts_ms = 6001; /* future ts */
    init_with_ev(f);
    f->fake.ts_ms = 5999;
    assert_int_equal(iems_observe_tick(&f->obs, 6000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_true(tick_is_zero(&res.tick));
    printf("C2a stale EV: age 3001 invalid, age 3000 fresh, future invalid\n");
}

/* Offline is data (any_pcs_online false); a missing roster fails the beat and
 * never turns into a false offline claim. all_online stays true in C2a. */
static void test_c2a_pcs_missing_and_offline(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    iems_observe_result_t res;

    f->fake_ev = (fake_ev_t){
        .p_ev_kw = 12.5, .ts_ms = 900, .ev_valid = true, .pcs_valid = true, .pcs_online = false};
    init_with_ev(f);
    f->fake.ts_ms = 900;
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res), IEMS_OBSERVE_OK);
    assert_true(res.tick.all_online);
    assert_false(res.tick.any_pcs_online);
    assert_float_equal(res.tick.p_ev_kw, 12.5, EPS);

    f->fake_ev.pcs_valid = false;
    init_with_ev(f);
    f->fake.ts_ms = 1900;
    assert_int_equal(iems_observe_tick(&f->obs, 2000, 480, &res), IEMS_OBSERVE_SAMPLE_INVALID);
    assert_true(tick_is_zero(&res.tick));
    assert_int_equal(f->obs.counters.sample_invalid, 1);
    printf("C2a pcs offline: any=false, all=true; missing roster invalid\n");
}

/* G2 reactive: the fresh PCS roster feeds the tick's q availability and PF
 * units. 100 kW rating at 60 kW gives sqrt(100^2 - 60^2) = 80 kvar. */
static void test_c2a_pcs_reactive_availability(void **state) {
    obs_fixture_t *f = (obs_fixture_t *)*state;
    f->fake_ev = (fake_ev_t){.p_ev_kw = 0.0,
                             .pcs_p_kw = 60.0,
                             .pcs_p_max_kw = 100.0,
                             .pcs_weight = 0.0,
                             .ts_ms = 900,
                             .ev_valid = true,
                             .pcs_valid = true,
                             .pcs_online = true};
    init_with_ev(f);
    f->fake.ts_ms = 900;

    iems_observe_result_t res;
    assert_int_equal(iems_observe_tick(&f->obs, 1000, 480, &res), IEMS_OBSERVE_OK);
    assert_float_equal(res.tick.q_avail_kvar, 80.0, EPS);
    assert_int_equal(res.tick.pf_unit_count, 1u);
    assert_non_null(res.tick.pf_units);
    assert_non_null(res.tick.pf_out_units);
    assert_true(res.tick.pf_units[0].eligible);
    assert_float_equal(res.tick.pf_units[0].p_max_kw, 100.0, EPS);
    assert_float_equal(res.tick.pf_units[0].p_cur_kw, 60.0, EPS);
    assert_float_equal(res.tick.pf_units[0].weight, 1.0, EPS);
    assert_int_equal(res.host_rc, 0);

    /* Offline is data: the row stays, but it is ineligible and adds no q. */
    f->fake_ev.pcs_online = false;
    init_with_ev(f);
    f->fake.ts_ms = 1900;
    assert_int_equal(iems_observe_tick(&f->obs, 2000, 480, &res), IEMS_OBSERVE_OK);
    assert_float_equal(res.tick.q_avail_kvar, 0.0, EPS);
    assert_int_equal(res.tick.pf_unit_count, 1u);
    assert_false(res.tick.pf_units[0].eligible);
    printf("C2a reactive q_avail=80 kvar from 100 kW @ 60 kW; offline adds 0\n");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_a1_normal_tick, setup, teardown),
        cmocka_unit_test_setup_teardown(test_default_cfg_six_channels, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a2_log_cadence, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a3_sample_read_failure_skips_host, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a4_sample_validation, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a5_host_rejection, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a6_read_shadow_adapter, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a7_zero_writes, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a9_init_and_tick_guards, setup, teardown),
        cmocka_unit_test_setup_teardown(test_invalid_beat_does_not_step_host, setup, teardown),
        cmocka_unit_test_setup_teardown(test_first_log_below_1000, setup, teardown),
        cmocka_unit_test_setup_teardown(test_adapter_quality, setup, teardown),
        cmocka_unit_test_setup_teardown(test_adapter_type, setup, teardown),
        cmocka_unit_test_setup_teardown(test_adapter_tag, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c2a_ev_power_follows_fake, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c2a_ev_missing_is_invalid_not_zero, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c2a_ev_stale_is_invalid, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c2a_pcs_missing_and_offline, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c2a_pcs_reactive_availability, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
