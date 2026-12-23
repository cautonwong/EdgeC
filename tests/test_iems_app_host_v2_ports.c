/**
 * @file test_iems_app_host_v2_ports.c
 * @brief EAP-3 wiring proof: IEMS product callbacks for command/stream/secret.
 */

#define _POSIX_C_SOURCE 200809L

#include <cmocka.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "app_grant_cache.h"
#include "crypto_backend_test_support.h"
#include "edge_app_host.h"
#include "edge_time_trust.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "iems_app_host_ports.h"
#include "iems_driver_adapter.h"
#include "iems_fire_safety_interlock.h"
#include "iems_node.h"
#include "sqlite_service.h"
#include "support/node_create_test.h"

#define APP_BASE 131072u

typedef struct {
    int calls;
    int bus_id;
    uint32_t slave_id;
    uint32_t tag_id;
    double value;
    char proto[16];
} fake_exec_t;

static int fake_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                      const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    fake_exec_t *exec = (fake_exec_t *)ctx;
    (void)on_done;
    (void)on_done_user;
    exec->calls++;
    exec->bus_id = bus_id;
    exec->slave_id = slave_id;
    exec->tag_id = tag_id;
    exec->value = value;
    snprintf(exec->proto, sizeof(exec->proto), "%s", proto ? proto : "");
    return 0;
}

static const char *test_key_path(void *ctx) {
    (void)ctx;
    extern char **environ;
    const char *name = "EDGEC_DEVICE_KEY_PATH";
    size_t len = strlen(name);
    for (char **entry = environ; entry && *entry; entry++) {
        if (strncmp(*entry, name, len) == 0 && (*entry)[len] == '=') return *entry + len + 1;
    }
    return NULL;
}

static const edge_tag_meta_t kProductTags[] = {
    {.id = 1001, .name = "U_A", .type = "number", .unit = "V"},
    {.id = 1002, .name = "U_B", .type = "number", .unit = "V"},
    {.id = 1003, .name = "U_C", .type = "number", .unit = "V"},
    {.id = 1004, .name = "U_D", .type = "number", .unit = "V"},
    {.id = 1005, .name = "U_E", .type = "number", .unit = "V"},
};

static void test_iems_v2_ports_wired(void **state) {
    (void)state;
    char db_path[128];
    snprintf(db_path, sizeof(db_path), "/tmp/test_iems_v2_ports_%d.db", (int)getpid());
    unlink(db_path);
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    assert_non_null(raw);
    const char *route_sql =
        "CREATE TABLE IF NOT EXISTS poll_tasks (bus_id INTEGER, device_id INTEGER, "
        "tag_id INTEGER);"
        "INSERT INTO inventory (id, addr, protocol) VALUES (1, '7', 'MODBUS');"
        "INSERT INTO poll_tasks (bus_id, device_id, tag_id) VALUES (0, 1, 1001);"
        "INSERT INTO telemetry (wall_ts_us, tag_id, ts, val, q, synced) VALUES "
        "(1000000, 1001, 1000000, 12.5, 0, 0),"
        "(2000000, 1001, 2000000, 13.5, 0, 0);";
    assert_int_equal(sqlite3_exec(raw, route_sql, NULL, NULL, NULL), SQLITE_OK);

    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "IEMS_HOST_V2_%d", (int)getpid());
    iems_node_config_t node_cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = shm_name,
        .datahub_capacity = 128,
    };
    iems_node_storage_t storage;
    iems_node_t *node = iems_node_create_in_test(&storage, &loop, &node_cfg);
    assert_non_null(node);
    fake_exec_t exec = {0};
    assert_int_equal(iems_node_set_execution_port(
                         node, (iems_execution_port_t){.ctx = &exec, .write_tag = fake_write}),
                     0);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);

    char key_path[256];
    test_crypto_register_openssl_gcm();
    assert_int_equal(test_crypto_install_device_key(key_path, sizeof(key_path)), 0);
    edge_secret_sqlite_storage_t secret_storage;
    edge_secret_store_t secret_store =
        edge_secret_sqlite(db, test_key_path, NULL, &secret_storage);
    char secret_reason[128] = "";
    assert_int_equal(edge_secret_set(&secret_store, "demo", "vendor.token", "s3cr3t", 6,
                                     secret_reason, sizeof(secret_reason)),
                     EDGE_SECRET_OK);

    char alarm_db[128];
    snprintf(alarm_db, sizeof(alarm_db), "/tmp/test_iems_v2_alarm_%d.db", (int)getpid());
    unlink(alarm_db);
    iems_alarm_store_t *alarm_store = NULL;
    char alarm_err[128] = "";
    assert_int_equal(iems_alarm_store_open(alarm_db, &alarm_store, alarm_err, sizeof(alarm_err)),
                     IEMS_ALARM_STORE_OK);
    assert_non_null(alarm_store);

    app_grant_cache_t *grants = calloc(1, app_grant_cache_storage_size());
    assert_non_null(grants);
    assert_non_null(app_grant_cache_init_in(grants, app_grant_cache_storage_size()));
    const app_grant_cache_grant_t grants_init[] = {
        {"demo", "command.submit", "U_A", 1},
        {"demo", "stream.read", "", 1},
        {"demo", "tags.read", "U_A", 1},
        {"demo", "tags.read", "U_B", 1},
        {"demo", "tags.read", "U_C", 1},
        {"demo", "tags.read", "U_D", 1},
        {"demo", "tags.read", "U_E", 1},
        {"demo", "secrets.read", "vendor.token", 1},
        {"demo", "secrets.read", "big.secret", 1},
        {"demo", "alarms.emit", "app.alarm.1", 1},
        {"demo", "alarms.emit", "core.alarm", 1},
    };
    assert_int_equal(app_grant_cache_set(grants, grants_init,
                                         sizeof(grants_init) / sizeof(grants_init[0]), NULL, 0,
                                         1),
                     0);

    iems_app_host_ctx_t ctx = {
        .app_id = "demo",
        .hub = iems_node_get_datahub(node),
        .store = iems_node_get_point_store(node),
        .latest_value = *iems_node_get_latest_value_port(node),
        .db = db,
        .node = node,
        .product_tags = kProductTags,
        .product_tag_count = 5,
        .app_base = APP_BASE,
        .grants = grants,
        .alarm_store = alarm_store,
    };
    app_host_ports_t ports;
    iems_app_host_ports_init(&ports, &ctx);
    /* init refreshes the snapshot from SQLite; the test seeds the cache directly. */
    assert_int_equal(app_grant_cache_set(grants, grants_init,
                                         sizeof(grants_init) / sizeof(grants_init[0]), NULL, 0,
                                         1),
                     0);
    assert_non_null(ports.command_submit);
    assert_non_null(ports.stream_pull);
    assert_non_null(ports.stream_ack);
    assert_non_null(ports.secret_get);
    assert_non_null(ports.alarm_raise);
    assert_non_null(ports.alarm_clear);
    assert_non_null(ports.point_history_query);
    assert_non_null(ports.wall_ms);

    char reason[128] = "";
    uint32_t handle = 0;
    uint8_t access = 0;
    assert_int_equal(ports.resolve(ports.ctx, "U_A", &handle, &access, reason, sizeof(reason)), 0);
    assert_int_equal(handle, 1001u);
    app_host_sample_t sample = {.kind = APP_HOST_VALUE_FLOAT, .number = 42.5};
    char out_req[64] = "";
    assert_int_equal(ports.command_submit(ports.ctx, handle, &sample, "req-1", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     0);
    assert_string_equal(out_req, "req-1");
    assert_int_equal(exec.calls, 1);
    assert_int_equal(exec.bus_id, 0);
    assert_int_equal(exec.slave_id, 7u);
    assert_int_equal(exec.tag_id, 1001u);
    assert_float_equal(exec.value, 42.5, 0.0);
    assert_string_equal(exec.proto, "ModbusRTU");

    /* Shadow, disabled writes, and fire interlock all reject before execution. */
    assert_int_equal(iems_node_set_execution_port(
                         node, (iems_execution_port_t){
                                   .ctx = &exec, .write_tag = fake_write, .shadow_mode = true}),
                     0);
    assert_int_equal(ports.command_submit(ports.ctx, handle, &sample, "req-shadow", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(exec.calls, 1);
    assert_int_equal(iems_node_set_execution_port(
                         node, (iems_execution_port_t){.ctx = &exec, .write_tag = fake_write}),
                     0);
    assert_int_equal(iems_node_set_write_enable(node, false), 0);
    assert_int_equal(ports.command_submit(ports.ctx, handle, &sample, "req-off", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_int_equal(exec.calls, 1);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);
    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(node);
    assert_non_null(fire);
    fire->current_stage = FIRE_STAGE_2_ALARM;
    assert_int_equal(ports.command_submit(ports.ctx, handle, &sample, "req-fire", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_int_equal(exec.calls, 1);
    fire->current_stage = FIRE_STAGE_NORMAL;

    app_host_stream_record_t records[4];
    size_t count = 0;
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 4, records, 4, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 2);
    assert_int_equal(records[0].cursor, 1ull);
    assert_int_equal(records[0].handle, 1001u);
    assert_float_equal(records[0].sample.number, 12.5, 0.0);
    assert_int_equal(ports.stream_ack(ports.ctx, 1ull, reason, sizeof(reason)), 0);
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 4, records, 4, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 1);
    assert_int_equal(records[0].cursor, 2ull);
    assert_int_equal(ports.stream_ack(ports.ctx, 2ull, reason, sizeof(reason)), 0);
    sqlite3_stmt *stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(raw,
                                        "SELECT acked_cursor FROM app_stream_state "
                                        "WHERE app_id='demo';",
                                        -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    assert_int_equal(sqlite3_column_int64(stmt, 0), 2);
    sqlite3_finalize(stmt);
    assert_int_equal(sqlite3_prepare_v2(raw,
                                        "SELECT COUNT(*) FROM app_stream_cursor "
                                        "WHERE app_id='demo';",
                                        -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    assert_int_equal(sqlite3_column_int64(stmt, 0), 0);
    sqlite3_finalize(stmt);

    /* 100 unauthorized rows before 5 authorized rows sharing one timestamp:
     * tag_id filtering precedes LIMIT, and the durable bookmark keeps every
     * shared-timestamp row across the 2-row batch boundary with ack pruning. */
    sqlite3_stmt *ins = NULL;
    assert_int_equal(sqlite3_prepare_v2(raw,
                                        "INSERT INTO telemetry (wall_ts_us, tag_id, ts, val, q, "
                                        "synced) VALUES (?, ?, ?, ?, 0, 0);",
                                        -1, &ins, NULL),
                     SQLITE_OK);
    for (int i = 0; i < 100; i++) {
        sqlite3_bind_int64(ins, 1, 5000000 + i);
        sqlite3_bind_int64(ins, 2, 9);
        sqlite3_bind_int64(ins, 3, 5000000 + i);
        sqlite3_bind_double(ins, 4, 1.0);
        assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
        sqlite3_reset(ins);
    }
    for (int i = 0; i < 5; i++) {
        sqlite3_bind_int64(ins, 1, 6000000);
        sqlite3_bind_int64(ins, 2, 1001 + i);
        sqlite3_bind_int64(ins, 3, 6000000);
        sqlite3_bind_double(ins, 4, 20.0 + i);
        assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
        sqlite3_reset(ins);
    }
    sqlite3_finalize(ins);
    int seen = 0;
    for (int batch = 0; batch < 3; batch++) {
        assert_int_equal(ports.stream_pull(ports.ctx, 0, 2, records, 2, &count, reason,
                                           sizeof(reason)),
                         0);
        assert_true(count == (size_t)(batch < 2 ? 2 : 1));
        for (size_t i = 0; i < count; i++) {
            assert_int_equal(records[i].handle, (uint32_t)(1001 + seen));
            assert_int_equal(records[i].cursor, (uint64_t)(3 + seen));
            assert_int_equal(records[i].ts_ms, 6000ull);
            assert_float_equal(records[i].sample.number, 20.0f + (float)seen, 0.0f);
            assert_int_equal(ports.stream_ack(ports.ctx, records[i].cursor, reason,
                                              sizeof(reason)),
                             0);
            seen++;
        }
    }
    assert_int_equal(seen, 5);
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 2, records, 2, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 0);

    char out[64] = "";
    assert_int_equal(ports.secret_get(ports.ctx, "vendor.token", out, sizeof(out), reason,
                                      sizeof(reason)),
                     0);
    assert_string_equal(out, "s3cr3t");

    /* Too-large and missing secrets cleanse the caller's out buffer. */
    const char *big = "0123456789abcdefghijklmnop";
    assert_int_equal(edge_secret_set(&secret_store, "demo", "big.secret", big, strlen(big),
                                     secret_reason, sizeof(secret_reason)),
                     EDGE_SECRET_OK);
    char small[8];
    memset(small, 0xA5, sizeof(small));
    assert_int_equal(ports.secret_get(ports.ctx, "big.secret", small, sizeof(small), reason,
                                      sizeof(reason)),
                     -1);
    assert_string_equal(reason, "too_large");
    for (size_t i = 0; i < sizeof(small); i++) assert_int_equal((unsigned char)small[i], 0);

    /* Real IEMS alarm management store wiring: app alarms carry source app.demo,
     * core alarms stay isolated even when alarms.emit is granted. */
    assert_int_equal(ports.alarm_raise(ports.ctx, "app.alarm.1", "critical", "over temp", reason,
                                       sizeof(reason)),
                     0);
    iems_alarm_mgmt_row_t alarm_rows[8];
    uint32_t alarm_count = 0;
    assert_int_equal(iems_alarm_store_query(alarm_store, 0, (int64_t)edge_time_now_wall_ms(), 10,
                                            alarm_rows, 8, &alarm_count),
                     IEMS_ALARM_STORE_OK);
    int found_app_alarm = 0;
    for (uint32_t i = 0; i < alarm_count; i++) {
        if (strcmp(alarm_rows[i].source, "app.demo") == 0 &&
            strcmp(alarm_rows[i].level, "critical") == 0 &&
            strcmp(alarm_rows[i].message, "over temp") == 0) {
            found_app_alarm = 1;
        }
    }
    assert_int_equal(found_app_alarm, 1);
    assert_int_equal(ports.alarm_raise(ports.ctx, "core.alarm", "critical", "spoof", reason,
                                       sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(iems_alarm_store_raise(alarm_store, "PCS", 4242u, "critical", "core trip",
                                            (int64_t)edge_time_now_wall_ms()),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(ports.alarm_clear(ports.ctx, "core.alarm", reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports.alarm_clear(ports.ctx, "app.alarm.1", reason, sizeof(reason)), 0);
    alarm_count = 0;
    assert_int_equal(iems_alarm_store_query(alarm_store, 0, (int64_t)edge_time_now_wall_ms(), 10,
                                            alarm_rows, 8, &alarm_count),
                     IEMS_ALARM_STORE_OK);
    int core_still_active = 0;
    for (uint32_t i = 0; i < alarm_count; i++) {
        assert_true(strcmp(alarm_rows[i].source, "app.demo") != 0);
        if (strcmp(alarm_rows[i].source, "PCS") == 0 && strcmp(alarm_rows[i].code, "4242") == 0) {
            core_still_active = 1;
        }
    }
    assert_int_equal(core_still_active, 1);

    /* GC/pruning removes oldest rows; after DB close/reopen the durable
     * bookmark still delivers new rows with cursors strictly above acked C. */
    assert_int_equal(sqlite3_exec(raw, "DELETE FROM telemetry WHERE wall_ts_us < 6000000;", NULL,
                                  NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_prepare_v2(raw,
                                        "INSERT INTO telemetry (wall_ts_us, tag_id, ts, val, q, "
                                        "synced) VALUES (?, ?, ?, ?, 0, 0);",
                                        -1, &ins, NULL),
                     SQLITE_OK);
    sqlite3_bind_int64(ins, 1, 7000000);
    sqlite3_bind_int64(ins, 2, 1001);
    sqlite3_bind_int64(ins, 3, 7000000);
    sqlite3_bind_double(ins, 4, 30.0);
    assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
    sqlite3_reset(ins);
    sqlite3_bind_int64(ins, 1, 7000000);
    sqlite3_bind_int64(ins, 2, 1002);
    sqlite3_bind_int64(ins, 3, 7000000);
    sqlite3_bind_double(ins, 4, 31.0);
    assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
    sqlite3_finalize(ins);
    sqlite_svc_destroy(db);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    ctx.db = db;
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 4, records, 4, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 2);
    assert_true(records[0].cursor > 7ull);
    assert_true(records[1].cursor > records[0].cursor);
    assert_int_equal(records[0].handle, 1001u);
    assert_int_equal(records[1].handle, 1002u);
    assert_float_equal(records[0].sample.number, 30.0, 0.0);
    assert_float_equal(records[1].sample.number, 31.0, 0.0);
    assert_int_equal(records[0].ts_ms, 7000ull);
    assert_int_equal(ports.stream_ack(ports.ctx, records[1].cursor, reason, sizeof(reason)), 0);

    /* Manifest-style boolean stream.read + profile handle 40001 must map to
     * SnF tag_id 1001 on query and back to handle 40001 on output; a negative
     * SQLite timestamp clamps to ts_ms 0 instead of wrapping. */
    assert_int_equal(sqlite3_prepare_v2(raw,
                                        "INSERT INTO telemetry (wall_ts_us, tag_id, ts, val, q, "
                                        "synced) VALUES (?, ?, ?, ?, 0, 0);",
                                        -1, &ins, NULL),
                     SQLITE_OK);
    sqlite3_bind_int64(ins, 1, -500000);
    sqlite3_bind_int64(ins, 2, 1001);
    sqlite3_bind_int64(ins, 3, -500000);
    sqlite3_bind_double(ins, 4, -1.0);
    assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
    sqlite3_finalize(ins);
    const app_grant_cache_grant_t profile_grants[] = {
        {"profileapp", "stream.read", "", 1},
        {"profileapp", "tags.read", "product.iems.area.voltage.avg", 1},
        {"profileapp", "history.read", "product.iems.area.voltage.avg", 1},
    };
    assert_int_equal(app_grant_cache_set(grants, profile_grants, 3, NULL, 0, 3), 0);
    app_host_product_ctx_t shared2 = {
        .app_id = "profileapp", .product = &ctx.product, .grants = grants};
    app_host_ports_t ports2;
    app_host_product_ports_init(&ports2, &shared2);
    app_host_stream_record_t recs2[4];
    size_t count2 = 0;
    assert_int_equal(ports2.stream_pull(ports2.ctx, 0, 4, recs2, 4, &count2, reason,
                                        sizeof(reason)),
                     0);
    assert_int_equal(count2, 3);
    assert_int_equal(recs2[0].handle, 40001u);
    assert_int_equal(recs2[1].handle, 40001u);
    assert_int_equal(recs2[2].handle, 40001u);
    assert_int_equal(recs2[0].ts_ms, 0ull);
    assert_float_equal(recs2[0].sample.number, -1.0, 0.0);
    assert_float_equal(recs2[1].sample.number, 20.0, 0.0);
    assert_float_equal(recs2[2].sample.number, 30.0, 0.0);
    assert_int_equal(recs2[0].cursor, 1ull);
    assert_int_equal(recs2[1].cursor, 2ull);
    assert_int_equal(recs2[2].cursor, 3ull);

    /* point_history_query uses point_history.h over real SQLite telemetry with
     * IEMS profile handle 40001 translated to product tag 1001 and bounded rows. */
    app_host_history_row_t hist[16];
    size_t hist_count = 0;
    assert_int_equal(ports2.point_history_query(ports2.ctx, 40001u, 0, 8000, 2, hist, 16,
                                                &hist_count, reason, sizeof(reason)),
                     0);
    assert_int_equal(hist_count, 2);
    assert_int_equal(hist[0].ts_ms, 7000);
    assert_float_equal(hist[0].sample.number, 30.0, 0.0);
    assert_int_equal(hist[0].sample.quality, APP_HOST_QUALITY_GOOD);
    assert_int_equal(hist[1].ts_ms, 6000);
    assert_float_equal(hist[1].sample.number, 20.0, 0.0);
    assert_int_equal(ports2.point_history_query(ports2.ctx, 40001u, 6000, 7000, 10, hist, 16,
                                                &hist_count, reason, sizeof(reason)),
                     0);
    assert_int_equal(hist_count, 2);
    assert_int_equal(hist[0].ts_ms, 7000);
    assert_int_equal(hist[1].ts_ms, 6000);
    assert_int_equal(ports2.point_history_query(ports2.ctx, 40001u, 0, 8000, 10, hist, 16,
                                                &hist_count, reason, sizeof(reason)),
                     0);
    assert_int_equal(hist_count, 3);
    assert_int_equal(hist[2].ts_ms, 0);
    assert_float_equal(hist[2].sample.number, -1.0, 0.0);
    hist_count = 99;
    assert_int_equal(ports2.point_history_query(ports2.ctx, 40001u, 0, 8000, 0, hist, 16,
                                                &hist_count, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "invalid");
    assert_int_equal(hist_count, 0);
    assert_int_equal(ports2.point_history_query(ports2.ctx, 40001u, 5000, 1000, 2, hist, 16,
                                                &hist_count, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "invalid");
    assert_int_equal(ports2.point_history_query(ports2.ctx, 40001u, 0, 8000, 501, hist, 16,
                                                &hist_count, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "invalid");
    assert_int_equal(ports2.point_history_query(ports2.ctx, 40002u, 0, 8000, 2, hist, 16,
                                                &hist_count, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_scope");

    /* A failing sqlite3_step (constraint here) must surface as internal, not
     * a successful empty/truncated pull. */
    assert_int_equal(sqlite3_exec(raw,
                                  "CREATE TRIGGER fail_stream_cursor BEFORE INSERT ON "
                                  "app_stream_cursor BEGIN SELECT RAISE(ABORT, 'boom'); END;",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    const app_grant_cache_grant_t error_grants[] = {
        {"errtest", "stream.read", "", 1},
        {"errtest", "tags.read", "U_A", 1},
    };
    assert_int_equal(app_grant_cache_set(grants, error_grants, 2, NULL, 0, 4), 0);
    app_host_product_ctx_t shared3 = {
        .app_id = "errtest", .product = &ctx.product, .grants = grants};
    app_host_ports_t ports3;
    app_host_product_ports_init(&ports3, &shared3);
    app_host_stream_record_t recs3[4];
    size_t count3 = 99;
    char reason3[128] = "";
    assert_int_equal(ports3.stream_pull(ports3.ctx, 0, 4, recs3, 4, &count3, reason3,
                                        sizeof(reason3)),
                     -1);
    assert_string_equal(reason3, "internal");
    assert_int_equal(count3, 0);
    assert_int_equal(sqlite3_exec(raw, "DROP TRIGGER fail_stream_cursor;", NULL, NULL, NULL),
                     SQLITE_OK);

    iems_alarm_store_close(alarm_store);
    iems_node_destroy(node);
    sqlite_svc_destroy(db);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    free(grants);
    unlink(alarm_db);
    char alarm_side[160];
    snprintf(alarm_side, sizeof(alarm_side), "%s-wal", alarm_db);
    unlink(alarm_side);
    snprintf(alarm_side, sizeof(alarm_side), "%s-shm", alarm_db);
    unlink(alarm_side);
    unlink(db_path);
    char side[160];
    snprintf(side, sizeof(side), "%s-wal", db_path);
    unlink(side);
    snprintf(side, sizeof(side), "%s-shm", db_path);
    unlink(side);
    unlink(key_path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_iems_v2_ports_wired),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
