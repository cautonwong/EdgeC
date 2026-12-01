/**
 * @file test_dcu_control_path.c
 * @brief D-18 端到端：控制命令必须经 645 驱动组帧，成功只以设备 9C 应答为准。
 *
 * 假表挂在 PTY 上。收到合法 1CH 帧后按用例回 9C、DC、坏 CS 或不回。
 * 控制成功只由完成回调报告；edge_api_raw_io 一次都不允许被调用。
 */
#define _GNU_SOURCE

#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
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

#include "arbiter.h"
#include "bus_datahub_adapter.h"
#include "bus_orchestrator.h"
#include "datahub.h"
#include "dcu_driver_adapter.h"
#include "dcu_inventory.h"
#include "dcu_node.h"
#include "dcu_router.h"
#include "dlt645_codec.h"
#include "driver_manager.h"
#include "edge_api.h"
#include "io_executor_linux.h"
#include "io_handle_priv.h"

#define METER_ADDR "563412"
#define METER_CHANNEL 0
#define CONTROL_WATCHDOG_MS 5000
#define FRAME_DATA_LEN 0x10

static int g_raw_io_calls;

int __wrap_edge_api_raw_io(int bus_id, net_buf_t *tx_buf, raw_io_on_complete_cb cb);

int __wrap_edge_api_raw_io(int bus_id, net_buf_t *tx_buf, raw_io_on_complete_cb cb) {
    (void)bus_id;
    (void)cb;
    g_raw_io_calls++;
    if (tx_buf) net_buf_unref(tx_buf);
    return -1;
}

typedef enum {
    REPLY_9C,
    REPLY_DC,
    REPLY_BAD_CS,
    REPLY_NONE,
} reply_mode_t;

typedef struct {
    uv_loop_t loop;
    uv_timer_t meter_tick;
    uv_timer_t watchdog;
    arbiter_t *arb;
    bus_orchestrator_t *orch;
    driver_manager_t *mgr;
    driver_manager_storage_t mgr_storage;
    dcu_node_t *node;
    void *node_mem;
    char db_path[128];
    char product_name[64];

    int master_fd;
    uint8_t addr_bcd[6];
    uint8_t req[64];
    size_t req_len;
    reply_mode_t mode;

    int frame_count;
    bool frame_ok;
    bool n1_ok;
    bool addr_ok;

    int cb_count;
    int cb_status;
    bool timed_out;
    bool submitted;
} control_ctx_t;

static void _put_head(uint8_t *f, size_t *p, const uint8_t *addr, uint8_t ctrl, uint8_t l) {
    f[(*p)++] = 0x68;
    memcpy(f + *p, addr, 6);
    *p += 6;
    f[(*p)++] = 0x68;
    f[(*p)++] = ctrl;
    f[(*p)++] = l;
}

static void _seal(uint8_t *f, size_t *p) {
    f[*p] = dlt645_calculate_cs(f, *p);
    (*p)++;
    f[(*p)++] = 0x16;
}

static void _reply(control_ctx_t *c) {
    uint8_t rsp[16];
    size_t p = 0;
    ssize_t sent = 0;

    switch (c->mode) {
        case REPLY_9C:
            _put_head(rsp, &p, c->addr_bcd, DLT645_CTRL_TRIP_RESPONSE, 0);
            _seal(rsp, &p);
            break;
        case REPLY_DC:
            _put_head(rsp, &p, c->addr_bcd, DLT645_CTRL_TRIP_ERROR, 1);
            rsp[p++] = (uint8_t)(0x02 + 0x33);
            _seal(rsp, &p);
            break;
        case REPLY_BAD_CS:
            _put_head(rsp, &p, c->addr_bcd, DLT645_CTRL_TRIP_RESPONSE, 0);
            rsp[p] = (uint8_t)(dlt645_calculate_cs(rsp, p) ^ 0xFF);
            p++;
            rsp[p++] = 0x16;
            break;
        case REPLY_NONE:
            return;
    }

    sent = write(c->master_fd, rsp, p);
    if (sent != (ssize_t)p) c->frame_ok = false;
}

static void _on_meter_tick(uv_timer_t *handle) {
    control_ctx_t *c = (control_ctx_t *)handle->data;
    ssize_t n = read(c->master_fd, c->req + c->req_len, sizeof(c->req) - c->req_len);
    if (n < 0) {
        if (errno == EAGAIN || errno == EINTR) return;
        c->frame_ok = false;
        return;
    }
    if (n == 0) return;
    c->req_len += (size_t)n;

    /* 主站发控制帧前先发 FE×4 唤醒，假表按标准 5.3.1 丢弃。 */
    size_t off = 0;
    while (off < c->req_len && c->req[off] == 0xFE) off++;
    if (c->req_len - off < 10) return;
    const uint8_t *f = c->req + off;
    if (f[0] != 0x68 || f[7] != 0x68) {
        c->frame_ok = false;
        return;
    }
    size_t total = (size_t)f[9] + 12;
    if (c->req_len - off < total) return;
    if (f[total - 1] != 0x16 || dlt645_calculate_cs(f, total - 2) != f[total - 2]) {
        c->frame_ok = false;
        return;
    }

    c->frame_count++;
    c->addr_ok = memcmp(f + 1, c->addr_bcd, 6) == 0;
    c->frame_ok = c->addr_ok && f[8] == DLT645_CTRL_TRIP_CONTROL && f[9] == FRAME_DATA_LEN;
    c->n1_ok = c->frame_ok && (uint8_t)(f[10 + 8] - 0x33) == DLT645_CMD_TRIP;
    c->req_len = 0;
    _reply(c);
}

static void _on_control_done(int status, void *user_data) {
    control_ctx_t *c = (control_ctx_t *)user_data;
    c->cb_count++;
    c->cb_status = status;
    uv_stop(&c->loop);
}

static void _on_watchdog(uv_timer_t *handle) {
    control_ctx_t *c = (control_ctx_t *)handle->data;
    c->timed_out = true;
    uv_stop(&c->loop);
}

static void _close_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static int setup(void **state) {
    control_ctx_t *c = (control_ctx_t *)calloc(1, sizeof(*c));
    assert_non_null(c);
    c->master_fd = -1;
    g_raw_io_calls = 0;

    snprintf(c->product_name, sizeof(c->product_name), "DCU_Control_Path_%d", (int)getpid());
    snprintf(c->db_path, sizeof(c->db_path), "/tmp/dcu_control_path_%d.db", (int)getpid());
    unlink(c->db_path);

    assert_int_equal(uv_loop_init(&c->loop), 0);

    dcu_node_config_t cfg = {.product_name = c->product_name,
                             .db_path = c->db_path,
                             .datahub_capacity = 1024,
                             .poll_interval_ms = 100};
    size_t storage_size = dcu_node_storage_size(&cfg);
    c->node_mem = malloc(storage_size);
    assert_non_null(c->node_mem);
    c->node = dcu_node_create_in(c->node_mem, storage_size, &c->loop, &cfg);
    assert_non_null(c->node);

    dcu_inventory_t *inv = dcu_node_get_inventory(c->node);
    assert_non_null(inv);
    assert_int_equal(dcu_inventory_add(inv, METER_ADDR, "DLT645", 2400, METER_CHANNEL), 0);
    /* 控制与读路径共用同一张 645 表地址表。 */
    dcu_driver_adapter_set_meters(inv->meters, inv->count);

    assert_int_equal(arbiter_init(&c->arb, &c->loop), 0);
    arbiter_resume(c->arb);

    c->mgr = driver_manager_create_in(&c->mgr_storage);
    assert_non_null(c->mgr);
    extern int dlt645_driver_register(driver_manager_t * mgr);
    assert_int_equal(dlt645_driver_register(c->mgr), 0);

    datahub_t *hub = dcu_node_get_datahub(c->node);
    assert_non_null(hub);
    c->orch = bus_orchestrator_create_hub_default(
        hub, c->arb, driver_manager_session_port_ptr(c->mgr), 2, 8, 256);
    assert_non_null(c->orch);
    datahub_bind_io_pool(hub, bus_orchestrator_get_pool(c->orch));
    edge_api_init(c->orch);
    assert_int_equal(bus_orchestrator_setup_master(c->orch, 0, "DLT645", 0), 0);

    int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    assert_true(master >= 0);
    assert_int_equal(grantpt(master), 0);
    assert_int_equal(unlockpt(master), 0);
    const char *slave_name = ptsname(master);
    assert_non_null(slave_name);
    c->master_fd = master;

    io_handle_t *io = io_executor_create_uart(&c->loop, slave_name, 2400, datahub_get_io_pool(hub));
    assert_non_null(io);
    assert_int_equal(bus_orchestrator_attach_io(c->orch, 0, io), 0);
    assert_int_equal(io_handle_enable_read(io, true), 0);

    dlt645_u64_to_bcd_addr(strtoull(METER_ADDR, NULL, 10), c->addr_bcd);

    assert_int_equal(uv_timer_init(&c->loop, &c->meter_tick), 0);
    c->meter_tick.data = c;
    assert_int_equal(uv_timer_start(&c->meter_tick, _on_meter_tick, 1, 1), 0);
    assert_int_equal(uv_timer_init(&c->loop, &c->watchdog), 0);
    c->watchdog.data = c;
    assert_int_equal(uv_timer_start(&c->watchdog, _on_watchdog, CONTROL_WATCHDOG_MS, 0), 0);

    *state = c;
    return 0;
}

static int teardown(void **state) {
    control_ctx_t *c = (control_ctx_t *)*state;
    if (!c) return 0;

    uv_timer_stop(&c->meter_tick);
    uv_timer_stop(&c->watchdog);

    if (c->submitted && c->cb_count == 0) {
        /* 用例提前停表：放行引擎自己的事务超时，别把在途命令带进销毁。 */
        c->timed_out = false;
        uv_timer_start(&c->watchdog, _on_watchdog, 3000, 0);
        uv_run(&c->loop, UV_RUN_DEFAULT);
        uv_timer_stop(&c->watchdog);
    }

    if (c->orch) {
        io_handle_t *io = bus_orchestrator_get_io(c->orch, 0);
        if (io && io->ops && io->ops->destroy) io->ops->destroy(io);
        bus_orchestrator_destroy(c->orch);
    }
    if (c->arb) arbiter_destroy(c->arb);
    if (c->node) dcu_node_destroy(c->node);
    free(c->node_mem);
    if (c->mgr) driver_manager_destroy(c->mgr);

    uv_walk(&c->loop, _close_handle, NULL);
    while (uv_loop_close(&c->loop) == UV_EBUSY) uv_run(&c->loop, UV_RUN_ONCE);

    if (c->master_fd >= 0) close(c->master_fd);
    unlink(c->db_path);
    free(c);
    return 0;
}

static void _dump_result(const control_ctx_t *c, const char *why) {
    fprintf(stderr,
            "[dcu-control] %s: timed_out=%d cb=%d/%d frames=%d frame_ok=%d addr_ok=%d n1_ok=%d "
            "raw_io=%d\n",
            why, c->timed_out, c->cb_count, c->cb_status, c->frame_count, c->frame_ok, c->addr_ok,
            c->n1_ok, g_raw_io_calls);
}

static void _run_control(control_ctx_t *c, reply_mode_t mode, bool trip) {
    c->mode = mode;
    int rc =
        dcu_node_execute_control(c->node, METER_ADDR, OI_REMOTE_CONTROL, trip, _on_control_done, c);
    assert_int_equal(rc, 0);
    c->submitted = true;
    uv_run(&c->loop, UV_RUN_DEFAULT);
}

/* 正常 9C 应答：成功只在应答校验后报告，raw_io 一次都不许调。 */
static void test_verified_9c_is_success(void **state) {
    control_ctx_t *c = (control_ctx_t *)*state;
    _run_control(c, REPLY_9C, true);

    if (c->timed_out || c->cb_status != 0 || !c->frame_ok || !c->n1_ok)
        _dump_result(c, "9C case failed");

    assert_false(c->timed_out);
    assert_int_equal(c->cb_count, 1);
    assert_int_equal(c->cb_status, 0);
    assert_int_equal(g_raw_io_calls, 0);
    assert_int_equal(c->frame_count, 1);
    assert_true(c->addr_ok);
    assert_true(c->frame_ok);
    assert_true(c->n1_ok);
}

/* 异常应答 DCH：设备拒绝，命令不能报成功。 */
static void test_dc_is_error(void **state) {
    control_ctx_t *c = (control_ctx_t *)*state;
    _run_control(c, REPLY_DC, true);

    if (c->timed_out || c->cb_status == 0 || c->frame_count != 1) _dump_result(c, "DC case failed");

    assert_false(c->timed_out);
    assert_int_equal(c->cb_count, 1);
    assert_true(c->cb_status != 0);
    assert_int_equal(g_raw_io_calls, 0);
    assert_int_equal(c->frame_count, 1);
    assert_true(c->frame_ok);
}

/* 坏 CS 的 9C 帧：格式错，命令不能报成功。 */
static void test_bad_cs_is_error(void **state) {
    control_ctx_t *c = (control_ctx_t *)*state;
    _run_control(c, REPLY_BAD_CS, true);

    if (c->timed_out || c->cb_status == 0 || c->frame_count != 1)
        _dump_result(c, "bad CS case failed");

    assert_false(c->timed_out);
    assert_int_equal(c->cb_count, 1);
    assert_true(c->cb_status != 0);
    assert_int_equal(g_raw_io_calls, 0);
    assert_int_equal(c->frame_count, 1);
    assert_true(c->frame_ok);
}

/* 设备不回：超时结算，命令不能报成功。 */
static void test_missing_response_is_error(void **state) {
    control_ctx_t *c = (control_ctx_t *)*state;
    _run_control(c, REPLY_NONE, true);

    if (c->timed_out || c->cb_status == 0) _dump_result(c, "missing response case failed");

    assert_false(c->timed_out);
    assert_int_equal(c->cb_count, 1);
    assert_true(c->cb_status != 0);
    assert_int_equal(g_raw_io_calls, 0);
    assert_int_equal(c->frame_count, 1);
    assert_true(c->frame_ok);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_verified_9c_is_success, setup, teardown),
        cmocka_unit_test_setup_teardown(test_dc_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_bad_cs_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_missing_response_is_error, setup, teardown),
    };
    return cmocka_run_group_tests_name("dcu_control_path", tests, NULL, NULL);
}
