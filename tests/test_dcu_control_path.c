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
#include "support/node_create_test.h"
#include "dcu_router.h"
#include "dlt645_codec.h"
#include "driver_manager.h"
#include "edge_api.h"
#include "io_executor_linux.h"
#include "io_handle_priv.h"

static edge_api_storage_t g_api_storage;
static edge_api_t *g_api;

static bus_orchestrator_storage_t g_orch_storage;

#define METER_ADDR "563412"
#define METER_CHANNEL 0
#define CONTROL_WATCHDOG_MS 5000
#define FRAME_DATA_LEN 0x10

static int g_raw_io_calls;
static int g_mock_prepare_calls;
static int g_mock_encode_calls;
static int g_mock_decode_calls;

/* 无 req_prepare_control 的驱动：具备读/写请求槽位，但明确没有控制能力。
 * 能力门控用例证明控制请求不会降级到这些槽位。 */
static int _mock_prepare(void *priv, uint32_t slave_id, uint32_t point_id, const void *meta_list,
                         uint32_t meta_list_len, const void *point_desc, size_t point_desc_len,
                         bool is_write, double value) {
    (void)priv;
    (void)slave_id;
    (void)point_id;
    (void)meta_list;
    (void)meta_list_len;
    (void)point_desc;
    (void)point_desc_len;
    (void)is_write;
    (void)value;
    g_mock_prepare_calls++;
    return 0;
}

static int _mock_encode(void *priv, void *session, net_buf_t *out) {
    (void)priv;
    (void)session;
    (void)out;
    g_mock_encode_calls++;
    return -1;
}

static int _mock_decode(void *priv, void *session, const uint8_t *buf, size_t len, size_t *consumed,
                        double *out_value) {
    (void)priv;
    (void)session;
    (void)buf;
    (void)len;
    (void)consumed;
    (void)out_value;
    g_mock_decode_calls++;
    return -1;
}

static const edge_driver_t g_mock_driver = {
    .name = "MOCK_CTRL",
    .req_priv_size = sizeof(uint64_t),
    .req_prepare = _mock_prepare,
    .req_encode = _mock_encode,
    .req_decode = _mock_decode,
    /* req_prepare_control 保持 NULL：没有控制能力。 */
};

int __wrap_edge_api_raw_io(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_cb cb);
int __wrap_edge_api_raw_io_ex(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_ex_cb cb,
                              void *user_data);

int __wrap_edge_api_raw_io(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_cb cb) {
    (void)api;
    (void)bus_id;
    (void)cb;
    g_raw_io_calls++;
    if (tx_buf) net_buf_unref(tx_buf);
    return -1;
}

int __wrap_edge_api_raw_io_ex(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_ex_cb cb,
                              void *user_data) {
    (void)api;
    (void)bus_id;
    (void)cb;
    (void)user_data;
    g_raw_io_calls++;
    if (tx_buf) net_buf_unref(tx_buf);
    return -1;
}

typedef enum {
    REPLY_9C,
    REPLY_DC,
    REPLY_BAD_CS,
    REPLY_NONE,
    REPLY_9C_WRONG_ADDR,
    REPLY_9C_WRONG_CTRL,
    REPLY_9C_BAD_END,
    REPLY_9C_WITH_DATA,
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
        case REPLY_9C_WRONG_ADDR: {
            uint8_t wrong[6];
            memcpy(wrong, c->addr_bcd, sizeof(wrong));
            wrong[5] = (uint8_t)(wrong[5] ^ 0xFFU);
            _put_head(rsp, &p, wrong, DLT645_CTRL_TRIP_RESPONSE, 0);
            _seal(rsp, &p);
            break;
        }
        case REPLY_9C_WRONG_CTRL:
            _put_head(rsp, &p, c->addr_bcd, DLT645_CTRL_WRITE_RESPONSE, 0);
            _seal(rsp, &p);
            break;
        case REPLY_9C_BAD_END:
            _put_head(rsp, &p, c->addr_bcd, DLT645_CTRL_TRIP_RESPONSE, 0);
            rsp[p] = dlt645_calculate_cs(rsp, p);
            p++;
            rsp[p++] = 0x17;
            break;
        case REPLY_9C_WITH_DATA:
            _put_head(rsp, &p, c->addr_bcd, DLT645_CTRL_TRIP_RESPONSE, 1);
            rsp[p++] = 0x00;
            _seal(rsp, &p);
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
    c->node = dcu_node_create_in_test(c->node_mem, storage_size, &c->loop, &cfg);
    assert_non_null(c->node);

    dcu_inventory_t *inv = dcu_node_get_inventory(c->node);
    assert_non_null(inv);
    assert_int_equal(dcu_inventory_add(inv, METER_ADDR, "DLT645", 2400, METER_CHANNEL), 0);
    /* 实例先建好（尚未绑定总线），地址表 meta 才能落到本实例上。 */
    g_api = edge_api_create_in(&g_api_storage, NULL);
    dcu_driver_adapter_set_meters(inv->meters, inv->count, g_api);

    assert_int_equal(arbiter_init(&c->arb, &c->loop), 0);
    arbiter_resume(c->arb);

    c->mgr = driver_manager_create_in(&c->mgr_storage);
    assert_non_null(c->mgr);
    extern int dlt645_driver_register(driver_manager_t * mgr);
    assert_int_equal(dlt645_driver_register(c->mgr), 0);

    datahub_t *hub = dcu_node_get_datahub(c->node);
    assert_non_null(hub);
    c->orch = bus_orchestrator_create_hub_default(&g_orch_storage, hub, c->arb, driver_manager_session_port_ptr(c->mgr), 2, 8, 256);
    assert_non_null(c->orch);
    datahub_bind_io_pool(hub, bus_orchestrator_get_pool(c->orch));
    assert_non_null(g_api);
    edge_api_set_orchestrator(g_api, c->orch);
    dcu_node_set_edge_api(c->node, g_api);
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

/* 负例共同约定：提交被受理，但设备应答不符预期时必须失败结算。 */
static void _run_control_expect_error(control_ctx_t *c, reply_mode_t mode, const char *label) {
    _run_control(c, mode, true);

    if (c->timed_out || c->cb_status == 0 || c->cb_count != 1) _dump_result(c, label);

    assert_false(c->timed_out);
    assert_int_equal(c->cb_count, 1);
    assert_true(c->cb_status != 0);
    assert_int_equal(g_raw_io_calls, 0);
    assert_int_equal(c->frame_count, 1);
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

/* 驱动没有 req_prepare_control：提交被受理后必须失败结算，不得降级到读/写槽位。 */
static void test_control_without_prepare_control_is_rejected(void **state) {
    control_ctx_t *c = (control_ctx_t *)*state;
    g_mock_prepare_calls = 0;
    g_mock_encode_calls = 0;
    g_mock_decode_calls = 0;
    assert_int_equal(driver_manager_register(c->mgr, &g_mock_driver), 0);

    dlt645_ctrl_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.cmd_type = DLT645_CMD_TRIP;

    int rc = edge_api_control(g_api, 0, g_mock_driver.name, 0, &desc, sizeof(desc), _on_control_done, c);
    assert_int_equal(rc, 0);
    c->submitted = true;
    uv_run(&c->loop, UV_RUN_DEFAULT);

    if (c->timed_out || c->cb_status == 0 || c->cb_count != 1)
        _dump_result(c, "missing prepare_control case failed");

    assert_false(c->timed_out);
    assert_int_equal(c->cb_count, 1);
    assert_true(c->cb_status != 0);
    assert_int_equal(g_mock_prepare_calls, 0);
    assert_int_equal(g_mock_encode_calls, 0);
    assert_int_equal(g_mock_decode_calls, 0);
    assert_int_equal(g_raw_io_calls, 0);
}

/* 9C 应答的表地址与请求不符：不能当成功。 */
static void test_wrong_addr_9c_is_error(void **state) {
    _run_control_expect_error((control_ctx_t *)*state, REPLY_9C_WRONG_ADDR,
                              "wrong addr case failed");
}

/* 控制码 0x94（写应答）冒充控制应答：不能当成功。 */
static void test_wrong_ctrl_code_is_error(void **state) {
    _run_control_expect_error((control_ctx_t *)*state, REPLY_9C_WRONG_CTRL,
                              "wrong ctrl code case failed");
}

/* 末字节不是 0x16：结束符校验失败，不能当成功。 */
static void test_bad_terminator_is_error(void **state) {
    _run_control_expect_error((control_ctx_t *)*state, REPLY_9C_BAD_END,
                              "bad terminator case failed");
}

/* 9C 带数据域（L=1）：标准正常应答没有数据域，不能当成功。 */
static void test_9c_with_data_is_error(void **state) {
    _run_control_expect_error((control_ctx_t *)*state, REPLY_9C_WITH_DATA,
                              "9C with data case failed");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_verified_9c_is_success, setup, teardown),
        cmocka_unit_test_setup_teardown(test_dc_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_bad_cs_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_missing_response_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_control_without_prepare_control_is_rejected, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_wrong_addr_9c_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_wrong_ctrl_code_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_bad_terminator_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(test_9c_with_data_is_error, setup, teardown),
    };
    return cmocka_run_group_tests_name("dcu_control_path", tests, NULL, NULL);
}
