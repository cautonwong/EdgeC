extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

#include <cmocka.h>
#include <arpa/inet.h>
#include <dirent.h>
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
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#include <uv.h>

#include "datahub.h"
#include "edge_composition_root.h"
#include "edge_loop_drain.h"
#include "iems_app.h"
#include "iems_app_observe.h"
#include "iems_node.h"
#include "pipe_msg.h"

#ifndef IEMS_CONFIG_GOLDEN_DIR
#error "IEMS_CONFIG_GOLDEN_DIR must point at tools/migration/golden"
#endif

#define SENTINEL_TAG 8005u

static char g_root[256];

static void remove_tree(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) {
        unlink(path);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char child[512];
        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            remove_tree(child);
        } else {
            unlink(child);
        }
    }
    closedir(dir);
    rmdir(path);
}

static int copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }
    char buf[4096];
    size_t n;
    int rc = 0;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            rc = -1;
            break;
        }
    }
    fclose(in);
    fclose(out);
    return rc;
}

static int setup(void **state) {
    (void)state;
    snprintf(g_root, sizeof(g_root), "/tmp/c13_teardown_%d", (int)getpid());
    remove_tree(g_root);
    char lc[512];
    snprintf(lc, sizeof(lc), "%s/lc", g_root);
    if (mkdir(g_root, 0755) != 0 || mkdir(lc, 0755) != 0) return -1;
    char dst[512];
    snprintf(dst, sizeof(dst), "%s/device_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/port_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/ems_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/ems/ems_cfg.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/lc/lc_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", dst) != 0) return -1;
    /* P5-04a-1: assembly also requires alarminfo/<lang>/alarm_def.json. */
    snprintf(dst, sizeof(dst), "%s/alarminfo", g_root);
    if (mkdir(dst, 0755) != 0 && errno != EEXIST) return -1;
    snprintf(dst, sizeof(dst), "%s/alarminfo/zh_CN", g_root);
    if (mkdir(dst, 0755) != 0 && errno != EEXIST) return -1;
    snprintf(dst, sizeof(dst), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    FILE *alarm = fopen(dst, "wb");
    if (!alarm) return -1;
    int wrote = fputs("{\"lang\":\"zh_CN\",\"vendor_models\":[]}", alarm) >= 0 ? 0 : -1;
    fclose(alarm);
    if (wrote != 0) return -1;

    char appctl[300];
    snprintf(appctl, sizeof(appctl), "%s/appctl.sock", g_root);
    assert_int_equal(setenv("EDGEC_APPCTL_SOCK", appctl, 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(setenv("EDGE_UDS_SOCK", appctl, 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(setenv("IEMS_IEC104_HOST", "127.0.0.1", 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(setenv("IEMS_IEC104_PORT", "0", 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(unsetenv("OMNIS_BUS_0_DEV"), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    return 0;
}

static int teardown(void **state) {
    (void)state;
    remove_tree(g_root);
    return 0;
}

static iems_app_t *assemble_app(uv_loop_t *loop, const char *tag, const char *shm,
                                int rest_port) {
    (void)rest_port;
    char db[300], wal[300], snap[300], ui[300], north[300];
    snprintf(db, sizeof(db), "%s/%s.db", g_root, tag);
    snprintf(wal, sizeof(wal), "%s/%s_wal.log", g_root, tag);
    snprintf(snap, sizeof(snap), "%s/%s_snap.bin", g_root, tag);
    snprintf(ui, sizeof(ui), "%s/%s_ui.sock", g_root, tag);
    snprintf(north, sizeof(north), "%s/%s_north.sock", g_root, tag);
    iems_app_config_t cfg = {
        .db_path = db,
        .shm_name = shm,
        .wal_path = wal,
        .snap_path = snap,
        .ui_sock = ui,
        .north_sock = north,
        .config_dir = g_root,
    };
    return iems_app_assemble(loop, &cfg);
}

static void on_stop_handle_close(uv_handle_t *handle) {
    free(handle);
}

static void on_stop_timer(uv_timer_t *timer) {

    uv_stop(timer->loop);
}

static void run_loop_for(uv_loop_t *loop, uint64_t ms) {
    uv_timer_t *stop = malloc(sizeof(*stop));
    assert_non_null(stop);
    assert_int_equal(uv_timer_init(loop, stop), 0);
    assert_int_equal(uv_timer_start(stop, on_stop_timer, ms, 0), 0);
    uv_run(loop, UV_RUN_DEFAULT);
    uv_close((uv_handle_t *)stop, on_stop_handle_close);
    uv_run(loop, UV_RUN_NOWAIT);
}

static void publish_scalar(datahub_t *hub, uint32_t tag, double value) {
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, tag, value, uv_hrtime());
    assert_int_equal(datahub_publish(hub, &msg), 0);
}

static void seed_samples(datahub_t *hub) {
    publish_scalar(hub, 1003u, 10000.0);
    publish_scalar(hub, 8001u, 2000.0);
    publish_scalar(hub, 4003u, -3.0);
    publish_scalar(hub, 4001u, 50.0);
}

static bool shm_name_exists(const char *name) {
    char path[300];
    snprintf(path, sizeof(path), "/edgeos_shadow_%s", name);
    int fd = shm_open(path, O_RDWR, 0666);
    if (fd >= 0) {
        close(fd);
        return true;
    }
    return false;
}

typedef struct {
    int total;
    int closing;
    char list[1024];
} walk_count_t;

static void count_handle(uv_handle_t *handle, void *arg) {
    walk_count_t *w = (walk_count_t *)arg;
    w->total++;
    if (uv_is_closing(handle)) w->closing++;
    size_t used = strlen(w->list);
    if (used + 96 < sizeof(w->list)) {
        snprintf(w->list + used, sizeof(w->list) - used, "  %s active=%d closing=%d\n",
                 uv_handle_type_name(handle->type), (int)uv_is_active(handle),
                 (int)uv_is_closing(handle));
    }
}

static void assert_walk_zero(uv_loop_t *loop) {
    walk_count_t w = {0};
    uv_walk(loop, count_handle, &w);
    fprintf(stderr, "post-destroy handle walk: total=%d closing=%d\n%s", w.total, w.closing,
            w.list);
    assert_int_equal(w.total, 0);
    assert_int_equal(w.closing, 0);
}

static void assert_loop_closable(uv_loop_t *loop) {
    assert_walk_zero(loop);
    /* uv_loop_close can still return UV_EBUSY with zero handles walked:
     * close callbacks and threadpool requests (fs/getaddrinfo) finish
     * asynchronously, and under parallel ctest load they may not have
     * drained yet — the parallel-only abort. Drain with a bounded wait;
     * the walk-zero assertion above stays the leak check. */
    int rc = uv_loop_close(loop);
    for (int i = 0; rc == UV_EBUSY && i < 200; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 10 * 1000 * 1000};
        nanosleep(&pause, NULL);
        rc = uv_loop_close(loop);
    }
    fprintf(stderr, "uv_loop_close rc=%d\n", rc);
    assert_int_equal(rc, 0);
}

/* The app lifecycle test binaries share one process, so each case uses its own
 * loop; the process owner guard is what keeps two live apps from coexisting. */

static void test_a1_a2_destroy_leaves_no_handles(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a12_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a12", shm, 19301);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);
    run_loop_for(&loop, 350);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
}

static void test_a3_destroy_before_start(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a3_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a3", shm, 19302);
    assert_non_null(app);
    iems_app_destroy(app);
    iems_app_destroy(NULL);
    assert_loop_closable(&loop);
}

static void test_a4_boot_failure_leaves_no_handles(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a4_%d", (int)getpid());

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    /* Force the management-plane bind to fail: a directory at the socket path
     * makes unlink+bind impossible, exactly like an unwritable /run/edgec. */
    const char *sock = getenv("EDGE_UDS_SOCK");
    if (!sock || !sock[0]) sock = "/tmp/edgec_test_a4.sock";
    remove(sock);
    assert_int_equal(mkdir(sock, 0700), 0);

    assert_null(assemble_app(&loop, "a4", shm, 19303));
    assert_int_equal(rmdir(sock), 0);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_loop_closable(&loop);

    char ems[512];
    snprintf(ems, sizeof(ems), "%s/ems_cfg.json", g_root);
    FILE *f = fopen(ems, "wb");
    assert_non_null(f);
    const char *bad = "{\"schema_version\":\"1.0.0\",\"Nope\":1}";
    assert_int_equal(fwrite(bad, 1, strlen(bad), f), strlen(bad));
    fclose(f);

    uv_loop_t loop2;
    assert_int_equal(uv_loop_init(&loop2), 0);
    assert_null(assemble_app(&loop2, "a4b", shm, 19304));
    for (int i = 0; i < 500 && uv_loop_alive(&loop2); i++) uv_run(&loop2, UV_RUN_NOWAIT);
    assert_loop_closable(&loop2);
}

static void test_a5_repeat_destroy_is_a_noop(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a5_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a5", shm, 19305);
    assert_non_null(app);
    iems_app_destroy(app);
    /* Repeated destroy on the same handle: the process owner no longer names
     * this app, so the call returns before touching freed storage. */
    iems_app_destroy(app);
    assert_loop_closable(&loop);

    uv_loop_t loop2;
    assert_int_equal(uv_loop_init(&loop2), 0);
    iems_app_t *again = assemble_app(&loop2, "a5b", shm, 19306);
    assert_non_null(again);
    iems_app_destroy(again);
    assert_loop_closable(&loop2);
}

static void test_a9_second_assemble_same_shm_rejected(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a9_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *a = assemble_app(&loop, "a9a", shm, 19311);
    assert_non_null(a);
    datahub_t *hub = iems_node_get_datahub(iems_app_get_node(a));
    assert_non_null(hub);
    seed_samples(hub);
    int configured = 0;
    assert_true(iems_app_connect_buses(a, &configured) >= 0);
    assert_int_equal(iems_app_start(a), 0);
    run_loop_for(&loop, 200);
    const iems_observe_ctx_t *obs = iems_app_get_observe(a);
    assert_non_null(obs);
    const uint64_t ticks_before = obs->counters.ticks;
    assert_false(shm_name_exists(shm)); /* no POSIX shadow segment exists */

    iems_app_t *b = assemble_app(&loop, "a9b", shm, 19312);
    printf("A9 second assemble (same shm) returned %s\n", b ? "APP" : "NULL");
    assert_null(b);

    assert_false(shm_name_exists(shm)); /* no POSIX shadow segment exists */

    run_loop_for(&loop, 1300);
    printf("A9 live app ticks before=%llu after=%llu\n", (unsigned long long)ticks_before,
           (unsigned long long)obs->counters.ticks);
    assert_true(obs->counters.ticks > ticks_before);
    iems_app_destroy(a);
    assert_loop_closable(&loop);
}

static void test_a9_second_assemble_other_shm_rejected(void **state) {
    (void)state;
    char shm_a[64], shm_b[64];
    snprintf(shm_a, sizeof(shm_a), "c13a9oa_%d", (int)getpid());
    snprintf(shm_b, sizeof(shm_b), "c13a9ob_%d", (int)getpid());
    uv_loop_t loop_a, loop_b;
    assert_int_equal(uv_loop_init(&loop_a), 0);
    iems_app_t *a = assemble_app(&loop_a, "a9oa", shm_a, 19313);
    assert_non_null(a);
    seed_samples(iems_node_get_datahub(iems_app_get_node(a)));
    int configured = 0;
    assert_true(iems_app_connect_buses(a, &configured) >= 0);
    assert_int_equal(iems_app_start(a), 0);
    run_loop_for(&loop_a, 200);
    const iems_observe_ctx_t *obs = iems_app_get_observe(a);
    const uint64_t ticks_before = obs->counters.ticks;

    assert_int_equal(uv_loop_init(&loop_b), 0);
    iems_app_t *b = assemble_app(&loop_b, "a9ob", shm_b, 19314);
    printf("A9 second assemble (other shm, other loop) returned %s\n", b ? "APP" : "NULL");
    assert_null(b);
    assert_loop_closable(&loop_b);

    run_loop_for(&loop_a, 1300);
    printf("A9 other-shm live app ticks before=%llu after=%llu\n",
           (unsigned long long)ticks_before, (unsigned long long)obs->counters.ticks);
    assert_true(obs->counters.ticks > ticks_before);
    iems_app_destroy(a);
    assert_loop_closable(&loop_a);
}

static void test_a10_second_start_rejected(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a10_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a10", shm, 19315);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);
    const int second = iems_app_start(app);
    printf("A10 second iems_app_start returned %d\n", second);
    assert_int_equal(second, -1);
    const iems_observe_ctx_t *obs = iems_app_get_observe(app);
    assert_non_null(obs);
    const uint64_t ticks = obs->counters.ticks;
    run_loop_for(&loop, 250);
    printf("A10 observe ticks after rejected start: %llu -> %llu\n", (unsigned long long)ticks,
           (unsigned long long)obs->counters.ticks);
    assert_true(obs->counters.ticks > ticks);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
}

static void test_a11_destroy_then_assemble_same_loop(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a11_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    iems_app_t *a = assemble_app(&loop, "a11a", shm, 19316);
    assert_non_null(a);
    int configured = 0;
    assert_true(iems_app_connect_buses(a, &configured) >= 0);
    assert_int_equal(iems_app_start(a), 0);
    run_loop_for(&loop, 200);
    iems_app_destroy(a);
    assert_walk_zero(&loop);

    iems_app_t *b = assemble_app(&loop, "a11b", shm, 19317);
    printf("A11 assemble after destroy on the same loop: %s\n", b ? "APP" : "NULL");
    assert_non_null(b);
    seed_samples(iems_node_get_datahub(iems_app_get_node(b)));
    assert_true(iems_app_connect_buses(b, &configured) >= 0);
    assert_int_equal(iems_app_start(b), 0);
    run_loop_for(&loop, 200);
    iems_app_destroy(b);
    assert_loop_closable(&loop);
}

static void run_loop_now(uv_loop_t *loop, int iterations) {
    for (int i = 0; i < iterations; i++) uv_run(loop, UV_RUN_NOWAIT);
}

static int connect_tcp_loopback(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    assert_int_equal(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr), 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int connect_unix_loopback(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    const size_t path_len = strlen(path);
    if (path_len >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    memcpy(addr.sun_path, path, path_len + 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void test_a18_iec104_master_connected_destroy(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a18_%d", (int)getpid());
    assert_int_equal(setenv("IEMS_IEC104_PORT", "19501", 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a18", shm, 19318);
    assert_non_null(app);

    int fd = connect_tcp_loopback(19501);
    assert_true(fd >= 0);
    run_loop_now(&loop, 10);
    printf("A18 destroying with an IEC104 master connected\n");
    iems_app_destroy(app);
    printf("A18 destroy returned with an IEC104 master connected\n");
    close(fd);
    assert_loop_closable(&loop);
}

static void test_a19_appctl_client_destroy(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a19_%d", (int)getpid());
    char sock[300];
    snprintf(sock, sizeof(sock), "%s/appctl.sock", g_root);
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a19", shm, 19319);
    assert_non_null(app);

    int fd = connect_unix_loopback(sock);
    assert_true(fd >= 0);
    run_loop_now(&loop, 5);
    iems_app_destroy(app);

    /* Count before any loop turn: the owner must close the client itself; the
     * old stop left it for the peer (or a later read) to close. */
    walk_count_t leaked = {0};
    uv_walk(&loop, count_handle, &leaked);
    printf("A19 handles after destroy=%d closing=%d\n", leaked.total, leaked.closing);

    /* CTL1 | method_len=3 | path_len=14 | body_len=0 | GET | /api/v1/health */
    uint8_t frame[33];
    memcpy(frame, "CTL1", 4);
    frame[4] = 3;
    frame[5] = frame[6] = frame[7] = 0;
    frame[8] = 14;
    frame[9] = frame[10] = frame[11] = 0;
    frame[12] = frame[13] = frame[14] = frame[15] = 0;
    memcpy(frame + 16, "GET", 3);
    memcpy(frame + 19, "/api/v1/health", 14);
    ssize_t sent = send(fd, frame, sizeof(frame), MSG_NOSIGNAL);
    printf("A19 post-destroy appctl send=%zd\n", sent);
    run_loop_now(&loop, 5);
    assert_int_equal(leaked.total, 0);
    assert_int_equal(leaked.closing, 0);
    close(fd);
    run_loop_now(&loop, 5);
    assert_loop_closable(&loop);
}

static iems_app_t *g_inloop_app;
static int g_inloop_destroys;

static void on_inloop_destroy_check(uv_check_t *check) {
    uv_check_stop(check);
    iems_app_destroy(g_inloop_app);
    g_inloop_app = NULL;
    g_inloop_destroys++;
}

static void test_a20_rest_client_closing_inloop_destroy(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a20_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a20", shm, 19321);
    assert_non_null(app);

    const char *sock = getenv("EDGE_UDS_SOCK");
    assert_non_null(sock);
    int fd = connect_unix_loopback(sock);
    assert_true(fd >= 0);
    run_loop_now(&loop, 5);
    const char *partial = "GET /api/v1/health HTTP/1.1\r\nHost: x\r\n";
    assert_int_equal((int)write(fd, partial, strlen(partial)), (int)strlen(partial));
    run_loop_now(&loop, 3);
    close(fd); /* the server client handle is closing when destroy runs */

    g_inloop_app = app;
    g_inloop_destroys = 0;
    uv_check_t *check = malloc(sizeof(*check));
    assert_non_null(check);
    assert_int_equal(uv_check_init(&loop, check), 0);
    assert_int_equal(uv_check_start(check, on_inloop_destroy_check), 0);
    assert_int_equal(uv_run(&loop, UV_RUN_NOWAIT), 0);
    printf("A20 in-loop destroy calls=%d\n", g_inloop_destroys);
    assert_int_equal(g_inloop_destroys, 1);
    uv_close((uv_handle_t *)check, on_stop_handle_close);
    run_loop_now(&loop, 10);
    assert_loop_closable(&loop);
}

static void test_a21_southbound_tcp_link_destroy(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a21_%d", (int)getpid());
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(srv >= 0);
    int one = 1;
    assert_int_equal(setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)), 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    /* Ephemeral port: the old hard-coded 19991 made parallel ctest runs of
     * this binary (or anything else holding 19991) fail bind with
     * EADDRINUSE and abort the case — the parallel-only flaky. */
    addr.sin_port = htons(0);
    assert_int_equal(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr), 1);
    assert_int_equal(bind(srv, (struct sockaddr *)&addr, sizeof(addr)), 0);
    assert_int_equal(listen(srv, 4), 0);
    socklen_t addr_len = sizeof(addr);
    assert_int_equal(getsockname(srv, (struct sockaddr *)&addr, &addr_len), 0);
    char bus_dev[64];
    snprintf(bus_dev, sizeof(bus_dev), "tcp://127.0.0.1:%u", (unsigned)ntohs(addr.sin_port));
    assert_int_equal(setenv("OMNIS_BUS_0_DEV", bus_dev, 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a21", shm, 19322);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    run_loop_for(&loop, 200);
    printf("A21 destroying with a TCP southbound link (%d configured)\n", configured);
    iems_app_destroy(app);
    close(srv);
    assert_loop_closable(&loop);
}

static void test_a22_stale_shadow_segment_is_ignored(void **state) {
    (void)state;
    /* W1-02c: latest values live in the process-private point_store; a stale
     * /edgeos_shadow_* segment from an older build must not block startup. */
    char bad[96], good[64], path[300];
    snprintf(bad, sizeof(bad), "c13a22bad_%d", (int)getpid());
    snprintf(good, sizeof(good), "c13a22good_%d", (int)getpid());
    snprintf(path, sizeof(path), "/edgeos_shadow_%s", bad);
    shm_unlink(path);
    int fd = shm_open(path, O_RDWR | O_CREAT, 0666);
    assert_true(fd >= 0);
    assert_int_equal(ftruncate(fd, 1), 0);
    close(fd);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *bad_app = assemble_app(&loop, "a22bad", bad, 19323);
    printf("A22 stale-shadow assemble: %s\n", bad_app ? "APP" : "NULL");
    assert_non_null(bad_app);
    iems_app_destroy(bad_app);

    iems_app_t *app = assemble_app(&loop, "a22", good, 19324);
    assert_non_null(app);
    iems_app_destroy(app);
    shm_unlink(path);
    assert_loop_closable(&loop);
}

static void test_a23_composition_root_drain_before_free(void **state) {
    (void)state;
    char shm[64];
    snprintf(shm, sizeof(shm), "c13a23_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    edge_composition_config_t cfg = {
        .product_name = "c13a23",
        .loop = &loop,
        .shm_name = shm,
        .ring_capacity = 64,
    };
    edge_composition_container_storage_t store;
    edge_composition_container_t *root = edge_composition_root_create_in(&store, &cfg);
    assert_non_null(root);
    assert_int_equal(edge_composition_root_destroy(root), 0);
    /* The hub block held the handles datahub_destroy closed. If the owner freed
     * it before their callbacks ran, this walk reads freed storage. */
    assert_true(edge_loop_drain_closing((edge_loop_t *)&loop, 64));
    assert_loop_closable(&loop);
}

/* Item 4: multi-cabinet BESS control is refused at startup until per-cabinet
 * PCS routing exists; config parsing itself still accepts 1..20. */
static void test_a24_multi_cabinet_startup_rejected(void **state) {
    (void)state;
    char path[320];
    snprintf(path, sizeof(path), "%s/system_cfg.json", g_root);
    FILE *f = fopen(path, "wb");
    assert_non_null(f);
    const char doc[] =
        "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":false,\"bess_cabinet_count\":2}";
    assert_true(fwrite(doc, 1, sizeof(doc) - 1, f) > 0);
    assert_int_equal(fclose(f), 0);

    char shm[64];
    snprintf(shm, sizeof(shm), "c13a24_%d", (int)getpid());
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "a24", shm, 19324);
    assert_null(app);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_loop_closable(&loop);
    assert_int_equal(unlink(path), 0);
}

int main(void) {
    (void)iems_target_config_load(0, NULL, NULL, 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_a1_a2_destroy_leaves_no_handles, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a3_destroy_before_start, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a4_boot_failure_leaves_no_handles, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a5_repeat_destroy_is_a_noop, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a9_second_assemble_same_shm_rejected, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a9_second_assemble_other_shm_rejected, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a10_second_start_rejected, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a11_destroy_then_assemble_same_loop, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a18_iec104_master_connected_destroy, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a19_appctl_client_destroy, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a20_rest_client_closing_inloop_destroy, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a21_southbound_tcp_link_destroy, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a22_stale_shadow_segment_is_ignored, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a23_composition_root_drain_before_free, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a24_multi_cabinet_startup_rejected, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
