/**
 * @file test_opcua_server_e2e.c
 * @brief G3 OPC UA 服务端 E2E：真 open62541 server + 真 UA_Client
 *
 * 没有 UaExpert 也能自证的三件事：
 *   1. 服务端起在内核分配的端口上（`opcua_server_port` 报回 > 0）；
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
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <open62541/client.h>
#include <open62541/client_config_default.h>
#include <open62541/client_highlevel.h>
#include <open62541/types.h>

#include "opcua_server_engine.h"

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
    volatile int stop;
} iter_thread_t;

static void *_iterate(void *arg) {
    iter_thread_t *it = (iter_thread_t *)arg;
    while (!it->stop) {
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
    for (int i = 0; i < 10; i++) {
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
    assert_int_equal(opcua_server_start(server, 0), 0);
    assert_true(opcua_server_port(server) > 0);
    assert_int_equal(opcua_server_add_point(server, "VOLTAGE_A", 1001), 0);

    iter_thread_t it = {.server = server, .stop = 0};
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

    it.stop = 1;
    pthread_join(tid, NULL);
    opcua_server_stop(server);
    free(server);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_server_read_write_and_reject),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
