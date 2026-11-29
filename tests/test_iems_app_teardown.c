/**
 * @file test_iems_app_teardown.c
 * @brief P5-03b c13: app teardown leaves no loop handles; one live app per process.
 *
 * A1/A2 walk the loop after destroy; A3/A4 cover the stop-before-start and boot
 * failure paths; A5 the repeated destroy; A9/A10 the process singleton and the
 * second start; A11 destroy then assemble on the same loop.
 */

#include <cmocka.h>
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
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <uv.h>

#include "datahub.h"
#include "iems_app.h"
#include "iems_app_observe.h"
#include "iems_node.h"
#include "pipe_msg.h"
#include "wasm_mgr.h"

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

    char appctl[300];
    snprintf(appctl, sizeof(appctl), "%s/appctl.sock", g_root);
    assert_int_equal(setenv("EDGEC_APPCTL_SOCK", appctl, 1), 0);
    assert_int_equal(setenv("IEMS_IEC104_HOST", "127.0.0.1", 1), 0);
    assert_int_equal(setenv("IEMS_IEC104_PORT", "0", 1), 0);
    return 0;
}

static int teardown(void **state) {
    (void)state;
    remove_tree(g_root);
    return 0;
}

static iems_app_t *assemble_app(uv_loop_t *loop, const char *tag, const char *shm,
                                int rest_port) {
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
        .rest_port = rest_port,
        .ui_sock = ui,
        .north_sock = north,
        .config_dir = g_root,
    };
    return iems_app_assemble(loop, &cfg);
}

static void on_stop_timer(uv_timer_t *timer) {
    uv_stop(timer->loop);
}

static void run_loop_for(uv_loop_t *loop, uint64_t ms) {
    uv_timer_t stop;
    assert_int_equal(uv_timer_init(loop, &stop), 0);
    assert_int_equal(uv_timer_start(&stop, on_stop_timer, ms, 0), 0);
    uv_run(loop, UV_RUN_DEFAULT);
    uv_close((uv_handle_t *)&stop, NULL);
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
    const int rc = uv_loop_close(loop);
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

    /* Late failure: everything up to the REST listener is built, the bind fails
     * and the assembler must tear its own half-built app down. */
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    uv_tcp_t blocker;
    assert_int_equal(uv_tcp_init(&loop, &blocker), 0);
    struct sockaddr_in addr;
    assert_int_equal(uv_ip4_addr("127.0.0.1", 19303, &addr), 0);
    assert_int_equal(uv_tcp_bind(&blocker, (const struct sockaddr *)&addr, 0), 0);
    assert_int_equal(uv_listen((uv_stream_t *)&blocker, 8, NULL), 0);

    assert_null(assemble_app(&loop, "a4", shm, 19303));
    uv_close((uv_handle_t *)&blocker, NULL);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_loop_closable(&loop);

    /* Early failure: the config loader rejects the boot before the REST step. */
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

typedef struct {
    char path[512];
    int fd;
    int saved_stdout;
    int saved_stderr;
} log_capture_t;

static void capture_begin(log_capture_t *cap) {
    snprintf(cap->path, sizeof(cap->path), "%s/capture.log", g_root);
    cap->fd = open(cap->path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    assert_true(cap->fd >= 0);
    fflush(NULL);
    cap->saved_stdout = dup(STDOUT_FILENO);
    cap->saved_stderr = dup(STDERR_FILENO);
    assert_true(cap->saved_stdout >= 0);
    assert_true(cap->saved_stderr >= 0);
    assert_int_equal(dup2(cap->fd, STDOUT_FILENO), STDOUT_FILENO);
    assert_int_equal(dup2(cap->fd, STDERR_FILENO), STDERR_FILENO);
}

static char *capture_end(log_capture_t *cap) {
    fflush(NULL);
    assert_int_equal(dup2(cap->saved_stdout, STDOUT_FILENO), STDOUT_FILENO);
    assert_int_equal(dup2(cap->saved_stderr, STDERR_FILENO), STDERR_FILENO);
    close(cap->saved_stdout);
    close(cap->saved_stderr);
    close(cap->fd);

    FILE *fp = fopen(cap->path, "rb");
    assert_non_null(fp);
    assert_int_equal(fseek(fp, 0, SEEK_END), 0);
    const long size = ftell(fp);
    assert_true(size >= 0);
    rewind(fp);
    char *text = (char *)malloc((size_t)size + 1u);
    assert_non_null(text);
    assert_int_equal(fread(text, 1, (size_t)size, fp), (size_t)size);
    text[size] = '\0';
    fclose(fp);
    return text;
}

static int marker_count(const char *text, const char *marker) {
    int count = 0;
    for (const char *p = text; (p = strstr(p, marker)) != NULL; p += strlen(marker)) count++;
    return count;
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
    assert_true(shm_name_exists(shm));

    log_capture_t cap;
    capture_begin(&cap);
    iems_app_t *b = assemble_app(&loop, "a9b", shm, 19312);
    (void)wasm_mgr_init(NULL); /* logs init only if the rejected boot cleaned it */
    char *observed = capture_end(&cap);
    printf("A9 second assemble (same shm) returned %s\n", b ? "APP" : "NULL");
    assert_null(b);
    assert_int_equal(marker_count(observed, "WASM: Secure Runtime initialized"), 0);
    free(observed);

    assert_true(shm_name_exists(shm));
    datahub_storage_t attached;
    memset(&attached, 0, sizeof(attached));
    assert_int_equal(datahub_attach((datahub_t *)&attached, shm), 0);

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
    assert_true(obs->counters.ticks > ticks); /* the first start's timer still fires */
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

int main(void) {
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
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
