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
#include "dcu_node.h"
#include "dcu_router.h"
#include "edge_app_host.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "sqlite_service.h"
#include "support/node_create_test.h"

#define APP_BASE (MAX_METERS * DCU_SLOTS_PER_DEVICE)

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

static void test_dcu_v2_ports_wired(void **state) {
    (void)state;
    char db_path[128];
    snprintf(db_path, sizeof(db_path), "/tmp/test_dcu_v2_ports_%d.db", (int)getpid());
    unlink(db_path);
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    assert_non_null(raw);
    assert_int_equal(sqlite3_exec(raw,
                                  "INSERT INTO telemetry (wall_ts_us, tag_id, ts, val, q, synced) "
                                  "VALUES (3000000, 0x20010200, 3000000, 231.5, 0, 0);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);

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

    dcu_node_config_t node_cfg = {.product_name = product_name, .db_path = NULL,
                                  .datahub_capacity = 256, .ring_capacity = 256,
                                  .poll_interval_ms = 100};
    size_t storage_size = dcu_node_storage_size(&node_cfg);
    void *node_mem = malloc(storage_size);
    assert_non_null(node_mem);
    dcu_node_t *node = dcu_node_create_in_test(node_mem, storage_size, &loop, &node_cfg);
    assert_non_null(node);

    app_grant_cache_t *grants = calloc(1, app_grant_cache_storage_size());
    assert_non_null(grants);
    assert_non_null(app_grant_cache_init_in(grants, app_grant_cache_storage_size()));
    const app_grant_cache_grant_t grants_init[] = {
        {"demo", "stream.read", "product.dcu.area.voltage.min", 1},
        {"demo", "tags.read", "product.dcu.area.voltage.min", 1},
        {"demo", "secrets.read", "vendor.token", 1},
    };
    assert_int_equal(app_grant_cache_set(grants, grants_init, 3, NULL, 0, 1), 0);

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

    char reason[128] = "";
    app_host_stream_record_t records[4];
    size_t count = 0;
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 4, records, 4, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 1);
    assert_int_equal(records[0].cursor, 3000000ull);
    assert_int_equal(records[0].handle, 0x20010200u);
    assert_float_equal(records[0].sample.number, 231.5, 0.0);
    assert_int_equal(ports.stream_ack(ports.ctx, 3000000ull, reason, sizeof(reason)), 0);
    assert_int_equal(ports.stream_pull(ports.ctx, 0, 4, records, 4, &count, reason,
                                       sizeof(reason)),
                     0);
    assert_int_equal(count, 0);

    char out[64] = "";
    assert_int_equal(ports.secret_get(ports.ctx, "vendor.token", out, sizeof(out), reason,
                                      sizeof(reason)),
                     0);
    assert_string_equal(out, "dcu-secret");

    /* DCU command goes through the generated OI 8000 ACL and relay map; an
     * unmapped relay and an offline meter both fail closed. */
    app_host_sample_t sample = {.kind = APP_HOST_VALUE_BOOLEAN, .boolean = true};
    char out_req[64] = "";
    assert_int_equal(ctx.product.command_submit(&ctx, "demo", 0x20000400u, &sample, "req-1",
                                                out_req, sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(dcu_node_set_relay(node, 0x20000400u, "202610180001", 5), 0);
    assert_int_equal(ctx.product.command_submit(&ctx, "demo", 0x20000400u, &sample, "req-2",
                                                out_req, sizeof(out_req), reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");

    dcu_node_destroy(node);
    free(node_mem);
    sqlite_svc_destroy(db);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    free(grants);
    unlink(db_path);
    unlink(key_path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_dcu_v2_ports_wired),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
