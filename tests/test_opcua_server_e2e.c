/**
 * @file test_opcua_server_e2e.c
 * @brief G3 OPC UA 服务端 E2E：真 open62541 server + 真 UA_Client
 *
 * 没有 UaExpert 也能自证的三件事：
 *   1. 服务端起在测试探测到的空闲端口上（`opcua_server_port` 报回 > 0）；
 *   2. 客户端按 ns=2;s=<name> 读到服务端当前值，`update_point` 后读到新值；
 *   3. 客户端写入先过消费者端口：接受后节点值更新，拒绝时返回 BadNotWritable
 *      且节点值不变。
 *
 * 不在本用例范围（见 docs/evidence/IEMS-G3/gate.md）：
 *   - 历史后端：vendored open62541 构建 UA_ENABLE_HISTORIZING=OFF；
 *   - 安全端点：UA_ENABLE_ENCRYPTION=OFF，且无现场 PKI；
 *   - 与 v3 节点树对拍：v3 侧没有可用的 OPC UA 服务端快照。
 *
 * 服务端与客户端在同一进程：server 的事件循环跑在单独线程，客户端在测试线程
 * 同步调用。open62541 服务端对象只由该线程触碰。
 */

#include <cmocka.h>
#include <netinet/in.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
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
#include <open62541/plugin/create_certificate.h>
#include <open62541/plugin/log_stdout.h>
#include <open62541/types.h>

#include "opcua_history_sqlite.h"
#include "opcua_server_engine.h"

/* The engine no longer opens sockets; the test picks a concrete loopback port. */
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

static _Atomic int g_writes;
static _Atomic double g_last_write;

static int _on_write(void *ctx, uint32_t point_id, double value) {
    (void)ctx;
    if (point_id != 1001) return -1;
    /* 负值是测试用的"聚合根拒绝"样本。 */
    if (value < 0.0) return -1;
    atomic_store(&g_last_write, value);
    atomic_fetch_add(&g_writes, 1);
    return 0;
}

typedef struct {
    opcua_server_t *server;
    _Atomic int stop;
} iter_thread_t;

static void *_iterate(void *arg) {
    iter_thread_t *it = (iter_thread_t *)arg;
    while (!atomic_load_explicit(&it->stop, memory_order_acquire)) {
        opcua_server_iterate(it->server);
        usleep(1000);
    }
    return NULL;
}

static UA_Client *_connect(const char *url) {
    UA_Client *client = UA_Client_new();
    assert_non_null(client);
    UA_ClientConfig *cc = UA_Client_getConfig(client);
    UA_ClientConfig_setDefault(cc);
    cc->timeout = 2000; /* 连不上时别让 ctest 等满 180s */
    UA_StatusCode st = UA_STATUSCODE_BADINTERNALERROR;
    /* A container/field DNS that does not answer PTR queries makes open62541's
     * listen-socket getnameinfo stall ~10s; retry well past that. */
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

static double _read_double(UA_Client *client, UA_NodeId node) {
    UA_Variant v;
    UA_Variant_init(&v);
    assert_int_equal(UA_Client_readValueAttribute(client, node, &v), UA_STATUSCODE_GOOD);
    assert_true(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_DOUBLE]));
    double out = *(UA_Double *)v.data;
    UA_Variant_clear(&v);
    return out;
}

static UA_StatusCode _write_double(UA_Client *client, UA_NodeId node, double value) {
    UA_Variant v;
    UA_Variant_init(&v);
    /* setScalar 不复制，clear 会 free 栈上的 value；用 Copy 版本。 */
    UA_Variant_setScalarCopy(&v, &value, &UA_TYPES[UA_TYPES_DOUBLE]);
    UA_StatusCode st = UA_Client_writeValueAttribute(client, node, &v);
    UA_Variant_clear(&v);
    return st;
}

static void test_server_read_write_and_reject(void **state) {
    (void)state;
    opcua_server_io_port_t io = {.ctx = NULL, .on_write = _on_write};
    opcua_server_t *server = opcua_server_init_in(malloc(opcua_server_storage_size()),
                                                  opcua_server_storage_size(), &io);
    assert_non_null(server);
    assert_int_equal(opcua_server_start(server, _pick_free_port()), 0);
    assert_true(opcua_server_port(server) > 0);
    assert_int_equal(opcua_server_add_point(server, "VOLTAGE_A", 1001), 0);

    iter_thread_t it = {.server = server};
    atomic_init(&it.stop, 0);
    pthread_t tid;
    assert_int_equal(pthread_create(&tid, NULL, _iterate, &it), 0);

    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", opcua_server_port(server));
    UA_Client *client = _connect(url);
    assert_non_null(client);

    UA_NodeId node = UA_NODEID_STRING(2, "VOLTAGE_A");
    assert_true(_read_double(client, node) == 0.0);

    assert_int_equal(opcua_server_update_point(server, 1001, 231.7), 0);
    double updated = _read_double(client, node);
    assert_true(updated > 231.69 && updated < 231.71);

    g_writes = 0;
    assert_int_equal(_write_double(client, node, 12.5), UA_STATUSCODE_GOOD);
    for (int i = 0; i < 100 && g_writes == 0; i++) usleep(10000);
    assert_int_equal(g_writes, 1);
    double last_write = g_last_write;
    assert_true(last_write > 12.49 && last_write < 12.51);
    double written = _read_double(client, node);
    assert_true(written > 12.49 && written < 12.51);

    /* 消费者端口拒绝：客户端看到 BadNotWritable，节点值保持 12.5。 */
    assert_int_not_equal(_write_double(client, node, -1.0), UA_STATUSCODE_GOOD);
    double unchanged = _read_double(client, node);
    assert_true(unchanged > 12.49 && unchanged < 12.51);

    UA_Client_disconnect(client);
    UA_Client_delete(client);

    atomic_store_explicit(&it.stop, 1, memory_order_release);
    pthread_join(tid, NULL);
    opcua_server_stop(server);
    free(server);
}

#ifdef UA_ENABLE_HISTORIZING
typedef struct {
    int values;
    double last;
    bool have_first;
    double first;
} history_capture_t;

static UA_Boolean _on_history_value(UA_Client *client, const UA_NodeId *node_id,
                                    UA_Boolean more_data_available,
                                    const UA_ExtensionObject *data, void *ctx) {
    (void)client;
    (void)node_id;
    (void)more_data_available;
    history_capture_t *capture = (history_capture_t *)ctx;
    if (!data || data->encoding != UA_EXTENSIONOBJECT_DECODED ||
        data->content.decoded.type != &UA_TYPES[UA_TYPES_HISTORYDATA]) {
        return false;
    }
    UA_HistoryData *history = (UA_HistoryData *)data->content.decoded.data;
    for (size_t i = 0; i < history->dataValuesSize; i++) {
        UA_DataValue *value = &history->dataValues[i];
        if (value->hasValue &&
            UA_Variant_hasScalarType(&value->value, &UA_TYPES[UA_TYPES_DOUBLE])) {
            double scalar = *(UA_Double *)value->value.data;
            if (capture->values == 0) {
                capture->have_first = true;
                capture->first = scalar;
            }
            capture->values++;
            capture->last = scalar;
        }
    }
    return false; /* no continuation point */
}

/* G3 history: memory backend, client writes are archived, UA_Client reads them. */
static void test_server_history_read(void **state) {
    (void)state;
    opcua_server_io_port_t io = {.ctx = NULL, .on_write = _on_write};
    opcua_server_t *server = opcua_server_init_in(malloc(opcua_server_storage_size()),
                                                  opcua_server_storage_size(), &io);
    assert_non_null(server);
    opcua_server_options_t opts = {.port = _pick_free_port(), .history = true};
    assert_int_equal(opcua_server_start_ex(server, &opts), 0);
    assert_int_equal(opcua_server_add_point(server, "VOLTAGE_A", 1001), 0);

    iter_thread_t it = {.server = server};
    atomic_init(&it.stop, 0);
    pthread_t tid;
    assert_int_equal(pthread_create(&tid, NULL, _iterate, &it), 0);

    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", opcua_server_port(server));
    UA_Client *client = _connect(url);
    assert_non_null(client);
    UA_NodeId node = UA_NODEID_STRING(2, "VOLTAGE_A");
    assert_int_equal(_write_double(client, node, 11.1), UA_STATUSCODE_GOOD);
    assert_int_equal(_write_double(client, node, 22.2), UA_STATUSCODE_GOOD);

    history_capture_t capture = {0};
    UA_DateTime end = UA_DateTime_now() + 86400LL * UA_DATETIME_SEC;
    UA_StatusCode st =
        UA_Client_HistoryRead_raw(client, &node, _on_history_value, 0, end, UA_STRING_NULL,
                                  false, 0, UA_TIMESTAMPSTORETURN_BOTH, &capture);
    assert_int_equal(st, UA_STATUSCODE_GOOD);
    assert_true(capture.values >= 2);
    assert_true(capture.last > 22.19 && capture.last < 22.21);

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    atomic_store_explicit(&it.stop, 1, memory_order_release);
    pthread_join(tid, NULL);
    opcua_server_stop(server);
    free(server);
}

typedef struct {
    opcua_server_t *server;
    iter_thread_t it;
    pthread_t tid;
    UA_Client *client;
} history_rig_t;

static void _history_rig_start(history_rig_t *rig, opcua_history_sqlite_t *store) {
    opcua_server_io_port_t io = {.ctx = NULL, .on_write = _on_write};
    rig->server = opcua_server_init_in(malloc(opcua_server_storage_size()),
                                       opcua_server_storage_size(), &io);
    assert_non_null(rig->server);
    opcua_server_options_t opts = {.port = _pick_free_port(),
                                   .history = true,
                                   .history_backend =
                                       opcua_history_sqlite_backend(store)};
    assert_int_equal(opcua_server_start_ex(rig->server, &opts), 0);
    assert_int_equal(opcua_server_add_point(rig->server, "VOLTAGE_A", 1001), 0);
    rig->it.server = rig->server;
    atomic_init(&rig->it.stop, 0);
    assert_int_equal(pthread_create(&rig->tid, NULL, _iterate, &rig->it), 0);
    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", opcua_server_port(rig->server));
    rig->client = _connect(url);
    assert_non_null(rig->client);
}

static void _history_rig_stop(history_rig_t *rig) {
    UA_Client_disconnect(rig->client);
    UA_Client_delete(rig->client);
    atomic_store_explicit(&rig->it.stop, 1, memory_order_release);
    pthread_join(rig->tid, NULL);
    opcua_server_stop(rig->server);
    free(rig->server);
}

static history_capture_t _read_history(UA_Client *client) {
    history_capture_t capture = {0};
    UA_NodeId node = UA_NODEID_STRING(2, "VOLTAGE_A");
    UA_DateTime end = UA_DateTime_now() + 86400LL * UA_DATETIME_SEC;
    UA_StatusCode st =
        UA_Client_HistoryRead_raw(client, &node, _on_history_value, 0, end, UA_STRING_NULL,
                                  false, 0, UA_TIMESTAMPSTORETURN_BOTH, &capture);
    assert_int_equal(st, UA_STATUSCODE_GOOD);
    return capture;
}

/* SQLite backend: values survive close/reopen of the engine and the store;
 * a tighter per-point cap prunes on the next write. */
static void test_history_sqlite_persists_and_retains(void **state) {
    (void)state;
    char db_path[160];
    snprintf(db_path, sizeof(db_path), "/tmp/edgec_opcua_history_%d.db", (int)getpid());
    (void)unlink(db_path);

    opcua_history_sqlite_config_t cfg = {.db_path = db_path, .max_rows_per_node = 100};
    opcua_history_sqlite_t *store = NULL;
    char reason[160];
    assert_int_equal(opcua_history_sqlite_open(&cfg, &store, reason, sizeof(reason)), 0);
    assert_non_null(store);
    assert_non_null(opcua_history_sqlite_backend(store));

    history_rig_t rig;
    _history_rig_start(&rig, store);
    UA_NodeId node = UA_NODEID_STRING(2, "VOLTAGE_A");
    assert_int_equal(_write_double(rig.client, node, 11.1), UA_STATUSCODE_GOOD);
    assert_int_equal(_write_double(rig.client, node, 22.2), UA_STATUSCODE_GOOD);
    history_capture_t first_run = _read_history(rig.client);
    assert_int_equal(first_run.values, 2);
    assert_true(first_run.have_first && first_run.first > 11.09 && first_run.first < 11.11);
    assert_true(first_run.last > 22.19 && first_run.last < 22.21);
    _history_rig_stop(&rig);
    opcua_history_sqlite_close(store);

    /* Reopen with retention 1: pre-restart rows are still there, then the next
     * write prunes everything but the newest value. */
    cfg.max_rows_per_node = 1;
    assert_int_equal(opcua_history_sqlite_open(&cfg, &store, reason, sizeof(reason)), 0);
    _history_rig_start(&rig, store);
    history_capture_t after_restart = _read_history(rig.client);
    assert_int_equal(after_restart.values, 2);
    assert_true(after_restart.have_first && after_restart.first > 11.09 &&
                after_restart.first < 11.11);
    assert_true(after_restart.last > 22.19 && after_restart.last < 22.21);

    assert_int_equal(_write_double(rig.client, node, 33.3), UA_STATUSCODE_GOOD);
    history_capture_t pruned = _read_history(rig.client);
    assert_int_equal(pruned.values, 1);
    assert_true(pruned.last > 33.29 && pruned.last < 33.31);
    _history_rig_stop(&rig);
    opcua_history_sqlite_close(store);
    (void)unlink(db_path);
}

/* Corrupt or unopenable history databases fail open; the engine refuses a
 * backend when history is off. */
static void test_history_sqlite_fail_closed(void **state) {
    (void)state;
    char path[192];
    snprintf(path, sizeof(path), "/tmp/edgec_opcua_corrupt_%d.db", (int)getpid());
    FILE *f = fopen(path, "wb");
    assert_non_null(f);
    for (int i = 0; i < 256; i++) assert_int_equal(fputc('X', f), 'X');
    assert_int_equal(fclose(f), 0);

    opcua_history_sqlite_config_t cfg = {.db_path = path, .max_rows_per_node = 0};
    opcua_history_sqlite_t *store = NULL;
    char reason[160];
    assert_int_not_equal(opcua_history_sqlite_open(&cfg, &store, reason, sizeof(reason)), 0);
    assert_null(store);
    assert_true(reason[0] != '\0');
    (void)unlink(path);

    char missing[192];
    snprintf(missing, sizeof(missing), "/nonexistent_edgec_%d/history.db", (int)getpid());
    cfg.db_path = missing;
    assert_int_not_equal(opcua_history_sqlite_open(&cfg, &store, reason, sizeof(reason)), 0);
    assert_null(store);

    snprintf(path, sizeof(path), "/tmp/edgec_opcua_valid_%d.db", (int)getpid());
    (void)unlink(path);
    cfg.db_path = path;
    assert_int_equal(opcua_history_sqlite_open(&cfg, &store, reason, sizeof(reason)), 0);
    opcua_server_t *server = opcua_server_init_in(malloc(opcua_server_storage_size()),
                                                  opcua_server_storage_size(), NULL);
    assert_non_null(server);
    opcua_server_options_t opts = {.port = _pick_free_port(),
                                   .history = false,
                                   .history_backend = opcua_history_sqlite_backend(store)};
    assert_int_not_equal(opcua_server_start_ex(server, &opts), 0);
    opcua_server_stop(server);
    free(server);
    opcua_history_sqlite_close(store);
    (void)unlink(path);
}
#endif /* UA_ENABLE_HISTORIZING */

#ifdef UA_ENABLE_ENCRYPTION
/* Self-signed certs only: site PKI (real trust lists/anchors) is out of repo. */
static void _make_self_signed(UA_ByteString *cert, UA_ByteString *key) {
    UA_String subject[] = {UA_STRING("C=DE"), UA_STRING("O=EdgeC"), UA_STRING("CN=localhost")};
    /* open62541's default client/server ApplicationUri comes from
     * ua_config_default.c; both sides use the same default, so the URI is
     * identical. Real deployments replace this with the site PKI. */
    UA_String san[] = {UA_STRING("DNS:localhost"),
                       UA_STRING("URI:urn:open62541.unconfigured.application")};
    UA_UInt16 key_bits = 2048; /* test speed; the default is 4096 */
    UA_KeyValuePair param = {.key = UA_QUALIFIEDNAME(0, "key-size-bits")};
    UA_Variant_setScalar(&param.value, &key_bits, &UA_TYPES[UA_TYPES_UINT16]);
    UA_KeyValueMap params = {.mapSize = 1, .map = &param};
    UA_StatusCode st = UA_CreateCertificate(UA_Log_Stdout, subject, 3, san, 2,
                                            UA_CERTIFICATEFORMAT_DER, &params, key, cert);
    assert_int_equal(st, UA_STATUSCODE_GOOD);
}

static UA_Client *_connect_secure(const char *url, UA_ByteString client_cert,
                                  UA_ByteString client_key, UA_ByteString server_cert) {
    UA_Client *client = UA_Client_new();
    assert_non_null(client);
    UA_ClientConfig *cc = UA_Client_getConfig(client);
    UA_ByteString trust[1] = {server_cert};
    assert_int_equal(UA_ClientConfig_setDefaultEncryption(cc, client_cert, client_key, trust, 1,
                                                          NULL, 0),
                     UA_STATUSCODE_GOOD);
    cc->timeout = 2000;
    UA_StatusCode st = UA_STATUSCODE_BADINTERNALERROR;
    /* Same slow-PTR allowance as _connect. */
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

/* G3 security: Basic256Sha256 SignAndEncrypt endpoint starts and serves reads. */
static void test_server_secure_endpoint(void **state) {
    (void)state;
    UA_ByteString server_cert, server_key, client_cert, client_key;
    _make_self_signed(&server_cert, &server_key);
    _make_self_signed(&client_cert, &client_key);

    opcua_server_io_port_t io = {.ctx = NULL, .on_write = _on_write};
    opcua_server_t *server = opcua_server_init_in(malloc(opcua_server_storage_size()),
                                                  opcua_server_storage_size(), &io);
    assert_non_null(server);
    opcua_server_options_t opts = {.port = _pick_free_port(),
                                   .certificate = server_cert.data,
                                   .certificate_size = server_cert.length,
                                   .private_key = server_key.data,
                                   .private_key_size = server_key.length};
    assert_int_equal(opcua_server_start_ex(server, &opts), 0);
    assert_int_equal(opcua_server_add_point(server, "VOLTAGE_A", 1001), 0);

    iter_thread_t it = {.server = server};
    atomic_init(&it.stop, 0);
    pthread_t tid;
    assert_int_equal(pthread_create(&tid, NULL, _iterate, &it), 0);

    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", opcua_server_port(server));

    /* The advertisement must expose the encrypted endpoint. */
    UA_Client *probe = _connect(url);
    assert_non_null(probe);
    size_t endpoint_count = 0;
    UA_EndpointDescription *endpoints = NULL;
    assert_int_equal(UA_Client_getEndpoints(probe, url, &endpoint_count, &endpoints),
                     UA_STATUSCODE_GOOD);
    UA_String policy = UA_STRING("http://opcfoundation.org/UA/SecurityPolicy#Basic256Sha256");
    bool secure_found = false;
    for (size_t i = 0; i < endpoint_count; i++) {
        if (UA_String_equal(&endpoints[i].securityPolicyUri, &policy) &&
            endpoints[i].securityMode == UA_MESSAGESECURITYMODE_SIGNANDENCRYPT) {
            secure_found = true;
        }
    }
    UA_Array_delete(endpoints, endpoint_count, &UA_TYPES[UA_TYPES_ENDPOINTDESCRIPTION]);
    UA_Client_disconnect(probe);
    UA_Client_delete(probe);
    assert_true(secure_found);

    UA_Client *client = _connect_secure(url, client_cert, client_key, server_cert);
    assert_non_null(client);
    assert_true(_read_double(client, UA_NODEID_STRING(2, "VOLTAGE_A")) == 0.0);
    assert_int_equal(opcua_server_update_point(server, 1001, 230.5), 0);
    double updated = _read_double(client, UA_NODEID_STRING(2, "VOLTAGE_A"));
    assert_true(updated > 230.49 && updated < 230.51);

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    atomic_store_explicit(&it.stop, 1, memory_order_release);
    pthread_join(tid, NULL);
    opcua_server_stop(server);
    free(server);
    UA_ByteString_clear(&server_cert);
    UA_ByteString_clear(&server_key);
    UA_ByteString_clear(&client_cert);
    UA_ByteString_clear(&client_key);
}
#endif /* UA_ENABLE_ENCRYPTION */

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_server_read_write_and_reject),
#ifdef UA_ENABLE_HISTORIZING
        cmocka_unit_test(test_server_history_read),
        cmocka_unit_test(test_history_sqlite_persists_and_retains),
        cmocka_unit_test(test_history_sqlite_fail_closed),
#endif
#ifdef UA_ENABLE_ENCRYPTION
        cmocka_unit_test(test_server_secure_endpoint),
#endif
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
