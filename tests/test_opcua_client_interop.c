/**
 * @file test_opcua_client_interop.c
 * @brief Wire-compatibility check: our OPC UA client against the existing
 *        open62541-backed server engine over a real loopback TCP connection.
 *
 * Localhost only; SecurityPolicy None. The client receives the already-connected
 * fd via opcua_client_attach_fd(). If this test cannot run reliably in an
 * environment it is registered conditionally in tests/suites/core.cmake.
 */
#include <arpa/inet.h>
#include <cmocka.h>
#include <netinet/in.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "opcua_client.h"
#include "opcua_server_engine.h"

static _Atomic int g_writes;
static _Atomic double g_last_write;

static int _on_write(void *ctx, uint32_t point_id, double value) {
    (void)ctx;
    if (point_id != 1001u) return -1;
    if (value < 0.0) return -1;
    g_last_write = value;
    atomic_fetch_add(&g_writes, 1);
    return 0;
}

static uint64_t _now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int _pick_free_port(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(fd >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert_int_equal(bind(fd, (struct sockaddr *)&addr, sizeof(addr)), 0);
    socklen_t len = sizeof(addr);
    assert_int_equal(getsockname(fd, (struct sockaddr *)&addr, &len), 0);
    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

typedef struct {
    opcua_server_t *server;
    _Atomic int stop;
} iter_ctx_t;

static void *_iterate_thread(void *arg) {
    iter_ctx_t *it = (iter_ctx_t *)arg;
    while (!atomic_load_explicit(&it->stop, memory_order_acquire)) {
        opcua_server_iterate(it->server);
        usleep(1000);
    }
    return NULL;
}

typedef struct {
    opcua_client_t *client;
    int errors;
    opcua_client_status_t last_err;
    uint32_t last_err_server;
    int responses;
    opcua_client_op_t last_op;
    double last_read_double;
    bool last_read_has_double;
    uint32_t last_read_status;
    uint32_t last_write_status;
    int browse_results;
    int browse_refs;
    bool browse_found_points;
} interop_capture_t;

static void _cb_state(void *ctx, opcua_client_state_t state) {
    (void)ctx;
    (void)state;
}

static void _cb_error(void *ctx, opcua_client_status_t status,
                      uint32_t server_status, const char *detail,
                      size_t detail_len) {
    interop_capture_t *c = (interop_capture_t *)ctx;
    (void)detail;
    (void)detail_len;
    c->errors++;
    c->last_err = status;
    c->last_err_server = server_status;
}

static void _cb_response(void *ctx, const opcua_client_result_t *res) {
    interop_capture_t *c = (interop_capture_t *)ctx;
    c->responses++;
    c->last_op = res->op;
    if (res->op == OPCUA_CLIENT_OP_READ && res->read.count >= 1u) {
        c->last_read_status = res->read.values[0].has_status
                                  ? res->read.values[0].status
                                  : 0u;
        double d = 0.0;
        c->last_read_has_double =
            opcua_variant_get_double(&res->read.values[0].value, 0, &d) == 0;
        if (c->last_read_has_double) c->last_read_double = d;
    } else if (res->op == OPCUA_CLIENT_OP_WRITE && res->write.count >= 1u) {
        c->last_write_status = res->write.statuses[0];
    } else if (res->op == OPCUA_CLIENT_OP_BROWSE) {
        c->browse_results = (int)res->browse.count;
        c->browse_refs = 0;
        c->browse_found_points = false;
        for (size_t i = 0; i < res->browse.count; i++) {
            const opcua_browse_result_t *br = &res->browse.results[i];
            c->browse_refs += (int)br->reference_count;
            for (size_t j = 0; j < br->reference_count; j++) {
                const opcua_qualified_name_t *bn = &br->references[j].browse_name;
                if (bn->name.data != NULL && bn->name.len == 6u &&
                    memcmp(bn->name.data, "Points", 6) == 0) {
                    c->browse_found_points = true;
                }
            }
        }
    }
}

static int _connect_retry(int port) {
    for (int attempt = 0; attempt < 200; attempt++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_port = htons((uint16_t)port);
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) return fd;
            close(fd);
        }
        usleep(20000);
    }
    return -1;
}

static void _wait_state(interop_capture_t *cap, opcua_client_state_t want,
                        uint64_t deadline_ms) {
    while (_now_ms() < deadline_ms) {
        if (opcua_client_state(cap->client) == want) return;
        if (opcua_client_state(cap->client) == OPCUA_CLIENT_STATE_BACKOFF) return;
        int rc = opcua_client_poll(cap->client, _now_ms());
        if (rc != OPCUA_CLIENT_OK) return;
        usleep(1000);
    }
}

static void _do_read(interop_capture_t *cap, const opcua_nodeid_t *node) {
    opcua_client_state_t st = opcua_client_state(cap->client);
    assert_int_equal(st, OPCUA_CLIENT_STATE_ACTIVE);
    int before = cap->responses;
    opcua_read_request_t req = {node, OPCUA_ATTRIBUTE_ID_VALUE};
    assert_int_equal(opcua_client_start_read(cap->client, _now_ms(), &req, 1,
                                             OPCUA_TIMESTAMPS_BOTH, 0.0),
                     0);
    uint64_t deadline = _now_ms() + 5000u;
    while (cap->responses == before && _now_ms() < deadline) {
        assert_int_equal(opcua_client_poll(cap->client, _now_ms()), 0);
        usleep(1000);
    }
    assert_true(cap->responses > before);
    assert_int_equal(cap->last_op, OPCUA_CLIENT_OP_READ);
    assert_true(cap->last_read_has_double);
}

static void test_client_against_open62541_server(void **state) {
    (void)state;
    g_writes = 0;
    int port = _pick_free_port();
    size_t ssz = opcua_server_storage_size();
    void *ss = malloc(ssz);
    assert_non_null(ss);
    opcua_server_io_port_t io = {.ctx = NULL, .on_write = _on_write};
    opcua_server_t *server = opcua_server_init_in(ss, ssz, &io);
    assert_non_null(server);
    assert_int_equal(opcua_server_start(server, port), 0);
    assert_int_equal(opcua_server_add_point(server, "VOLTAGE_A", 1001), 0);
    iter_ctx_t it;
    it.server = server;
    atomic_init(&it.stop, 0);
    pthread_t tid;
    assert_int_equal(pthread_create(&tid, NULL, _iterate_thread, &it), 0);

    int fd = _connect_retry(port);
    assert_true(fd >= 0);

    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", port);
    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = url;
    cfg.request_timeout_ms = 5000;
    interop_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    cfg.on_state = _cb_state;
    cfg.on_error = _cb_error;
    cfg.on_response = _cb_response;
    cfg.callback_ctx = &cap;
    size_t csz = opcua_client_storage_size();
    void *raw = malloc(csz + 16u);
    assert_non_null(raw);
    uintptr_t aligned = ((uintptr_t)raw + 15u) & ~(uintptr_t)15u;
    opcua_client_t *client = opcua_client_create_in((void *)aligned, csz, &cfg);
    assert_non_null(client);
    cap.client = client;
    assert_int_equal(opcua_client_attach_fd(client, fd), 0);
    assert_int_equal(opcua_client_start(client, _now_ms()), 0);
    _wait_state(&cap, OPCUA_CLIENT_STATE_ACTIVE, _now_ms() + 8000u);
    assert_int_equal(opcua_client_state(client), OPCUA_CLIENT_STATE_ACTIVE);
    if (opcua_client_state(client) != OPCUA_CLIENT_STATE_ACTIVE) {
        fprintf(stderr, "interop handshake failed err=%d server=0x%08x\n",
                (int)cap.last_err, cap.last_err_server);
        assert_true(false);
    }

    char scratch[64];
    opcua_nodeid_t node;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=VOLTAGE_A", &node, scratch,
                                        sizeof(scratch)), 0);
    _do_read(&cap, &node);
    assert_true(cap.last_read_double > -0.001 && cap.last_read_double < 0.001);

    assert_int_equal(opcua_server_update_point(server, 1001, 231.7), 0);
    _do_read(&cap, &node);
    assert_true(cap.last_read_double > 231.69 && cap.last_read_double < 231.71);

    opcua_variant_t wv;
    assert_int_equal(opcua_variant_set_double(&wv, 12.5), 0);
    opcua_write_request_t wr = {&node, OPCUA_ATTRIBUTE_ID_VALUE, wv};
    int before = cap.responses;
    assert_int_equal(opcua_client_start_write(client, _now_ms(), &wr, 1), 0);
    uint64_t deadline = _now_ms() + 5000u;
    while (cap.responses == before && _now_ms() < deadline) {
        assert_int_equal(opcua_client_poll(client, _now_ms()), 0);
        usleep(1000);
    }
    assert_true(cap.responses > before);
    assert_int_equal(cap.last_op, OPCUA_CLIENT_OP_WRITE);
    assert_int_equal(cap.last_write_status, 0);
    for (int i = 0; i < 200 && atomic_load(&g_writes) == 0; i++) usleep(1000);
    assert_true(atomic_load(&g_writes) >= 1);
    _do_read(&cap, &node);
    assert_true(cap.last_read_double > 12.49 && cap.last_read_double < 12.51);

    opcua_nodeid_t objects;
    memset(&objects, 0, sizeof(objects));
    objects.kind = OPCUA_NODEID_NUMERIC;
    objects.ns = 0;
    objects.id.numeric = 85;
    before = cap.responses;
    assert_int_equal(opcua_client_start_browse(client, _now_ms(), &objects,
                                               OPCUA_DIRECTION_FORWARD, true, 0,
                                               0x3Fu), 0);
    deadline = _now_ms() + 5000u;
    while (cap.responses == before && _now_ms() < deadline) {
        assert_int_equal(opcua_client_poll(client, _now_ms()), 0);
        usleep(1000);
    }
    assert_true(cap.responses > before);
    assert_int_equal(cap.last_op, OPCUA_CLIENT_OP_BROWSE);
    assert_int_equal(cap.browse_results, 1);
    assert_true(cap.browse_refs > 0);
    assert_true(cap.browse_found_points);

    /* Clean close: CloseSession response followed by CLO. */
    assert_int_equal(opcua_client_start_close_session(client, _now_ms()), 0);
    deadline = _now_ms() + 5000u;
    while (opcua_client_state(client) != OPCUA_CLIENT_STATE_CLOSED &&
           _now_ms() < deadline) {
        int rc = opcua_client_poll(client, _now_ms());
        if (rc != OPCUA_CLIENT_OK) break;
        usleep(1000);
    }
    assert_int_equal(opcua_client_state(client), OPCUA_CLIENT_STATE_CLOSED);
    if (opcua_client_fd(client) < 0) {
        /* client never owned fd; close our copy */
        close(fd);
    }

    atomic_store(&it.stop, 1);
    pthread_join(tid, NULL);
    opcua_server_stop(server);
    free(raw);
    free(ss);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_client_against_open62541_server),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
