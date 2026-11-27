/**
 * @file test_iems_reactive_stub_app.c
 * @brief P2-03a: install/start/tick/stop for the reactive stub app, plus point
 * ownership isolation at the product Host ABI ports.
 *
 * The app under test is tests/fixtures/ems_reactive_stub_app.c, a native
 * stand-in for the wasm package because this environment has no wasm toolchain.
 * It is spawned in place of app-host by the product runtime, so the lifecycle,
 * tick delivery, settings, authz and DataHub writes all go through the real
 * product path.
 */

#include <cmocka.h>
#include <math.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <uv.h>

#include "app_points_sqlite.h"
#include "app_repo_sqlite.h"
#include "datahub_priv.h"
#include "edge_app_host.h"
#include "edge_app_mgr.h"
#include "edge_app_sdk.h"
#include "edge_authz_sqlite.h"
#include "edge_time_trust.h"
#include "edgeos/edge_authz.h"
#include "iems_app_host_ports.h"
#include "iems_app_manager_adapter.h"
#include "iems_app_runtime.h"
#include "pipe_msg.h"
#include "rest_control_port.h"
#include "sqlite_service.h"

#define APP_ID "ems"
#define OTHER_APP_ID "other"
#define APP_BASE 131072u
#define GRID_TAG 1001u
#define MANIFEST_PATH EDGEC_REACTIVE_STUB_MANIFEST

static const edge_tag_meta_t kProductTags[] = {
    {.id = GRID_TAG, .name = "grid_p", .type = "number", .unit = "kW"},
};

static const uint8_t kStubWasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};

typedef struct {
    uv_loop_t loop;
    sqlite_svc_t *db;
    datahub_t *hub;
    edge_app_mgr_t *mgr;
    void *mgr_mem;
    rest_control_port_t control;
    iems_control_ctx_t control_ctx;
    iems_app_runtime_t *runtime;
    char db_path[128];
    char apps_dir[128];
    char shm_name[64];
    char shm_path[96];
} scenario_t;

static void close_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static void trust_clock(sqlite_svc_t *db) {
    char reason[EDGE_TIME_TRUST_REASON_SIZE];
    /* WSL wall time can step back slightly; floor 5 s in the past. */
    uint64_t wall = edge_time_now_wall_ms();
    assert_true(wall > 5000);
    assert_int_equal(edge_time_trust_mark(db, wall - 5000, edge_time_now_monotonic_ms(), reason,
                                          sizeof(reason)),
                     0);
}

static void grant_app(sqlite_svc_t *db, const char *app_id, const char *capability,
                      const char *scope_json) {
    edge_authz_store_t store = edge_authz_sqlite_store(db);
    edge_app_grant_t grant = {0};
    snprintf(grant.app_id, sizeof(grant.app_id), "%s", app_id);
    snprintf(grant.capability, sizeof(grant.capability), "%s", capability);
    snprintf(grant.scope_json, sizeof(grant.scope_json), "%s", scope_json);
    snprintf(grant.purpose, sizeof(grant.purpose), "test");
    assert_int_equal(edge_authz_approve_grant(&store, &grant, 1000), EDGE_AUTHZ_OK);
}

static char *read_text_file(const char *path) {
    FILE *file = fopen(path, "rb");
    assert_non_null(file);
    assert_int_equal(fseek(file, 0, SEEK_END), 0);
    long size = ftell(file);
    assert_true(size > 0);
    rewind(file);
    char *text = malloc((size_t)size + 1);
    assert_non_null(text);
    assert_int_equal(fread(text, 1, (size_t)size, file), (size_t)size);
    fclose(file);
    text[size] = '\0';
    return text;
}

/* Resolve app.<owner>.<name> through the product point table, then read the
 * app slot. A zeroed shadow slot is "never published": return 0 only when the
 * stored message belongs to this handle and carries a publish timestamp. */
static int read_app_point(datahub_t *hub, sqlite_svc_t *db, const char *app_id, const char *name,
                          pipe_msg_t *out) {
    app_point_row_t rows[8];
    size_t count = 0;
    char reason[160];
    if (app_points_list(db, app_id, rows, 8, &count, reason, sizeof(reason)) != 0) return -1;
    for (size_t i = 0; i < count; i++) {
        if (strcmp(rows[i].name, name) != 0) continue;
        uint32_t handle = APP_BASE + (uint32_t)rows[i].slot;
        memset(out, 0, sizeof(*out));
        if (datahub_read_shadow(hub, handle, out) != 0) return -1;
        if (out->ts == 0 || out->tag_id != handle) return -1;
        return 0;
    }
    return -1;
}

/* The app logs through the host to stdout; capture it to assert on the
 * observable stub/degradation lines. */
typedef struct {
    int saved_fd;
    FILE *file;
} stdout_capture_t;

static void capture_stdout(stdout_capture_t *cap) {
    fflush(stdout);
    cap->saved_fd = dup(STDOUT_FILENO);
    assert_true(cap->saved_fd >= 0);
    cap->file = tmpfile();
    assert_non_null(cap->file);
    assert_int_equal(dup2(fileno(cap->file), STDOUT_FILENO), STDOUT_FILENO);
}

static char *restore_stdout(stdout_capture_t *cap) {
    fflush(stdout);
    assert_int_equal(dup2(cap->saved_fd, STDOUT_FILENO), STDOUT_FILENO);
    close(cap->saved_fd);
    rewind(cap->file);
    char *buf = calloc(1, 16384);
    assert_non_null(buf);
    size_t n = fread(buf, 1, 16383, cap->file);
    buf[n] = '\0';
    fclose(cap->file);
    return buf;
}

static int count_substr(const char *haystack, const char *needle) {
    int count = 0;
    size_t len = strlen(needle);
    for (const char *p = strstr(haystack, needle); p; p = strstr(p + len, needle)) count++;
    return count;
}

static void scenario_start(scenario_t *s, int grant_publish) {
    memset(s, 0, sizeof(*s));
    assert_int_equal(uv_loop_init(&s->loop), 0);

    snprintf(s->db_path, sizeof(s->db_path), "/tmp/iems_reactive_stub_%d.db", (int)getpid());
    unlink(s->db_path);
    sqlite_config_t sqlite_cfg = {.strategy = STRATEGY_LITE, .db_path = s->db_path};
    s->db = sqlite_svc_create(&s->loop, &sqlite_cfg);
    assert_non_null(s->db);
    trust_clock(s->db);

    size_t mgr_size = edge_app_mgr_storage_size();
    s->mgr_mem = malloc(mgr_size);
    assert_non_null(s->mgr_mem);
    edge_app_repo_t repo = app_repo_sqlite(s->db);
    s->mgr = edge_app_mgr_create_with_repo_in(s->mgr_mem, mgr_size, &s->loop, &repo, NULL);
    assert_non_null(s->mgr);
    snprintf(s->apps_dir, sizeof(s->apps_dir), "/tmp/iems_reactive_stub_apps_%d", (int)getpid());
    edge_app_mgr_set_apps_dir(s->mgr, s->apps_dir);

    s->hub = calloc(1, sizeof(datahub_t));
    assert_non_null(s->hub);
    snprintf(s->shm_name, sizeof(s->shm_name), "iems_reactive_stub_%d", (int)getpid());
    snprintf(s->shm_path, sizeof(s->shm_path), "/edgeos_shadow_%s", s->shm_name);
    shm_unlink(s->shm_path);
    assert_int_equal(datahub_init(s->hub, &s->loop, s->shm_name, 64, APP_BASE + 4096, NULL, 0,
                                  NULL, NULL, NULL),
                     0);
    pipe_msg_t seed;
    pipe_msg_init_scalar(&seed, GRID_TAG, 220.5, 1720000000000ULL);
    assert_int_equal(datahub_write_shadow(s->hub, &seed), 0);

    iems_control_port_init(&s->control, &s->control_ctx, s->mgr, NULL, s->db);

    /* Direct spawn: this container has no launcher isolation. */
    setenv("EDGEC_LAUNCHER", "0", 1);
    const char *stub_app = getenv("EDGEC_REACTIVE_STUB_APP");
    assert_non_null(stub_app);
    iems_app_runtime_config_t runtime_cfg = {
        .hub = s->hub,
        .db = s->db,
        .tags = kProductTags,
        .tag_count = 1,
        .app_base = APP_BASE,
        .app_host_path = stub_app,
    };
    s->runtime = iems_app_runtime_create(&s->loop, &runtime_cfg);
    assert_non_null(s->runtime);
    iems_control_set_app_runtime(&s->control_ctx, s->runtime);

    grant_app(s->db, APP_ID, "tags.read", "[\"grid_p\"]");
    if (grant_publish) {
        grant_app(s->db, APP_ID, "points.publish",
                  "[\"app.ems.q_target_kvar\",\"app.ems.strategy_status\","
                  "\"app.ems.strategy_ts_ms\"]");
    }
}

static void scenario_stop(scenario_t *s) {
    if (s->runtime) iems_app_runtime_destroy(s->runtime);
    if (s->mgr) edge_app_mgr_destroy(s->mgr);
    free(s->mgr_mem);
    if (s->db) sqlite_svc_destroy(s->db);
    if (s->hub) {
        datahub_destroy(s->hub);
        free(s->hub);
    }
    unlink(s->db_path);
    char wasm_path[256];
    snprintf(wasm_path, sizeof(wasm_path), "%s/%s/app.wasm", s->apps_dir, APP_ID);
    unlink(wasm_path);
    char app_dir[256];
    snprintf(app_dir, sizeof(app_dir), "%s/%s", s->apps_dir, APP_ID);
    rmdir(app_dir);
    rmdir(s->apps_dir);
    uv_walk(&s->loop, close_handle, NULL);
    for (int i = 0; i < 100; i++) uv_run(&s->loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&s->loop), 0);
}

/* cmocka teardown runs even after a failed assertion, so a red test still
 * stops its app child and closes the loop instead of leaking SIGCHLD state. */
static scenario_t g_scenario;

static int setup_with_publish(void **state) {
    scenario_start(&g_scenario, 1);
    *state = &g_scenario;
    return 0;
}

static int setup_read_only(void **state) {
    scenario_start(&g_scenario, 0);
    *state = &g_scenario;
    return 0;
}

static int teardown_scenario(void **state) {
    (void)state;
    scenario_stop(&g_scenario);
    return 0;
}

static void drain_until(uv_loop_t *loop, int (*ready)(void *), void *ctx, int timeout_ms) {
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        uv_run(loop, UV_RUN_NOWAIT);
        if (ready(ctx)) return;
        usleep(10000);
    }
}

typedef struct {
    iems_app_runtime_t *runtime;
} running_probe_t;

static int stub_is_running(void *ctx) {
    running_probe_t *probe = (running_probe_t *)ctx;
    return iems_app_runtime_is_running(probe->runtime, APP_ID) == 1;
}

static int stub_ticked(void *ctx) {
    running_probe_t *probe = (running_probe_t *)ctx;
    uint64_t enqueued = 0;
    uint64_t skipped = 0;
    if (iems_app_runtime_tick_counters(probe->runtime, APP_ID, &enqueued, &skipped) != 0) return 0;
    return enqueued >= 10;
}

typedef struct {
    iems_app_runtime_t *runtime;
    uint64_t base;
} tick_probe_t;

static int ticks_grew(void *ctx) {
    tick_probe_t *probe = (tick_probe_t *)ctx;
    uint64_t enqueued = 0;
    uint64_t skipped = 0;
    if (iems_app_runtime_tick_counters(probe->runtime, APP_ID, &enqueued, &skipped) != 0) return 0;
    return enqueued >= probe->base + 3;
}

typedef struct {
    datahub_t *hub;
    sqlite_svc_t *db;
    const char *name;
} point_probe_t;

static int point_published(void *ctx) {
    point_probe_t *probe = (point_probe_t *)ctx;
    pipe_msg_t msg;
    return read_app_point(probe->hub, probe->db, APP_ID, probe->name, &msg) == 0;
}

static void test_install_start_tick_stop(void **state) {
    scenario_t *s = (scenario_t *)*state;
    running_probe_t probe = {.runtime = s->runtime};

    char *manifest = read_text_file(MANIFEST_PATH);
    stdout_capture_t cap;
    capture_stdout(&cap);
    int install_rc = s->control.install_app(s->control.ctx, manifest, NULL, 0, NULL, kStubWasm,
                                           sizeof(kStubWasm), "p2-03a-install");
    free(manifest);
    drain_until(&s->loop, stub_is_running, &probe, 5000);
    /* Ten acked ticks prove the host consumed the frames queued after the
     * startup log; one post may still be in flight at the tenth, so wait for
     * three more before counting the disabled-tick read lines. */
    drain_until(&s->loop, stub_ticked, &probe, 5000);
    tick_probe_t read_probe = {.runtime = s->runtime, .base = 10};
    drain_until(&s->loop, ticks_grew, &read_probe, 5000);
    uint64_t enqueued = 0;
    uint64_t skipped = 0;
    int counts_rc = iems_app_runtime_tick_counters(s->runtime, APP_ID, &enqueued, &skipped);
    char *startup_logs = restore_stdout(&cap);

    assert_int_equal(install_rc, 0);
    assert_int_equal(iems_app_runtime_is_running(s->runtime, APP_ID), 1);
    /* Stub marker: the manifest declares strategy_status as text, which the
     * product shadow cannot carry, so the app reports it on the host log. */
    assert_non_null(strstr(startup_logs, "ems.reactive.stub: strategy_status=STUB"));
    /* A2: disabled ticks still read grid_p once each; enable gates publishing
     * only, and the app acked at least ten ticks. */
    assert_true(count_substr(startup_logs, "ems.reactive.stub: grid_p=220.5") >= 10);
    free(startup_logs);

    app_manifest_t installed;
    assert_int_equal(edge_app_mgr_get_app(s->mgr, APP_ID, &installed), 0);
    assert_int_equal(installed.state, APP_STATE_RUNNING);
    /* A4: the installed manifest keeps the declared tick period. */
    assert_int_equal(installed.tick_ms, 100);

    /* The manifest declares exactly the three stub points in app.ems. */
    app_point_row_t rows[8];
    size_t point_count = 0;
    char reason[160];
    assert_int_equal(app_points_list(s->db, APP_ID, rows, 8, &point_count, reason, sizeof(reason)),
                     0);
    assert_int_equal(point_count, 3);
    assert_string_equal(rows[0].name, "q_target_kvar");
    assert_string_equal(rows[1].name, "strategy_status");
    assert_string_equal(rows[2].name, "strategy_ts_ms");

    /* A3: settings default enable=false; the app acked >= 10 ticks (a pending
     * unacked tick would make the server skip instead of enqueue) and published nothing. */
    assert_int_equal(counts_rc, 0);
    assert_true(enqueued >= 10);

    pipe_msg_t before_enable;
    assert_int_not_equal(read_app_point(s->hub, s->db, APP_ID, "q_target_kvar", &before_enable), 0);
    assert_int_not_equal(read_app_point(s->hub, s->db, APP_ID, "strategy_ts_ms", &before_enable),
                         0);

    /* A1: enable=true; every tick publishes the stub target. */
    capture_stdout(&cap);
    int enable_rc = s->control.settings_set(s->control.ctx, APP_ID, "enable", "true", reason,
                                            sizeof(reason));
    /* The tick publishes q_target before strategy_ts_ms; waiting for the last
     * point proves both publishes of that tick completed. */
    point_probe_t ts_probe = {.hub = s->hub, .db = s->db, .name = "strategy_ts_ms"};
    drain_until(&s->loop, point_published, &ts_probe, 5000);

    pipe_msg_t first_tick;
    int first_rc = read_app_point(s->hub, s->db, APP_ID, "q_target_kvar", &first_tick);
    /* The target is constant, so a one-shot publish is indistinguishable by
     * value; require a second publish across ~4 tick periods (tick_ms=100). */
    for (int i = 0; i < 40; i++) {
        uv_run(&s->loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    pipe_msg_t later_tick;
    int later_rc = read_app_point(s->hub, s->db, APP_ID, "q_target_kvar", &later_tick);
    char *tick_logs = restore_stdout(&cap);

    assert_int_equal(enable_rc, 0);
    assert_int_equal(first_rc, 0);
    assert_int_equal(later_rc, 0);
    assert_true(later_tick.ts > first_tick.ts);
    /* The tick read the seeded grid input; a deleted read leaves no line. */
    assert_non_null(strstr(tick_logs, "ems.reactive.stub: grid_p=220.5"));
    free(tick_logs);

    pipe_msg_t q_target = later_tick;
    assert_true(fabs(q_target.payload.val.f - 0.0) < 1e-9);

    pipe_msg_t ts_ms;
    assert_int_equal(read_app_point(s->hub, s->db, APP_ID, "strategy_ts_ms", &ts_ms), 0);
    assert_true(ts_ms.payload.val.f > 0.0);

    /* The stub value 0.0 lives on the app point; the grid input is untouched. */
    pipe_msg_t grid;
    assert_int_equal(datahub_read_shadow(s->hub, GRID_TAG, &grid), 0);
    assert_true(fabs(grid.payload.val.f - 220.5) < 1e-9);

    /* A4: stop freezes publishing and leaves no live tick source. */
    assert_int_equal(s->control.stop_app(s->control.ctx, APP_ID), 0);
    for (int waited = 0; waited < 5000 && iems_app_runtime_is_running(s->runtime, APP_ID);
         waited += 10) {
        uv_run(&s->loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    assert_int_equal(iems_app_runtime_is_running(s->runtime, APP_ID), 0);
    uint64_t stop_sent = 0;
    uint64_t stop_acked = 0;
    uint64_t stop_expired = 0;
    iems_app_runtime_stop_counters(s->runtime, &stop_sent, &stop_acked, &stop_expired);
    assert_int_equal(stop_sent, 1);
    assert_int_equal(stop_acked, 1);
    assert_int_equal(stop_expired, 0);

    uint64_t stopped_enqueued = 0;
    uint64_t stopped_skipped = 0;
    assert_int_not_equal(
        iems_app_runtime_tick_counters(s->runtime, APP_ID, &stopped_enqueued, &stopped_skipped), 0);

    pipe_msg_t after_stop;
    assert_int_equal(read_app_point(s->hub, s->db, APP_ID, "q_target_kvar", &after_stop), 0);
    for (int i = 0; i < 30; i++) {
        uv_run(&s->loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    pipe_msg_t idle;
    assert_int_equal(read_app_point(s->hub, s->db, APP_ID, "q_target_kvar", &idle), 0);
    assert_int_equal(idle.ts, after_stop.ts);
    assert_true(fabs(idle.payload.val.f - after_stop.payload.val.f) < 1e-9);

    app_manifest_t stopped;
    assert_int_equal(edge_app_mgr_get_app(s->mgr, APP_ID, &stopped), 0);
    assert_int_equal(stopped.state, APP_STATE_STOPPED);
}

/* Publishing without the points.publish grant is denied; the app must keep
 * running (read-only degradation), not fault. */
static void test_denied_publish_degrades_read_only(void **state) {
    scenario_t *s = (scenario_t *)*state;
    running_probe_t probe = {.runtime = s->runtime};

    char *manifest = read_text_file(MANIFEST_PATH);
    stdout_capture_t cap;
    capture_stdout(&cap);
    int install_rc = s->control.install_app(s->control.ctx, manifest, NULL, 0, NULL, kStubWasm,
                                            sizeof(kStubWasm), "p2-03a-denied");
    free(manifest);
    drain_until(&s->loop, stub_is_running, &probe, 5000);
    drain_until(&s->loop, stub_ticked, &probe, 5000);

    uint64_t enqueued = 0;
    uint64_t skipped = 0;
    int counts_rc = iems_app_runtime_tick_counters(s->runtime, APP_ID, &enqueued, &skipped);
    pipe_msg_t before_enable;
    int before_rc = read_app_point(s->hub, s->db, APP_ID, "q_target_kvar", &before_enable);

    /* Enable: the next ticks read grid_p and attempt the publish the manifest
     * declares but no points.publish grant covers. */
    char reason[160];
    int enable_rc = s->control.settings_set(s->control.ctx, APP_ID, "enable", "true", reason,
                                            sizeof(reason));
    tick_probe_t tick_probe = {.runtime = s->runtime, .base = enqueued};
    drain_until(&s->loop, ticks_grew, &tick_probe, 5000);
    /* Let the last queued ticks and their log frames reach the host. */
    for (int i = 0; i < 10; i++) {
        uv_run(&s->loop, UV_RUN_NOWAIT);
        usleep(10000);
    }

    uint64_t after_enqueued = 0;
    uint64_t after_skipped = 0;
    int after_counts_rc = iems_app_runtime_tick_counters(s->runtime, APP_ID, &after_enqueued,
                                                         &after_skipped);
    int running_after = iems_app_runtime_is_running(s->runtime, APP_ID);
    pipe_msg_t q_target;
    int publish_rc = read_app_point(s->hub, s->db, APP_ID, "q_target_kvar", &q_target);
    char *logs = restore_stdout(&cap);

    assert_int_equal(install_rc, 0);
    assert_int_equal(counts_rc, 0);
    assert_true(enqueued >= 10);
    /* A3 during the disabled phase: nothing published yet. */
    assert_int_not_equal(before_rc, 0);
    assert_int_equal(enable_rc, 0);
    /* The denied publish did not stop the app: it kept acking ticks. */
    assert_int_equal(after_counts_rc, 0);
    assert_true(after_enqueued >= enqueued + 3);
    assert_int_equal(running_after, 1);

    app_manifest_t manifest_state;
    assert_int_equal(edge_app_mgr_get_app(s->mgr, APP_ID, &manifest_state), 0);
    assert_int_equal(manifest_state.state, APP_STATE_RUNNING);

    assert_int_not_equal(publish_rc, 0);
    /* The host rejected the publish with the missing-grant code; the app
     * degraded to read-only but kept reading grid_p on every later tick. */
    const char *degrade =
        strstr(logs, "ems.reactive.stub: publish denied_not_granted, read-only");
    assert_non_null(degrade);
    assert_non_null(strstr(degrade, "ems.reactive.stub: grid_p=220.5"));
    free(logs);

    assert_int_equal(s->control.stop_app(s->control.ctx, APP_ID), 0);
    for (int waited = 0; waited < 5000 && iems_app_runtime_is_running(s->runtime, APP_ID);
         waited += 10) {
        uv_run(&s->loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    assert_int_equal(iems_app_runtime_is_running(s->runtime, APP_ID), 0);
}

static void child_write_isolation(int fd) {
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) _exit(10);

    uint32_t handle = 0;
    const char *access = NULL;
    const char *err = edge_app_point_resolve(sdk, "grid_p", &handle, &access);
    if (err || !access || handle != GRID_TAG || strcmp(access, "read") != 0) _exit(11);

    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = 1.0;
    sample.quality = "good";

    /* Writing a product point is a scope violation, not a missing grant. */
    err = edge_app_point_publish(sdk, GRID_TAG, &sample);
    if (!err || strcmp(err, "denied_scope") != 0) _exit(12);

    /* Another app's point resolves read-only and cannot be written. */
    handle = 0;
    access = NULL;
    err = edge_app_point_resolve(sdk, "app.other.value", &handle, &access);
    if (err || !access || strcmp(access, "read") != 0) _exit(13);
    err = edge_app_point_publish(sdk, handle, &sample);
    if (!err || strcmp(err, "denied_scope") != 0) _exit(14);

    /* Positive control: the manifest's own point is writable. */
    handle = 0;
    access = NULL;
    err = edge_app_point_resolve(sdk, "app.ems.q_target_kvar", &handle, &access);
    if (err || !access || strcmp(access, "publish") != 0) _exit(15);
    err = edge_app_point_publish(sdk, handle, &sample);
    if (err) _exit(16);

    edge_app_sdk_destroy(sdk);
    _exit(0);
}

static void test_write_isolation(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    char db_path[128];
    snprintf(db_path, sizeof(db_path), "/tmp/iems_reactive_iso_%d.db", (int)getpid());
    unlink(db_path);
    sqlite_config_t sqlite_cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &sqlite_cfg);
    assert_non_null(db);

    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(
                         raw,
                         "INSERT INTO app_registry(id, version, state) VALUES('ems','0.1.0',1);",
                         -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
    assert_int_equal(sqlite3_prepare_v2(
                         raw,
                         "INSERT INTO app_registry(id, version, state) VALUES('other','1.0.0',1);",
                         -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);

    app_point_spec_t own[3];
    memset(own, 0, sizeof(own));
    snprintf(own[0].name, sizeof(own[0].name), "q_target_kvar");
    own[0].type = APP_POINT_NUMBER;
    own[0].contract_version = 1;
    snprintf(own[1].name, sizeof(own[1].name), "strategy_status");
    own[1].type = APP_POINT_TEXT;
    own[1].contract_version = 1;
    snprintf(own[2].name, sizeof(own[2].name), "strategy_ts_ms");
    own[2].type = APP_POINT_INTEGER;
    own[2].contract_version = 1;
    char reason[160];
    assert_int_equal(app_points_sync(db, APP_ID, own, 3, reason, sizeof(reason)), 0);

    app_point_spec_t other;
    memset(&other, 0, sizeof(other));
    snprintf(other.name, sizeof(other.name), "value");
    other.type = APP_POINT_NUMBER;
    other.contract_version = 1;
    assert_int_equal(app_points_sync(db, OTHER_APP_ID, &other, 1, reason, sizeof(reason)), 0);

    /* Deliberately over-broad admin grant: the ownership check, not authz,
     * must still reject a write to another app's point. */
    grant_app(db, APP_ID, "points.publish",
              "[\"app.ems.q_target_kvar\",\"app.other.value\"]");

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "iems_reactive_iso_%d", (int)getpid());
    char shm_path[96];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", shm_name);
    shm_unlink(shm_path);
    assert_int_equal(datahub_init(hub, &loop, shm_name, 64, APP_BASE + 4096, NULL, 0, NULL, NULL,
                                  NULL),
                     0);

    iems_app_host_ctx_t ctx = {
        .app_id = APP_ID,
        .hub = hub,
        .db = db,
        .product_tags = kProductTags,
        .product_tag_count = 1,
        .app_base = APP_BASE,
    };
    app_host_ports_t ports;
    iems_app_host_ports_init(&ports, &ctx);

    int fds[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    app_host_server_t *server = app_host_server_create(&loop, fds[0], &ports);
    assert_non_null(server);

    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        child_write_isolation(fds[1]);
    }
    close(fds[1]);

    int status = -1;
    for (int waited = 0; waited < 5000; waited += 10) {
        uv_run(&loop, UV_RUN_NOWAIT);
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        usleep(10000);
    }
    if (status == -1) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    assert_true(status != -1);
    assert_true(WIFEXITED(status));
    assert_int_equal(WEXITSTATUS(status), 0);

    app_host_server_destroy(server);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    datahub_destroy(hub);
    free(hub);
    sqlite_svc_destroy(db);
    unlink(db_path);
    uv_walk(&loop, close_handle, NULL);
    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_install_start_tick_stop, setup_with_publish,
                                        teardown_scenario),
        cmocka_unit_test_setup_teardown(test_denied_publish_degrades_read_only, setup_read_only,
                                        teardown_scenario),
        cmocka_unit_test(test_write_isolation),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
