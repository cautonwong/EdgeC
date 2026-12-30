/**
 * @file test_iems_control_loop.c
 * @brief W2-03: strategy -> BESS aggregate -> resolved PCS command -> verified
 * response, plus the fire-trip override and the safe-boot write gate.
 *
 * Expected values come from the spec: write_enable defaults false; a fire trip
 * overrides every strategy/northbound PCS command and forces a verified zero;
 * a strategy beat is accepted only while the site gate is open; control
 * success is counted only after the execution completion callback says OK.
 */

#include <cmocka.h>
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

#include "iems_control_loop.h"
#include "iems_driver_adapter.h"
#include "iems_node.h"
#include "iems_site_config.h"
#include "support/node_create_test.h"

#define ROUTE_BUS 0
#define ROUTE_SLAVE 7u
#define ROUTE_PROTO "ModbusRTU"

typedef struct {
    int calls;
    int bus_id;
    uint32_t slave_id;
    uint32_t tag_id;
    double value;
    bool invoke_done;
    iems_write_done_status_t done_status;
    int ret;
} fake_exec_t;

static int fake_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                      const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    fake_exec_t *exec = ctx;
    (void)proto;
    exec->calls++;
    exec->bus_id = bus_id;
    exec->slave_id = slave_id;
    exec->tag_id = tag_id;
    exec->value = value;
    if (exec->ret != 0) return exec->ret;
    if (exec->invoke_done && on_done) on_done(on_done_user, exec->done_status);
    return 0;
}

typedef struct {
    uv_loop_t loop;
    iems_node_storage_t node_storage;
    iems_node_t *node;
    fake_exec_t exec;
    iems_control_loop_ctx_t loop_ctx;
    iems_bess_storage_t bess_storage;
    iems_bess_t *bess;
    iems_site_config_t site;
    uint64_t node_seq;
} fixture_t;

static void fixture_up_ex(fixture_t *f, bool seed_bms, bool prime_pcs) {
    memset(f, 0, sizeof(*f));
    assert_int_equal(uv_loop_init(&f->loop), 0);
    char shm[64];
    snprintf(shm, sizeof(shm), "W203_CTRL_%d_%d", (int)getpid(), (int)seed_bms + 2 * (int)prime_pcs);
    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = shm,
        .datahub_capacity = 256,
        .max_pcs_power_kw = 500.0,
    };
    f->node = iems_node_create_in_test(&f->node_storage, &f->loop, &cfg);
    assert_non_null(f->node);
    assert_int_equal(iems_node_start(f->node), 0);
    f->exec.invoke_done = true;
    f->exec.done_status = IEMS_WRITE_DONE_OK;
    iems_execution_port_t port = {.ctx = &f->exec, .write_tag = fake_write};
    assert_int_equal(iems_node_set_execution_port(f->node, port), 0);
    assert_int_equal(iems_node_set_safety_route(f->node, ROUTE_BUS, ROUTE_SLAVE, ROUTE_PROTO), 0);
    assert_int_equal(iems_node_set_write_enable(f->node, true), 0);

    if (seed_bms) {
        /* Product sampling seam only: no direct iems_node_update_bms_rack seeding. */
        const uint64_t ts = uv_hrtime();
        assert_int_equal(iems_node_ingest_sample(f->node, 1, IEMS_TAG_BATTERY_SOC, 50.0, ts), 0);
        assert_int_equal(iems_node_ingest_sample(f->node, 1, IEMS_TAG_BATTERY_CURRENT, 10.0, ts),
                         0);
        assert_int_equal(iems_node_ingest_sample(f->node, 1, IEMS_TAG_BATTERY_POWER, 7.5, ts), 0);
    }

    iems_site_config_default(&f->site);
    f->site.pcs_write_enable = true;
    iems_control_loop_init(&f->loop_ctx, f->node, NULL, 1, iems_node_max_pcs_power_kw(f->node));
    f->loop_ctx.route_cached = true;
    f->loop_ctx.route = (iems_device_route_t){
        .bus_id = ROUTE_BUS, .slave_id = ROUTE_SLAVE, .protocol = ROUTE_PROTO};
    f->bess = iems_control_loop_bess_create(&f->loop_ctx, &f->bess_storage, &f->site);
    assert_non_null(f->bess);

    if (prime_pcs) {
        /* One real zero-power command through the 8005 sink establishes the
         * verified PCS response that the truthful status port reports. */
        iems_pcs_command_t prime = {
            .source = IEMS_PCS_SOURCE_STRATEGY,
            .seq = 1,
            .ts_ms = uv_hrtime() / 1000000ULL,
            .p_kw = 0.0,
            .valid_mask = IEMS_PCS_COMMAND_VALID_P,
            .ttl_ms = 0,
            .group_result = IEMS_STRAT_OK,
        };
        assert_int_equal(iems_node_apply_pcs_command(f->node, &prime, ROUTE_BUS, ROUTE_SLAVE,
                                                     ROUTE_PROTO),
                         0);
        f->exec.calls = 0;
        f->exec.bus_id = 0;
        f->exec.slave_id = 0;
        f->exec.tag_id = 0;
        f->exec.value = 0.0;
    }
}

static void fixture_up(fixture_t *f) {
    fixture_up_ex(f, true, true);
}

static void ingest_soc(fixture_t *f, double soc_pct) {
    assert_int_equal(
        iems_node_ingest_sample(f->node, 1, IEMS_TAG_BATTERY_SOC, soc_pct, uv_hrtime()), 0);
}

static int node_apply_power(fixture_t *f, double p_kw) {
    iems_pcs_command_t cmd = {
        .source = IEMS_PCS_SOURCE_STRATEGY,
        .seq = ++f->node_seq,
        .ts_ms = uv_hrtime() / 1000000ULL,
        .p_kw = p_kw,
        .valid_mask = IEMS_PCS_COMMAND_VALID_P,
        .ttl_ms = 0,
        .group_result = IEMS_STRAT_OK,
    };
    return iems_node_apply_pcs_command(f->node, &cmd, ROUTE_BUS, ROUTE_SLAVE, ROUTE_PROTO);
}

static void fixture_down(fixture_t *f) {
    if (f->bess) iems_bess_destroy(f->bess);
    iems_node_destroy(f->node);
    for (int i = 0; i < 10 && uv_loop_alive(&f->loop); i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    uv_loop_close(&f->loop);
}

static iems_strategy_host_output_t output(double p_kw, iems_strategy_result_t result) {
    iems_strategy_host_output_t out = {0};
    out.pcs_p_kw = p_kw;
    out.group_result = result;
    return out;
}

static void test_gate_defaults_and_health(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    assert_true(iems_control_loop_gate_open(f.node, true));
    assert_false(iems_control_loop_gate_open(f.node, false));

    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(f.node);
    fire->is_pcs_emergency_stop = true;
    assert_false(iems_control_loop_gate_open(f.node, true));
    fire->is_pcs_emergency_stop = false;

    /* Sensor loss beyond the short threshold closes the control gate. */
    fire->unavailable_ticks = IEMS_FIRE_UNAVAILABLE_MAX_TICKS;
    assert_true(iems_control_loop_gate_open(f.node, true));
    fire->unavailable_ticks = IEMS_FIRE_UNAVAILABLE_MAX_TICKS + 1u;
    assert_false(iems_control_loop_gate_open(f.node, true));
    fire->unavailable_ticks = 0u;

    /* Drive the production watchdog path: a 0 us budget trips deterministically
     * on the first dispatch cycle regardless of host speed, and the gate must close. */
    assert_int_equal(iems_node_set_watchdog_budget(f.node, 0), 0);
    (void)iems_node_dispatch_power(f.node, 0.0, NULL);
    iems_loop_watchdog_stats_t wd;
    assert_int_equal(iems_node_get_watchdog_stats(f.node, &wd), 0);
    assert_true(wd.watchdog_degraded);
    assert_false(iems_control_loop_gate_open(f.node, true));
    fixture_down(&f);
}

static void test_strategy_closed_loop_verified(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_int_equal(f.exec.bus_id, ROUTE_BUS);
    assert_int_equal(f.exec.slave_id, ROUTE_SLAVE);
    assert_int_equal(f.exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(f.exec.value, -100.0, 1e-6);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    /* 1 verified from the fixture prime write + 1 from this command. */
    assert_int_equal(stats.verified_ok, 2u);
    assert_int_equal(stats.verified_failed, 0u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    fixture_down(&f);
}

static void test_fire_trip_overrides_every_pcs_command(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 1);

    /* Fire trip: mandatory verified zero through the SAFETY source. */
    assert_int_equal(iems_node_emergency_trip(f.node, "unit fire trip"), 0);
    assert_int_equal(f.exec.calls, 2);
    assert_float_equal(f.exec.value, 0.0, 1e-9);
    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_SAFETY].accepted, 1u);
    /* prime + strategy + safety zero */
    assert_int_equal(stats.verified_ok, 3u);

    /* Strategy and northbound commands can no longer move the PCS. */
    assert_int_not_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 2);
    int north_rc = iems_node_write_tag(f.node, ROUTE_BUS, ROUTE_SLAVE, 0, IEMS_TAG_PCS_CONTROL,
                                       50.0, ROUTE_PROTO, NULL, NULL);
    assert_int_equal(north_rc, IEMS_WRITE_DENIED_NOT_OWNER);
    assert_int_equal(f.exec.calls, 2);
    assert_false(iems_control_loop_gate_open(f.node, true));
    fixture_down(&f);
}

static void test_soc_full_blocks_charge(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    /* Soft max 95: a charge request at 100% SOC must not reach the device.
     * Inject through the product sampling seam, never update_bms_rack(). */
    ingest_soc(&f, 100.0);
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    int rc = iems_control_loop_apply(&f.loop_ctx, f.bess, &out);
    if (f.exec.calls > 0) assert_float_equal(f.exec.value, 0.0, 1e-9);
    assert_true(rc <= 0);
    assert_int_equal(f.exec.calls, 0);
    fixture_down(&f);
}

/* The file source terminates at data[len]; a valid system_cfg.json must load. */
/* W2-03 + G2 reactive: the station Q target follows the P command through the
 * same sink. Q-only commands do not repeat the 8005 write; a changed Q is
 * applied even while P sits inside the aggregate deadband. */
static void test_strategy_closed_loop_applies_q(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    out.has_pcs_q = true;
    out.pcs_q_kvar = 80.0;
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_int_equal(f.exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(f.exec.value, -100.0, 1e-6);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, 80.0, 1e-6);

    out.pcs_q_kvar = -40.0;
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, -40.0, 1e-6);

    /* The group stops setting the Q bit: the held target is cleared once, and
     * no 8005 write is added. */
    out.has_pcs_q = false;
    out.pcs_q_kvar = 0.0;
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(iems_node_get_pcs(f.node)->current_reactive_kvar, 0.0, 1e-6);
    fixture_down(&f);
}

static void test_site_config_file_is_accepted(void **state) {
    (void)state;
    char tmpl[] = "/tmp/iems-site-cfg-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_non_null(dir);
    char path[256];
    snprintf(path, sizeof(path), "%s/system_cfg.json", dir);
    FILE *f = fopen(path, "wb");
    assert_non_null(f);
    const char doc[] = "{\"schema_version\":\"1.0.0\",\"bess_cabinet_count\":3}";
    assert_int_equal(fwrite(doc, 1, sizeof(doc) - 1, f), sizeof(doc) - 1);
    assert_int_equal(fclose(f), 0);

    iems_site_config_t site;
    char err[256] = {0};
    assert_int_equal(iems_site_config_load_dir(dir, &site, err, sizeof(err)), 0);
    assert_false(site.pcs_write_enable);
    assert_int_equal(site.bess_cabinet_count, 3);

    assert_int_equal(unlink(path), 0);
    assert_int_equal(rmdir(dir), 0);
}

static int write_site_doc(const char *path, const char *doc) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t len = strlen(doc);
    int rc = fwrite(doc, 1, len, f) == len ? 0 : -1;
    fclose(f);
    return rc;
}

/* Fire input tags are mandatory when the site write gate is open, and each
 * entry must be a unique positive integer tag id. */
static void test_site_config_fire_input_tags_validation(void **state) {
    (void)state;
    char tmpl[] = "/tmp/iems-site-fire-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_non_null(dir);
    char path[256];
    snprintf(path, sizeof(path), "%s/system_cfg.json", dir);
    iems_site_config_t site;
    char err[256] = {0};

    assert_int_equal(write_site_doc(path,
                                    "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":true,"
                                    "\"bess_cabinet_count\":1}"),
                     0);
    assert_int_equal(iems_site_config_load_dir(dir, &site, err, sizeof(err)), -1);
    assert_true(strstr(err, "fire_input_tags") != NULL);

    assert_int_equal(write_site_doc(path,
                                    "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":true,"
                                    "\"fire_input_tags\":[7001,7002]}"),
                     0);
    assert_int_equal(iems_site_config_load_dir(dir, &site, err, sizeof(err)), -1);

    assert_int_equal(write_site_doc(path,
                                    "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":true,"
                                    "\"fire_input_tags\":[7001,7002,7003,7004,7005,7006,7007,"
                                    "7008,7009,7010,9001,9002,9003,9004,9005,2001,2002,3001,"
                                    "4001,4001]}"),
                     0);
    assert_int_equal(iems_site_config_load_dir(dir, &site, err, sizeof(err)), -1);

    assert_int_equal(write_site_doc(path,
                                    "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":true,"
                                    "\"fire_input_tags\":[7001,7002,7003,7004,7005,7006,7007,"
                                    "7008,7009,7010,9001,9002,9003,9004,9005,2001,2002,3001,"
                                    "4001,4002]}"),
                     0);
    assert_int_equal(iems_site_config_load_dir(dir, &site, err, sizeof(err)), 0);
    assert_true(site.pcs_write_enable);
    assert_int_equal(site.fire_input_tags[0], 7001u);
    assert_int_equal(site.fire_input_tags[19], 4002u);

    assert_int_equal(unlink(path), 0);
    assert_int_equal(rmdir(dir), 0);
}

/* Multi-cabinet sites cannot be routed by the single-route adapter yet: refuse
 * at startup instead of sending every cabinet's 1/N setpoint N times. */
static void test_multi_cabinet_bess_create_refused(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    iems_site_config_t multi = f.site;
    multi.bess_cabinet_count = 2;
    iems_bess_storage_t storage;
    assert_null(iems_control_loop_bess_create(&f.loop_ctx, &storage, &multi));
    fixture_down(&f);
}

/* verified_kw is only advanced by a completion callback with OK for that write;
 * timeout, failed, and synchronous submit/reject failures keep the last
 * verified value. */
static void test_verified_kw_only_on_ok(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    iems_pcs_command_stats_t stats;
    assert_int_equal(node_apply_power(&f, -100.0), 0);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_ok, 2u); /* fixture prime + this command */
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    const uint64_t first_verified_ts = stats.last_verified_ts_ms;

    f.exec.done_status = IEMS_WRITE_DONE_TIMEOUT;
    assert_int_equal(node_apply_power(&f, -120.0), 0);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_timeout, 1u);
    assert_int_equal(stats.verified_ok, 2u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    assert_int_equal(stats.last_verified_ts_ms, first_verified_ts);

    f.exec.done_status = IEMS_WRITE_DONE_FAILED;
    assert_int_equal(node_apply_power(&f, -140.0), 0);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_failed, 1u);
    assert_int_equal(stats.verified_ok, 2u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);

    f.exec.invoke_done = false;
    f.exec.ret = -5;
    assert_int_not_equal(node_apply_power(&f, -160.0), 0);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_failed, 1u);
    assert_int_equal(stats.verified_ok, 2u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    fixture_down(&f);
}

/* P0-1: BMS data injected only through the product sampling seam (not
 * update_bms_rack). 100% SOC blocks charge, 0% blocks discharge, missing or
 * stale SOC fails closed in both directions; fresh readings drive the cluster. */
static void test_bms_sampling_seam_and_soc_fail_closed(void **state) {
    (void)state;
    fixture_t f;
    fixture_up_ex(&f, false, false);
    double actual_kw = -1.0;
    /* No BMS data at all: charging must NOT be allowed as if SOC were 0%. */
    assert_int_equal(iems_node_dispatch_power(f.node, -100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);
    actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(f.node, 100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);

    const uint64_t ts = uv_hrtime();
    assert_int_equal(iems_node_ingest_sample(f.node, 1, IEMS_TAG_BATTERY_SOC, 100.0, ts), 0);
    assert_int_equal(iems_node_ingest_sample(f.node, 1, IEMS_TAG_BATTERY_CURRENT, 10.0, ts), 0);
    assert_int_equal(iems_node_ingest_sample(f.node, 1, IEMS_TAG_BATTERY_POWER, 7.5, ts), 0);
    iems_bms_cluster_engine_t *bms = iems_node_get_bms(f.node);
    assert_non_null(bms);
    assert_int_equal(bms->active_rack_count, 1u);
    assert_true(bms->racks[0].is_online);
    assert_true(bms->racks[0].sample_valid);
    assert_float_equal(bms->racks[0].soc_pct, 100.0, 1e-6);
    assert_float_equal(bms->racks[0].current_a, 10.0, 1e-6);
    assert_float_equal(bms->racks[0].total_voltage_v, 750.0, 1e-6);
    /* Unmeasured temperature/cell spread/insulation are not fabricated. */
    assert_int_equal(bms->racks[0].valid_fields & BMS_RACK_FIELD_TEMP_MAX, 0u);
    assert_float_equal(bms->racks[0].cell_t_max_c, 0.0, 1e-9);

    actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(f.node, -100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);

    ingest_soc(&f, 0.0);
    actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(f.node, 100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);

    ingest_soc(&f, 50.0);
    actual_kw = 0.0;
    assert_int_equal(iems_node_dispatch_power(f.node, 100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 100.0, 1e-6);
    fixture_down(&f);

    /* Control-loop integration: no BMS data fails closed (no PCS command), and
     * 0% SOC blocks a discharge request at the aggregate before any submit. */
    fixture_t nodata;
    fixture_up_ex(&nodata, false, false);
    iems_strategy_host_output_t nodata_out = output(-100.0, IEMS_STRAT_OK);
    assert_int_not_equal(iems_control_loop_apply(&nodata.loop_ctx, nodata.bess, &nodata_out), 0);
    assert_int_equal(nodata.exec.calls, 0);
    fixture_down(&nodata);

    fixture_t zero;
    fixture_up(&zero);
    ingest_soc(&zero, 0.0);
    zero.exec.calls = 0;
    iems_strategy_host_output_t dis = output(100.0, IEMS_STRAT_OK);
    assert_int_equal(iems_control_loop_apply(&zero.loop_ctx, zero.bess, &dis), 0);
    assert_int_equal(zero.exec.calls, 0);
    fixture_down(&zero);

    /* Stale-only SOC sample also fails closed for charging. */
    fixture_t stale;
    fixture_up_ex(&stale, false, false);
    const uint64_t old_ts = uv_hrtime() - 4000ULL * 1000000ULL;
    assert_int_equal(iems_node_ingest_sample(stale.node, 1, IEMS_TAG_BATTERY_SOC, 50.0, old_ts),
                     0);
    actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(stale.node, -100.0, &actual_kw), 0);
    assert_float_equal(actual_kw, 0.0, 1e-9);
    assert_false(iems_node_bms_fresh(stale.node));
    fixture_down(&stale);
}

/* P0-1 / P2-3: non-finite BMS sample is the highest alarm, never NONE. */
static void test_bms_nan_sample_fails_closed(void **state) {
    (void)state;
    fixture_t f;
    fixture_up_ex(&f, false, false);
    const uint64_t ts = uv_hrtime();
    assert_int_equal(iems_node_ingest_sample(f.node, 1, IEMS_TAG_BATTERY_SOC, NAN, ts), 0);
    iems_bms_cluster_engine_t *bms = iems_node_get_bms(f.node);
    assert_int_equal(bms->racks[0].alarm_level, BMS_ALARM_LEVEL_3);
    assert_true(bms->is_emergency_trip);
    double actual_kw = -1.0;
    assert_int_equal(iems_node_dispatch_power(f.node, -100.0, &actual_kw), -3);
    assert_float_equal(actual_kw, 0.0, 1e-9);
    fixture_down(&f);
}

static void assert_pcs_status_no_verify(fixture_t *f) {
    iems_bess_pcs_status_t st;
    memset(&st, 0x5A, sizeof(st));
    assert_int_equal(iems_control_loop_read_pcs_status(&f->loop_ctx, 1, &st), IEMS_BESS_PORT_OK);
    assert_false(st.valid);
    assert_false(st.online);
    assert_false(st.onoff_acked);
    assert_int_equal(st.sample_ts_ns, 0u);
    assert_int_equal(st.fault_bits, 0u);
}

/* P1-1: PCS status comes from verified responses, not fabricated true/now. */
static void test_pcs_status_truthful_four_cases(void **state) {
    (void)state;
    fixture_t f;
    /* 1) No verification record. */
    fixture_up_ex(&f, true, false);
    assert_pcs_status_no_verify(&f);

    /* 2) Verification failed (no success yet). */
    f.exec.done_status = IEMS_WRITE_DONE_FAILED;
    assert_int_equal(node_apply_power(&f, 10.0), 0);
    iems_bess_pcs_status_t st;
    assert_int_equal(iems_control_loop_read_pcs_status(&f.loop_ctx, 1, &st), IEMS_BESS_PORT_OK);
    assert_false(st.valid);
    assert_false(st.online);
    assert_int_equal(st.sample_ts_ns, 0u);
    assert_true((st.fault_bits & 1u) != 0u);
    fixture_down(&f);

    /* 3) Verification timeout (no success yet). */
    fixture_up_ex(&f, true, false);
    f.exec.done_status = IEMS_WRITE_DONE_TIMEOUT;
    assert_int_equal(node_apply_power(&f, 10.0), 0);
    assert_int_equal(iems_control_loop_read_pcs_status(&f.loop_ctx, 1, &st), IEMS_BESS_PORT_OK);
    assert_false(st.valid);
    assert_false(st.online);
    assert_int_equal(st.sample_ts_ns, 0u);
    assert_true((st.fault_bits & 2u) != 0u);
    fixture_down(&f);

    /* 4) Normal verified response. */
    fixture_up_ex(&f, true, false);
    f.exec.done_status = IEMS_WRITE_DONE_OK;
    assert_int_equal(node_apply_power(&f, 10.0), 0);
    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    const uint64_t verified_ns = stats.last_verified_ts_ms * 1000000ULL;
    assert_int_equal(iems_control_loop_read_pcs_status(&f.loop_ctx, 1, &st), IEMS_BESS_PORT_OK);
    assert_true(st.valid);
    assert_true(st.online);
    assert_true(st.onoff_acked);
    assert_int_equal(st.fault_bits, 0u);
    assert_int_equal(st.sample_ts_ns, verified_ns);
    assert_true(st.sample_ts_ns <= uv_hrtime());
    assert_float_equal(st.measured_active_kw, 10.0, 1e-6);

    /* A later failure is a fault on the same verified snapshot (not "now"). */
    f.exec.done_status = IEMS_WRITE_DONE_FAILED;
    assert_int_equal(node_apply_power(&f, 20.0), 0);
    assert_int_equal(iems_control_loop_read_pcs_status(&f.loop_ctx, 1, &st), IEMS_BESS_PORT_OK);
    assert_true((st.fault_bits & 1u) != 0u);
    assert_false(st.online);
    assert_false(st.onoff_acked);
    assert_int_equal(st.sample_ts_ns, verified_ns);
    assert_float_equal(st.measured_active_kw, 10.0, 1e-6);
    fixture_down(&f);
}

/* PCS bootstrap: with no verified response the aggregate never dispatches
 * (target stays 0 because status is not valid). The control loop must send
 * one STRATEGY zero-power probe through the same 8005 sink, return the
 * distinguishable not-ready result without any non-zero write, and only send
 * the non-zero request on the next beat once the probe is verified. */
static void test_pcs_bootstrap_zero_probe_then_nonzero(void **state) {
    (void)state;
    fixture_t f;
    fixture_up_ex(&f, true, false);
    assert_pcs_status_no_verify(&f);
    assert_int_equal(f.exec.calls, 0);

    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    int rc = iems_control_loop_apply(&f.loop_ctx, f.bess, &out);
    assert_int_equal(rc, IEMS_CONTROL_LOOP_NOT_READY);
    assert_int_equal(f.exec.calls, 1);
    assert_int_equal(f.exec.bus_id, ROUTE_BUS);
    assert_int_equal(f.exec.slave_id, ROUTE_SLAVE);
    assert_int_equal(f.exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(f.exec.value, 0.0, 1e-9);

    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_STRATEGY].accepted, 1u);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_SAFETY].accepted, 0u);
    assert_int_equal(stats.verified_ok, 1u);
    assert_float_equal(stats.last_verified_kw, 0.0, 1e-9);

    /* Probe verified: the next beat sees a fresh valid status and dispatches
     * the non-zero strategy target. */
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 2);
    assert_int_equal(f.exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(f.exec.value, -100.0, 1e-6);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.by_source[IEMS_PCS_SOURCE_SAFETY].accepted, 0u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    fixture_down(&f);
}

/* Failed/timed-out probes must not spam one write per apply beat. */
static void test_pcs_probe_failure_timeout_throttled(void **state) {
    (void)state;
    const iems_write_done_status_t statuses[] = {IEMS_WRITE_DONE_FAILED,
                                                 IEMS_WRITE_DONE_TIMEOUT};
    for (size_t i = 0; i < sizeof(statuses) / sizeof(statuses[0]); i++) {
        fixture_t f;
        fixture_up_ex(&f, true, false);
        f.exec.done_status = statuses[i];
        iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);

        assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out),
                         IEMS_CONTROL_LOOP_NOT_READY);
        assert_int_equal(f.exec.calls, 1);
        assert_float_equal(f.exec.value, 0.0, 1e-9);

        /* Same stale window: no second probe, no non-zero command. */
        assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out),
                         IEMS_CONTROL_LOOP_NOT_READY);
        assert_int_equal(f.exec.calls, 1);
        assert_float_equal(f.exec.value, 0.0, 1e-9);

        iems_bess_pcs_status_t st;
        assert_int_equal(iems_control_loop_read_pcs_status(&f.loop_ctx, 1, &st),
                         IEMS_BESS_PORT_OK);
        assert_false(st.valid);
        assert_true(st.fault_bits != 0u);
        fixture_down(&f);
    }
}

/* After a failed probe the retry cadence is command_timeout (2 s). Simulate
 * the elapsed window on the monotonic probe clock; the retry must be a single
 * zero probe, verified so the following beat can dispatch non-zero. */
static void test_pcs_probe_retries_at_command_timeout(void **state) {
    (void)state;
    fixture_t f;
    fixture_up_ex(&f, true, false);
    f.exec.done_status = IEMS_WRITE_DONE_TIMEOUT;
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out),
                     IEMS_CONTROL_LOOP_NOT_READY);
    assert_int_equal(f.exec.calls, 1);

    /* Keep a non-zero last written value so the zero probe is not dropped by
     * the strategy deadband when retried (the real 2 s wait satisfies the
     * heartbeat in production; tests cannot wait two seconds). */
    f.exec.done_status = IEMS_WRITE_DONE_FAILED;
    assert_int_equal(node_apply_power(&f, 10.0), 0);
    f.exec.calls = 0;
    f.exec.value = 0.0;

    f.loop_ctx.last_probe_ms = uv_hrtime() / 1000000ULL - IEMS_CONTROL_LOOP_PROBE_RETRY_MS;
    f.exec.done_status = IEMS_WRITE_DONE_OK;
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out),
                     IEMS_CONTROL_LOOP_NOT_READY);
    assert_int_equal(f.exec.calls, 1);
    assert_float_equal(f.exec.value, 0.0, 1e-9);

    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 2);
    assert_float_equal(f.exec.value, -100.0, 1e-6);
    fixture_down(&f);
}

/* Drive a single PCS write failure/timeout through the production control
 * loop only: apply submits the failing command and then lets the aggregate
 * latch the active PCS fault, recovery comes from a verified zero-power probe
 * after the retry/heartbeat window, and reset_faults releases the latch only
 * after three healthy recovery beats. */
static void recover_from_pcs_write_fault(fixture_t *f, iems_write_done_status_t fail_status,
                                         bool check_reset_gate) {
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    f->exec.done_status = fail_status;
    assert_int_equal(iems_control_loop_apply(&f->loop_ctx, f->bess, &out), 0);
    assert_int_equal(f->exec.calls, 1);
    assert_float_equal(f->exec.value, -100.0, 1e-6);

    iems_bess_pcs_status_t st;
    assert_int_equal(iems_control_loop_read_pcs_status(&f->loop_ctx, 1, &st), IEMS_BESS_PORT_OK);
    assert_false(st.online);
    const uint32_t want_bit =
        fail_status == IEMS_WRITE_DONE_FAILED ? 1u : 2u;
    assert_true((st.fault_bits & want_bit) != 0u);

    /* Next apply refreshes the aggregate fault view (latching the active PCS
     * fault) and sends the throttled zero-power probe, which still fails. */
    assert_int_equal(iems_control_loop_apply(&f->loop_ctx, f->bess, &out),
                     IEMS_CONTROL_LOOP_NOT_READY);
    assert_int_equal(f->exec.calls, 2);
    assert_float_equal(f->exec.value, 0.0, 1e-9);
    assert_true(iems_bess_has_latched_faults(f->bess));
    assert_int_not_equal(iems_control_loop_reset_faults(&f->loop_ctx, f->bess), 0);
    assert_true(iems_bess_has_latched_faults(f->bess));

    if (check_reset_gate) {
        /* Fire unhealthy blocks the product reset entry. */
        iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(f->node);
        assert_non_null(fire);
        fire->is_pcs_emergency_stop = true;
        assert_int_not_equal(iems_control_loop_reset_faults(&f->loop_ctx, f->bess), 0);
        assert_true(iems_bess_has_latched_faults(f->bess));
        fire->is_pcs_emergency_stop = false;
    }

    /* Wait past the 1 s write heartbeat so the retried zero-power probe is not
     * dropped by the strategy deadband against the previous zero write, and
     * advance the probe retry clock past IEMS_CONTROL_LOOP_PROBE_RETRY_MS. */
    usleep(1100000u);
    f->loop_ctx.last_probe_ms = uv_hrtime() / 1000000ULL - IEMS_CONTROL_LOOP_PROBE_RETRY_MS;
    f->exec.calls = 0;
    f->exec.value = 0.0;
    f->exec.done_status = IEMS_WRITE_DONE_OK;
    assert_int_equal(iems_control_loop_recovery_tick(&f->loop_ctx, f->bess, true), 0);
    assert_int_equal(f->exec.calls, 1);
    assert_float_equal(f->exec.value, 0.0, 1e-9);
    assert_int_equal(iems_control_loop_read_pcs_status(&f->loop_ctx, 1, &st), IEMS_BESS_PORT_OK);
    assert_int_equal(st.fault_bits, 0u);
    assert_true(st.valid);

    /* Active fault is clear, but the latch needs the remaining healthy beats. */
    assert_true(iems_bess_has_latched_faults(f->bess));
    assert_int_equal(iems_control_loop_recovery_tick(&f->loop_ctx, f->bess, true), 0);
    assert_true(iems_bess_has_latched_faults(f->bess));
    assert_int_equal(iems_control_loop_recovery_tick(&f->loop_ctx, f->bess, true), 0);
    assert_false(iems_bess_has_latched_faults(f->bess));

    /* Cabinet participates in allocation again. */
    f->exec.calls = 0;
    f->exec.value = 0.0;
    assert_int_equal(iems_control_loop_apply(&f->loop_ctx, f->bess, &out), 0);
    assert_int_equal(f->exec.calls, 1);
    assert_float_equal(f->exec.value, -100.0, 1e-6);
}

/* P1-2: transient fault latches, reset is refused while active and accepted
 * only after health recovery; the cabinet rejoins allocation afterwards. */
static void test_fault_reset_requires_clear_and_healthy(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    recover_from_pcs_write_fault(&f, IEMS_WRITE_DONE_FAILED, true);
    fixture_down(&f);
}

/* Blocker regression: a failed PCS write must not deadlock FAULT forever. */
static void test_pcs_write_failed_recovers_via_probe(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    recover_from_pcs_write_fault(&f, IEMS_WRITE_DONE_FAILED, false);
    fixture_down(&f);
}

/* Blocker regression: a timed-out PCS write must not deadlock FAULT forever. */
static void test_pcs_write_timeout_recovers_via_probe(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    recover_from_pcs_write_fault(&f, IEMS_WRITE_DONE_TIMEOUT, false);
    fixture_down(&f);
}

/* The recovery probe must not be sent while fire/watchdog/BMS health or the
 * write/shadow gate is unhealthy. */
static void test_pcs_fault_probe_requires_health_and_gates(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f);
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    f.exec.done_status = IEMS_WRITE_DONE_FAILED;
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 1);

    /* Fire trip: apply is denied and recovery_tick does not probe. */
    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(f.node);
    assert_non_null(fire);
    fire->is_pcs_emergency_stop = true;
    assert_int_not_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(f.exec.calls, 1);
    assert_int_equal(iems_control_loop_recovery_tick(&f.loop_ctx, f.bess, true), 0);
    assert_int_equal(f.exec.calls, 1);
    fire->is_pcs_emergency_stop = false;

    /* BMS unhealthy (invalid NaN sample): no probe from apply or recovery. */
    assert_int_equal(iems_node_ingest_sample(f.node, 1, IEMS_TAG_BATTERY_SOC, NAN, uv_hrtime()),
                     0);
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out),
                     IEMS_CONTROL_LOOP_NOT_READY);
    assert_int_equal(f.exec.calls, 1);
    assert_int_equal(iems_control_loop_recovery_tick(&f.loop_ctx, f.bess, true), 0);
    assert_int_equal(f.exec.calls, 1);
    fixture_down(&f);

    /* Shadow mode: probe is refused before touching the sink. */
    fixture_t shadow;
    fixture_up(&shadow);
    shadow.exec.done_status = IEMS_WRITE_DONE_FAILED;
    assert_int_equal(iems_control_loop_apply(&shadow.loop_ctx, shadow.bess, &out), 0);
    assert_int_equal(shadow.exec.calls, 1);
    iems_execution_port_t port = {
        .ctx = &shadow.exec,
        .shadow_mode = true,
        .write_tag = fake_write,
    };
    assert_int_equal(iems_node_set_execution_port(shadow.node, port), 0);
    assert_int_not_equal(iems_control_loop_apply(&shadow.loop_ctx, shadow.bess, &out), 0);
    assert_int_equal(shadow.exec.calls, 1);
    assert_int_equal(iems_control_loop_recovery_tick(&shadow.loop_ctx, shadow.bess, true), 0);
    assert_int_equal(shadow.exec.calls, 1);
    fixture_down(&shadow);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_gate_defaults_and_health),
        cmocka_unit_test(test_strategy_closed_loop_verified),
        cmocka_unit_test(test_fire_trip_overrides_every_pcs_command),
        cmocka_unit_test(test_soc_full_blocks_charge),
        cmocka_unit_test(test_strategy_closed_loop_applies_q),
        cmocka_unit_test(test_site_config_file_is_accepted),
        cmocka_unit_test(test_site_config_fire_input_tags_validation),
        cmocka_unit_test(test_multi_cabinet_bess_create_refused),
        cmocka_unit_test(test_verified_kw_only_on_ok),
        cmocka_unit_test(test_bms_sampling_seam_and_soc_fail_closed),
        cmocka_unit_test(test_bms_nan_sample_fails_closed),
        cmocka_unit_test(test_pcs_status_truthful_four_cases),
        cmocka_unit_test(test_pcs_bootstrap_zero_probe_then_nonzero),
        cmocka_unit_test(test_pcs_probe_failure_timeout_throttled),
        cmocka_unit_test(test_pcs_probe_retries_at_command_timeout),
        cmocka_unit_test(test_fault_reset_requires_clear_and_healthy),
        cmocka_unit_test(test_pcs_write_failed_recovers_via_probe),
        cmocka_unit_test(test_pcs_write_timeout_recovers_via_probe),
        cmocka_unit_test(test_pcs_fault_probe_requires_health_and_gates),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
