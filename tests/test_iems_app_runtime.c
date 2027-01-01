extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

/**
 * @file test_iems_app_runtime.c
 * @brief Product path: control.start_app spawns app-host, probe publishes, stop reaps.
 */

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "app_points_sqlite.h"
#include "app_repo_sqlite.h"
#include "arbiter.h"
#include "datahub_priv.h"
#include "edge_service.h"
#include "edge_app_mgr.h"
#include "edge_authz_sqlite.h"
#include "edgeos/edge_authz.h"
#include "iems_app_manager_adapter.h"
#include "iems_app_internal.h"
#include "iems_app_runtime.h"
#include "iems_app_profile.h"
#include "edgeos/app_manifest.h"
#include "edgeos/edge_mcp_bus.h"
#include "iems_driver_adapter.h"
#include "latest_value_fixture.h"
#include "pipe_msg.h"
#include "rest_control_port.h"
#include "sqlite_service.h"

#define APP_BASE 131072u

static latest_value_fixture_t s_lv;

static int _runtime_port_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return iems_tag_map_fn(tag_id, device_id);
}

static void _lv_begin(void) {
    latest_value_fixture_destroy(&s_lv);
    assert_int_equal(latest_value_fixture_init(&s_lv, APP_BASE, 4096u, _runtime_port_map, NULL), 0);
}

#ifndef IEMS_APP_RUNTIME_SOURCE
#error "IEMS_APP_RUNTIME_SOURCE must point at cmd/iems/iems_app_runtime.c"
#endif

static const edge_tag_meta_t kTags[] = {
    {.id = 1001, .name = "U_A", .type = "number", .unit = "V"},
};

static int copy_file(const char *from, const char *to) {
    FILE *src = fopen(from, "rb");
    if (!src) return -1;
    FILE *dst = fopen(to, "wb");
    if (!dst) {
        fclose(src);
        return -1;
    }
    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), src)) > 0) {
        if (fwrite(buffer, 1, n, dst) != n) {
            fclose(src);
            fclose(dst);
            return -1;
        }
    }
    fclose(src);
    fclose(dst);
    return 0;
}

static void grant(sqlite_svc_t *db, const char *capability, const char *scope_json) {
    edge_authz_store_t store = edge_authz_sqlite_store(db);
    edge_app_grant_t grant = {0};
    snprintf(grant.app_id, sizeof(grant.app_id), "demo");
    snprintf(grant.capability, sizeof(grant.capability), "%s", capability);
    snprintf(grant.scope_json, sizeof(grant.scope_json), "%s", scope_json);
    snprintf(grant.purpose, sizeof(grant.purpose), "test");
    assert_int_equal(edge_authz_approve_grant(&store, &grant, 1000), EDGE_AUTHZ_OK);
}

static int wait_for_publish(uv_loop_t *loop, datahub_t *hub, int timeout_ms, double expected) {
    (void)hub;
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        uv_run(loop, UV_RUN_NOWAIT);
        pipe_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        if (latest_value_fixture_read(&s_lv, APP_BASE, &msg) == 0 &&
            fabs(msg.payload.val.f - expected) < 1e-6) {
            return 0;
        }
        usleep(10000);
    }
    return -1;
}

static void on_app_fault(void *ctx, const char *app_id, int64_t status, int term_signal) {
    iems_control_app_faulted((iems_control_ctx_t *)ctx, app_id, status, term_signal);
}

static void on_app_restarted(void *ctx, const char *app_id) {
    iems_control_app_restarted((iems_control_ctx_t *)ctx, app_id);
}

static void close_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static void test_control_start_spawns_app_host(void **state) {
    (void)state;
    const char *app_host = getenv("EDGEC_APP_HOST_PATH");
    const char *probe = getenv("EDGEC_ABI_PROBE_WASM");
    assert_non_null(app_host);
    assert_non_null(probe);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    char app_dir[] = "/tmp/edgeos_runtime_XXXXXX";
    assert_non_null(mkdtemp(app_dir));
    char wasm_path[256];
    snprintf(wasm_path, sizeof(wasm_path), "%s/app.wasm", app_dir);
    assert_int_equal(copy_file(probe, wasm_path), 0);

    const char *db_path = "test_iems_app_runtime.db";
    unlink(db_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);

    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(raw,
                                        "INSERT INTO app_registry(id, version, state, wasm_path, "
                                        "heap_limit_kb, tick_ms) "
                                        "VALUES('demo','1.0.0',1,?1,64,50);",
                                        -1, &stmt, NULL),
                     SQLITE_OK);
    sqlite3_bind_text(stmt, 1, wasm_path, -1, SQLITE_STATIC);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);

    app_point_spec_t point;
    memset(&point, 0, sizeof(point));
    snprintf(point.name, sizeof(point.name), "value");
    point.type = APP_POINT_NUMBER;
    point.contract_version = 1;
    char reason[160];
    assert_int_equal(app_points_sync(db, "demo", &point, 1, reason, sizeof(reason)), 0);
    grant(db, "tags.read", "[\"U_A\"]");
    grant(db, "points.publish", "[\"app.demo.value\"]");

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_app_runtime_%d", (int)getpid());
    char shm_path[96];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", shm_name);
    shm_unlink(shm_path);
    assert_int_equal(datahub_init(hub, &loop, shm_name, 64, NULL, 0, NULL),
                     0);
    _lv_begin();
    pipe_msg_t seed;
    pipe_msg_init_scalar(&seed, 1001, 220.5, 1720000000000ULL);
    assert_int_equal(latest_value_fixture_write(&s_lv, &seed), 0);

    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    edge_app_repo_t repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, &loop, &repo, NULL);
    assert_non_null(mgr);

    service_t *svc = service_new(&loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    iems_control_ctx_t control_ctx;
    rest_control_port_t control;
    iems_control_port_init(&control, &control_ctx, mgr, NULL, db, NULL);
    service_set_control_port(svc, &control);

    setenv("EDGEC_LAUNCHER", "0", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    /* Direct spawn is the explicit degraded path in this container. */
    setenv("EDGEC_APP_HOST_ALLOW_DEGRADED", "1", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    iems_app_runtime_config_t runtime_cfg = {
        .hub = hub,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = db,
        .tags = kTags,
        .tag_count = 1,
        .app_base = APP_BASE,
        .app_host_path = app_host,
        .on_fault = on_app_fault,
        .on_fault_ctx = &control_ctx,
        .on_restarted = on_app_restarted,
        .on_restarted_ctx = &control_ctx,
    };
    iems_app_runtime_t *runtime = iems_app_runtime_create(&loop, &runtime_cfg);
    assert_non_null(runtime);
    iems_control_set_app_runtime(&control_ctx, runtime);

    assert_int_equal(control.start_app(control.ctx, "demo"), 0);
    for (int i = 0; i < 3000 && edge_app_mgr_is_busy(mgr); i++) { uv_run(&loop, UV_RUN_NOWAIT); usleep(1000); }
    assert_int_equal(iems_app_runtime_is_running(runtime, "demo"), 1);
    assert_int_equal(wait_for_publish(&loop, hub, 3000, 221.5), 0);

    /* The manifest tick_ms reaches the per-app server and the probe acks it. */
    uint64_t ticks = 0;
    uint64_t skipped = 0;
    int saw_tick = 0;
    for (int i = 0; i < 300; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        if (iems_app_runtime_tick_counters(runtime, "demo", &ticks, &skipped) == 0 &&
            ticks >= 1) {
            saw_tick = 1;
            break;
        }
        usleep(10000);
    }
    assert_int_equal(saw_tick, 1);

    assert_int_equal(control.stop_app(control.ctx, "demo"), 0);
    for (int i = 0; i < 3000 && edge_app_mgr_is_busy(mgr); i++) { uv_run(&loop, UV_RUN_NOWAIT); usleep(1000); }
    for (int i = 0; i < 1000 && iems_app_runtime_is_running(runtime, "demo"); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    assert_int_equal(iems_app_runtime_is_running(runtime, "demo"), 0);

    /* The probe acks app_will_stop, so stop terminates before the deadline. */
    uint64_t stop_sent = 0;
    uint64_t stop_acked = 0;
    uint64_t stop_expired = 0;
    iems_app_runtime_stop_counters(runtime, &stop_sent, &stop_acked, &stop_expired);
    assert_int_equal(stop_sent, 1);
    assert_int_equal(stop_acked, 1);
    assert_int_equal(stop_expired, 0);
    /* A second stop after the app is gone joins the first and sends nothing. */
    iems_app_runtime_stop(runtime, "demo");
    iems_app_runtime_stop_counters(runtime, &stop_sent, &stop_acked, &stop_expired);
    assert_int_equal(stop_sent, 1);

    app_manifest_t manifest;
    assert_int_equal(edge_app_mgr_get_app(mgr, "demo", &manifest), 0);
    assert_int_equal(manifest.state, APP_STATE_STOPPED);

    /* A crashing app-host is isolated, then restarted up to the cap. */
    setenv("EDGEC_APP_RESTART_DELAY_MS", "20", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    uint64_t fault_sent = stop_sent;
    assert_int_equal(control.start_app(control.ctx, "demo"), 0);
    for (int i = 0; i < 3000 && edge_app_mgr_is_busy(mgr); i++) { uv_run(&loop, UV_RUN_NOWAIT); usleep(1000); }
    assert_int_equal(wait_for_publish(&loop, hub, 3000, 221.5), 0);

    for (uint32_t attempt = 1; attempt <= IEMS_APP_RESTART_CAP + 1; attempt++) {
        int pid = iems_app_runtime_pid(runtime, "demo");
        assert_true(pid > 0);
        assert_int_equal(kill(pid, SIGKILL), 0);

        if (attempt <= IEMS_APP_RESTART_CAP) {
            int restarted = 0;
            for (int i = 0; i < 300; i++) {
                uv_run(&loop, UV_RUN_NOWAIT);
                int next_pid = iems_app_runtime_pid(runtime, "demo");
                if (next_pid > 0 && next_pid != pid &&
                    edge_app_mgr_get_app(mgr, "demo", &manifest) == 0 &&
                    manifest.state == APP_STATE_RUNNING &&
                    manifest.restart_count == attempt) {
                    restarted = 1;
                    break;
                }
                usleep(10000);
            }
            assert_int_equal(restarted, 1);
        } else {
            int isolated = 0;
            for (int i = 0; i < 300; i++) {
                uv_run(&loop, UV_RUN_NOWAIT);
                if (!iems_app_runtime_is_running(runtime, "demo") &&
                    edge_app_mgr_get_app(mgr, "demo", &manifest) == 0 &&
                    manifest.state == APP_STATE_QUARANTINED &&
                    manifest.restart_count == attempt) {
                    isolated = 1;
                    break;
                }
                usleep(10000);
            }
            assert_int_equal(isolated, 1);
        }
    }

    /* Faults terminate the app without an app_will_stop event. */
    iems_app_runtime_stop_counters(runtime, &stop_sent, &stop_acked, &stop_expired);
    assert_int_equal(stop_sent, fault_sent);

    /* A fault after the window starts a new streak, not a continuation. */
    edge_app_mgr_set_fault_window_ms(mgr, 1);
    assert_int_equal(control.start_app(control.ctx, "demo"), 0);
    int running = 0;
    for (int i = 0; i < 300; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        if (iems_app_runtime_is_running(runtime, "demo")) {
            running = 1;
            break;
        }
        usleep(10000);
    }
    assert_int_equal(running, 1);

    usleep(5000);
    int pid = iems_app_runtime_pid(runtime, "demo");
    assert_true(pid > 0);
    assert_int_equal(kill(pid, SIGKILL), 0);
    int restarted = 0;
    for (int i = 0; i < 300; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        int next_pid = iems_app_runtime_pid(runtime, "demo");
        if (next_pid > 0 && next_pid != pid &&
            edge_app_mgr_get_app(mgr, "demo", &manifest) == 0 &&
            manifest.state == APP_STATE_RUNNING && manifest.restart_count == 1) {
            restarted = 1;
            break;
        }
        usleep(10000);
    }
    assert_int_equal(restarted, 1);

    iems_app_runtime_destroy(runtime);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    service_delete(svc);
    sqlite_svc_destroy(db);
    datahub_destroy(hub);
    unlink(db_path);
    unlink(wasm_path);
    rmdir(app_dir);
    uv_walk(&loop, close_handle, NULL);
    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
    free(hub);
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* A child that never reads or acks app_will_stop: the runtime must wait for
 * its own deadline and then take the existing SIGTERM path. */
static void test_stop_deadline_ignores_ack(void **state) {
    (void)state;
    const char *fake_host = getenv("EDGEC_FAKE_APP_HOST_PATH");
    assert_non_null(fake_host);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    const char *db_path = "test_iems_app_runtime_stop.db";
    unlink(db_path);
    sqlite_config_t sqlite_cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &sqlite_cfg);
    assert_non_null(db);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_app_stop_%d", (int)getpid());
    char shm_path[96];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", shm_name);
    shm_unlink(shm_path);
    assert_int_equal(datahub_init(hub, &loop, shm_name, 64, NULL, 0, NULL),
                     0);

    setenv("EDGEC_LAUNCHER", "0", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    _lv_begin();
    iems_app_runtime_config_t runtime_cfg = {
        .hub = hub,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = db,
        .tags = kTags,
        .tag_count = 1,
        .app_base = APP_BASE,
        .app_host_path = fake_host,
    };
    iems_app_runtime_t *runtime = iems_app_runtime_create(&loop, &runtime_cfg);
    assert_non_null(runtime);
    /* The fake host ignores argv, so the wasm path is never opened. */
    assert_int_equal(iems_app_runtime_start(runtime, "demo", "/nonexistent.wasm", 64, 64), 0);
    assert_int_equal(iems_app_runtime_is_running(runtime, "demo"), 1);

    uint64_t sent_before = 0;
    uint64_t acked_before = 0;
    uint64_t expired_before = 0;
    iems_app_runtime_stop_counters(runtime, &sent_before, &acked_before, &expired_before);
    uint64_t started_ns = uv_hrtime();
    iems_app_runtime_stop(runtime, "demo");
    iems_app_runtime_stop(runtime, "demo"); /* joins the wait, sends nothing */
    for (int i = 0; i < 1000 && iems_app_runtime_is_running(runtime, "demo"); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    uint64_t elapsed_ms = (uv_hrtime() - started_ns) / 1000000ULL;
    assert_int_equal(iems_app_runtime_is_running(runtime, "demo"), 0);

    uint64_t sent_after = 0;
    uint64_t acked_after = 0;
    uint64_t expired_after = 0;
    iems_app_runtime_stop_counters(runtime, &sent_after, &acked_after, &expired_after);
    assert_int_equal(sent_after, sent_before + 1);
    assert_int_equal(acked_after, acked_before);
    assert_int_equal(expired_after, expired_before + 1);
    assert_true(elapsed_ms >= 990); /* bounded 1s wait elapsed (allow uv_now ms truncation) */

    iems_app_runtime_destroy(runtime);
    sqlite_svc_destroy(db);
    datahub_destroy(hub);
    unlink(db_path);
    uv_walk(&loop, close_handle, NULL);
    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
    free(hub);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static uint64_t cpu_ms_now(void) {
    struct timespec ts;
    assert_int_equal(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts), 0);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Minimal runtime for the destroy cases: loop, sqlite and datahub are all
 * create() asks for; fake_app_host stands in for app-host. */
static iems_app_runtime_t *destroy_fixture(uv_loop_t *loop, const char *fake_host, const char *tag,
                                           sqlite_svc_t **db_out, datahub_t **hub_out,
                                           char *db_path, size_t db_path_size) {
    assert_int_equal(uv_loop_init(loop), 0);
    snprintf(db_path, db_path_size, "test_iems_app_destroy_%s_%d.db", tag, (int)getpid());
    unlink(db_path);
    sqlite_config_t sqlite_cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    *db_out = sqlite_svc_create(loop, &sqlite_cfg);
    assert_non_null(*db_out);

    *hub_out = calloc(1, sizeof(datahub_t));
    assert_non_null(*hub_out);
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_app_destroy_%s_%d", tag, (int)getpid());
    char shm_path[96];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", shm_name);
    shm_unlink(shm_path);
    assert_int_equal(datahub_init(*hub_out, loop, shm_name, 64, NULL, 0, NULL),
                     0);

    setenv("EDGEC_LAUNCHER", "0", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    _lv_begin();
    iems_app_runtime_config_t runtime_cfg = {
        .hub = *hub_out,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = *db_out,
        .tags = kTags,
        .tag_count = 1,
        .app_base = APP_BASE,
        .app_host_path = fake_host,
    };
    iems_app_runtime_t *runtime = iems_app_runtime_create(loop, &runtime_cfg);
    assert_non_null(runtime);
    return runtime;
}

static void destroy_fixture_close(uv_loop_t *loop, sqlite_svc_t *db, datahub_t *hub,
                                  const char *db_path) {
    sqlite_svc_destroy(db);
    datahub_destroy(hub);
    unlink(db_path);
    uv_walk(loop, close_handle, NULL);
    for (int i = 0; i < 100; i++) uv_run(loop, UV_RUN_NOWAIT);
    free(hub);
    assert_int_equal(uv_loop_close(loop), 0);
}

static void assert_reaped(pid_t pid) {
    errno = 0;
    assert_int_equal(kill(pid, 0), -1);
    assert_int_equal(errno, ESRCH);
}

/* The child must have installed SIG_IGN before destroy SIGTERMs it; otherwise
 * the default action kills it and the kill-grace path is never exercised. */
static void wait_for_sigterm_ignored(pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    for (int attempt = 0; attempt < 500; attempt++) {
        FILE *file = fopen(path, "r");
        assert_non_null(file);
        char line[256];
        unsigned long mask = 0;
        int found = 0;
        while (fgets(line, sizeof(line), file)) {
            if (sscanf(line, "SigIgn: %lx", &mask) == 1) {
                found = 1;
                break;
            }
        }
        fclose(file);
        if (found && (mask & (1UL << (SIGTERM - 1)))) return;
        usleep(1000);
    }
    fail_msg("child %d never ignored SIGTERM", (int)pid);
}

/* The drain wakes on the exit event: a SIGTERM-exiting child is reaped well
 * before the SIGKILL grace, so a fixed sleep would only add latency. */
static void test_destroy_reaps_exited_child(void **state) {
    (void)state;
    const char *fake_host = getenv("EDGEC_FAKE_APP_HOST_PATH");
    assert_non_null(fake_host);
    unsetenv("EDGEC_FAKE_IGNORE_SIGTERM");
    (void)iems_target_config_load(0, NULL, NULL, 0);

    uv_loop_t loop;
    sqlite_svc_t *db = NULL;
    datahub_t *hub = NULL;
    char db_path[96];
    iems_app_runtime_t *runtime =
        destroy_fixture(&loop, fake_host, "reap", &db, &hub, db_path, sizeof(db_path));
    assert_int_equal(iems_app_runtime_start(runtime, "demo", "/nonexistent.wasm", 64, 64), 0);
    pid_t pid = (pid_t)iems_app_runtime_pid(runtime, "demo");
    assert_true(pid > 0);

    uint64_t started_ms = uv_hrtime() / 1000000ULL;
    iems_app_runtime_destroy(runtime);
    uint64_t elapsed_ms = uv_hrtime() / 1000000ULL - started_ms;
    fprintf(stderr, "destroy prompt-exit duration: %llu ms\n", (unsigned long long)elapsed_ms);
    assert_reaped(pid);
    assert_true(elapsed_ms < 400); /* SIGTERM sufficed: no kill-grace wait */

    destroy_fixture_close(&loop, db, hub, db_path);
}

/* A child that ignores SIGTERM is killed at the grace deadline and still
 * reaped; the wait blocks in the loop, so it costs no CPU. */
static void test_destroy_sigkills_term_ignorer(void **state) {
    (void)state;
    const char *fake_host = getenv("EDGEC_FAKE_APP_HOST_PATH");
    assert_non_null(fake_host);
    setenv("EDGEC_FAKE_IGNORE_SIGTERM", "1", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);

    uv_loop_t loop;
    sqlite_svc_t *db = NULL;
    datahub_t *hub = NULL;
    char db_path[96];
    iems_app_runtime_t *runtime =
        destroy_fixture(&loop, fake_host, "sigkill", &db, &hub, db_path, sizeof(db_path));
    assert_int_equal(iems_app_runtime_start(runtime, "demo", "/nonexistent.wasm", 64, 64), 0);
    pid_t pid = (pid_t)iems_app_runtime_pid(runtime, "demo");
    assert_true(pid > 0);
    wait_for_sigterm_ignored(pid);

    uint64_t started_ns = uv_hrtime();
    uint64_t cpu_before_ms = cpu_ms_now();
    iems_app_runtime_destroy(runtime);
    uint64_t elapsed_ms = (uv_hrtime() - started_ns) / 1000000ULL;
    uint64_t cpu_ms = cpu_ms_now() - cpu_before_ms;
    unsetenv("EDGEC_FAKE_IGNORE_SIGTERM");
    (void)iems_target_config_load(0, NULL, NULL, 0);
    fprintf(stderr, "destroy SIGTERM-ignorer duration: %llu ms, cpu %llu ms\n",
            (unsigned long long)elapsed_ms, (unsigned long long)cpu_ms);
    assert_reaped(pid);
    assert_true(elapsed_ms >= 400);  /* SIGKILL only after the kill grace */
    assert_true(elapsed_ms <= 2500); /* the drain deadline bounds the wait */
    assert_true(cpu_ms < 100);       /* event-driven, not a spin */

    destroy_fixture_close(&loop, db, hub, db_path);
}

/* D-60b invariant: the destroy body has no fixed sleep. A source check is the
 * deterministic regression catch; wall-clock timing cannot see a 10 ms sleep. */
static void test_destroy_source_has_no_sleep(void **state) {
    (void)state;
    static char source[131072];
    FILE *file = fopen(IEMS_APP_RUNTIME_SOURCE, "rb");
    assert_non_null(file);
    size_t n = fread(source, 1, sizeof(source) - 1, file);
    fclose(file);
    assert_true(n > 0);
    source[n] = '\0';

    char *start = strstr(source, "void iems_app_runtime_destroy(");
    assert_non_null(start);
    char *end = strstr(start, "\n}\n");
    assert_non_null(end);
    *end = '\0';
    char *sleep = strstr(start, "sleep(");
    if (sleep) fprintf(stderr, "destroy body still sleeps: %.40s\n", sleep);
    assert_null(sleep);
}

static void _mcp_remove_tree(const char *path) {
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
            _mcp_remove_tree(child);
        } else {
            unlink(child);
        }
    }
    closedir(dir);
    rmdir(path);
}

static int _mcp_make_dir(const char *path) {
    return mkdir(path, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static int hub_has_tool(mcp_bus_hub_t *hub, const char *name) {
    if (!hub) return 0;
    cJSON *tools = edge_mcp_list_tools_json(mcp_bus_get_dispatcher(hub));
    if (!tools) return 0;
    char *text = cJSON_PrintUnformatted(tools);
    cJSON_Delete(tools);
    if (!text) return 0;
    char needle[128];
    snprintf(needle, sizeof(needle), "\"%s\"", name);
    int found = strstr(text, needle) != NULL;
    free(text);
    return found;
}

static char *hub_call_tool(mcp_bus_hub_t *hub, const char *tool, mcp_security_level_t level) {
    mcp_security_context_t sec = {.client_id = "test",
                                  .operator_id = "op",
                                  .role_level = level,
                                  .request_timestamp_ns = 1};
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":"
                     "{\"name\":\"%s\",\"arguments\":{}}}",
                     tool);
    assert_true(n > 0 && (size_t)n < sizeof(req));
    return mcp_bus_dispatch_with_security(hub, req, &sec);
}

static void test_product_mcp_hub_and_contributes(void **state) {
    (void)state;
    const char *fake_host = getenv("EDGEC_FAKE_APP_HOST_PATH");
    assert_non_null(fake_host);
    char root[256];
    snprintf(root, sizeof(root), "/tmp/eap5_iems_mcp_%d", (int)getpid());
    _mcp_remove_tree(root);
    assert_int_equal(_mcp_make_dir(root), 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/lc", root);
    assert_int_equal(_mcp_make_dir(path), 0);
    snprintf(path, sizeof(path), "%s/apps", root);
    assert_int_equal(_mcp_make_dir(path), 0);
    snprintf(path, sizeof(path), "%s/data", root);
    assert_int_equal(_mcp_make_dir(path), 0);
    snprintf(path, sizeof(path), "%s/alarminfo", root);
    assert_int_equal(_mcp_make_dir(path), 0);
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN", root);
    assert_int_equal(_mcp_make_dir(path), 0);
    snprintf(path, sizeof(path), "%s/device_config.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", path), 0);
    snprintf(path, sizeof(path), "%s/port_config.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", path), 0);
    snprintf(path, sizeof(path), "%s/ems_cfg.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/ems/ems_cfg.json", path), 0);
    snprintf(path, sizeof(path), "%s/lc/lc_cfg.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", path), 0);
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN/alarm_def.json", root);
    assert_int_equal(copy_file(IEMS_ALARM_REAL_DIR "/alarm_def.json", path), 0);

    char apps_dir[300];
    snprintf(apps_dir, sizeof(apps_dir), "%s/apps", root);
    char data_dir[300];
    snprintf(data_dir, sizeof(data_dir), "%s/data", root);
    setenv("EDGEC_APPS_ROOT", apps_dir, 1);
    setenv("EDGE_APPS_DIR", apps_dir, 1);
    setenv("EDGEC_APP_DATA_ROOT", data_dir, 1);
    setenv("EDGEC_APP_HOST_PATH", fake_host, 1);
    setenv("EDGEC_LAUNCHER", "0", 1);
    setenv("EDGEC_LAUNCHER_REQUIRE_ISOLATION", "0", 1);
    setenv("EDGEC_FAKE_CLOSE_ON_USR1", "1", 1);
    unsetenv("EDGEC_FAKE_IGNORE_SIGTERM");
    char uds[300];
    snprintf(uds, sizeof(uds), "%s/appctl.sock", root);
    setenv("EDGE_UDS_SOCK", uds, 1);
    setenv("IEMS_IEC104_HOST", "127.0.0.1", 1);
    setenv("IEMS_IEC104_PORT", "0", 1);
    (void)iems_target_config_load(0, NULL, NULL, 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/mcp.db", root);
    snprintf(wal, sizeof(wal), "%s/mcp_wal.log", root);
    snprintf(snap, sizeof(snap), "%s/mcp_snap.bin", root);
    snprintf(ui, sizeof(ui), "%s/ui.sock", root);
    snprintf(north, sizeof(north), "%s/north.sock", root);
    snprintf(shm, sizeof(shm), "EAP5_IEMS_MCP_%d", (int)getpid());
    iems_app_config_t cfg = {
        .db_path = db,
        .shm_name = shm,
        .wal_path = wal,
        .snap_path = snap,
        .ui_sock = ui,
        .north_sock = north,
        .config_dir = root,
        .alarm_lang = "zh_CN",
    };
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    mcp_bus_hub_t *hub = iems_app_get_mcp_hub(app);
    assert_non_null(hub);
    assert_int_equal(app->control.time_mark(app->control.ctx, 0, NULL, 0), 0);

    const char *manifest =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":8,\"cpuMsPerSec\":50,"
        "\"callsPerSec\":100,\"publishPerSec\":10,\"pidsMax\":4},"
        "\"capabilities\":{\"mcp.tools\":true},\"products\":[\"iems@1\"],"
        "\"settings\":{\"schemaVersion\":1,\"fields\":{"
        "\"threshold\":{\"type\":\"number\",\"default\":1}}},"
        "\"contributes\":{\"mcp\":{\"tools\":[{\"name\":\"app.demo.app_tool_write\","
        "\"action_id\":\"act-write\",\"securityLevel\":\"L2\","
        "\"interlockRule\":\"prevent_misclose_breaker\"}]}}}";
    const uint8_t wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    assert_int_equal(app->control.install_app(app->control.ctx, manifest, "x", 0, NULL, wasm,
                                              sizeof(wasm), "mcp-iems-1"),
                     0);
    for (int i = 0; i < 400; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        if (app->app_runtime && iems_app_runtime_is_running(app->app_runtime, "demo")) break;
        usleep(1000);
    }
    assert_true(app->app_runtime && iems_app_runtime_is_running(app->app_runtime, "demo"));
    assert_false(hub_has_tool(hub, "app.demo.app_tool_write"));
    assert_int_equal(app->control.approve_grant(app->control.ctx, "demo", "mcp.tools",
                                                "[\"app.demo.app_tool_write\"]", "test", 0, 1,
                                                "tester"),
                     0);
    /* Boolean scope="" grants are accepted by the real authz SQLite store. */
    assert_int_equal(app->control.approve_grant(app->control.ctx, "demo", "alarms.emit",
                                                "[\"\"]", "test", 0, 1, "tester"),
                     0);
    assert_true(hub_has_tool(hub, "app.demo.app_tool_write"));
    char *resp = hub_call_tool(hub, "app.demo.app_tool_write", MCP_SEC_L0_SAFE_READ);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32002"));
    free(resp);
    resp = hub_call_tool(hub, "app.demo.app_tool_write", MCP_SEC_L2_CRITICAL_ACTION);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32001"));
    assert_non_null(strstr(resp, "interlock fails closed"));
    free(resp);

    /* Socket EOF / on_abi_server_closed before process exit must unregister MCP
     * tools before freeing srv; a call fails as unknown with zero UAF. */
    int app_pid = iems_app_runtime_pid(app->app_runtime, "demo");
    assert_true(app_pid > 0);
    assert_int_equal(kill((pid_t)app_pid, SIGUSR1), 0);
    for (int i = 0; i < 2000 && hub_has_tool(hub, "app.demo.app_tool_write"); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(1000);
    }
    assert_false(hub_has_tool(hub, "app.demo.app_tool_write"));
    assert_true(iems_app_runtime_is_running(app->app_runtime, "demo"));
    resp = hub_call_tool(hub, "app.demo.app_tool_write", MCP_SEC_L2_CRITICAL_ACTION);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32601"));
    free(resp);

    /* Uninstall stops the app and must unregister its MCP tools before the
     * server is freed; a later call fails as unknown without UAF. */
    assert_int_equal(app->control.uninstall_app(app->control.ctx, "demo", "purge", NULL), 0);
    assert_false(hub_has_tool(hub, "app.demo.app_tool_write"));
    resp = hub_call_tool(hub, "app.demo.app_tool_write", MCP_SEC_L2_CRITICAL_ACTION);
    assert_non_null(resp);
    assert_non_null(strstr(resp, "-32601"));
    free(resp);
    for (int i = 0; i < 100; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(1000);
    }

    iems_app_destroy(app);
    uv_walk(&loop, close_handle, NULL);
    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    _mcp_remove_tree(root);
}

static void test_profile_native_maps_to_native_launcher(void **state) {
    (void)state;
    app_manifest_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.execution_profile, sizeof(m.execution_profile), "native");
    assert_int_equal(iems_app_profile_of(&m), APP_EXECUTION_PROFILE_SIDECAR);
    snprintf(m.execution_profile, sizeof(m.execution_profile), "sidecar");
    assert_int_equal(iems_app_profile_of(&m), APP_EXECUTION_PROFILE_SIDECAR);
    snprintf(m.execution_profile, sizeof(m.execution_profile), "wasm");
    assert_int_equal(iems_app_profile_of(&m), APP_EXECUTION_PROFILE_WASM);
    snprintf(m.execution_profile, sizeof(m.execution_profile), "script");
    assert_int_equal(iems_app_profile_of(&m), APP_EXECUTION_PROFILE_SCRIPT);
    assert_int_equal(iems_app_profile_of(NULL), APP_EXECUTION_PROFILE_WASM);
}

int main(void) {
    (void)iems_target_config_load(0, NULL, NULL, 0);
    /* 应用崩溃后 IPC 对端已关闭，写入不能把测试进程打死。 */
    signal(SIGPIPE, SIG_IGN);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_control_start_spawns_app_host),
        cmocka_unit_test(test_stop_deadline_ignores_ack),
        cmocka_unit_test(test_destroy_reaps_exited_child),
        cmocka_unit_test(test_destroy_sigkills_term_ignorer),
        cmocka_unit_test(test_destroy_source_has_no_sleep),
        cmocka_unit_test(test_product_mcp_hub_and_contributes),
        cmocka_unit_test(test_profile_native_maps_to_native_launcher),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
