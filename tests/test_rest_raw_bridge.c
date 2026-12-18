/**
 * @file test_rest_raw_bridge.c
 * @brief REST raw-I/O completion bridge lifecycle (thread-safe, zero-alloc).
 *
 * The bridge is refcounted: the server owns one reference, every submitted
 * request owns one, and the owner's state pointer is cleared under a mutex on
 * stop. These cases drive the three lifetimes directly:
 *   (a) submit failure (no bound orchestrator) drops the request reference;
 *   (b) a completion/teardown callback may run after the server state is gone;
 *   (c) a normal completion updates only the owning server state.
 */

#define _GNU_SOURCE

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "arbiter.h"
#include "datahub_priv.h"
#include "edge_api.h"
#include "edge_service.h"
#include "net_buf.h"
#include "rest_control_port.h"
#include "rest_internal.h"
#include "rest_server.h"

typedef struct {
    raw_io_on_complete_ex_cb cb;
    void *user_data;
    int submissions;
    size_t tx_len;
} capture_t;

static capture_t g_capture;
static bool g_capture_mode;

int __real_edge_api_raw_io_ex(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_ex_cb cb,
                              void *user_data);
int __wrap_edge_api_raw_io_ex(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_ex_cb cb,
                              void *user_data);

int __wrap_edge_api_raw_io_ex(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_ex_cb cb,
                              void *user_data) {
    if (!g_capture_mode) {
        return __real_edge_api_raw_io_ex(api, bus_id, tx_buf, cb, user_data);
    }
    g_capture.cb = cb;
    g_capture.user_data = user_data;
    g_capture.submissions++;
    g_capture.tx_len = tx_buf ? tx_buf->b.len : 0;
    if (tx_buf) net_buf_unref(tx_buf); /* the real entry takes ownership of tx */
    return 0;                          /* simulated in-flight; the test completes it */
}

typedef struct {
    uv_loop_t loop;
    datahub_t *hub;
    service_t *svc;
    net_buf_pool_t pool;
    rest_control_port_t control;
} bridge_fixture_t;

static const char *allow_write(void *ctx, const char *endpoint) {
    (void)ctx;
    (void)endpoint;
    return NULL;
}

static int setup(void **state) {
    bridge_fixture_t *f = calloc(1, sizeof(*f));
    assert_non_null(f);
    assert_int_equal(uv_loop_init(&f->loop), 0);
    f->hub = calloc(1, sizeof(*f->hub));
    assert_non_null(f->hub);
    assert_int_equal(net_buf_pool_init(&f->pool, 8, 256, 0, NULL, NULL), 0);
    f->hub->io_pool = &f->pool;
    f->svc = service_new(&f->loop, f->hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(f->svc);
    memset(&f->control, 0, sizeof(f->control));
    f->control.control_write_denial = allow_write;
    service_set_control_port(f->svc, &f->control);
    memset(&g_capture, 0, sizeof(g_capture));
    g_capture_mode = false;
    *state = f;
    return 0;
}

static int teardown(void **state) {
    bridge_fixture_t *f = (bridge_fixture_t *)*state;
    service_delete(f->svc);
    net_buf_pool_unref(&f->pool);
    free(f->hub);
    assert_int_equal(uv_loop_close(&f->loop), 0);
    free(f);
    return 0;
}

static char *dispatch_raw_io(bridge_fixture_t *f, rest_server_state_t *state) {
    int status = 0;
    char *resp = rest_dispatch_with_state(f->svc, state, "POST", "/api/v1/io/raw",
                                          "{\"bus_id\":0,\"payload\":\"0102\"}", &status);
    assert_non_null(resp);
    assert_int_equal(status, 200);
    return resp;
}

static char *latest_payload(bridge_fixture_t *f, rest_server_state_t *state) {
    char *resp = rest_dispatch_with_state(f->svc, state, "GET", "/api/v1/io/raw/latest", "",
                                          NULL);
    assert_non_null(resp);
    return resp;
}

static void test_submit_failure_releases_bridge(void **state) {
    bridge_fixture_t *f = (bridge_fixture_t *)*state;
    rest_server_state_t *st = calloc(1, sizeof(*st));
    assert_non_null(st);
    rest_server_state_init(st);
    assert_non_null(st->raw_bridge);

    g_capture_mode = false;
    char *resp = dispatch_raw_io(f, st);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    free(resp);

    /* The real entry called cb(-1, NULL, bridge) synchronously, so only the
     * server reference remained; close frees it (LSan checks the balance). */
    rest_server_state_close(st);
    assert_null(st->raw_bridge);
    free(st);
}

static void test_late_callback_after_state_free_is_safe(void **state) {
    bridge_fixture_t *f = (bridge_fixture_t *)*state;
    g_capture_mode = true;

    for (int variant = 0; variant < 2; variant++) {
        rest_server_state_t *st = calloc(1, sizeof(*st));
        assert_non_null(st);
        rest_server_state_init(st);
        memset(&g_capture, 0, sizeof(g_capture));

        char *resp = dispatch_raw_io(f, st);
        free(resp);
        assert_int_equal(g_capture.submissions, 1);
        assert_non_null(g_capture.cb);
        assert_non_null(g_capture.user_data);

        /* Server stop detaches the state; the server block itself is freed
         * before the transport reports back. */
        rest_server_state_close(st);
        free(st);

        net_buf_t *rx = NULL;
        if (variant == 0) {
            rx = net_buf_alloc(&f->pool, 0);
            assert_non_null(rx);
            assert_non_null(net_buf_simple_add_mem(&rx->b, "AB", 2));
        }
        /* Late completion (0), then late teardown (-1): neither may touch the
         * freed state, and each releases the request's bridge reference. */
        g_capture.cb(variant == 0 ? 0 : -1, rx, g_capture.user_data);
        net_buf_unref(rx);
    }
    g_capture_mode = false;
}

static void test_completion_updates_only_owner(void **state) {
    bridge_fixture_t *f = (bridge_fixture_t *)*state;
    rest_server_state_t a;
    rest_server_state_t b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    rest_server_state_init(&a);
    rest_server_state_init(&b);
    g_capture_mode = true;

    memset(&g_capture, 0, sizeof(g_capture));
    char *resp = dispatch_raw_io(f, &a);
    free(resp);
    net_buf_t *rx = net_buf_alloc(&f->pool, 0);
    assert_non_null(rx);
    assert_non_null(net_buf_simple_add_mem(&rx->b, "AB", 2));
    g_capture.cb(0, rx, g_capture.user_data);
    net_buf_unref(rx);

    resp = latest_payload(f, &a);
    assert_non_null(strstr(resp, "\"payload\":\"4142\""));
    free(resp);
    resp = latest_payload(f, &b);
    assert_non_null(strstr(resp, "\"payload\":\"\""));
    free(resp);

    memset(&g_capture, 0, sizeof(g_capture));
    resp = dispatch_raw_io(f, &b);
    free(resp);
    rx = net_buf_alloc(&f->pool, 0);
    assert_non_null(rx);
    assert_non_null(net_buf_simple_add_mem(&rx->b, "CD", 2));
    g_capture.cb(0, rx, g_capture.user_data);
    net_buf_unref(rx);

    resp = latest_payload(f, &b);
    assert_non_null(strstr(resp, "\"payload\":\"4344\""));
    free(resp);
    resp = latest_payload(f, &a);
    assert_non_null(strstr(resp, "\"payload\":\"4142\""));
    free(resp);

    rest_server_state_close(&a);
    rest_server_state_close(&b);
    g_capture_mode = false;
}

static char *dispatch_raw_hex(bridge_fixture_t *f, rest_server_state_t *state, const char *hex) {
    size_t body_size = strlen(hex) + 64;
    char *body = malloc(body_size);
    assert_non_null(body);
    snprintf(body, body_size, "{\"bus_id\":0,\"payload\":\"%s\"}", hex);
    int status = 0;
    char *resp = rest_dispatch_with_state(f->svc, state, "POST", "/api/v1/io/raw", body, &status);
    free(body);
    assert_non_null(resp);
    return resp;
}

static void test_raw_io_bounds_and_strict_hex(void **state) {
    bridge_fixture_t *f = (bridge_fixture_t *)*state;
    rest_server_state_t *st = calloc(1, sizeof(*st));
    assert_non_null(st);
    rest_server_state_init(st);
    g_capture_mode = true;

    /* Pool is 256 bytes, net_buf_alloc reserves 64 -> 192 bytes of tailroom. */
    size_t big_bytes = 193;
    char *hex = malloc(big_bytes * 2 + 1);
    assert_non_null(hex);
    memset(hex, 'a', big_bytes * 2);
    hex[big_bytes * 2] = '\0';
    memset(&g_capture, 0, sizeof(g_capture));
    char *resp = dispatch_raw_hex(f, st, hex);
    assert_non_null(strstr(resp, "\"status\":\"error\""));
    assert_non_null(strstr(resp, "payload_too_large"));
    assert_int_equal(g_capture.submissions, 0);
    free(resp);

    /* Exactly at the tailroom bound is accepted and forwarded. */
    size_t fit_bytes = 192;
    memset(hex, 'a', fit_bytes * 2);
    hex[fit_bytes * 2] = '\0';
    memset(&g_capture, 0, sizeof(g_capture));
    resp = dispatch_raw_hex(f, st, hex);
    assert_non_null(strstr(resp, "\"status\":\"ok\""));
    assert_int_equal(g_capture.submissions, 1);
    assert_int_equal(g_capture.tx_len, fit_bytes);
    assert_non_null(g_capture.cb);
    g_capture.cb(-1, NULL, g_capture.user_data); /* release the request's bridge ref */
    free(resp);
    free(hex);

    /* Non-hex characters must not decode via sscanf prefix acceptance. */
    memset(&g_capture, 0, sizeof(g_capture));
    resp = dispatch_raw_hex(f, st, "1g");
    assert_non_null(strstr(resp, "\"status\":\"error\""));
    assert_non_null(strstr(resp, "invalid_hex"));
    assert_int_equal(g_capture.submissions, 0);
    free(resp);

    memset(&g_capture, 0, sizeof(g_capture));
    resp = dispatch_raw_hex(f, st, " 1");
    assert_non_null(strstr(resp, "invalid_hex"));
    assert_int_equal(g_capture.submissions, 0);
    free(resp);

    rest_server_state_close(st);
    free(st);
    g_capture_mode = false;
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_submit_failure_releases_bridge, setup, teardown),
        cmocka_unit_test_setup_teardown(test_late_callback_after_state_free_is_safe, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_completion_updates_only_owner, setup, teardown),
        cmocka_unit_test_setup_teardown(test_raw_io_bounds_and_strict_hex, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
