/**
 * @file test_dcu_app_host_v2_ports.c
 * @brief EAP-3 wiring proof: DCU product callbacks for command/stream/secret.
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
#include "../targets/dcu/app/config_load.h"
#include "crypto_backend_test_support.h"
#include "dcu_app_host_ports.h"
#include "dcu_inventory.h"
#include "dcu_node.h"
#include "dcu_router.h"
#include "dlt645_codec.h"
#include "edge_app_host.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "sqlite_service.h"
#include "support/node_create_test.h"

#define APP_BASE (MAX_METERS * DCU_SLOTS_PER_DEVICE)

typedef struct {
    int calls;
    int bus_id;
    char protocol[16];
    uint32_t meter_idx;
    size_t desc_len;
    dlt645_ctrl_desc_t desc;
} fake_control_t;

static int fake_control_submit(void *ctx, int bus_id, const char *protocol, uint32_t meter_idx,
                               const void *desc, size_t desc_len, dcu_control_done_cb done,
                               void *user_data) {
    (void)done;
    (void)user_data;
    fake_control_t *f = ctx;
    f->calls++;
    f->bus_id = bus_id;
    snprintf(f->protocol, sizeof(f->protocol), "%s", protocol ? protocol : "");
    f->meter_idx = meter_idx;
    f->desc_len = desc_len;
    memset(&f->desc, 0, sizeof(f->desc));
    if (desc && desc_len >= sizeof(dlt645_ctrl_desc_t)) {
        memcpy(&f->desc, desc, sizeof(f->desc));
    }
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

static void unlink_db(const char *path) {
    unlink(path);
    char side[320];
    snprintf(side, sizeof(side), "%s-wal", path);
    unlink(side);
    snprintf(side, sizeof(side), "%s-shm", path);
    unlink(side);
}

static void test_dcu_v2_ports_wired(void **state) {
    (void)state;
    char platform_db[128];
    char node_db[128];
    snprintf(platform_db, sizeof(platform_db), "/tmp/test_dcu_v2_platform_%d.db", (int)getpid());
    snprintf(node_db, sizeof(node_db), "/tmp/test_dcu_v2_node_%d.db", (int)getpid());
    unlink_db(platform_db);
    unlink_db(node_db);
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = platform_db};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);

    char product_name[64];
    snprintf(product_name, sizeof(product_name), "DCU_HOST_V2_%d", (int)getpid());
    setenv("EDGE_SHM_NAME", product_name, 1);
    char key_path[256];
    test_crypto_register_openssl_gcm();
    assert_int_equal(test_crypto_install_device_key(key_path, sizeof(key_path)), 0);
    assert_int_equal(dcu_config_load(0, NULL, NULL, 0), 0);
    edge_secret_sqlite_storage_t secret_storage;
    edge_secret_store_t secret_store =
        edge_secret_sqlite(db, test_key_path, NULL, &secret_storage);
    char secret_reason[128] = "";
    assert_int_equal(edge_secret_set(&secret_store, "demo", "vendor.token", "dcu-secret", 10,
                                     secret_reason, sizeof(secret_reason)),
                     EDGE_SECRET_OK);
    const char *big = "0123456789abcdefghijklmnop";
    assert_int_equal(edge_secret_set(&secret_store, "demo", "big.secret", big, strlen(big),
                                     secret_reason, sizeof(secret_reason)),
                     EDGE_SECRET_OK);

    dcu_node_config_t node_cfg = {.product_name = product_name,
                                  .db_path = node_db,
                                  .datahub_capacity = 256,
                                  .ring_capacity = 256,
                                  .poll_interval_ms = 100};
    size_t storage_size = dcu_node_storage_size(&node_cfg);
    void *node_mem = malloc(storage_size);
    assert_non_null(node_mem);
    dcu_node_t *node = dcu_node_create_in_test(node_mem, storage_size, &loop, &node_cfg);
    assert_non_null(node);

    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    assert_int_equal(dcu_inventory_add(inv, "202610180001", "DLT645", 9600, 5), 0);
    assert_int_equal(dcu_inventory_add(inv, "202610180002", "DLT645", 9600, 6), 0);
    production_meter_t *offline = dcu_inventory_get(inv, "202610180002");
    assert_non_null(offline);
    offline->is_online = false;
    assert_int_equal(dcu_node_set_relay(node, 0x20000400u, "202610180001", 5), 0);
    assert_int_equal(dcu_node_set_relay(node, 0x20000401u, "202610180001", 5), 0);
    assert_int_equal(dcu_node_set_relay(node, 0x20000402u, "202610180002", 6), 0);
    fake_control_t control = {0};
    assert_int_equal(dcu_node_set_control_port(
                         node, (dcu_control_port_t){
                                   .ctx = &control, .submit = fake_control_submit}),
                     0);

    app_grant_cache_t *grants = calloc(1, app_grant_cache_storage_size());
    assert_non_null(grants);
    assert_non_null(app_grant_cache_init_in(grants, app_grant_cache_storage_size()));
    const app_grant_cache_grant_t grants_init[] = {
        {"demo", "stream.read", "", 1},
        {"demo", "tags.read", "product.dcu.area.voltage.min", 1},
        {"demo", "tags.read", "product.dcu.area.voltage.avg", 1},
        {"demo", "tags.read", "product.dcu.area.voltage.max", 1},
        {"demo", "tags.read", "relay.0x20000400", 1},
        {"demo", "tags.read", "relay.0x20000401", 1},
        {"demo", "secrets.read", "vendor.token", 1},
        {"demo", "secrets.read", "big.secret", 1},
        {"demo", "command.submit", "relay.0x20000400", 1},
        {"demo", "command.submit", "relay.0x20000402", 1},
        {"demo", "command.submit", "relay.0x20000499", 1},
        {"demo", "history.read", "product.dcu.area.voltage.min", 1},
        {"demo", "alarms.emit", "app.alarm.1", 1},
        {"demo", "alarms.emit", "core.alarm", 1},
        {"demo", "alarms.emit", "shared", 1},
    };
    assert_int_equal(app_grant_cache_set(grants, grants_init,
                                         sizeof(grants_init) / sizeof(grants_init[0]), NULL, 0,
                                         1),
                     0);

    dcu_app_host_ctx_t ctx = {
        .app_id = "demo",
        .hub = dcu_node_get_datahub(node),
        .store = dcu_node_get_point_store(node),
        .latest_value = *dcu_node_get_latest_value_port(node),
        .db = db,
        .node = node,
        .app_base = APP_BASE,
        .grants = grants,
    };
    app_host_ports_t ports;
    dcu_app_host_ports_init(&ports, &ctx);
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
    assert_int_equal(ports.resolve(ports.ctx, "relay.0x20000400", &handle, &access, reason,
                                   sizeof(reason)),
                     0);
    assert_int_equal(handle, 0x20000400u);

    /* Real dcu_storage_init schema (timestamp,tag_id,value,device_id,quality). */
    dcu_storage_t *storage = dcu_node_get_storage(node);
    assert_non_null(storage);
    assert_non_null(storage->db);
    assert_int_equal(
        dcu_storage_write_telemetry(storage, "202610180001", 1, 0x20010200u, 231.5), 0);
    assert_int_equal(
        dcu_storage_write_telemetry(storage, "202610180001", 1, 0x20010200u, 232.5), 0);
    assert_int_equal(dcu_storage_flush(storage), 0);

    app_host_stream_record_t records[4];
    size_t count = 0;
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 1, records, 1, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 1);
    assert_int_equal(records[0].cursor, 1ull);
    assert_int_equal(records[0].handle, 0x20010200u);
    assert_float_equal(records[0].sample.number, 231.5, 0.0);
    assert_true(records[0].ts_ms > 0);
    assert_int_equal(records[0].ts_ms % 1000, 0);
    assert_int_equal(ports.stream_ack(ports.ctx, 1ull, reason, sizeof(reason)), 0);

    /* point_history_query via point_history.h over real DCU telemetry. */
    app_host_history_row_t hist[8];
    size_t hist_count = 0;
    assert_int_equal(ports.point_history_query(ports.ctx, 0x20010200u, 0, 9000000000000ULL, 2,
                                                hist, 8, &hist_count, reason, sizeof(reason)),
                     0);
    assert_int_equal(hist_count, 2);
    assert_float_equal(hist[0].sample.number, 232.5, 0.0);
    assert_float_equal(hist[1].sample.number, 231.5, 0.0);
    assert_true(hist[0].ts_ms > 0 && hist[0].ts_ms % 1000 == 0);
    assert_int_equal(hist[0].sample.quality, APP_HOST_QUALITY_GOOD);
    hist_count = 99;
    assert_int_equal(ports.point_history_query(ports.ctx, 0x20010200u, 5000, 1000, 2, hist, 8,
                                                &hist_count, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "invalid");
    assert_int_equal(hist_count, 0);
    assert_int_equal(ports.point_history_query(ports.ctx, 0x20010200u, 0, 9000000000000ULL, 501,
                                                hist, 8, &hist_count, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "invalid");
    assert_int_equal(ports.point_history_query(ports.ctx, 0x20010201u, 0, 9000000000000ULL, 2,
                                                hist, 8, &hist_count, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_scope");

    /* Real DCU SOE alarm engine wiring with app.<id> source isolation. */
    const dcu_soe_event_engine_t *soe = dcu_node_get_soe_engine(node);
    assert_non_null(soe);
    uint32_t active_before = dcu_soe_get_active_alarms(soe);
    assert_int_equal(ports.alarm_raise(ports.ctx, "app.alarm.1", "critical", "over temp", reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(dcu_soe_get_active_alarms(soe), active_before + 1);
    assert_int_equal(dcu_soe_app_alarm_active(soe, "app.demo", "app.alarm.1"), 1);
    assert_int_equal(ports.alarm_raise(ports.ctx, "app.alarm.1", "critical", "retry", reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(dcu_soe_get_active_alarms(soe), active_before + 1);
    assert_int_equal(ports.alarm_raise(ports.ctx, "core.alarm", "critical", "spoof", reason,
                                       sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(ports.alarm_clear(ports.ctx, "core.alarm", reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(dcu_soe_get_active_alarms(soe), active_before + 1);
    assert_int_equal(dcu_node_app_alarm_raise(node, "app.other", "shared", "critical", "sibling",
                                              1),
                     0);
    assert_int_equal(dcu_soe_get_active_alarms(soe), active_before + 2);
    assert_int_equal(ports.alarm_clear(ports.ctx, "shared", reason, sizeof(reason)), 0);
    assert_int_equal(dcu_soe_app_alarm_active(soe, "app.other", "shared"), 1);
    assert_int_equal(ports.alarm_clear(ports.ctx, "app.alarm.1", reason, sizeof(reason)), 0);
    assert_int_equal(dcu_soe_app_alarm_active(soe, "app.demo", "app.alarm.1"), 0);
    assert_int_equal(dcu_soe_get_active_alarms(soe), active_before + 1);
    assert_int_equal(dcu_node_app_alarm_clear(node, "app.other", "shared", 2), 0);
    assert_int_equal(dcu_soe_get_active_alarms(soe), active_before);

    char out[64] = "";
    assert_int_equal(ports.secret_get(ports.ctx, "vendor.token", out, sizeof(out), reason,
                                      sizeof(reason)),
                     0);
    assert_string_equal(out, "dcu-secret");
    char small[8];
    memset(small, 0xA5, sizeof(small));
    assert_int_equal(ports.secret_get(ports.ctx, "big.secret", small, sizeof(small), reason,
                                      sizeof(reason)),
                     -1);
    assert_string_equal(reason, "too_large");
    for (size_t i = 0; i < sizeof(small); i++) assert_int_equal((unsigned char)small[i], 0);

    /* Command through the public host port (relay scope ACL + relay map + online). */
    app_host_sample_t trip = {.kind = APP_HOST_VALUE_BOOLEAN, .boolean = true};
    char out_req[64] = "";
    assert_int_equal(ports.command_submit(ports.ctx, 0x20000400u, &trip, "req-1", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     0);
    assert_string_equal(out_req, "req-1");
    assert_int_equal(control.calls, 1);
    assert_int_equal(control.bus_id, 5);
    assert_int_equal(control.meter_idx, 0u);
    assert_string_equal(control.protocol, "DLT645");
    assert_int_equal(control.desc_len, sizeof(dlt645_ctrl_desc_t));
    assert_int_equal(control.desc.cmd_type, DLT645_CMD_TRIP);

    app_host_sample_t allow = {.kind = APP_HOST_VALUE_BOOLEAN, .boolean = false};
    assert_int_equal(ports.command_submit(ports.ctx, 0x20000400u, &allow, "req-2", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     0);
    assert_int_equal(control.calls, 2);
    assert_int_equal(control.desc.cmd_type, DLT645_CMD_ALLOW_CLOSE);

    /* Unauthorized relay scope, unmapped relay, and offline meter all fail closed. */
    assert_int_equal(ports.command_submit(ports.ctx, 0x20000401u, &trip, "req-3", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_scope");
    assert_int_equal(control.calls, 2);
    assert_int_equal(ports.command_submit(ports.ctx, 0x20000499u, &trip, "req-4", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(control.calls, 2);
    assert_int_equal(ports.command_submit(ports.ctx, 0x20000402u, &trip, "req-5", out_req,
                                          sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(control.calls, 2);

    /* GC/pruning removes the acked oldest row; after close/reopen of the real
     * dcu_storage_init DB, the durable bookmark still delivers new rows with
     * cursors strictly above acked C. */
    assert_int_equal(sqlite3_exec(storage->db,
                                  "DELETE FROM dcu_telemetry_history WHERE rowid = "
                                  "(SELECT MIN(rowid) FROM dcu_telemetry_history);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(
        dcu_storage_write_telemetry(storage, "202610180001", 1, 0x20010200u, 233.5), 0);
    assert_int_equal(dcu_storage_flush(storage), 0);
    dcu_node_destroy(node);
    free(node_mem);
    node_mem = NULL;
    node = NULL;
    node_cfg.point_store = NULL;
    node_cfg.point_slots = NULL;
    char product_name2[64];
    snprintf(product_name2, sizeof(product_name2), "DCU_HOST_V2_R3_%d", (int)getpid());
    setenv("EDGE_SHM_NAME", product_name2, 1);
    node_cfg.product_name = product_name2;
    node_mem = malloc(storage_size);
    assert_non_null(node_mem);
    node = dcu_node_create_in_test(node_mem, storage_size, &loop, &node_cfg);
    assert_non_null(node);
    assert_int_equal(dcu_node_set_relay(node, 0x20000400u, "202610180001", 5), 0);
    assert_int_equal(dcu_node_set_relay(node, 0x20000401u, "202610180001", 5), 0);
    ctx = (dcu_app_host_ctx_t){
        .app_id = "demo",
        .hub = dcu_node_get_datahub(node),
        .store = dcu_node_get_point_store(node),
        .latest_value = *dcu_node_get_latest_value_port(node),
        .db = db,
        .node = node,
        .app_base = APP_BASE,
        .grants = grants,
    };
    dcu_app_host_ports_init(&ports, &ctx);
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 4, records, 4, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 2);
    assert_true(records[0].cursor > 1ull);
    assert_true(records[1].cursor > records[0].cursor);
    assert_int_equal(records[0].handle, 0x20010200u);
    assert_float_equal(records[0].sample.number, 232.5, 0.0);
    assert_float_equal(records[1].sample.number, 233.5, 0.0);
    assert_int_equal(ports.stream_ack(ports.ctx, records[1].cursor, reason, sizeof(reason)), 0);

    /* 100 unauthorized rows before 5 authorized rows sharing one timestamp:
     * tag filtering precedes LIMIT and the durable bookmark survives ack. */
    dcu_storage_t *storage2 = dcu_node_get_storage(node);
    assert_non_null(storage2);
    assert_non_null(storage2->db);
    sqlite3_stmt *ins = NULL;
    assert_int_equal(sqlite3_prepare_v2(storage2->db,
                                        "INSERT INTO dcu_telemetry_history"
                                        "(timestamp, tag_id, value, device_id, quality) "
                                        "VALUES(?, ?, ?, ?, 0);",
                                        -1, &ins, NULL),
                     SQLITE_OK);
    for (int i = 0; i < 100; i++) {
        sqlite3_bind_int64(ins, 1, 1900000000 + i);
        sqlite3_bind_int64(ins, 2, 9);
        sqlite3_bind_double(ins, 3, 1.0);
        sqlite3_bind_int64(ins, 4, 0);
        assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
        sqlite3_reset(ins);
    }
    static const uint32_t kSharedTags[5] = {0x20010200u, 0x20010201u, 0x20010202u,
                                            0x20000400u, 0x20000401u};
    for (int i = 0; i < 5; i++) {
        sqlite3_bind_int64(ins, 1, 2000000000);
        sqlite3_bind_int64(ins, 2, (sqlite3_int64)kSharedTags[i]);
        sqlite3_bind_double(ins, 3, 100.0 + i);
        sqlite3_bind_int64(ins, 4, 1);
        assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
        sqlite3_reset(ins);
    }
    sqlite3_finalize(ins);
    int seen = 0;
    uint64_t last_cursor = 0;
    for (int batch = 0; batch < 3; batch++) {
        assert_int_equal(ports.stream_pull(ports.ctx, 0, 2, records, 2, &count, reason,
                                           sizeof(reason)),
                         0);
        assert_true(count == (size_t)(batch < 2 ? 2 : 1));
        for (size_t i = 0; i < count; i++) {
            assert_int_equal(records[i].handle, kSharedTags[seen]);
            assert_float_equal(records[i].sample.number, 100.0f + (float)seen, 0.0f);
            assert_int_equal(records[i].ts_ms, 2000000000000ull);
            assert_true(records[i].cursor > last_cursor);
            last_cursor = records[i].cursor;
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
    sqlite3_stmt *stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(storage2->db,
                                        "SELECT COUNT(*) FROM app_stream_cursor "
                                        "WHERE app_id='demo';",
                                        -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    assert_int_equal(sqlite3_column_int64(stmt, 0), 0);
    sqlite3_finalize(stmt);
    assert_int_equal(sqlite3_prepare_v2(storage2->db,
                                        "SELECT acked_cursor FROM app_stream_state "
                                        "WHERE app_id='demo';",
                                        -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    assert_int_equal((uint64_t)sqlite3_column_int64(stmt, 0), last_cursor);
    sqlite3_finalize(stmt);

    /* Per-app alarm quota (max 8 active per source), 63-char app_id source
     * width, and uninstall source cleanup. */
    char long_id[64];
    memset(long_id, 'd', 63);
    long_id[63] = '\0';
    app_grant_cache_grant_t quota_grants[3];
    memset(quota_grants, 0, sizeof(quota_grants));
    snprintf(quota_grants[0].app_id, sizeof(quota_grants[0].app_id), "demo");
    snprintf(quota_grants[0].capability, sizeof(quota_grants[0].capability), "alarms.emit");
    snprintf(quota_grants[1].app_id, sizeof(quota_grants[1].app_id), "otherapp");
    snprintf(quota_grants[1].capability, sizeof(quota_grants[1].capability), "alarms.emit");
    snprintf(quota_grants[2].app_id, sizeof(quota_grants[2].app_id), "%s", long_id);
    snprintf(quota_grants[2].capability, sizeof(quota_grants[2].capability), "alarms.emit");
    assert_int_equal(app_grant_cache_set(grants, quota_grants, 3, NULL, 0, 6), 0);
    for (int i = 0; i < 8; i++) {
        char code[24];
        snprintf(code, sizeof(code), "quota.%d", i);
        assert_int_equal(ports.alarm_raise(ports.ctx, code, "warn", "d", reason, sizeof(reason)),
                         0);
    }
    assert_int_equal(ports.alarm_raise(ports.ctx, "quota.9", "warn", "d", reason,
                                       sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_quota");
    dcu_app_host_ctx_t other_ctx = ctx;
    other_ctx.app_id = "otherapp";
    app_host_ports_t other_ports;
    dcu_app_host_ports_init(&other_ports, &other_ctx);
    assert_int_equal(other_ports.alarm_raise(other_ports.ctx, "other.1", "warn", "d", reason,
                                             sizeof(reason)),
                     0);
    dcu_app_host_ctx_t long_ctx = ctx;
    long_ctx.app_id = long_id;
    app_host_ports_t long_ports;
    dcu_app_host_ports_init(&long_ports, &long_ctx);
    assert_int_equal(long_ports.alarm_raise(long_ports.ctx, "long.code", "critical", "d", reason,
                                            sizeof(reason)),
                     0);
    const dcu_soe_event_engine_t *soe2 = dcu_node_get_soe_engine(node);
    assert_non_null(soe2);
    char expected_source[96];
    snprintf(expected_source, sizeof(expected_source), "app.%s", long_id);
    assert_int_equal(dcu_soe_app_alarm_active(soe2, expected_source, "long.code"), 1);
    uint32_t before_clear = dcu_soe_get_active_alarms(soe2);
    assert_int_equal(dcu_node_app_alarm_clear_source(node, "app.otherapp"), 0);
    assert_int_equal(dcu_soe_get_active_alarms(soe2), before_clear - 1);
    assert_int_equal(long_ports.alarm_clear(long_ports.ctx, "long.code", reason, sizeof(reason)),
                     0);
    assert_int_equal(dcu_soe_app_alarm_active(soe2, expected_source, "long.code"), 0);

    dcu_node_destroy(node);
    free(node_mem);
    sqlite_svc_destroy(db);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    free(grants);
    unlink_db(platform_db);
    unlink_db(node_db);
    unlink(key_path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_dcu_v2_ports_wired),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
