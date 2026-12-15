#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_orchestrator.h"
#include "bus_datahub_adapter.h"
#include "datahub.h"
#include "driver_manager.h"
#include "edge_driver.h"
#include "edge_request.h"
#include "io_executor.h"
#include "io_handle_priv.h"
#include "datahub_priv.h"

extern const edge_driver_t modbus_rtu_driver;

static void test_bus_orchestrator_dynamic_create(void** state) {
    (void)state;
    fprintf(stderr, "[DEBUG] Start test_bus_orchestrator_dynamic_create\n");

    uv_loop_t loop;
    uv_loop_init(&loop);

    datahub_t hub;
    datahub_init(&hub, &loop, "test_bus", 64, NULL, 0, NULL);

    arbiter_t* arb = NULL;
    arbiter_init(&arb, &loop);
    driver_manager_storage_t mgr_storage = {0};
    driver_manager_t* mgr = driver_manager_create_in(&mgr_storage);

    bus_orchestrator_storage_t orch_storage = {0};
    bus_orchestrator_t* ctx = bus_orchestrator_create_hub_default(
        &orch_storage, &hub, arb, driver_manager_session_port_ptr(mgr), 8, 32, 2048);
    assert_non_null(ctx);

    fprintf(stderr, "[DEBUG] Created Orchestrator, now destroying...\n");
    bus_orchestrator_destroy(ctx);
    driver_manager_destroy(mgr);
    arbiter_destroy(arb);

    fprintf(stderr, "[DEBUG] Entering cleanup loop...\n");

    // 先销毁 DataHub，释放它的异步句柄

    datahub_destroy(&hub);

    // 使用 DEFAULT 模式跑，直到没有任何活跃句柄

    // Libuv 保证在没有活跃 handle 时 uv_run 会返回 0

    uv_run(&loop, UV_RUN_DEFAULT);

    fprintf(stderr, "[DEBUG] Cleanup loop done. Remaining alive: %d\n", uv_loop_alive(&loop));

    uv_loop_close(&loop);

    fprintf(stderr, "[DEBUG] Test finished successfully\n");
}

static void test_bus_orchestrator_destroy_releases_engines_and_pools(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    datahub_t hub;
    assert_int_equal(datahub_init(&hub, &loop, "test_bus_teardown", 64, NULL, 0, NULL), 0);

    arbiter_t* arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);

    driver_manager_storage_t mgr_storage = {0};
    driver_manager_t* mgr = driver_manager_create_in(&mgr_storage);
    assert_non_null(mgr);
    assert_int_equal(driver_manager_register(mgr, &modbus_rtu_driver), 0);

    bus_orchestrator_storage_t orch_storage = {0};
    bus_orchestrator_t* ctx = bus_orchestrator_create_hub(
        &orch_storage, &hub, arb, driver_manager_session_port_ptr(mgr), 8, 32, 2048);
    assert_non_null(ctx);

    assert_int_equal(bus_orchestrator_setup_master(ctx, 0, "ModbusRTU", 1), 0);
    assert_int_equal(bus_orchestrator_setup_slave(ctx, 1, "ModbusRTU", 1), 0);
    assert_int_equal(bus_orchestrator_run(ctx), 0);

    bus_orchestrator_destroy(NULL);
    bus_orchestrator_destroy(ctx);
    bus_orchestrator_destroy(ctx);

    driver_manager_destroy(mgr);
    arbiter_destroy(arb);
    datahub_destroy(&hub);

    uv_run(&loop, UV_RUN_DEFAULT);
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* The arbiter outlives the orchestrator storage. Destroy must detach the
 * executor before the storage is freed, so driving every executor entry point
 * afterwards cannot touch freed memory. */
static void test_destroy_releases_dangling_executor(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    datahub_t hub;
    assert_int_equal(datahub_init(&hub, &loop, "orch_executor_detach", 64, NULL, 0, NULL), 0);

    arbiter_t* arb = NULL;
    assert_int_equal(arbiter_init(&arb, &loop), 0);
    arbiter_resume(arb);

    bus_orchestrator_storage_t* storage = calloc(1, sizeof(*storage));
    assert_non_null(storage);
    bus_orchestrator_t* orch =
        bus_orchestrator_create_hub(storage, &hub, arb, NULL, 4, 16, 256);
    assert_non_null(orch);
    assert_int_equal(bus_orchestrator_setup_master(orch, 0, "ModbusRTU", 1), 0);

    bus_orchestrator_destroy(orch);
    /* The embedded audit_timer closes asynchronously on the loop; let the
     * close complete before reclaiming the storage it lives in. */
    for (int i = 0; i < 2; i++) uv_run(&loop, UV_RUN_NOWAIT);
    free(storage);

    cmd_msg_t* done = calloc(1, sizeof(*done));
    assert_non_null(done);
    done->timeout_ms = 10;
    assert_int_equal(arbiter_submit_cmd(arb, 0, done), 0);
    arbiter_on_io_done(arb, 0, done, CMD_STATUS_SUCCESS);

    cmd_msg_t* expired = calloc(1, sizeof(*expired));
    assert_non_null(expired);
    expired->timeout_ms = 10;
    expired->deadline_ns = 1;
    assert_int_equal(arbiter_submit_cmd(arb, 0, expired), 0);
    assert_int_equal(arbiter_check_timeouts(arb), 1);

    arbiter_destroy(arb);
    datahub_destroy(&hub);
    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
}

typedef struct {
    int finishes;
    int last_status;
} req_state_t;

static int _req_setup(edge_req_t* req, void* ctx) {
    (void)req;
    (void)ctx;
    return 0;
}

static int _req_encode(edge_req_t* req, net_buf_t* buf) {
    (void)req;
    net_buf_simple_add_u8(&buf->b, 0xAA);
    return 0;
}

static int _req_decode(edge_req_t* req, net_buf_t* buf, size_t* consumed) {
    (void)req;
    (void)buf;
    *consumed = 0;
    return REQ_STATUS_ERROR;
}

static void _req_teardown(edge_req_t* req) { (void)req; }

static void _req_on_finish(edge_req_t* req, int status) {
    req_state_t* st = (req_state_t*)req->priv_data;
    if (st) {
        st->finishes++;
        st->last_status = status;
    }
}

static const request_ops_t k_req_ops = {
    .setup = _req_setup,
    .encode = _req_encode,
    .decode = _req_decode,
    .teardown = _req_teardown,
    .on_finish = _req_on_finish,
};

static int _mock_write_async(io_handle_t* h, net_buf_t* buf) {
    (void)h;
    (void)buf;
    return 0;
}

static int _mock_enable_read(io_handle_t* h, bool enable) {
    (void)h;
    (void)enable;
    return 0;
}

static int _mock_ioctl(io_handle_t* h, int cmd, void* arg) {
    (void)h;
    (void)cmd;
    (void)arg;
    return 0;
}

static void _mock_io_destroy(io_handle_t* h) { (void)h; }

static const io_ops_t k_mock_io_ops = {
    .enable_read = _mock_enable_read,
    .write_async = _mock_write_async,
    .ioctl = _mock_ioctl,
    .destroy = _mock_io_destroy,
};

static int _guard_count_validate(void* ctx, uint32_t tag_id, double value) {
    (void)tag_id;
    (void)value;
    (*(int*)ctx)++;
    return 0;
}

/* Legacy handle_rx producer: emits one scalar telemetry message per frame so
 * the slave engine's guard port is exercised. */
typedef struct {
    int unused;
} guard_drv_priv_t;

static int _guard_drv_rx(edge_driver_ctx_t* ctx, net_buf_t* in, net_buf_t* resp_out,
                         pipe_msg_t* async_msgs, int* async_count, size_t* consumed) {
    (void)ctx;
    (void)resp_out;
    if (!in || !async_msgs || !async_count || !consumed) return -1;
    pipe_msg_init_scalar(&async_msgs[0], 7001, 11.0, 1000);
    *async_count = 1;
    *consumed = in->b.len;
    return 0;
}

static const edge_driver_t g_guard_driver = {
    .name = "TESTGUARD",
    .ctx_size = sizeof(guard_drv_priv_t),
    .handle_rx = _guard_drv_rx,
};

static cmd_msg_t* _submit_master_cmd(bus_orchestrator_t* orch, edge_req_t* req) {
    cmd_msg_t* cmd = calloc(1, sizeof(*cmd));
    assert_non_null(cmd);
    cmd->action = CMD_ACTION_READ;
    cmd->tag_id = 1001;
    cmd->timeout_ms = 2;
    cmd->req = req;
    assert_int_equal(bus_orchestrator_submit_cmd(orch, 0, cmd), 0);
    return cmd;
}

static void _feed_slave_rx(io_handle_t* io, net_buf_pool_t* pool) {
    net_buf_t* rx = net_buf_alloc(pool, 0);
    assert_non_null(rx);
    net_buf_simple_add_u8(&rx->b, 0xAA);
    assert_non_null(io->cb);
    io->cb(io, IO_EVENT_RX, rx, io->user_data);
    net_buf_unref(rx);
}

static void test_two_orchestrators_are_isolated(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    datahub_t hub_a;
    datahub_t hub_b;
    assert_int_equal(datahub_init(&hub_a, &loop, "orch_iso_a", 64, NULL, 0, NULL), 0);
    assert_int_equal(datahub_init(&hub_b, &loop, "orch_iso_b", 64, NULL, 0, NULL), 0);

    static driver_manager_storage_t mgr_storage;
    memset(&mgr_storage, 0, sizeof(mgr_storage));
    driver_manager_t* mgr = driver_manager_create_in(&mgr_storage);
    assert_non_null(mgr);
    assert_int_equal(driver_manager_register(mgr, &g_guard_driver), 0);

    arbiter_t* arb_a = NULL;
    arbiter_t* arb_b = NULL;
    assert_int_equal(arbiter_init(&arb_a, &loop), 0);
    assert_int_equal(arbiter_init(&arb_b, &loop), 0);
    arbiter_resume(arb_a);
    arbiter_resume(arb_b);

    static bus_orchestrator_storage_t storage_a;
    static bus_orchestrator_storage_t storage_b;
    memset(&storage_a, 0, sizeof(storage_a));
    memset(&storage_b, 0, sizeof(storage_b));
    bus_orchestrator_t* orch_a = bus_orchestrator_create_hub(
        &storage_a, &hub_a, arb_a, driver_manager_session_port_ptr(mgr), 4, 16, 256);
    bus_orchestrator_t* orch_b = bus_orchestrator_create_hub(
        &storage_b, &hub_b, arb_b, driver_manager_session_port_ptr(mgr), 4, 16, 256);
    assert_non_null(orch_a);
    assert_non_null(orch_b);
    assert_ptr_not_equal(bus_orchestrator_get_pool(orch_a), bus_orchestrator_get_pool(orch_b));

    int hits_a = 0;
    int hits_b = 0;
    edge_io_guard_port_t guard_a = {.ctx = &hits_a, .validate_telemetry = _guard_count_validate};
    edge_io_guard_port_t guard_b = {.ctx = &hits_b, .validate_telemetry = _guard_count_validate};
    bus_orchestrator_set_guard_port(orch_a, &guard_a);
    bus_orchestrator_set_guard_port(orch_b, &guard_b);
    assert_ptr_equal(bus_orchestrator_get_guard_port(orch_a), &guard_a);
    assert_ptr_equal(bus_orchestrator_get_guard_port(orch_b), &guard_b);

    assert_int_equal(bus_orchestrator_setup_master(orch_a, 0, "ModbusRTU", 1), 0);
    assert_int_equal(bus_orchestrator_setup_slave(orch_a, 1, "TESTGUARD", 1), 0);
    assert_int_equal(bus_orchestrator_setup_master(orch_b, 0, "ModbusRTU", 2), 0);
    assert_int_equal(bus_orchestrator_setup_slave(orch_b, 1, "TESTGUARD", 2), 0);

    io_handle_t io_master_a = {.ops = &k_mock_io_ops};
    io_handle_t io_slave_a = {.ops = &k_mock_io_ops};
    io_handle_t io_master_b = {.ops = &k_mock_io_ops};
    io_handle_t io_slave_b = {.ops = &k_mock_io_ops};
    assert_int_equal(bus_orchestrator_attach_io(orch_a, 0, &io_master_a), 0);
    assert_int_equal(bus_orchestrator_attach_io(orch_a, 1, &io_slave_a), 0);
    assert_int_equal(bus_orchestrator_attach_io(orch_b, 0, &io_master_b), 0);
    assert_int_equal(bus_orchestrator_attach_io(orch_b, 1, &io_slave_b), 0);

    /* (a) Dispatch + arbiter timeout settlement stays on each own engine. */
    req_state_t st_a = {0};
    req_state_t st_b = {0};
    edge_req_t req_a = {.ops = &k_req_ops, .priv_data = &st_a};
    edge_req_t req_b = {.ops = &k_req_ops, .priv_data = &st_b};
    cmd_msg_t* cmd_a = _submit_master_cmd(orch_a, &req_a);
    cmd_msg_t* cmd_b = _submit_master_cmd(orch_b, &req_b);
    cmd_a->deadline_ns = uv_hrtime() - 1;
    cmd_b->deadline_ns = uv_hrtime() - 1;
    assert_int_equal(arbiter_check_timeouts(arb_a), 1);
    assert_int_equal(st_a.finishes, 1);
    assert_int_equal(st_a.last_status, CMD_STATUS_TIMEOUT);
    assert_int_equal(st_b.finishes, 0);
    assert_int_equal(arbiter_check_timeouts(arb_b), 1);
    assert_int_equal(st_b.finishes, 1);
    assert_int_equal(st_b.last_status, CMD_STATUS_TIMEOUT);

    /* (b) Telemetry guards fire per slave engine on their own counters. */
    _feed_slave_rx(&io_slave_a, bus_orchestrator_get_pool(orch_a));
    assert_int_equal(hits_a, 1);
    assert_int_equal(hits_b, 0);
    _feed_slave_rx(&io_slave_b, bus_orchestrator_get_pool(orch_b));
    assert_int_equal(hits_a, 1);
    assert_int_equal(hits_b, 1);

    /* Tearing one orchestrator down must not touch the other's state. */
    bus_orchestrator_destroy(orch_a);
    for (int i = 0; i < 2; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_ptr_equal(bus_orchestrator_get_guard_port(orch_b), &guard_b);
    assert_non_null(bus_orchestrator_get_pool(orch_b));

    /* The surviving slave still runs its guard and the surviving master still
     * dispatches and settles on its own arbiter. */
    _feed_slave_rx(&io_slave_b, bus_orchestrator_get_pool(orch_b));
    assert_int_equal(hits_a, 1);
    assert_int_equal(hits_b, 2);
    uv_sleep(5); /* let the earlier timeout recovery window expire */
    cmd_msg_t* cmd_b2 = _submit_master_cmd(orch_b, &req_b);
    cmd_b2->deadline_ns = uv_hrtime() - 1;
    assert_int_equal(arbiter_check_timeouts(arb_b), 1);
    assert_int_equal(st_b.finishes, 2);
    assert_int_equal(st_b.last_status, CMD_STATUS_TIMEOUT);

    bus_orchestrator_destroy(orch_b);
    for (int i = 0; i < 2; i++) uv_run(&loop, UV_RUN_NOWAIT);
    driver_manager_destroy(mgr);
    arbiter_destroy(arb_a);
    arbiter_destroy(arb_b);
    datahub_destroy(&hub_a);
    datahub_destroy(&hub_b);
    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_bus_orchestrator_dynamic_create),
        cmocka_unit_test(test_bus_orchestrator_destroy_releases_engines_and_pools),
        cmocka_unit_test(test_destroy_releases_dangling_executor),
        cmocka_unit_test(test_two_orchestrators_are_isolated),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
