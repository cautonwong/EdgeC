/*
 * IEMS-ARCH-D60a：北向 accept 路径不得阻塞事件循环。
 *
 * 测试接缝：直接包含实现 TU，用桩替换 io/bus/日志依赖，驱动真实的
 * _on_north_connect。生产头文件与 UDS 协议不变。
 *
 * 探针：旧客户端仍活时接入第二路，测 accept 回调所在那轮事件循环的耗时。
 * 旧实现 _north_peer_closed 里的 poll(20ms) 会让该轮 >= 20ms。
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <uv.h>

#include "../targets/iems/app/iems_north_listener.c"

/* 假 io 句柄：只托管 dup 的 fd，避免测试泄漏 fd。 */
struct io_handle_s {
    int fd;
};

#define ACCEPT_BUDGET_MS 1.0
#define PUMP_DEADLINE_MS 2000.0
#define PATH_MAX_LEN 108

static int g_attach_calls;
static int g_failures;
static io_handle_t *g_stub_attached;

void io_handle_destroy(io_handle_t *h);

/* --- 被 iems_north_listener.c 引用的外部依赖桩 --- */

struct net_buf_pool *datahub_get_io_pool(const datahub_t *hub) {
    (void)hub;
    return NULL;
}

io_handle_t *io_executor_create_from_fd(uv_loop_t *loop, int fd, net_buf_pool_t *pool) {
    (void)loop;
    (void)pool;
    io_handle_t *h = calloc(1, sizeof(*h));
    if (h) h->fd = fd;
    return h;
}

int bus_orchestrator_attach_io(bus_orchestrator_t *ctx, int bus_id, io_handle_t *io) {
    (void)ctx;
    (void)bus_id;
    if (g_stub_attached && g_stub_attached != io) io_handle_destroy(g_stub_attached);
    g_stub_attached = io;
    g_attach_calls++;
    return 0;
}

int io_handle_enable_read(io_handle_t *h, bool enable) {
    (void)h;
    (void)enable;
    return 0;
}

void io_handle_destroy(io_handle_t *h) {
    if (!h) return;
    close(h->fd);
    free(h);
}

void io_handle_set_link_cb(io_handle_t *h, void (*cb)(io_handle_t *, io_event_t, void *),
                           void *user_data) {
    (void)h;
    (void)cb;
    (void)user_data;
}

const edge_connectivity_t *iems_get_connectivity(uint32_t *count) {
    if (count) *count = 0;
    return NULL;
}

void edge_log_out(edge_log_t *logger, edge_log_cat_t cat, int level, const char *fmt, ...) {
    (void)logger;
    (void)cat;
    (void)level;
    (void)fmt;
}

/* --- 夹具与探针 --- */

static double now_ms(void) {
    return (double)uv_hrtime() / 1e6;
}

static void check(bool cond, const char *msg) {
    if (cond) {
        printf("PASS: %s\n", msg);
    } else {
        printf("FAIL: %s\n", msg);
        g_failures++;
    }
}

static int connect_client(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    size_t len = strlen(path);
    if (len >= sizeof(sa.sun_path)) {
        close(fd);
        return -1;
    }
    memcpy(sa.sun_path, path, len + 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* 服务端关闭已 accept 的 fd 后，客户端会读到 EOF（recv 返回 0）。 */
static bool client_saw_eof(int fd) {
    char c;
    ssize_t n = recv(fd, &c, 1, MSG_DONTWAIT);
    if (n == 0) return true;
    return n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR;
}

static double pump_once(uv_loop_t *loop) {
    double t0 = now_ms();
    uv_run(loop, UV_RUN_NOWAIT);
    return now_ms() - t0;
}

typedef struct {
    uv_loop_t loop;
    uv_pipe_t server;
    iems_north_accept_ctx_t ctx;
    char dir[PATH_MAX_LEN];
    char path[PATH_MAX_LEN];
} fixture_t;

static int fixture_up(fixture_t *f) {
    int rc = uv_loop_init(&f->loop);
    if (rc != 0) {
        fprintf(stderr, "uv_loop_init: %s\n", uv_strerror(rc));
        return -1;
    }
    strcpy(f->dir, "/tmp/iems-d60a-XXXXXX");
    if (!mkdtemp(f->dir)) {
        perror("mkdtemp");
        return -1;
    }
    int n = snprintf(f->path, sizeof(f->path), "%s/north.sock", f->dir);
    if (n < 0 || (size_t)n >= sizeof(f->path)) {
        fprintf(stderr, "socket path too long\n");
        return -1;
    }

    uv_pipe_init(&f->loop, &f->server, 0);
    f->server.data = &f->ctx;
    rc = uv_pipe_bind(&f->server, f->path);
    if (rc != 0) {
        fprintf(stderr, "uv_pipe_bind(%s): %s\n", f->path, uv_strerror(rc));
        return -1;
    }
    rc = uv_listen((uv_stream_t *)&f->server, 16, _on_north_connect);
    if (rc != 0) {
        fprintf(stderr, "uv_listen: %s\n", uv_strerror(rc));
        return -1;
    }

    f->ctx.orch = (bus_orchestrator_t *)f->dir; /* 桩不 deref，仅需非 NULL */
    f->ctx.hub = (datahub_t *)f->dir;
    f->ctx.bus_id = 0;
    f->ctx.active_io = NULL;
    f->ctx.active_fd = -1;
    f->ctx.active_stale = false;
    g_attach_calls = 0;
    g_stub_attached = NULL;
    return 0;
}

static void fixture_down(fixture_t *f) {
    if (f->ctx.active_io) io_handle_destroy(f->ctx.active_io);
    if (g_stub_attached && g_stub_attached != f->ctx.active_io) {
        io_handle_destroy(g_stub_attached);
    }
    g_stub_attached = NULL;
    f->ctx.active_io = NULL;
    uv_close((uv_handle_t *)&f->server, NULL);
    for (int i = 0; i < 100 && uv_loop_alive(&f->loop); i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
    }
    uv_loop_close(&f->loop);
    unlink(f->path);
    rmdir(f->dir);
}

int main(void) {
    fixture_t f;
    if (fixture_up(&f) != 0) {
        fprintf(stderr, "fixture setup failed\n");
        return 1;
    }

    /* 旧客户端接入。 */
    int old_fd = connect_client(f.path);
    check(old_fd >= 0, "old client connected");
    for (int i = 0; i < 1000 && g_attach_calls < 1; i++) pump_once(&f.loop);
    check(g_attach_calls == 1, "old client attached");

    /* 用例 A：旧客户端仍活，第二路必须被拒，且 accept 那轮不阻塞。 */
    int second_fd = connect_client(f.path);
    check(second_fd >= 0, "second client connected");
    double accept_block_ms = 0.0;
    double deadline = now_ms() + PUMP_DEADLINE_MS;
    while (!client_saw_eof(second_fd) && now_ms() < deadline) {
        double dt = pump_once(&f.loop);
        if (dt > accept_block_ms) accept_block_ms = dt;
    }
    printf("MEASURE live-old-client accept block: %.3f ms (budget %.1f ms)\n", accept_block_ms,
           ACCEPT_BUDGET_MS);
    check(accept_block_ms < ACCEPT_BUDGET_MS, "accept path blocks < 1 ms");
    check(g_attach_calls == 1, "second client rejected while old client live");
    check(client_saw_eof(second_fd), "rejected second client sees EOF");

    /* 用例 B：旧客户端 close 后立刻重连，必须能接入。 */
    close(old_fd);
    old_fd = -1;
    int reconnect_fd = connect_client(f.path);
    check(reconnect_fd >= 0, "reconnect client connected");
    deadline = now_ms() + PUMP_DEADLINE_MS;
    while (g_attach_calls < 2 && now_ms() < deadline) {
        pump_once(&f.loop);
    }
    printf("MEASURE reconnect attach calls: %d\n", g_attach_calls);
    check(g_attach_calls == 2, "reconnect after old client close is accepted");

    /* 用例 C：重连后的客户端成为新的旧客户端，第三路仍被拒。 */
    int third_fd = connect_client(f.path);
    check(third_fd >= 0, "third client connected");
    deadline = now_ms() + PUMP_DEADLINE_MS;
    while (!client_saw_eof(third_fd) && now_ms() < deadline) {
        pump_once(&f.loop);
    }
    check(g_attach_calls == 2, "third client rejected while reconnected client live");
    check(client_saw_eof(third_fd), "rejected third client sees EOF");

    if (second_fd >= 0) close(second_fd);
    if (third_fd >= 0) close(third_fd);
    if (reconnect_fd >= 0) close(reconnect_fd);
    fixture_down(&f);

    printf("%s: %d failure(s)\n", g_failures == 0 ? "RESULT PASS" : "RESULT FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
