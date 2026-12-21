/**
 * @file test_iems_strategy_exec_io.c
 * @brief Behavior tests for the real DataHub/node IO adapter (P2-04a-s2).
 *
 * Expected values come from the ticket's five-column spec, not from a run of
 * the implementation:
 *   - read: point_store SCALAR with tag_id == handle and quality 0 only;
 *     ns -> ms is one division by 1_000_000 (1_500_000_000 -> 1500).
 *   - read failures (missing slot, quality 1/2) return IO_FAILED and leave
 *     value/ts_ms untouched; a non-SCALAR payload is rejected at write.
 *   - write: one iems_node_write_tag; 0 -> OK, -100 (shadow gate) -> DENIED,
 *     other negative -> FAILED. The real node's fake execution port records
 *     the command tuple.
 *   - A6 joins the real node, the s1 bridge and this adapter: 42.5 flows
 *     shadow -> read port -> bridge -> write port -> fake execution port;
 *     an equal sample is suppressed by the deadband, and a sample whose ts is
 *     now - 1001 ms is stale when stale_after_ms is 1000.
 */

#include <cmocka.h>
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "iems_node.h"
#include "support/node_create_test.h"
#include "iems_strategy_exec.h"
#include "iems_strategy_exec_io.h"
#include "pipe_msg.h"

#define APP_BASE 1000u
#define APP_HANDLE 131072u /* point_store app region */
#define PRODUCT_TAG 7u
#define BUS_ID 3
#define SLAVE_ID 7u
#define DEVICE_ID 0u
#define PROTO "ModbusRTU"
#define CAPACITY 2048u /* APP_HANDLE falls back to idx == tag_id, so > 1024 */

typedef struct {
    int calls;
    int ret;
    int bus_id;
    uint32_t slave_id;
    uint32_t tag_id;
    double value;
    char proto[IEMS_STRATEGY_EXEC_PROTO_MAX];
    iems_write_done_fn on_done;
} fake_exec_t;

static int fake_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                      const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    fake_exec_t *exec = ctx;
    (void)on_done_user;
    exec->calls++;
    exec->bus_id = bus_id;
    exec->slave_id = slave_id;
    exec->tag_id = tag_id;
    exec->value = value;
    snprintf(exec->proto, sizeof(exec->proto), "%s", proto ? proto : "");
    exec->on_done = on_done;
    return exec->ret;
}

typedef struct {
    uv_loop_t loop;
    iems_node_storage_t storage;
    iems_node_t *node;
} fixture_t;

static void fixture_up(fixture_t *f, const char *tag) {
    memset(f, 0, sizeof(*f));
    assert_int_equal(uv_loop_init(&f->loop), 0);
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "P04AS2_%s_%d", tag, (int)getpid());
    iems_node_config_t cfg = {
        .product_name = "IEMS_TEST",
        .shm_name = shm_name,
        .datahub_capacity = CAPACITY,
    };
    f->node = iems_node_create_in_test(&f->storage, &f->loop, &cfg);
    assert_non_null(f->node);
    assert_int_equal(iems_node_set_write_enable(f->node, true), 0);
}

static void fixture_down(fixture_t *f) {
    iems_node_destroy(f->node);
    uv_run(&f->loop, UV_RUN_NOWAIT);
    uv_loop_close(&f->loop);
}

static void set_port(iems_node_t *node, fake_exec_t *exec, bool shadow_mode) {
    iems_execution_port_t port = {
        .ctx = exec,
        .write_tag = fake_write,
        .shadow_mode = shadow_mode,
    };
    assert_int_equal(iems_node_set_execution_port(node, port), 0);
}

static iems_strategy_exec_io_t io_up(iems_node_t *node, iems_strategy_exec_io_state_t *storage) {
    iems_strategy_exec_io_t io = iems_strategy_exec_io_create(node, storage);
    assert_true(io.read_app_point != NULL);
    assert_true(io.write_product != NULL);
    return io;
}

static void seed_scalar(iems_node_t *node, uint32_t tag, double value, uint64_t ts_ns,
                        uint8_t quality) {
    pipe_msg_t msg = {0};
    pipe_msg_init_scalar(&msg, tag, value, ts_ns);
    msg.quality = quality;
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(node);
    assert_non_null(port);
    assert_int_equal(port->write(port->ctx, &msg), 0);
}

/* Writes the slot the handle reads, bypassing the tag map. */
static int seed_slot(iems_node_t *node, uint32_t idx, uint32_t tag, uint16_t type, double value,
                     uint64_t ts_ns, uint8_t quality) {
    pipe_msg_t msg = {0};
    msg.ts = ts_ns;
    msg.tag_id = tag;
    msg.type = type;
    msg.quality = quality;
    msg.payload.val.f = value;
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(node);
    assert_non_null(port);
    return port->write_idx(port->ctx, (int)idx, &msg);
}

static iems_strategy_exec_map_t product_map(void) {
    return (iems_strategy_exec_map_t){
        .source = {.value = APP_HANDLE},
        .dest = {.value = PRODUCT_TAG},
        .bus_id = BUS_ID,
        .slave_id = SLAVE_ID,
        .device_id = DEVICE_ID,
        .proto = PROTO,
        .deadband = 0.0,
        .heartbeat_ms = 0,
    };
}

static void expect_read(iems_node_t *node, uint32_t handle, iems_strategy_exec_io_status_t want,
                        double want_value, uint64_t want_ts_ms) {
    iems_strategy_exec_io_state_t storage;
    iems_strategy_exec_io_t io = io_up(node, &storage);
    double value = -1.0;
    uint64_t ts_ms = 777;
    iems_app_point_handle_t source = {.value = handle};
    assert_int_equal(io.read_app_point(io.ctx, source, &value, &ts_ms), want);
    assert_true(value == want_value);
    assert_int_equal(ts_ms, want_ts_ms);
}

static void test_a1_read_scalar_shadow_ns_to_ms(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A1");
    seed_scalar(f.node, APP_HANDLE, 42.5, 1500000000ULL, 0);
    expect_read(f.node, APP_HANDLE, IEMS_STRATEGY_EXEC_IO_OK, 42.5, 1500);
    fixture_down(&f);
}

static void test_a2_read_rejects_bad_shadow(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A2");
    /* A never-written slot is absent, not a zero sample. */
    expect_read(f.node, APP_HANDLE, IEMS_STRATEGY_EXEC_IO_FAILED, -1.0, 777);
    seed_scalar(f.node, APP_HANDLE, 42.5, 2000000000ULL, 1);
    expect_read(f.node, APP_HANDLE, IEMS_STRATEGY_EXEC_IO_FAILED, -1.0, 777);
    seed_scalar(f.node, APP_HANDLE, 42.5, 2000000000ULL, 2);
    expect_read(f.node, APP_HANDLE, IEMS_STRATEGY_EXEC_IO_FAILED, -1.0, 777);
    /* The store admits scalar samples only; a non-scalar payload cannot be
     * smuggled into a slot and read back as a scalar. */
    assert_int_equal(seed_slot(f.node, APP_HANDLE, APP_HANDLE, PIPEMSG_TYPE_METRIC, 42.5,
                               2000000000ULL, 0),
                     -EINVAL);
    expect_read(f.node, APP_HANDLE, IEMS_STRATEGY_EXEC_IO_FAILED, -1.0, 777);
    /* The slot handle is the identity: a claimed tag in the message cannot
     * relabel it, so the sample reads back as the handle's scalar. */
    assert_int_equal(seed_slot(f.node, APP_HANDLE, APP_HANDLE + 1, PIPEMSG_TYPE_SCALAR, 42.5,
                               2000000000ULL, 0),
                     0);
    expect_read(f.node, APP_HANDLE, IEMS_STRATEGY_EXEC_IO_OK, 42.5, 2000);
    fixture_down(&f);
}

static void test_a3_write_records_command_on_real_node(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A3");
    fake_exec_t exec = {0};
    set_port(f.node, &exec, false);
    iems_strategy_exec_io_state_t storage;
    iems_strategy_exec_io_t io = io_up(f.node, &storage);
    iems_strategy_exec_map_t map = product_map();

    assert_int_equal(io.write_product(io.ctx, &map, 42.5), IEMS_STRATEGY_EXEC_IO_OK);
    assert_int_equal(exec.calls, 1);
    assert_int_equal(exec.bus_id, BUS_ID);
    assert_int_equal(exec.slave_id, SLAVE_ID);
    assert_int_equal(exec.tag_id, PRODUCT_TAG);
    assert_true(exec.value == 42.5);
    assert_string_equal(exec.proto, PROTO);
    assert_null(exec.on_done);
    fixture_down(&f);
}

static void test_a4_shadow_gate_maps_to_denied(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A4");
    fake_exec_t exec = {0};
    set_port(f.node, &exec, true);
    iems_strategy_exec_io_state_t storage;
    iems_strategy_exec_io_t io = io_up(f.node, &storage);
    iems_strategy_exec_map_t map = product_map();

    assert_int_equal(io.write_product(io.ctx, &map, 42.5), IEMS_STRATEGY_EXEC_IO_DENIED);
    assert_int_equal(exec.calls, 0);
    fixture_down(&f);
}

static void test_a5_port_failure_maps_to_failed(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A5");
    fake_exec_t exec = {0};
    exec.ret = -3;
    set_port(f.node, &exec, false);
    iems_strategy_exec_io_state_t storage;
    iems_strategy_exec_io_t io = io_up(f.node, &storage);
    iems_strategy_exec_map_t map = product_map();

    assert_int_equal(io.write_product(io.ctx, &map, 42.5), IEMS_STRATEGY_EXEC_IO_FAILED);
    assert_int_equal(exec.calls, 1);
    fixture_down(&f);
}

static void test_a6_end_to_end_bridge_over_real_node(void **state) {
    (void)state;
    fixture_t f;
    fixture_up(&f, "A6");
    fake_exec_t exec = {0};
    set_port(f.node, &exec, false);
    iems_strategy_exec_io_state_t io_state;
    iems_strategy_exec_io_t io = io_up(f.node, &io_state);

    iems_strategy_exec_map_t map = product_map();
    iems_strategy_exec_config_t cfg = {
        .app_base = APP_BASE,
        .stale_after_ms = 1000,
        .io = io,
        .maps = &map,
        .map_count = 1,
    };
    iems_strategy_exec_storage_t bridge_storage;
    const char *error = NULL;
    iems_strategy_exec_t *bridge = iems_strategy_exec_create_in(&bridge_storage, &cfg, &error);
    assert_non_null(bridge);
    assert_null(error);

    iems_strategy_exec_result_t out;
    seed_scalar(f.node, APP_HANDLE, 42.5, 10000000000ULL, 0); /* 10000 ms, fresh */
    assert_int_equal(iems_strategy_exec_tick(bridge, 10000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_WROTE);
    assert_int_equal(out.wrote, 1);
    assert_int_equal(exec.calls, 1);
    assert_true(exec.value == 42.5);
    assert_int_equal(exec.bus_id, BUS_ID);
    assert_int_equal(exec.slave_id, SLAVE_ID);
    assert_int_equal(exec.tag_id, PRODUCT_TAG);
    assert_string_equal(exec.proto, PROTO);

    /* Same sample: deadband 0 suppresses a second command. */
    assert_int_equal(iems_strategy_exec_tick(bridge, 10000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND);
    assert_int_equal(exec.calls, 1);

    /* now - ts = 1001 ms > stale_after_ms 1000: the changed value is not written. */
    seed_scalar(f.node, APP_HANDLE, 43.0, 8999000000ULL, 0); /* 8999 ms */
    assert_int_equal(iems_strategy_exec_tick(bridge, 10000, &out), 0);
    assert_int_equal(out.map[0].status, IEMS_STRATEGY_EXEC_SKIPPED_STALE);
    assert_true(out.map[0].value == 43.0); /* read succeeded; freshness rejected it */
    assert_int_equal(exec.calls, 1);

    iems_strategy_exec_destroy(bridge);
    fixture_down(&f);
}

static void test_create_null_returns_empty_ports(void **state) {
    (void)state;
    iems_strategy_exec_io_state_t storage = {0};
    iems_strategy_exec_io_t io = iems_strategy_exec_io_create(NULL, &storage);
    assert_true(io.read_app_point == NULL);
    assert_true(io.write_product == NULL);

    fixture_t f;
    fixture_up(&f, "NULL");
    io = iems_strategy_exec_io_create(f.node, NULL);
    assert_true(io.read_app_point == NULL);
    assert_true(io.write_product == NULL);
    fixture_down(&f);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_read_scalar_shadow_ns_to_ms),
        cmocka_unit_test(test_a2_read_rejects_bad_shadow),
        cmocka_unit_test(test_a3_write_records_command_on_real_node),
        cmocka_unit_test(test_a4_shadow_gate_maps_to_denied),
        cmocka_unit_test(test_a5_port_failure_maps_to_failed),
        cmocka_unit_test(test_a6_end_to_end_bridge_over_real_node),
        cmocka_unit_test(test_create_null_returns_empty_ports),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
