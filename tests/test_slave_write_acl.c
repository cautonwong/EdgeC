/* DCU-D-20：从站写入口逐点授权，默认拒绝。
 *
 * 本文件先于实现提交（红）：引擎侧授权谓词 `authorize_write` 尚不存在，
 * 测试编译失败即本轮证据。实现后三个用例分别锁定未授权拒绝、授权放行、
 * 谓词缺失默认拒绝。
 *
 * 只走 legacy `handle_rx` 引擎路径；生产 request-native 驱动不经过该路径，
 * 其应答前授权语义由 test_driver_dlt698 / test_modbus_write_guard 覆盖。
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_orchestrator.h"
#include "driver_manager.h"
#include "edge_bus_datahub_port.h"
#include "edge_driver.h"
#include "edge_slave_plane.h"
#include "io_executor.h"
#include "net_buf.h"
#include "pipe_msg.h"

#define FAKE_PROTO "FAKE_SLAVE"
#define FAKE_TAG 7u

typedef struct {
    uv_loop_t *loop;
    int publish_count;
    uint32_t published_tag;
} fake_bus_t;

static fake_bus_t g_bus;
static int g_authorize_calls;
static int g_authorize_rc;
static uint32_t g_authorize_tag;

static int fake_authorize(void *ctx, uint32_t point_id) {
    (void)ctx;
    g_authorize_calls++;
    g_authorize_tag = point_id;
    return g_authorize_rc;
}

/* legacy 从站驱动：每帧产出一条写消息，然后停循环，避免测试依赖超时。 */
static int fake_handle_rx(edge_driver_ctx_t *ctx, net_buf_t *in, net_buf_t *resp_out,
                          pipe_msg_t *async_msgs, int *async_count, size_t *consumed) {
    (void)resp_out;
    pipe_msg_init_scalar(&async_msgs[0], FAKE_TAG, 42.0, 0);
    *async_count = 1;
    *consumed = in->b.len;
    fake_bus_t *bus = (fake_bus_t *)ctx->user_data;
    if (bus && bus->loop) uv_stop(bus->loop);
    return 0;
}

static const edge_driver_t k_fake_driver = {
    .name = FAKE_PROTO,
    .handle_rx = fake_handle_rx,
};

static uv_loop_t *fake_get_loop(void *ctx) { return ((fake_bus_t *)ctx)->loop; }

static int fake_publish(void *ctx, const PipeMsg *msg) {
    fake_bus_t *bus = (fake_bus_t *)ctx;
    bus->publish_count++;
    bus->published_tag = msg->tag_id;
    return 0;
}

typedef struct {
    uv_loop_t loop;
    arbiter_t *arb;
    driver_manager_t *mgr;
    driver_manager_storage_t mgr_storage;
    bus_orchestrator_t *orch;
    net_buf_pool_t pool;
    uv_timer_t watchdog;
    int peer_fd;
    bool timed_out;
} acl_fixture_t;

static void on_watchdog(uv_timer_t *handle) {
    acl_fixture_t *fx = (acl_fixture_t *)handle->data;
    fx->timed_out = true;
    uv_stop(&fx->loop);
}

static int setup(void **state) {
    acl_fixture_t *fx = calloc(1, sizeof(*fx));
    assert_non_null(fx);
    fx->peer_fd = -1;
    assert_int_equal(uv_loop_init(&fx->loop), 0);

    memset(&g_bus, 0, sizeof(g_bus));
    g_bus.loop = &fx->loop;
    g_authorize_calls = 0;
    g_authorize_tag = 0;
    g_authorize_rc = 0;

    assert_int_equal(arbiter_init(&fx->arb, &fx->loop), 0);
    assert_int_equal(net_buf_pool_init(&fx->pool, 16, 512, 0, NULL, NULL), 0);

    fx->mgr = driver_manager_create_in(&fx->mgr_storage);
    assert_non_null(fx->mgr);
    assert_int_equal(driver_manager_register(fx->mgr, &k_fake_driver), 0);

    int fds[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    fx->peer_fd = fds[1];
    io_handle_t *slave_io = io_executor_create_from_fd(&fx->loop, fds[0], &fx->pool);
    assert_non_null(slave_io);

    const edge_bus_datahub_port_t port = {
        .ctx = &g_bus,
        .get_loop = fake_get_loop,
        .publish = fake_publish,
    };
    fx->orch = bus_orchestrator_create(&port, fx->arb, driver_manager_session_port_ptr(fx->mgr),
                                       2, 32, 512);
    assert_non_null(fx->orch);
    assert_int_equal(bus_orchestrator_attach_io(fx->orch, 0, slave_io), 0);
    assert_int_equal(bus_orchestrator_setup_slave(fx->orch, 0, FAKE_PROTO, 1), 0);

    assert_int_equal(uv_timer_init(&fx->loop, &fx->watchdog), 0);
    fx->watchdog.data = fx;

    *state = fx;
    return 0;
}

static void on_walk_close(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static int teardown(void **state) {
    acl_fixture_t *fx = *state;

    if (fx->peer_fd >= 0) close(fx->peer_fd);
    if (fx->orch) bus_orchestrator_destroy(fx->orch);
    if (fx->arb) arbiter_destroy(fx->arb);
    uv_walk(&fx->loop, on_walk_close, NULL);
    for (int i = 0; i < 200 && uv_loop_alive(&fx->loop); i++) {
        uv_run(&fx->loop, UV_RUN_NOWAIT);
    }
    if (fx->mgr) driver_manager_destroy(fx->mgr);
    net_buf_pool_destroy(&fx->pool);
    int rc = uv_loop_close(&fx->loop);
    if (rc != 0) fprintf(stderr, "uv_loop_close failed: %s\n", uv_strerror(rc));
    free(fx);
    return 0;
}

static void trigger_write(acl_fixture_t *fx, const edge_slave_source_ops_t *src) {
    assert_int_equal(bus_orchestrator_set_slave_source(fx->orch, 0, src, fx), 0);
    uv_timer_start(&fx->watchdog, on_watchdog, 2000, 0);
    assert_int_equal(write(fx->peer_fd, "w", 1), 1);
    uv_run(&fx->loop, UV_RUN_DEFAULT);
    uv_timer_stop(&fx->watchdog);
    assert_false(fx->timed_out);
}

static void test_slave_write_unauthorized_dropped(void **state) {
    acl_fixture_t *fx = *state;
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));
    src.authorize_write = fake_authorize;

    g_authorize_rc = -1;
    trigger_write(fx, &src);

    assert_int_equal(g_authorize_calls, 1);
    assert_int_equal(g_authorize_tag, FAKE_TAG);
    assert_int_equal(g_bus.publish_count, 0);
}

static void test_slave_write_authorized_published(void **state) {
    acl_fixture_t *fx = *state;
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));
    src.authorize_write = fake_authorize;

    g_authorize_rc = 0;
    trigger_write(fx, &src);

    assert_int_equal(g_authorize_calls, 1);
    assert_int_equal(g_authorize_tag, FAKE_TAG);
    assert_int_equal(g_bus.publish_count, 1);
    assert_int_equal(g_bus.published_tag, FAKE_TAG);
}

static void test_slave_write_default_deny_without_predicate(void **state) {
    acl_fixture_t *fx = *state;
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));

    trigger_write(fx, &src);

    assert_int_equal(g_authorize_calls, 0);
    assert_int_equal(g_bus.publish_count, 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_slave_write_unauthorized_dropped, setup, teardown),
        cmocka_unit_test_setup_teardown(test_slave_write_authorized_published, setup, teardown),
        cmocka_unit_test_setup_teardown(test_slave_write_default_deny_without_predicate, setup,
                                        teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
