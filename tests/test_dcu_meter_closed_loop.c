/**
 * @file test_dcu_meter_closed_loop.c
 * @brief TD-1 closed-loop DCU meter reading: real 698 config/readback + virtual 645 wire.
 */
#define _GNU_SOURCE

#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <sqlite3.h>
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
#include "dcu_698_appconn.h"
#include "dcu_698_report.h"
#include "dcu_698_axdr.h"
#include "dcu_bus_source.h"
#include "dcu_driver_adapter.h"
#include "dcu_inventory.h"
#include "dcu_node.h"
#include "dcu_north_adapter.h"
#include "dcu_poller.h"
#include "dcu_router.h"
#include "dcu_storage.h"
#include "dlt698_codec.h"
#include "edge_api.h"
#include "edge_driver.h"
#include "edge_driver_runtime.h"
#include "edge_slave_plane.h"
#include "io_executor_linux.h"
#include "io_handle_priv.h"
#include "support/node_create_test.h"
#include "support/test_tmpdir.h"

extern const edge_driver_t dlt698_driver;

#define METER_ADDR "000000000001"
#define TASK_ID 7
#define SCHEME_ID 2
#define TASK_INTERVAL_S 2u
#define TASK_INTERVAL_NS ((uint64_t)TASK_INTERVAL_S * 1000000000ULL)
#define EXPECTED_OAD OAD_ACTIVE_ENERGY
#define EXPECTED_DI 0x00010000u
#define EXPECTED_RAW 12345678
#define EXPECTED_VALUE 123456.78
#define APDU_OFF 9

typedef enum {
    REPLY_NORMAL = 0,
    REPLY_WAKEUP,
    REPLY_FRAGMENTED,
    REPLY_CORRUPTED,
    REPLY_SILENT,
} reply_mode_t;

typedef struct {
    uint8_t b[2048];
    size_t n;
} axdr_buf_t;

typedef struct {
    uv_loop_t loop;
    test_tmpdir_t tmpdir;
    char db_path[PATH_MAX];
    char product_name[96];
    void *node_mem;
    dcu_node_t *node;
    edge_api_storage_t api_storage;
    edge_api_t *api;
    arbiter_t *arb;
    edge_driver_runtime_t drv_runtime;
    bus_orchestrator_storage_t orch_storage;
    bus_orchestrator_t *orch;
    dcu_bus_source_t *bus_source;
    io_handle_t *io;
    int master_fd;
    uv_timer_t meter_tick;
    bool meter_tick_inited;

    uint64_t now_ns;
    edge_clock_port_t clock;

    uint8_t rx_buf[1024];
    size_t rx_len;
    uint8_t last_req[128];
    size_t last_req_len;
    int request_count;
    int bad_request_count;
    reply_mode_t mode;

    bool frag_pending;
    uint8_t frag_frame[128];
    size_t frag_len;
    size_t frag_off;

    uint8_t north_priv[REQ_DRV_PRIV_MAX];
    uint8_t north_session[DRIVER_PRIV_SIZE];
} bench_t;

static uint64_t _vclock_mono_ns(void *ctx) {
    bench_t *b = (bench_t *)ctx;
    return b ? b->now_ns : 0;
}

static uint64_t _vclock_wall_ms(void *ctx) {
    bench_t *b = (bench_t *)ctx;
    return b ? b->now_ns / 1000000ULL : 0;
}

static void _a8(axdr_buf_t *a, uint8_t v) { a->b[a->n++] = v; }

static void _a_struct(axdr_buf_t *a, uint8_t count) {
    _a8(a, DLT698_TAG_STRUCTURE);
    _a8(a, count);
}

static void _a_enum(axdr_buf_t *a, uint8_t v) {
    _a8(a, DLT698_TAG_ENUM);
    _a8(a, v);
}

static void _a_unsigned(axdr_buf_t *a, uint8_t v) {
    _a8(a, DLT698_TAG_UNSIGNED);
    _a8(a, v);
}

static void _a_long_unsigned(axdr_buf_t *a, uint16_t v) {
    _a8(a, DLT698_TAG_LONG_UNSIGNED);
    _a8(a, (uint8_t)(v >> 8));
    _a8(a, (uint8_t)v);
}

static void _a_octets(axdr_buf_t *a, const uint8_t *p, uint8_t len) {
    _a8(a, DLT698_TAG_OCTET_STRING);
    _a8(a, len);
    for (uint8_t i = 0; i < len; i++) _a8(a, p[i]);
}

static void _a_ti(axdr_buf_t *a, uint8_t unit, uint16_t value) {
    _a8(a, DLT698_TAG_TI);
    _a8(a, unit);
    _a8(a, (uint8_t)(value >> 8));
    _a8(a, (uint8_t)value);
}

static void _a_zero_datetime(axdr_buf_t *a) {
    _a8(a, DLT698_TAG_DATE_TIME_S);
    for (int i = 0; i < 7; i++) _a8(a, 0);
}

static size_t _build_698_frame(uint8_t *out, const uint8_t *apdu, size_t apdu_len) {
    size_t n = 0;
    out[n++] = DLT698_HEAD;
    size_t len_off = n;
    n += 2;
    out[n++] = 0x43;
    out[n++] = 0x00; /* SA: type 0, len 1 */
    out[n++] = 0x01;
    out[n++] = 0x10; /* CA */
    uint16_t l = (uint16_t)(9 + apdu_len + 3 - 2);
    out[len_off] = (uint8_t)(l & 0xFF);
    out[len_off + 1] = (uint8_t)(l >> 8);
    uint16_t hcs = dlt698_calculate_fcs(out + 1, n - 1);
    out[n++] = (uint8_t)(hcs & 0xFF);
    out[n++] = (uint8_t)(hcs >> 8);
    memcpy(out + n, apdu, apdu_len);
    n += apdu_len;
    uint16_t fcs = dlt698_calculate_fcs(out + 1, n - 1);
    out[n++] = (uint8_t)(fcs & 0xFF);
    out[n++] = (uint8_t)(fcs >> 8);
    out[n++] = DLT698_END;
    return n;
}

static int product_object_list(void *ctx, uint32_t oad, uint8_t *buf, size_t cap, size_t *len) {
    (void)ctx;
    (void)oad;
    return dcu_698_appconn_object_list(buf, cap, len) == 0 ? 0 : EDGE_SLAVE_SRC_TEMPORARY;
}

static const edge_slave_source_ops_t k_north_src = {
    .object_list_oad = 0x44000200u,
    .object_list = product_object_list,
    .resolve_axdr = dcu_north_resolve_axdr,
    .accept_axdr = dcu_north_accept_axdr,
    .accept_action = dcu_north_accept_action,
};

static int _wire_exchange(bench_t *b, const uint8_t *apdu, size_t apdu_len, uint8_t *backing,
                          size_t cap, size_t *out_len) {
    uint8_t frame[1024];
    assert_true(apdu_len + 16 <= sizeof(frame));
    size_t flen = _build_698_frame(frame, apdu, apdu_len);
    _Alignas(max_align_t) uint8_t priv[REQ_DRV_PRIV_MAX];
    memset(priv, 0, sizeof(priv));
    net_buf_t out;
    memset(&out, 0, sizeof(out));
    net_buf_simple_init_with_data(&out.b, backing, (uint16_t)cap);
    size_t consumed = 0;
    int rc = dlt698_driver.req_slave_exchange(priv, b->north_session, frame, flen, &k_north_src,
                                              NULL, &out, &consumed);
    if (out_len) *out_len = out.b.len;
    return rc;
}

static uint8_t _wire_action(bench_t *b, uint8_t piid, uint16_t oi, uint8_t method,
                            const uint8_t *axdr, size_t axdr_len) {
    uint8_t apdu[1024];
    size_t n = 0;
    apdu[n++] = 0x07; /* ACTION-Request */
    apdu[n++] = 0x01; /* Normal */
    apdu[n++] = piid;
    apdu[n++] = (uint8_t)(oi >> 8);
    apdu[n++] = (uint8_t)oi;
    apdu[n++] = method;
    apdu[n++] = 0x00;
    if (axdr_len) {
        assert_true(n + axdr_len + 1 <= sizeof(apdu));
        memcpy(apdu + n, axdr, axdr_len);
        n += axdr_len;
    }
    apdu[n++] = DLT698_NO_TIME_TAG;
    uint8_t backing[512];
    size_t out_len = 0;
    assert_int_equal(_wire_exchange(b, apdu, n, backing, sizeof(backing), &out_len), 0);
    assert_true(out_len >= APDU_OFF + 8);
    uint8_t *resp = backing + APDU_OFF;
    assert_int_equal(resp[0], 0x87);
    assert_int_equal(resp[1], 0x01);
    assert_int_equal(resp[2], piid);
    assert_int_equal(resp[3], (uint8_t)(oi >> 8));
    assert_int_equal(resp[4], (uint8_t)oi);
    assert_int_equal(resp[5], method);
    assert_int_equal(resp[6], 0x00);
    return resp[7];
}

static size_t _wire_get(bench_t *b, uint8_t piid, uint32_t oad, uint8_t *backing, size_t cap) {
    uint8_t apdu[16];
    size_t n = 0;
    apdu[n++] = 0x05;
    apdu[n++] = 0x01;
    apdu[n++] = piid;
    apdu[n++] = (uint8_t)(oad >> 24);
    apdu[n++] = (uint8_t)(oad >> 16);
    apdu[n++] = (uint8_t)(oad >> 8);
    apdu[n++] = (uint8_t)oad;
    apdu[n++] = DLT698_NO_TIME_TAG;
    size_t out_len = 0;
    assert_int_equal(_wire_exchange(b, apdu, n, backing, cap, &out_len), 0);
    return out_len;
}

static int _wire_add_meter(bench_t *b) {
    axdr_buf_t a = {0};
    _a_struct(&a, 4);
    _a_long_unsigned(&a, 0); /* config_seq: allocate next */
    _a_struct(&a, 10);
    _a_octets(&a, (const uint8_t *)METER_ADDR, (uint8_t)strlen(METER_ADDR));
    _a_enum(&a, 6); /* 9600 bps */
    _a_enum(&a, 2); /* DL/T 645-2007 */
    _a8(&a, DLT698_TAG_OAD);
    _a8(&a, 0);
    _a8(&a, 0);
    _a8(&a, 0);
    _a8(&a, 0); /* channel 0 */
    _a_octets(&a, NULL, 0);
    _a_unsigned(&a, 1); /* tariff_count */
    _a_unsigned(&a, 0); /* user_type */
    _a_enum(&a, 1);     /* wiring_mode */
    _a_long_unsigned(&a, 2200);
    _a_long_unsigned(&a, 500);
    _a_struct(&a, 4);
    _a_octets(&a, NULL, 0);
    _a_octets(&a, NULL, 0);
    _a_long_unsigned(&a, 1);
    _a_long_unsigned(&a, 1);
    _a8(&a, DLT698_TAG_ARRAY);
    _a8(&a, 0);
    return _wire_action(b, 0x01, OI_METER_ARCHIVE, 127, a.b, a.n) == 0 ? 0 : -1;
}

static int _wire_clear_tasks(bench_t *b) {
    axdr_buf_t a = {0};
    _a8(&a, DLT698_TAG_NULL);
    return _wire_action(b, 0x02, OI_TASK_SCHEDULER, 129, a.b, a.n) == 0 ? 0 : -1;
}

static int _wire_add_scheme(bench_t *b) {
    axdr_buf_t a = {0};
    _a8(&a, DLT698_TAG_ARRAY);
    _a8(&a, 1);
    _a_struct(&a, 6); /* 6015 unit */
    _a_unsigned(&a, SCHEME_ID);
    _a_long_unsigned(&a, 0); /* storage_depth */
    _a_struct(&a, 2);
    _a_unsigned(&a, 0); /* capture_type */
    _a8(&a, DLT698_TAG_NULL);
    _a8(&a, DLT698_TAG_ARRAY);
    _a8(&a, 1); /* CSD count */
    _a8(&a, DCU_698_TAG_CSD);
    _a8(&a, 0);
    _a8(&a, (uint8_t)(EXPECTED_OAD >> 24));
    _a8(&a, (uint8_t)(EXPECTED_OAD >> 16));
    _a8(&a, (uint8_t)(EXPECTED_OAD >> 8));
    _a8(&a, (uint8_t)EXPECTED_OAD);
    _a8(&a, DCU_698_TAG_MS);
    _a8(&a, 1);
    _a_enum(&a, 0); /* storage_time */
    return _wire_action(b, 0x03, OI_NORMAL_SCHEME, 127, a.b, a.n) == 0 ? 0 : -1;
}

static int _wire_add_task(bench_t *b) {
    axdr_buf_t a = {0};
    _a8(&a, DLT698_TAG_ARRAY);
    _a8(&a, 1);
    _a_struct(&a, 12);
    _a_unsigned(&a, TASK_ID);
    _a_ti(&a, 0, TASK_INTERVAL_S);
    _a_enum(&a, 1); /* scheme type normal */
    _a_unsigned(&a, SCHEME_ID);
    _a_zero_datetime(&a);
    _a_zero_datetime(&a);
    _a_ti(&a, 0, 0); /* delay */
    _a_unsigned(&a, 0); /* priority */
    _a_enum(&a, DCU_TASK_STATUS_NORMAL);
    _a_long_unsigned(&a, 0);
    _a_long_unsigned(&a, 0);
    _a_struct(&a, 2);
    _a_enum(&a, 0); /* period_type */
    _a8(&a, DLT698_TAG_ARRAY);
    _a8(&a, 0);
    return _wire_action(b, 0x04, OI_TASK_SCHEDULER, 127, a.b, a.n) == 0 ? 0 : -1;
}

static void _put_645_head(uint8_t *f, size_t *p, const uint8_t addr[6], uint8_t ctrl, uint8_t l) {
    f[(*p)++] = 0x68;
    memcpy(f + *p, addr, 6);
    *p += 6;
    f[(*p)++] = 0x68;
    f[(*p)++] = ctrl;
    f[(*p)++] = l;
}

static void _seal_645(uint8_t *f, size_t *p, bool bad_cs) {
    uint8_t cs = 0;
    for (size_t i = 0; i < *p; i++) cs = (uint8_t)(cs + f[i]);
    if (bad_cs) cs ^= 0x01;
    f[(*p)++] = cs;
    f[(*p)++] = 0x16;
}

static size_t _build_645_reply(const uint8_t *req, size_t req_len, uint8_t *out) {
    (void)req_len;
    const uint8_t addr[6] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t data[4];
    int32_t v = EXPECTED_RAW;
    for (int i = 0; i < 4; i++) {
        int32_t d = v % 100;
        v /= 100;
        uint8_t bcd = (uint8_t)(((d / 10) << 4) | (d % 10));
        data[i] = (uint8_t)(bcd + 0x33);
    }
    size_t p = 0;
    _put_645_head(out, &p, addr, 0x91, 8);
    memcpy(out + p, req + 10, 4); /* echo DI */
    p += 4;
    memcpy(out + p, data, 4);
    p += 4;
    _seal_645(out, &p, false);
    return p;
}

static size_t _expected_read_req(uint8_t *out) {
    const uint8_t addr[6] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t di_wire[4] = {
        (uint8_t)((EXPECTED_DI & 0xFF) + 0x33),
        (uint8_t)(((EXPECTED_DI >> 8) & 0xFF) + 0x33),
        (uint8_t)(((EXPECTED_DI >> 16) & 0xFF) + 0x33),
        (uint8_t)(((EXPECTED_DI >> 24) & 0xFF) + 0x33),
    };
    size_t p = 0;
    _put_645_head(out, &p, addr, 0x11, 4);
    memcpy(out + p, di_wire, 4);
    p += 4;
    _seal_645(out, &p, false);
    return p;
}

static bool _check_645_req(const uint8_t *req, size_t len) {
    if (!req || len < 16) return false;
    if (req[0] != 0x68 || req[7] != 0x68 || req[8] != 0x11 || req[9] != 4) return false;
    uint8_t cs = 0;
    for (size_t i = 0; i < 14; i++) cs = (uint8_t)(cs + req[i]);
    if (cs != req[14] || req[15] != 0x16) return false;
    const uint8_t want[6] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
    if (memcmp(req + 1, want, 6) != 0) return false;
    const uint8_t want_di[4] = {
        (uint8_t)((EXPECTED_DI & 0xFF) + 0x33),
        (uint8_t)(((EXPECTED_DI >> 8) & 0xFF) + 0x33),
        (uint8_t)(((EXPECTED_DI >> 16) & 0xFF) + 0x33),
        (uint8_t)(((EXPECTED_DI >> 24) & 0xFF) + 0x33),
    };
    return memcmp(req + 10, want_di, 4) == 0;
}

static void _send_meter_bytes(bench_t *b, const uint8_t *data, size_t len) {
    if (b->master_fd < 0 || len == 0) return;
    ssize_t n = write(b->master_fd, data, len);
    (void)n;
}

static void _handle_meter_request(bench_t *b, const uint8_t *frame, size_t len) {
    if (!_check_645_req(frame, len)) {
        b->bad_request_count++;
        return;
    }
    if (len < sizeof(b->last_req)) {
        memcpy(b->last_req, frame, len);
        b->last_req_len = len;
    }
    b->request_count++;

    uint8_t reply[128];
    size_t reply_len = _build_645_reply(frame, len, reply);
    switch (b->mode) {
        case REPLY_NORMAL:
            _send_meter_bytes(b, reply, reply_len);
            break;
        case REPLY_WAKEUP: {
            uint8_t w[132];
            memset(w, 0xFE, 4);
            memcpy(w + 4, reply, reply_len);
            _send_meter_bytes(b, w, reply_len + 4);
            break;
        }
        case REPLY_FRAGMENTED: {
            memcpy(b->frag_frame, reply, reply_len);
            b->frag_len = reply_len;
            b->frag_off = 9;
            b->frag_pending = true;
            _send_meter_bytes(b, reply, b->frag_off);
            break;
        }
        case REPLY_CORRUPTED: {
            uint8_t bad[128];
            memcpy(bad, reply, reply_len);
            size_t p = 0;
            _put_645_head(bad, &p, (const uint8_t[]){0x01, 0, 0, 0, 0, 0}, 0x91, 8);
            memcpy(bad + p, frame + 10, 4);
            p += 4;
            memcpy(bad + p, reply + 14, 4);
            p += 4;
            _seal_645(bad, &p, true);
            _send_meter_bytes(b, bad, p);
            break;
        }
        case REPLY_SILENT:
        default:
            break;
    }
}

static void _meter_tick_cb(uv_timer_t *handle) {
    bench_t *b = (bench_t *)handle->data;
    if (!b) return;
    if (b->frag_pending) {
        _send_meter_bytes(b, b->frag_frame + b->frag_off, b->frag_len - b->frag_off);
        b->frag_pending = false;
    }
    for (;;) {
        uint8_t tmp[256];
        ssize_t n = read(b->master_fd, tmp, sizeof(tmp));
        if (n <= 0) break;
        if (b->rx_len + (size_t)n > sizeof(b->rx_buf)) b->rx_len = 0;
        memcpy(b->rx_buf + b->rx_len, tmp, (size_t)n);
        b->rx_len += (size_t)n;
    }
    while (b->rx_len > 0) {
        size_t off = 0;
        while (off < b->rx_len && b->rx_buf[off] != 0x68) off++;
        if (off > 0) {
            memmove(b->rx_buf, b->rx_buf + off, b->rx_len - off);
            b->rx_len -= off;
        }
        if (b->rx_len < 12) return;
        if (b->rx_buf[0] != 0x68 || b->rx_buf[7] != 0x68) {
            memmove(b->rx_buf, b->rx_buf + 1, b->rx_len - 1);
            b->rx_len--;
            continue;
        }
        size_t total = (size_t)b->rx_buf[9] + 12;
        if (b->rx_len < total) return;
        uint8_t frame[128];
        if (total <= sizeof(frame)) {
            memcpy(frame, b->rx_buf, total);
            _handle_meter_request(b, frame, total);
        } else {
            b->bad_request_count++;
        }
        memmove(b->rx_buf, b->rx_buf + total, b->rx_len - total);
        b->rx_len -= total;
    }
}

static void _close_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static int _bench_boot(bench_t *b, const char *tmpdir_path, const char *tag, bool full_setup) {
    memset(b, 0, sizeof(*b));
    b->master_fd = -1;
    snprintf(b->tmpdir.path, sizeof(b->tmpdir.path), "%s", tmpdir_path);
    b->tmpdir.active = 1;
    snprintf(b->db_path, sizeof(b->db_path), "%s/dcu.db", tmpdir_path);
    snprintf(b->product_name, sizeof(b->product_name), "DCU_MeterLoop_%d_%s", (int)getpid(), tag);

    assert_int_equal(uv_loop_init(&b->loop), 0);
    b->now_ns = 0;
    b->clock = (edge_clock_port_t){
        .ctx = b, .mono_ns = _vclock_mono_ns, .wall_ms = _vclock_wall_ms};

    dcu_node_config_t cfg = {
        .product_name = b->product_name,
        .db_path = b->db_path,
        .datahub_capacity = 1024,
        .poll_interval_ms = 1000,
        .source_ops = {0},
    };
    size_t storage_size = dcu_node_storage_size(&cfg);
    b->node_mem = malloc(storage_size);
    assert_non_null(b->node_mem);
    b->node = dcu_node_create_in_test(b->node_mem, storage_size, &b->loop, &cfg);
    assert_non_null(b->node);

    b->api = edge_api_create_in(&b->api_storage, NULL);
    assert_non_null(b->api);
    dcu_node_set_edge_api(b->node, b->api);
    dcu_poller_set_clock(dcu_node_get_poller(b->node), b->clock);
    if (!full_setup) return 0;

    assert_int_equal(_wire_add_meter(b), 0);
    assert_int_equal(_wire_clear_tasks(b), 0);
    assert_int_equal(_wire_add_scheme(b), 0);
    assert_int_equal(_wire_add_task(b), 0);

    assert_int_equal(arbiter_init(&b->arb, &b->loop), 0);
    arbiter_set_clock(b->arb, b->clock);
    assert_int_equal(edge_driver_runtime_init(&b->drv_runtime), 0);
    assert_int_equal(dcu_driver_registry_init(&b->drv_runtime.registry), 0);

    datahub_t *hub = dcu_node_get_datahub(b->node);
    assert_non_null(hub);
    b->orch = bus_orchestrator_create_hub_default(
        &b->orch_storage, hub, b->arb, &b->drv_runtime.session, 2, 64, 1024);
    assert_non_null(b->orch);
    datahub_bind_io_pool(hub, bus_orchestrator_get_pool(b->orch));
    edge_api_set_orchestrator(b->api, b->orch);
    assert_int_equal(bus_orchestrator_setup_master(b->orch, 0, "DLT645", 0), 0);

    b->master_fd = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    assert_true(b->master_fd >= 0);
    assert_int_equal(grantpt(b->master_fd), 0);
    assert_int_equal(unlockpt(b->master_fd), 0);
    const char *slave_name = ptsname(b->master_fd);
    assert_non_null(slave_name);
    b->io = io_executor_create_uart(&b->loop, slave_name, 9600, datahub_get_io_pool(hub));
    assert_non_null(b->io);
    assert_int_equal(bus_orchestrator_attach_io(b->orch, 0, b->io), 0);
    assert_int_equal(io_handle_enable_read(b->io, true), 0);

    dcu_inventory_t *inv = dcu_node_get_inventory(b->node);
    assert_non_null(inv);
    b->bus_source = dcu_bus_source_start(hub, inv, b->node, 4000);
    assert_non_null(b->bus_source);
    dcu_node_set_source_ops(b->node, dcu_bus_source_ops(b->bus_source));
    arbiter_resume(b->arb);

    assert_int_equal(uv_timer_init(&b->loop, &b->meter_tick), 0);
    b->meter_tick.data = b;
    b->meter_tick_inited = true;
    assert_int_equal(uv_timer_start(&b->meter_tick, _meter_tick_cb, 1, 1), 0);
    return 0;
}

static void _bench_teardown(bench_t *b, bool keep_tmpdir) {
    if (b->meter_tick_inited) {
        uv_timer_stop(&b->meter_tick);
        uv_close((uv_handle_t *)&b->meter_tick, NULL);
        b->meter_tick_inited = false;
    }
    if (b->bus_source) {
        dcu_bus_source_stop(b->bus_source);
        b->bus_source = NULL;
    }
    if (b->orch) {
        io_handle_t *io = bus_orchestrator_get_io(b->orch, 0);
        if (io && io->ops && io->ops->destroy) io->ops->destroy(io);
        b->io = NULL;
        bus_orchestrator_destroy(b->orch);
        b->orch = NULL;
    }
    if (b->arb) {
        arbiter_destroy(b->arb);
        b->arb = NULL;
    }
    if (b->node) {
        dcu_node_destroy(b->node);
        b->node = NULL;
    }
    if (b->node_mem) {
        free(b->node_mem);
        b->node_mem = NULL;
    }
    edge_driver_runtime_destroy(&b->drv_runtime);
    if (b->master_fd >= 0) {
        close(b->master_fd);
        b->master_fd = -1;
    }
    uv_walk(&b->loop, _close_handle, NULL);
    for (int i = 0; i < 2000 && uv_loop_alive(&b->loop); i++) uv_run(&b->loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&b->loop), 0);
    if (!keep_tmpdir) test_tmpdir_finish(&b->tmpdir, 1);
}

static bool _task_done(bench_t *b) {
    const dcu_task_unit_t *t = dcu_poller_task_find(dcu_node_get_poller(b->node), TASK_ID);
    return t && t->monitor.status == DCU_EXEC_DONE;
}

static void _run_until_done(bench_t *b, int max_ticks) {
    for (int i = 0; i < max_ticks; i++) {
        if (_task_done(b)) return;
        uv_run(&b->loop, UV_RUN_ONCE);
    }
    assert_true(_task_done(b));
}

static void _run_ticks(bench_t *b, int n) {
    for (int i = 0; i < n; i++) uv_run(&b->loop, UV_RUN_ONCE);
}

static void _pump_at(bench_t *b, uint64_t ns) {
    b->now_ns = ns;
    assert_int_equal(dcu_node_pump(b->node), 0);
}

static double _db_latest(bench_t *b, bool *found) {
    assert_int_equal(dcu_storage_flush(dcu_node_get_storage(b->node)), 0);
    sqlite3 *db = dcu_node_get_storage(b->node)->db;
    assert_non_null(db);
    sqlite3_stmt *stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(
                         db,
                         "SELECT value FROM dcu_telemetry_latest WHERE meter_address=? AND oad=? "
                         "ORDER BY updated_at DESC LIMIT 1",
                         -1, &stmt, NULL),
                     SQLITE_OK);
    sqlite3_bind_text(stmt, 1, METER_ADDR, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)EXPECTED_OAD);
    int rc = sqlite3_step(stmt);
    *found = (rc == SQLITE_ROW);
    double v = *found ? sqlite3_column_double(stmt, 0) : 0.0;
    sqlite3_finalize(stmt);
    return v;
}

static void _assert_get_value(bench_t *b) {
    uint8_t backing[512];
    size_t out_len = _wire_get(b, 0x11, EXPECTED_OAD, backing, sizeof(backing));
    static const uint8_t want[] = {0x85, 0x01, 0x11, 0x00, 0x10, 0x02, 0x00, 0x01,
                                   0x01, 0x01, 0x06, 0x00, 0xBC, 0x61, 0x4E, 0x00,
                                   0x00};
    assert_int_equal(out_len, (size_t)APDU_OFF + sizeof(want) + 3u);
    assert_memory_equal(backing + APDU_OFF, want, sizeof(want));
}

static void _assert_get_task_stats(bench_t *b, uint8_t want_status) {
    uint8_t backing[512];
    uint32_t oad = ((uint32_t)OI_TASK_MONITOR << 16) | (2u << 8) | TASK_ID;
    size_t out_len = _wire_get(b, 0x12, oad, backing, sizeof(backing));
    assert_true(out_len >= (size_t)APDU_OFF + 14u + 3u);
    const uint8_t *apdu = backing + APDU_OFF;
    assert_int_equal(apdu[0], 0x85);
    assert_int_equal(apdu[1], 0x01);
    assert_int_equal(apdu[2], 0x12);
    assert_int_equal(apdu[3], (uint8_t)(OI_TASK_MONITOR >> 8));
    assert_int_equal(apdu[4], (uint8_t)OI_TASK_MONITOR);
    assert_int_equal(apdu[5], 2);
    assert_int_equal(apdu[6], TASK_ID);
    assert_int_equal(apdu[7], 0x01); /* Data present */
    assert_int_equal(apdu[8], DLT698_TAG_STRUCTURE);
    assert_int_equal(apdu[9], 8);
    assert_int_equal(apdu[10], DLT698_TAG_UNSIGNED);
    assert_int_equal(apdu[11], TASK_ID);
    assert_int_equal(apdu[12], DLT698_TAG_ENUM);
    assert_int_equal(apdu[13], want_status);
}

static void test_dcu_meter_closed_loop(void **state) {
    bench_t *b = (bench_t *)*state;
    dcu_poller_t *poller = dcu_node_get_poller(b->node);
    dcu_inventory_t *inv = dcu_node_get_inventory(b->node);
    assert_non_null(inv);
    assert_int_equal(inv->count, 1);
    assert_string_equal(inv->meters[0].address, METER_ADDR);
    assert_string_equal(inv->meters[0].protocol, "DLT645");
    const dcu_task_unit_t *t = dcu_poller_task_find(poller, TASK_ID);
    assert_non_null(t);
    assert_int_equal(t->interval_s, TASK_INTERVAL_S);

    uint8_t want_req[32];
    size_t want_req_len = _expected_read_req(want_req);
    assert_int_equal(want_req_len, 16u);

    /* t=0: first periodic execution runs immediately; normal reply. */
    b->mode = REPLY_NORMAL;
    _pump_at(b, 0);
    _run_until_done(b, 2000);
    assert_int_equal(b->request_count, 1);
    assert_int_equal(b->bad_request_count, 0);
    assert_int_equal(b->last_req_len, want_req_len);
    assert_memory_equal(b->last_req, want_req, want_req_len);
    t = dcu_poller_task_find(poller, TASK_ID);
    assert_int_equal(t->monitor.success_meters, 1);
    _assert_get_value(b);
    _assert_get_task_stats(b, DCU_EXEC_DONE);
    bool found = false;
    double stored = _db_latest(b, &found);
    assert_true(found);
    assert_true(stored > EXPECTED_VALUE - 0.01 && stored < EXPECTED_VALUE + 0.01);

    /* Exact boundary: T-1ms emits 0 outbound bytes; T emits the canonical 645 frame. */
    b->mode = REPLY_NORMAL;
    _pump_at(b, TASK_INTERVAL_NS - 1000000ULL);
    _run_ticks(b, 10);
    assert_int_equal(b->request_count, 1);

    _pump_at(b, TASK_INTERVAL_NS);
    _run_until_done(b, 2000);
    assert_int_equal(b->request_count, 2);
    assert_int_equal(b->bad_request_count, 0);
    assert_int_equal(b->last_req_len, want_req_len);
    assert_memory_equal(b->last_req, want_req, want_req_len);
    _assert_get_value(b);

    /* 0xFE wakeup prefix reply. */
    b->mode = REPLY_WAKEUP;
    _pump_at(b, 2 * TASK_INTERVAL_NS);
    _run_until_done(b, 2000);
    assert_int_equal(b->request_count, 3);
    assert_int_equal(b->bad_request_count, 0);
    t = dcu_poller_task_find(poller, TASK_ID);
    assert_int_equal(t->monitor.success_meters, 1);
    _assert_get_value(b);

    /* Fragmented (half-frame) reply must wait for the second half. */
    b->mode = REPLY_FRAGMENTED;
    _pump_at(b, 3 * TASK_INTERVAL_NS);
    _run_until_done(b, 2000);
    assert_int_equal(b->request_count, 4);
    assert_int_equal(b->bad_request_count, 0);
    assert_false(b->frag_pending);
    t = dcu_poller_task_find(poller, TASK_ID);
    assert_int_equal(t->monitor.success_meters, 1);
    _assert_get_value(b);

    /* Corrupted checksum reply fails closed; persisted value is unchanged. */
    b->mode = REPLY_CORRUPTED;
    _pump_at(b, 4 * TASK_INTERVAL_NS);
    _run_until_done(b, 2000);
    assert_int_equal(b->request_count, 5);
    assert_int_equal(b->bad_request_count, 0);
    t = dcu_poller_task_find(poller, TASK_ID);
    assert_int_equal(t->monitor.success_meters, 0);
    stored = _db_latest(b, &found);
    assert_true(found);
    assert_true(stored > EXPECTED_VALUE - 0.01 && stored < EXPECTED_VALUE + 0.01);

    /* Timeout reply fails closed within deadline; no hidden retry request. */
    b->mode = REPLY_SILENT;
    _pump_at(b, 5 * TASK_INTERVAL_NS);
    for (int i = 0; i < 2000 && b->request_count < 6; i++) uv_run(&b->loop, UV_RUN_ONCE);
    assert_int_equal(b->request_count, 6);
    b->now_ns = uv_hrtime() + 3000000000ULL;
    assert_int_equal(arbiter_check_timeouts(b->arb), 1);
    _run_until_done(b, 100);
    assert_int_equal(b->request_count, 6);
    assert_int_equal(b->bad_request_count, 0);
    t = dcu_poller_task_find(poller, TASK_ID);
    assert_int_equal(t->monitor.success_meters, 0);
    stored = _db_latest(b, &found);
    assert_true(found);
    assert_true(stored > EXPECTED_VALUE - 0.01 && stored < EXPECTED_VALUE + 0.01);

    /* Durable 698 report queue: enqueue before close, read back after reopen. */
    assert_int_equal(dcu_698_report_bind(dcu_node_get_storage(b->node)->db), 0);
    dcu_698_report_enqueue(EXPECTED_OAD, DLT698_TAG_DOUBLE_LONG_UNSIGNED, EXPECTED_RAW);

    /* SQLite close + reopen: archive/task/scheme/latest value/report survive restart. */
    char tmpdir[PATH_MAX];
    snprintf(tmpdir, sizeof(tmpdir), "%s", b->tmpdir.path);
    _bench_teardown(b, true);
    _bench_boot(b, tmpdir, "reopen", false);
    inv = dcu_node_get_inventory(b->node);
    assert_non_null(inv);
    assert_int_equal(inv->count, 1);
    assert_string_equal(inv->meters[0].address, METER_ADDR);
    assert_string_equal(inv->meters[0].protocol, "DLT645");
    poller = dcu_node_get_poller(b->node);
    const dcu_task_unit_t *rt = dcu_poller_task_find(poller, TASK_ID);
    assert_non_null(rt);
    assert_int_equal(rt->interval_s, TASK_INTERVAL_S);
    const dcu_scheme_t *rs = dcu_poller_get_scheme(poller, SCHEME_ID);
    assert_non_null(rs);
    assert_int_equal(rs->data.normal.csd_count, 1);
    assert_int_equal(rs->data.normal.csd_list[0], EXPECTED_OAD);
    stored = _db_latest(b, &found);
    assert_true(found);
    assert_true(stored > EXPECTED_VALUE - 0.01 && stored < EXPECTED_VALUE + 0.01);
    _assert_get_task_stats(b, DCU_EXEC_IDLE);

    assert_int_equal(dcu_698_report_bind(dcu_node_get_storage(b->node)->db), 0);
    uint8_t report_body[256];
    size_t report_len = 0;
    assert_int_equal(dcu_698_report_next(NULL, report_body, sizeof(report_body), &report_len), 0);
    assert_int_equal(report_len, 13u);
    assert_int_equal(report_body[0], DLT698_REPORT_LIST);
    assert_int_equal(report_body[2], 1);
    assert_int_equal(report_body[3], 0x00);
    assert_int_equal(report_body[4], 0x10);
    assert_int_equal(report_body[5], 0x02);
    assert_int_equal(report_body[6], 0x00);
    assert_int_equal(report_body[7], 0x01);
    assert_int_equal(report_body[8], DLT698_TAG_DOUBLE_LONG_UNSIGNED);
    assert_int_equal(report_body[9], 0x00);
    assert_int_equal(report_body[10], 0xBC);
    assert_int_equal(report_body[11], 0x61);
    assert_int_equal(report_body[12], 0x4E);
    size_t report_len2 = 99;
    assert_int_equal(dcu_698_report_next(NULL, report_body, sizeof(report_body), &report_len2), 0);
    assert_int_equal(report_len2, 0);
}

static int setup(void **state) {
    bench_t *b = calloc(1, sizeof(*b));
    assert_non_null(b);
    assert_int_equal(test_tmpdir_create(&b->tmpdir, "dcu_meter_loop"), 0);
    char tmpdir[PATH_MAX];
    snprintf(tmpdir, sizeof(tmpdir), "%s", b->tmpdir.path);
    assert_int_equal(_bench_boot(b, tmpdir, "run", true), 0);
    *state = b;
    return 0;
}

static int teardown(void **state) {
    bench_t *b = (bench_t *)*state;
    if (b) {
        _bench_teardown(b, false);
        free(b);
    }
    return 0;
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_dcu_meter_closed_loop, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
