/**
 * @file test_opcua_server_paths.c
 * @brief Unit/integration coverage for OPC UA server validation, points,
 *        methods, and lifecycle error paths.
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
#include <unistd.h>

#include <open62541/client.h>
#include <open62541/client_config_default.h>
#include <open62541/client_highlevel.h>
#include <open62541/plugin/historydata/history_data_backend.h>
#include <open62541/server.h>
#include <open62541/types.h>

#include "opcua_server_engine.h"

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
    close(fd);
    return ntohs(addr.sin_port);
}

static int _on_write_accept(void *ctx, uint32_t point_id, double value) {
    (void)ctx;
    (void)point_id;
    (void)value;
    return 0;
}

typedef struct {
    int calls;
    size_t last_arg_count;
    char last_args[4][32];
} method_capture_t;

static int method_join(void *ctx, const char *const *args, size_t arg_count, char *out,
                       size_t out_size) {
    method_capture_t *c = (method_capture_t *)ctx;
    c->calls++;
    c->last_arg_count = arg_count;
    if (arg_count < 2 || !args || !args[0] || !args[1]) return -1;
    snprintf(c->last_args[0], sizeof(c->last_args[0]), "%s", args[0]);
    snprintf(c->last_args[1], sizeof(c->last_args[1]), "%s", args[1]);
    snprintf(out, out_size, "%s+%s", args[0], args[1]);
    return 0;
}

static int method_zero(void *ctx, const char *const *args, size_t arg_count, char *out,
                       size_t out_size) {
    method_capture_t *c = (method_capture_t *)ctx;
    (void)args;
    c->calls++;
    c->last_arg_count = arg_count;
    snprintf(out, out_size, "zero");
    return 0;
}

static int method_fail(void *ctx, const char *const *args, size_t arg_count, char *out,
                       size_t out_size) {
    (void)ctx;
    (void)args;
    (void)arg_count;
    (void)out;
    (void)out_size;
    return -1;
}

static int method_four(void *ctx, const char *const *args, size_t arg_count, char *out,
                       size_t out_size) {
    method_capture_t *c = (method_capture_t *)ctx;
    c->calls++;
    c->last_arg_count = arg_count;
    if (arg_count < 4 || !args || !args[3]) return -1;
    snprintf(out, out_size, "%s", args[3]);
    return 0;
}

static void test_opcua_validation_and_points(void **state) {
    (void)state;
    size_t storage_size = opcua_server_storage_size();
    uint8_t *storage = malloc(storage_size);
    assert_non_null(storage);
    opcua_server_io_port_t io = {.ctx = NULL, .on_write = _on_write_accept};
    assert_null(opcua_server_init_in(NULL, storage_size, &io));
    assert_null(opcua_server_init_in(storage, 4, &io));
    opcua_server_t *server = opcua_server_init_in(storage, storage_size, &io);
    assert_non_null(server);
    assert_int_equal(opcua_server_port(NULL), -1);
    opcua_server_iterate(NULL);
    opcua_server_stop(NULL);

    int port = _pick_free_port();
    assert_int_equal(opcua_server_start(NULL, port), -1);
    assert_int_equal(opcua_server_start(server, 0), -1);
    assert_int_equal(opcua_server_start(server, 70000), -1);
    assert_int_equal(opcua_server_start_ex(server, NULL), -1);

    opcua_server_options_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.port = port;
    opts.certificate = "x";
    opts.certificate_size = 1;
    assert_int_equal(opcua_server_start_ex(server, &opts), -1);
    memset(&opts, 0, sizeof(opts));
    opts.port = port;
    opts.private_key = "k";
    opts.private_key_size = 1;
    assert_int_equal(opcua_server_start_ex(server, &opts), -1);

    UA_HistoryDataBackend zero_backend;
    memset(&zero_backend, 0, sizeof(zero_backend));
    memset(&opts, 0, sizeof(opts));
    opts.port = port;
    opts.history_backend = &zero_backend;
    assert_int_equal(opcua_server_start_ex(server, &opts), -1);
    opts.history = true;
    assert_int_equal(opcua_server_start_ex(server, &opts), -1);

    /* Caller supplied malformed cert/key pair fails open62541 config and
     * cleans up the half-built server. */
    memset(&opts, 0, sizeof(opts));
    opts.port = port;
    opts.certificate = "notcert";
    opts.certificate_size = 7;
    opts.private_key = "notkey";
    opts.private_key_size = 6;
    assert_int_not_equal(opcua_server_start_ex(server, &opts), 0);
    assert_int_equal(opcua_server_add_point(server, "PRESTART", 1), -1);

    /* Fresh unstarted server: update/add/iterate/stop guard paths. */
    uint8_t *storage2 = malloc(storage_size);
    assert_non_null(storage2);
    opcua_server_t *server2 = opcua_server_init_in(storage2, storage_size, NULL);
    assert_non_null(server2);
    assert_int_equal(opcua_server_update_point(server2, 1, 2.0), -1);
    assert_int_equal(opcua_server_add_point(server2, "X", 1), -1);
    assert_int_equal(opcua_server_add_method(server2, "X", 0, method_zero, NULL), -1);
    opcua_server_iterate(server2);
    opcua_server_stop(server2);
    free(storage2);

    assert_int_equal(opcua_server_start(server, port), 0);
    assert_int_equal(opcua_server_port(server), port);
    assert_int_equal(opcua_server_update_point(server, 999, 1.0), -1);

    assert_int_equal(opcua_server_add_point(server, NULL, 1), -1);
    assert_int_equal(opcua_server_add_point(server, "", 1), -1);
    char longname[65];
    memset(longname, 'a', 64);
    longname[64] = '\0';
    assert_int_equal(opcua_server_add_point(server, longname, 1), -1);
    assert_int_equal(opcua_server_add_point(server, "PT1", 1), 0);
    assert_int_equal(opcua_server_update_point(server, 1, 12.5), 0);
    assert_int_equal(opcua_server_add_point(server, "DUPID", 1), -1);
    assert_int_equal(opcua_server_add_point(server, "PT1", 999), -1);
    for (uint32_t i = 1; i < OPCUA_SERVER_MAX_POINTS; i++) {
        char name[16];
        snprintf(name, sizeof(name), "PT%u", i + 1);
        assert_int_equal(opcua_server_add_point(server, name, i + 1), 0);
    }
    assert_int_equal(opcua_server_add_point(server, "OVER", 1000), -1);

    method_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    assert_int_equal(opcua_server_add_method(server, NULL, 0, method_zero, &cap), -1);
    assert_int_equal(opcua_server_add_method(server, "", 0, method_zero, &cap), -1);
    assert_int_equal(opcua_server_add_method(server, longname, 0, method_zero, &cap), -1);
    assert_int_equal(opcua_server_add_method(server, "NoFn", 0, NULL, &cap), -1);
    assert_int_equal(opcua_server_add_method(server, "TooMany", 5, method_zero, &cap), -1);
    assert_int_equal(opcua_server_add_method(server, "Join", 2, method_join, &cap), 0);
    assert_int_equal(opcua_server_add_method(server, "Zero", 0, method_zero, &cap), 0);
    assert_int_equal(opcua_server_add_method(server, "Fail", 1, method_fail, &cap), 0);
    assert_int_equal(opcua_server_add_method(server, "Four", 4, method_four, &cap), 0);
    assert_int_equal(opcua_server_add_method(server, "Join", 2, method_join, &cap), -1);
    assert_int_equal(opcua_server_add_method(server, "Extra", 0, method_zero, &cap), -1);
    opcua_server_stop(server);
    assert_int_equal(opcua_server_start(server, port), 0);
    opcua_server_stop(server);
    free(storage);
}

typedef struct {
    opcua_server_t *server;
    _Atomic int stop;
} iter_thread_t;

static void *_iterate_thread(void *arg) {
    iter_thread_t *it = (iter_thread_t *)arg;
    while (!atomic_load_explicit(&it->stop, memory_order_acquire)) {
        opcua_server_iterate(it->server);
        usleep(1000);
    }
    return NULL;
}

static UA_Client *_connect_client(const char *url) {
    UA_Client *client = UA_Client_new();
    assert_non_null(client);
    UA_ClientConfig *cc = UA_Client_getConfig(client);
    assert_int_equal(UA_ClientConfig_setDefault(cc), UA_STATUSCODE_GOOD);
    cc->timeout = 2000;
    UA_StatusCode st = UA_STATUSCODE_BADINTERNALERROR;
    for (int i = 0; i < 30; i++) {
        st = UA_Client_connect(client, url);
        if (st == UA_STATUSCODE_GOOD) break;
        usleep(100000);
    }
    if (st != UA_STATUSCODE_GOOD) {
        UA_Client_delete(client);
        return NULL;
    }
    return client;
}

static UA_StatusCode _call_method(UA_Client *client, const char *method, const char *const *args,
                                  size_t count, char *out, size_t out_size) {
    UA_Variant inputs[4];
    memset(inputs, 0, sizeof(inputs));
    size_t n = count > 4 ? 4 : count;
    for (size_t i = 0; i < n; i++) {
        UA_String s = UA_STRING((char *)args[i]);
        UA_Variant_setScalarCopy(&inputs[i], &s, &UA_TYPES[UA_TYPES_STRING]);
    }
    UA_Variant *outputs = NULL;
    size_t nout = 0;
    UA_StatusCode st =
        UA_Client_call(client, UA_NODEID_STRING(2, "Vendor"),
                       UA_NODEID_STRING(2, (char *)method), count, n == 0 ? NULL : inputs, &nout,
                       &outputs);
    if (out && out_size > 0) out[0] = '\0';
    if (st == UA_STATUSCODE_GOOD && nout >= 1 && outputs && out && out_size > 0 &&
        UA_Variant_hasScalarType(&outputs[0], &UA_TYPES[UA_TYPES_STRING])) {
        UA_String *s = (UA_String *)outputs[0].data;
        size_t len = s->length < out_size - 1 ? s->length : out_size - 1;
        memcpy(out, s->data, len);
        out[len] = '\0';
    }
    for (size_t i = 0; i < n; i++) UA_Variant_clear(&inputs[i]);
    if (outputs) UA_Array_delete(outputs, nout, &UA_TYPES[UA_TYPES_VARIANT]);
    return st;
}

static void test_opcua_methods_and_writes(void **state) {
    (void)state;
    size_t storage_size = opcua_server_storage_size();
    uint8_t *storage = malloc(storage_size);
    assert_non_null(storage);
    opcua_server_io_port_t io = {.ctx = NULL, .on_write = _on_write_accept};
    opcua_server_t *server = opcua_server_init_in(storage, storage_size, &io);
    assert_non_null(server);
    int port = _pick_free_port();
    assert_int_equal(opcua_server_start(server, port), 0);
    assert_int_equal(opcua_server_add_point(server, "VAL", 7), 0);
    method_capture_t join_cap;
    method_capture_t zero_cap;
    method_capture_t four_cap;
    memset(&join_cap, 0, sizeof(join_cap));
    memset(&zero_cap, 0, sizeof(zero_cap));
    memset(&four_cap, 0, sizeof(four_cap));
    assert_int_equal(opcua_server_add_method(server, "Join", 2, method_join, &join_cap), 0);
    assert_int_equal(opcua_server_add_method(server, "Zero", 0, method_zero, &zero_cap), 0);
    assert_int_equal(opcua_server_add_method(server, "Fail", 1, method_fail, NULL), 0);
    assert_int_equal(opcua_server_add_method(server, "Four", 4, method_four, &four_cap), 0);

    iter_thread_t it = {.server = server};
    atomic_init(&it.stop, 0);
    pthread_t tid;
    assert_int_equal(pthread_create(&tid, NULL, _iterate_thread, &it), 0);
    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", port);
    UA_Client *client = _connect_client(url);
    assert_non_null(client);

    /* Write with a value of the wrong OPC UA type fails at the data source. */
    UA_Variant sv;
    UA_Variant_init(&sv);
    UA_String bad = UA_STRING("bad");
    UA_Variant_setScalar(&sv, &bad, &UA_TYPES[UA_TYPES_STRING]);
    UA_StatusCode wst =
        UA_Client_writeValueAttribute(client, UA_NODEID_STRING(2, "VAL"), &sv);
    assert_int_not_equal(wst, UA_STATUSCODE_GOOD);

    char out[512];
    UA_StatusCode st = _call_method(client, "Zero", NULL, 0, out, sizeof(out));
    assert_int_equal(st, UA_STATUSCODE_GOOD);
    assert_string_equal(out, "zero");
    assert_int_equal(zero_cap.calls, 1);

    const char *jargs[2] = {"ab", "cd"};
    st = _call_method(client, "Join", jargs, 2, out, sizeof(out));
    assert_int_equal(st, UA_STATUSCODE_GOOD);
    assert_string_equal(out, "ab+cd");
    assert_int_equal(join_cap.calls, 1);
    assert_string_equal(join_cap.last_args[0], "ab");
    assert_string_equal(join_cap.last_args[1], "cd");

    const char *fargs[4] = {"1", "2", "3", "4"};
    st = _call_method(client, "Four", fargs, 4, out, sizeof(out));
    assert_int_equal(st, UA_STATUSCODE_GOOD);
    assert_string_equal(out, "4");
    assert_int_equal(four_cap.calls, 1);

    const char *failargs[1] = {"x"};
    st = _call_method(client, "Fail", failargs, 1, out, sizeof(out));
    assert_int_not_equal(st, UA_STATUSCODE_GOOD);

    char longarg[128];
    memset(longarg, 'x', 100);
    longarg[100] = '\0';
    const char *longargs[2] = {longarg, "b"};
    st = _call_method(client, "Join", longargs, 2, out, sizeof(out));
    assert_int_not_equal(st, UA_STATUSCODE_GOOD);

    const char *onearg[1] = {"only"};
    st = _call_method(client, "Join", onearg, 1, out, sizeof(out));
    assert_int_not_equal(st, UA_STATUSCODE_GOOD);

    UA_Variant bad_inputs[2];
    memset(bad_inputs, 0, sizeof(bad_inputs));
    int32_t iv1 = 1;
    int32_t iv2 = 2;
    UA_Variant_setScalar(&bad_inputs[0], &iv1, &UA_TYPES[UA_TYPES_INT32]);
    UA_Variant_setScalar(&bad_inputs[1], &iv2, &UA_TYPES[UA_TYPES_INT32]);
    UA_Variant *bad_outputs = NULL;
    size_t bad_nout = 0;
    st = UA_Client_call(client, UA_NODEID_STRING(2, "Vendor"), UA_NODEID_STRING(2, "Join"), 2,
                        bad_inputs, &bad_nout, &bad_outputs);
    assert_int_not_equal(st, UA_STATUSCODE_GOOD);
    if (bad_outputs) UA_Array_delete(bad_outputs, bad_nout, &UA_TYPES[UA_TYPES_VARIANT]);

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    atomic_store_explicit(&it.stop, 1, memory_order_release);
    pthread_join(tid, NULL);
    opcua_server_stop(server);
    free(storage);
}

static void test_opcua_iterate_startup_failure(void **state) {
    (void)state;
    int holder = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(holder >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = 0;
    assert_int_equal(bind(holder, (struct sockaddr *)&addr, sizeof(addr)), 0);
    assert_int_equal(listen(holder, 1), 0);
    socklen_t alen = sizeof(addr);
    assert_int_equal(getsockname(holder, (struct sockaddr *)&addr, &alen), 0);
    int port = ntohs(addr.sin_port);

    uint8_t *storage = malloc(opcua_server_storage_size());
    assert_non_null(storage);
    opcua_server_t *server = opcua_server_init_in(storage, opcua_server_storage_size(), NULL);
    assert_non_null(server);
    assert_int_equal(opcua_server_start(server, port), 0);
    /* Startup bind fails while the port is held; iterate logs and stays down. */
    opcua_server_iterate(server);
    opcua_server_iterate(server);
    opcua_server_stop(server);
    close(holder);
    free(storage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_opcua_validation_and_points),
        cmocka_unit_test(test_opcua_methods_and_writes),
        cmocka_unit_test(test_opcua_iterate_startup_failure),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
