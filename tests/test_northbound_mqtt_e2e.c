/**
 * @file test_northbound_mqtt_e2e.c
 * @brief MQTT 北向端到端（G3）：真 broker + 真 Paho + MqttJson 驱动
 *
 * 链路：假数据源 → northbound_mgr（MqttJson 编码）→ mqtt_producer → mosquitto
 *      → 第二个订阅客户端。
 *
 * 钉住的判据是主站观察到的**主题与载荷**：
 *   - 主题走协议缺省模板 `edge/{node}/{kind}` → `edge/N1/NDATA`
 *   - 载荷是 `{"p":"<point>","v":<value>}`
 *
 * 订阅/重连/重订阅已由 test_mqtt_subscribe 用真 broker 覆盖，这里不重复。
 * broker 不存在时整组 SKIP（与 test_mqtt_subscribe 一致），不把缺环境判红。
 */

#include <arpa/inet.h>
#include <cmocka.h>
#include <netinet/in.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "edge_north_plane.h"
#include "mqtt_producer.h"
#include "north_driver_test_port.h"
#include "northbound_mgr.h"
#include "thread_port_uv.h"

#define WAIT_MS 5000
#define FAKE_QUEUE 8

typedef struct {
    pipe_msg_t msgs[FAKE_QUEUE];
    _Atomic int head;
    _Atomic int tail;
} fake_source_t;

static int fs_read_next(void *ctx, uint64_t *seq, pipe_msg_t *out) {
    fake_source_t *fs = (fake_source_t *)ctx;
    int head = atomic_load_explicit(&fs->head, memory_order_relaxed);
    int tail = atomic_load_explicit(&fs->tail, memory_order_acquire);
    if (head == tail) return 1;
    *out = fs->msgs[head];
    atomic_store_explicit(&fs->head, (head + 1) % FAKE_QUEUE, memory_order_release);
    if (seq) (*seq)++;
    return 0;
}

static void fs_push(fake_source_t *fs, uint32_t tag, double val) {
    pipe_msg_t m;
    memset(&m, 0, sizeof(m));
    m.tag_id = tag;
    m.ts = 1;
    m.payload.val.f = val;
    m.type = PIPEMSG_TYPE_SCALAR;
    int tail = atomic_load_explicit(&fs->tail, memory_order_relaxed);
    fs->msgs[tail] = m;
    atomic_store_explicit(&fs->tail, (tail + 1) % FAKE_QUEUE, memory_order_release);
}

static const char *tag_name(void *ctx, uint32_t tag_id) {
    (void)ctx;
    return tag_id == 1001 ? "VOLTAGE_A" : NULL;
}

/* ---- 真 broker ---- */

static int _free_port(void) {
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

static pid_t _start_broker(int port) {
    pid_t pid = fork();
    if (pid == 0) {
        char p[16];
        snprintf(p, sizeof(p), "%d", port);
        if (freopen("/dev/null", "w", stderr) == NULL) _exit(127);
        execlp("mosquitto", "mosquitto", "-p", p, (char *)NULL);
        execl("/usr/sbin/mosquitto", "mosquitto", "-p", p, (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void _stop_broker(pid_t pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
}

static int _port_open(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int ok = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
    close(fd);
    return ok;
}

static int _wait_connected(nb_transport_ops_t *t, int ms) {
    for (int i = 0; i < ms / 20; i++) {
        if (t->is_connected(t->ctx)) return 0;
        usleep(20000);
    }
    return -1;
}

/* ---- 订阅端记录 ---- */

static _Atomic int g_hits;
static char g_topic[128];
static char g_payload[128];

static void _on_msg(void *user, const char *topic, const uint8_t *p, size_t len) {
    (void)user;
    snprintf(g_topic, sizeof(g_topic), "%s", topic ? topic : "");
    size_t n = len < sizeof(g_payload) - 1 ? len : sizeof(g_payload) - 1;
    memcpy(g_payload, p, n);
    g_payload[n] = '\0';
    atomic_fetch_add_explicit(&g_hits, 1, memory_order_release);
}

static void test_publish_topic_and_payload(void **state) {
    (void)state;
    int port = _free_port();
    pid_t broker = _start_broker(port);
    assert_true(broker > 0);
    int up = 0;
    for (int i = 0; i < WAIT_MS / 20 && !up; i++) {
        usleep(20000);
        up = _port_open(port);
    }
    if (!up) {
        _stop_broker(broker);
        print_message("[FAIL] mosquitto 在，但 broker 起不来（端口被占？）\n");
        assert_true(up);
    }

    char url[64];
    snprintf(url, sizeof(url), "tcp://127.0.0.1:%d", port);

    nb_transport_ops_t sub = mqtt_producer_create(url, "edge-e2e-sub");
    assert_non_null(sub.ctx);
    assert_int_equal(_wait_connected(&sub, WAIT_MS), 0);
    atomic_store(&g_hits, 0);
    assert_int_equal(sub.subscribe(sub.ctx, "edge/N1/NDATA", _on_msg, NULL), 0);
    usleep(200000); /* SUBACK */

    nb_transport_ops_t pub = mqtt_producer_create(url, "edge-e2e-pub");
    assert_non_null(pub.ctx);

    fake_source_t fs;
    memset(&fs, 0, sizeof(fs));
    atomic_init(&fs.head, 0);
    atomic_init(&fs.tail, 0);
    nb_source_ops_t src = {.ctx = &fs, .read_next = fs_read_next};
    edge_north_source_ops_t ns = {0};
    ns.name = tag_name;

    northbound_mgr_t mgr;
    assert_int_equal(northbound_mgr_init_ex(&mgr, src, "e2e", NULL, pub), 0);
    northbound_mgr_set_driver_port(&mgr, test_north_driver_port());
    northbound_mgr_set_north_source(&mgr, &ns, NULL);
    assert_int_equal(northbound_mgr_set_protocol(&mgr, "MqttJson"), 0);
    northbound_mgr_set_address(&mgr, "edge/{node}/{kind}", "G", "N1");
    assert_int_equal(northbound_mgr_start(&mgr), 0);

    /* 等发布端真连上，再塞数据；否则 publish 返回 -1 被丢弃（本用例无 SnF）。 */
    assert_int_equal(_wait_connected(&pub, WAIT_MS), 0);
    usleep(100000);
    fs_push(&fs, 1001, 231.7);

    for (int i = 0; i < WAIT_MS / 10 &&
                    atomic_load_explicit(&g_hits, memory_order_acquire) == 0;
         i++) {
        usleep(10000);
    }
    assert_true(atomic_load_explicit(&g_hits, memory_order_acquire) > 0);
    assert_string_equal(g_topic, "edge/N1/NDATA");
    assert_string_equal(g_payload, "{\"p\":\"VOLTAGE_A\",\"v\":231.7}");

    northbound_mgr_stop(&mgr);
    northbound_mgr_destroy(&mgr);
    mqtt_producer_destroy(&pub);
    mqtt_producer_destroy(&sub);
    _stop_broker(broker);
}

int main(void) {
    /* CI 镜像可能没有 mosquitto；与 test_mqtt_subscribe 同一策略：整组 SKIP。 */
    if (system("command -v mosquitto >/dev/null 2>&1") != 0 &&
        access("/usr/sbin/mosquitto", X_OK) != 0) {
        print_message("[SKIP] 没有 mosquitto，跳过 MQTT E2E\n");
        return 0;
    }
    signal(SIGPIPE, SIG_IGN);
    edge_thread_port_install_uv();
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_publish_topic_and_payload),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
