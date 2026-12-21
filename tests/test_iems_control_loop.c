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
} fixture_t;

static void fixture_up(fixture_t *f) {
    memset(f, 0, sizeof(*f));
    assert_int_equal(uv_loop_init(&f->loop), 0);
    char shm[64];
    snprintf(shm, sizeof(shm), "W203_CTRL_%d", (int)getpid());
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
    assert_int_equal(iems_node_update_bms_rack(f->node, 1, 750.0, 10.0, 50.0, 28.0), 0);

    iems_site_config_default(&f->site);
    f->site.pcs_write_enable = true;
    iems_control_loop_init(&f->loop_ctx, f->node, NULL, 1, iems_node_max_pcs_power_kw(f->node));
    f->loop_ctx.route_cached = true;
    f->loop_ctx.route = (iems_device_route_t){
        .bus_id = ROUTE_BUS, .slave_id = ROUTE_SLAVE, .protocol = ROUTE_PROTO};
    f->bess = iems_control_loop_bess_create(&f->loop_ctx, &f->bess_storage, &f->site);
    assert_non_null(f->bess);
    assert_int_equal(iems_node_set_write_enable(f->node, true), 0);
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
    assert_int_equal(stats.verified_ok, 1u);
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
    assert_int_equal(stats.verified_ok, 2u);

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
    /* Soft max 95: a charge request at 99% SOC must not reach the device. */
    assert_int_equal(iems_node_update_bms_rack(f.node, 1, 750.0, 10.0, 99.0, 28.0), 0);
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    int rc = iems_control_loop_apply(&f.loop_ctx, f.bess, &out);
    if (f.exec.calls > 0) assert_float_equal(f.exec.value, 0.0, 1e-9);
    assert_true(rc <= 0);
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
    iems_strategy_host_output_t out = output(-100.0, IEMS_STRAT_OK);
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    iems_pcs_command_stats_t stats;
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_ok, 1u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    const uint64_t first_verified_ts = stats.last_verified_ts_ms;

    f.exec.done_status = IEMS_WRITE_DONE_TIMEOUT;
    out.pcs_p_kw = -120.0;
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_timeout, 1u);
    assert_int_equal(stats.verified_ok, 1u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    assert_int_equal(stats.last_verified_ts_ms, first_verified_ts);

    f.exec.done_status = IEMS_WRITE_DONE_FAILED;
    out.pcs_p_kw = -140.0;
    assert_int_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_failed, 1u);
    assert_int_equal(stats.verified_ok, 1u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);

    f.exec.invoke_done = false;
    f.exec.ret = -5;
    out.pcs_p_kw = -160.0;
    assert_int_not_equal(iems_control_loop_apply(&f.loop_ctx, f.bess, &out), 0);
    assert_int_equal(iems_node_get_pcs_command_stats(f.node, &stats), 0);
    assert_int_equal(stats.verified_failed, 1u);
    assert_int_equal(stats.verified_ok, 1u);
    assert_float_equal(stats.last_verified_kw, -100.0, 1e-6);
    fixture_down(&f);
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
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
