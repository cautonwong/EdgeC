extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason,
                                                  unsigned long reason_size) {
    (void)argc;
    (void)argv;
    (void)reason;
    (void)reason_size;
    return 0;
}

/**
 * @file test_iems_app_observe_app.c
 * @brief P5-03b c10-observe: iems_app wiring, fail-closed boot and 8005 sentinel.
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
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <uv.h>

#include "datahub.h"
#include "iems_app.h"
#include "iems_app_observe.h"
#include "iems_driver_adapter.h"
#include "iems_microgrid_coordinator.h"
#include "iems_node.h"
#include "iems_strategy_host.h"
#include "pipe_msg.h"

#ifndef IEMS_CONFIG_GOLDEN_DIR
#error "IEMS_CONFIG_GOLDEN_DIR must point at tools/migration/golden"
#endif

#define SENTINEL_TAG 8005u
#define EPS 1e-9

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

static int write_text(const char *path, const char *text) {
    FILE *out = fopen(path, "wb");
    if (!out) return -1;
    size_t len = strlen(text);
    int rc = fwrite(text, 1, len, out) == len ? 0 : -1;
    fclose(out);
    return rc;
}

static int setup(void **state) {
    (void)state;
    snprintf(g_root, sizeof(g_root), "/tmp/iems_app_observe_%d", (int)getpid());
    remove_tree(g_root);
    char lc[512];
    snprintf(lc, sizeof(lc), "%s/lc", g_root);
    if (mkdir(g_root, 0755) != 0 || mkdir(lc, 0755) != 0) return -1;
    /* P5-04a-1: assembly also requires alarminfo/<lang>/alarm_def.json. */
    char alarminfo[512];
    snprintf(alarminfo, sizeof(alarminfo), "%s/alarminfo", g_root);
    if (mkdir(alarminfo, 0755) != 0 && errno != EEXIST) return -1;
    snprintf(alarminfo, sizeof(alarminfo), "%s/alarminfo/zh_CN", g_root);
    if (mkdir(alarminfo, 0755) != 0 && errno != EEXIST) return -1;
    snprintf(alarminfo, sizeof(alarminfo), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    return write_text(alarminfo, "{\"lang\":\"zh_CN\",\"vendor_models\":[]}");
}

static int teardown(void **state) {
    (void)state;
    remove_tree(g_root);
    return 0;
}

static int copy_golden_device_port(void) {
    char dst[512];
    snprintf(dst, sizeof(dst), "%s/device_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/port_config.json", g_root);
    return copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", dst);
}

static int copy_golden_ems_lc(void) {
    char dst[512];
    snprintf(dst, sizeof(dst), "%s/ems_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/ems/ems_cfg.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/lc/lc_cfg.json", g_root);
    return copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", dst);
}

static int write_ems(const char *text) {
    char path[512];
    snprintf(path, sizeof(path), "%s/ems_cfg.json", g_root);
    return write_text(path, text);
}

static void assert_app_soc_bounds(iems_app_t *app, double want_min, double want_max) {
    iems_microgrid_coordinator_t *coord = iems_node_get_coordinator(iems_app_get_node(app));
    assert_non_null(coord);
    double min = -1.0;
    double max = -1.0;
    assert_int_equal(iems_coordinator_get_soc_bounds(coord, &min, &max), 0);
    printf("c14 app bounds min=%.1f max=%.1f (want %.1f/%.1f)\n", min, max, want_min, want_max);
    assert_float_equal(min, want_min, EPS);
    assert_float_equal(max, want_max, EPS);
}

/* c17: the app writes the loaded power keys into the one coordinator envelope
 * and mirrors the PCS pair into the controller (hardware capped, counted). */
static void assert_app_power_envelope(iems_app_t *app, iems_power_envelope_t want,
                                      uint32_t want_clamps) {
    iems_node_t *node = iems_app_get_node(app);
    iems_microgrid_coordinator_t *coord = iems_node_get_coordinator(node);
    iems_pcs_controller_t *pcs = iems_node_get_pcs(node);
    iems_power_envelope_t got = {0};
    assert_int_equal(iems_coordinator_get_power_envelope(coord, &got), 0);
    printf(
        "c17 app envelope %.1f/%.1f/%.1f pcs %.1f/%.1f (want %.1f/%.1f/%.1f pcs %.1f/%.1f, "
        "controller %.1f/%.1f clamps=%u)\n",
        got.transformer_kva, got.demand_limit_kw, got.anti_reverse_kw, got.pcs_charge_max_kw,
        got.pcs_discharge_max_kw, want.transformer_kva, want.demand_limit_kw, want.anti_reverse_kw,
        want.pcs_charge_max_kw, want.pcs_discharge_max_kw, pcs->max_charge_kw,
        pcs->max_discharge_kw, (unsigned)pcs->hardware_clamp_count);
    assert_float_equal(got.transformer_kva, want.transformer_kva, EPS);
    assert_float_equal(got.demand_limit_kw, want.demand_limit_kw, EPS);
    assert_float_equal(got.anti_reverse_kw, want.anti_reverse_kw, EPS);
    assert_float_equal(got.pcs_charge_max_kw, want.pcs_charge_max_kw, EPS);
    assert_float_equal(got.pcs_discharge_max_kw, want.pcs_discharge_max_kw, EPS);
    /* Config within the 500 kW node rating reaches the controller unchanged;
     * above it the controller clamps and counts. */
    double want_charge = want.pcs_charge_max_kw > 500.0 ? 500.0 : want.pcs_charge_max_kw;
    double want_discharge = want.pcs_discharge_max_kw > 500.0 ? 500.0 : want.pcs_discharge_max_kw;
    assert_float_equal(pcs->max_charge_kw, want_charge, EPS);
    assert_float_equal(pcs->max_discharge_kw, want_discharge, EPS);
    assert_int_equal(pcs->hardware_clamp_count, want_clamps);
}

static void set_app_env(void) {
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
}

static iems_app_t *assemble_root(uv_loop_t *loop, const char *tag) {
    char db[300], wal[300], snap[300], ui[300], north[300], shm[64];
    snprintf(db, sizeof(db), "%s/%s.db", g_root, tag);
    snprintf(wal, sizeof(wal), "%s/%s_wal.log", g_root, tag);
    snprintf(snap, sizeof(snap), "%s/%s_snap.bin", g_root, tag);
    snprintf(ui, sizeof(ui), "%s/ui.sock", g_root);
    snprintf(north, sizeof(north), "%s/north.sock", g_root);
    snprintf(shm, sizeof(shm), "IEMS_OBS_%d_%s", (int)getpid(), tag);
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

static void close_live_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static void close_loop(uv_loop_t *loop) {
    uv_walk(loop, close_live_handle, NULL);
    for (int i = 0; i < 500 && uv_loop_alive(loop); i++) uv_run(loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(loop), 0);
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

/* The observe log line goes to stdout through edge_log_out, so the only way
 * to observe the app's 1 s log gate is to capture the fds for the run. */
typedef struct {
    char path[512];
    int fd;
    int saved_stdout;
    int saved_stderr;
} log_capture_t;

static void capture_begin(log_capture_t *cap) {
    snprintf(cap->path, sizeof(cap->path), "%s/observe.log", g_root);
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

typedef struct {
    int residual;
    int active_100ms_timers;
} walk_count_t;

static void inspect_handle(uv_handle_t *handle, void *arg) {
    walk_count_t *counts = (walk_count_t *)arg;
    counts->residual++;
    if (handle->type == UV_TIMER && uv_is_active(handle) &&
        uv_timer_get_repeat((const uv_timer_t *)handle) == 100u) {
        counts->active_100ms_timers++;
    }
}

static void test_a8_app_assembly_zero_write_sentinel(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(copy_golden_ems_lc(), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "sentinel");
    assert_non_null(app);
    /* The golden ems carries SOCmax=90/SOCmin=10, so boot moves the
     * coordinator from its 10/95 defaults to 10/90. */
    assert_app_soc_bounds(app, 10.0, 90.0);
    const iems_observe_ctx_t *obs = iems_app_get_observe(app);
    assert_non_null(obs);
    /* C2a: the composition root injects the empty producer, so the default
     * boot keeps the p_ev 0 placeholder and the online flags true. */
    assert_true(obs->ev_port.read_ev_power == NULL);
    assert_true(obs->ev_port.read_pcs == NULL);

    datahub_t *hub = iems_node_get_datahub(iems_app_get_node(app));
    assert_non_null(hub);
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(iems_app_get_node(app));
    assert_non_null(port);
    pipe_msg_t sentinel;
    pipe_msg_init_scalar(&sentinel, SENTINEL_TAG, 321.5, uv_hrtime());
    assert_int_equal(port->write(port->ctx, &sentinel), 0);
    /* The golden buses are not connected in this test, so seed the six
     * samples the beat reads; uv_hrtime and sched_mono_now share one clock. */
    const uint32_t tags[6] = {1003u, 8001u, 4003u, 4001u, 1005u, 1006u};
    const double values[6] = {10000.0, 2000.0, -3.0, 50.0, 3.0, 10.44};
    for (size_t i = 0; i < 6u; i++) {
        pipe_msg_t sample;
        pipe_msg_init_scalar(&sample, tags[i], values[i], uv_hrtime());
        assert_int_equal(port->write(port->ctx, &sample), 0);
    }
    pipe_msg_t before, after;
    assert_int_equal(port->read(port->ctx, SENTINEL_TAG, &before), 0);

    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);
    /* Two beats are the minimum that makes the 1 s gate observable: with the
     * gate, one line; without it, one line per beat. */
    log_capture_t capture;
    capture_begin(&capture);
    for (int i = 0; i < 20 && obs->counters.ticks < 2u; i++) run_loop_for(&loop, 50);
    char *observed = capture_end(&capture);
    assert_true(obs->counters.ticks >= 2);
    assert_int_equal(marker_count(observed, "[IEMS-OBSERVE]"), 1);
    const char *line = strstr(observed, "[IEMS-OBSERVE]");
    assert_non_null(line);
    const char *fields = strstr(line, "grid=");
    assert_non_null(fields);
    double grid = 0.0, pv = 0.0, batt = 0.0, soc = 0.0, q = 0.0, s = 0.0, pf = 0.0;
    assert_int_equal(sscanf(fields, "grid=%lf pv=%lf batt=%lf soc=%lf q=%lf s=%lf pf=%lf", &grid,
                            &pv, &batt, &soc, &q, &s, &pf),
                     7);
    assert_float_equal(grid, 10.0, EPS);
    assert_float_equal(pv, 2.0, EPS);
    assert_float_equal(batt, -3.0, EPS);
    assert_float_equal(soc, 50.0, EPS);
    assert_double_equal(q, 3.0, EPS);
    assert_double_equal(s, 10.44, EPS);
    /* The log prints three decimals, so the check carries the log precision. */
    assert_double_equal(pf, 10.0 / 10.44, 1e-3);
    assert_non_null(strstr(line, "p_ev=0.000"));
    free(observed);

    assert_true(obs->counters.sample_ok >= 1);
    assert_int_equal(obs->counters.host_rejected, 0);
    assert_int_equal(obs->counters.ticks, obs->counters.sample_ok + obs->counters.sample_invalid);
    assert_int_equal(port->read(port->ctx, SENTINEL_TAG, &after), 0);
    assert_memory_equal(&before, &after, sizeof(before));
    printf(
        "A8 ticks=%llu sample_ok=%llu sample_invalid=%llu host_rejected=%llu logs=%llu; "
        "8005 before=%.3f after=%.3f bytes_equal=%d\n",
        (unsigned long long)obs->counters.ticks, (unsigned long long)obs->counters.sample_ok,
        (unsigned long long)obs->counters.sample_invalid,
        (unsigned long long)obs->counters.host_rejected, (unsigned long long)obs->counters.logs,
        before.payload.val.f, after.payload.val.f,
        (int)(memcmp(&before, &after, sizeof(before)) == 0));

    iems_app_destroy(app);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    walk_count_t counts = {0};
    uv_walk(&loop, inspect_handle, &counts);
    assert_int_equal(counts.active_100ms_timers, 0);
    printf(
        "A8 residual handles after destroy=%d (pre-existing app/subsystem), active 100ms "
        "timers=0\n",
        counts.residual);
    close_loop(&loop);
}

static void test_a9_bad_ems_refuses_boot(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/ems_cfg.json", g_root);
    assert_int_equal(write_text(path, "{\"schema_version\":\"1.0.0\",\"Nope\":1}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "badems");
    assert_null(app);
    close_loop(&loop);
    printf("A9 bad ems: assemble NULL\n");
}

static void test_a9_host_create_failure_leaves_no_host(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(copy_golden_ems_lc(), 0);
    set_app_env();

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_host_storage_t storage;
    iems_strategy_host_config_t hc = {.coord = &coord};
    iems_strategy_host_t *owner = iems_strategy_host_create_in(&storage, &hc, NULL);
    assert_non_null(owner);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "ownerbusy");
    assert_null(app);

    iems_strategy_host_destroy(owner);
    iems_strategy_host_t *again = iems_strategy_host_create_in(&storage, &hc, NULL);
    assert_non_null(again); /* the failed assembly leaked no host */
    iems_strategy_host_destroy(again);
    close_loop(&loop);
    printf("A9 host create failure: assemble NULL, singleton released\n");
}

/* A9: a missing ems file disables observe instead of faking a zero config. */
static void test_a9_ems_absent_disables_observe(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "absent");
    assert_non_null(app);
    assert_null(iems_app_get_observe(app));
    assert_app_soc_bounds(app, 10.0, 95.0);
    iems_app_destroy(app);
    close_loop(&loop);
    printf("A9 ems absent: boot OK, observe getter NULL, bounds 10/95\n");
}

static void test_c14_app_both_keys(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"SOCmax\":80,\"SOCmin\":20}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c14both");
    assert_non_null(app);
    assert_app_soc_bounds(app, 20.0, 80.0);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c14_app_absent_keys_keep_defaults(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\"}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c14absent");
    assert_non_null(app);
    assert_app_soc_bounds(app, 10.0, 95.0);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c14_app_only_min(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"SOCmin\":5}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c14min");
    assert_non_null(app);
    assert_app_soc_bounds(app, 5.0, 95.0);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c14_app_only_max(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"SOCmax\":90}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c14max");
    assert_non_null(app);
    assert_app_soc_bounds(app, 10.0, 90.0);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c14_app_explicit_zero(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"SOCmax\":100,\"SOCmin\":0}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c14zero");
    assert_non_null(app);
    /* W2-03: v3's 0/100 endpoints clamp to the policy soft defaults. */
    assert_app_soc_bounds(app, 10.0, 95.0);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c14_app_invalid_bounds_refuse_boot(void **state) {
    (void)state;
    const char *cases[] = {
        "{\"schema_version\":\"1.0.0\",\"SOCmin\":90,\"SOCmax\":10}",
        "{\"schema_version\":\"1.0.0\",\"SOCmin\":-1}",
        "{\"schema_version\":\"1.0.0\",\"SOCmax\":101}",
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        assert_int_equal(copy_golden_device_port(), 0);
        assert_int_equal(write_ems(cases[i]), 0);
        set_app_env();
        char tag[32];
        snprintf(tag, sizeof(tag), "c14bad%zu", i);
        uv_loop_t loop;
        assert_int_equal(uv_loop_init(&loop), 0);
        iems_app_t *app = assemble_root(&loop, tag);
        assert_null(app);
        close_loop(&loop);
        printf("c14 A6 invalid[%zu]: assemble NULL\n", i);
    }
}

static void test_c17_app_golden_envelope(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(copy_golden_ems_lc(), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c17golden");
    assert_non_null(app);
    /* Pmlmax*K1/100 = 800*90/100 = 720; A1: the golden's cab_power 80 x 5
     * cabinets derives PcsRatingKw=400, so the startup PCS pair is 400/400. */
    assert_app_power_envelope(app, (iems_power_envelope_t){800.0, 720.0, 5.0, 400.0, 400.0}, 0u);
    iems_app_destroy(app);
    close_loop(&loop);
}

/* A1: 额定来自 typed ems 的 PcsRatingKw，不是 app 侧 500 字面量。 */
static void test_a1_app_rating_from_config(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"PcsRatingKw\":420}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "a1rating");
    assert_non_null(app);
    iems_pcs_controller_t *pcs = iems_node_get_pcs(iems_app_get_node(app));
    assert_float_equal(pcs->hardware_max_charge_kw, 420.0, EPS);
    assert_float_equal(pcs->hardware_max_discharge_kw, 420.0, EPS);
    assert_int_equal(pcs->hardware_clamp_count, 0u);
    iems_app_destroy(app);
    close_loop(&loop);
}

/* A1: 额定超过 8005 合同 max 时 boot 显式夹到 500 并计数，不拒绝启动。 */
static void test_a1_app_rating_capped_at_8005_max(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"PcsRatingKw\":600}"), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "a1cap");
    assert_non_null(app);
    iems_pcs_controller_t *pcs = iems_node_get_pcs(iems_app_get_node(app));
    assert_float_equal(pcs->hardware_max_charge_kw, 500.0, EPS);
    assert_float_equal(pcs->hardware_max_discharge_kw, 500.0, EPS);
    assert_int_equal(pcs->hardware_clamp_count, 1u);
    iems_app_destroy(app);
    close_loop(&loop);
}

/* The v3 site config: Pmlmax=1000, K1=100, Pset=5, SOC 95/5. The stale EdgeC
 * 630/500/5 must not survive; the PCS pair stays at the 500 kW hardware
 * rating because the site config does not set the two PCS keys. */
static void test_c17_app_v3_site_config(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"Pmlmax\":1000,"
                               "\"K1\":100,\"Pset\":5,\"SOCmax\":95,\"SOCmin\":5}"),
                     0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c17site");
    assert_non_null(app);
    assert_app_power_envelope(app, (iems_power_envelope_t){1000.0, 1000.0, 5.0, 500.0, 500.0}, 0u);
    assert_app_soc_bounds(app, 5.0, 95.0);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c17_app_absent_keeps_startup(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c17absent");
    assert_non_null(app);
    assert_app_power_envelope(app, (iems_power_envelope_t){630.0, 500.0, 5.0, 500.0, 500.0}, 0u);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c17_app_configured_pcs_limits(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"Pmlmax\":800,"
                               "\"K1\":90,\"Pset\":5,\"chargeMaxPower\":300,"
                               "\"dischargeMaxPower\":400}"),
                     0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c17pcs");
    assert_non_null(app);
    assert_app_power_envelope(app, (iems_power_envelope_t){800.0, 720.0, 5.0, 300.0, 400.0}, 0u);
    iems_app_destroy(app);
    close_loop(&loop);
}

/* Configured 800/700 exceeds the app's 500 kW hardware rating: boot succeeds,
 * the controller clamps both directions and counts them. */
static void test_c17_app_above_hardware_clamps(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"chargeMaxPower\":800,"
                               "\"dischargeMaxPower\":700}"),
                     0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c17clamp");
    assert_non_null(app);
    assert_app_power_envelope(app, (iems_power_envelope_t){630.0, 500.0, 5.0, 800.0, 700.0}, 2u);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c17_app_explicit_zero_pcs(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(write_ems("{\"schema_version\":\"1.0.0\",\"chargeMaxPower\":0,"
                               "\"dischargeMaxPower\":0}"),
                     0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "c17zero");
    assert_non_null(app);
    assert_app_power_envelope(app, (iems_power_envelope_t){630.0, 500.0, 5.0, 0.0, 0.0}, 0u);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_c17_app_invalid_power_refuses_boot(void **state) {
    (void)state;
    const char *cases[] = {
        "{\"schema_version\":\"1.0.0\",\"Pmlmax\":0}",
        "{\"schema_version\":\"1.0.0\",\"K1\":101}",
        "{\"schema_version\":\"1.0.0\",\"chargeMaxPower\":-1}",
        "{\"schema_version\":\"1.0.0\",\"MaxDemand\":-1}",
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        assert_int_equal(copy_golden_device_port(), 0);
        assert_int_equal(write_ems(cases[i]), 0);
        set_app_env();
        char tag[32];
        snprintf(tag, sizeof(tag), "c17bad%zu", i);
        uv_loop_t loop;
        assert_int_equal(uv_loop_init(&loop), 0);
        iems_app_t *app = assemble_root(&loop, tag);
        assert_null(app);
        close_loop(&loop);
        printf("c17 invalid[%zu]: assemble NULL\n", i);
    }
}

/* P0-2: when observe samples go stale the same beat must issue SAFETY 0 and
 * close the write gate, latched on the edge (no per-beat resend). */
typedef struct {
    int calls;
    uint32_t tag_id;
    double value;
} obs_exec_t;

static int obs_fake_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                          const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    obs_exec_t *exec = ctx;
    (void)bus_id;
    (void)slave_id;
    (void)proto;
    (void)on_done;
    (void)on_done_user;
    exec->calls++;
    exec->tag_id = tag_id;
    exec->value = value;
    return 0;
}

static const uint32_t k_observe_fire_tags[IEMS_FIRE_INPUT_COUNT] = {
    7001, 7002, 7003, 7004, 7005, 7006, 7007, 7008, 7009, 7010,
    9001, 9002, 9003, 9004, 9005, 2001, 2002, 3001, 1001, 1002};

static void seed_observe_fire_tags(iems_app_t *app) {
    const edge_latest_value_port_t *port =
        iems_node_get_latest_value_port(iems_app_get_node(app));
    assert_non_null(port);
    const uint64_t ts = uv_hrtime();
    for (uint32_t i = 0; i < IEMS_FIRE_INPUT_COUNT; i++) {
        pipe_msg_t msg;
        pipe_msg_init_scalar(&msg, k_observe_fire_tags[i], 0.0, ts);
        assert_int_equal(port->write(port->ctx, &msg), 0);
    }
}

static void test_observe_sample_expiry_issues_safety_zero(void **state) {
    (void)state;
    assert_int_equal(copy_golden_device_port(), 0);
    assert_int_equal(copy_golden_ems_lc(), 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/system_cfg.json", g_root);
    assert_int_equal(
        write_text(path,
                   "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":false,"
                   "\"fire_input_tags\":[7001,7002,7003,7004,7005,7006,7007,7008,7009,"
                   "7010,9001,9002,9003,9004,9005,2001,2002,3001,1001,1002]}"),
        0);
    set_app_env();

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_root(&loop, "obsstale");
    assert_non_null(app);
    iems_node_t *node = iems_app_get_node(app);
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(node);
    assert_non_null(port);
    const uint32_t tags[6] = {1003u, 8001u, 4003u, 4001u, 1005u, 1006u};
    const double values[6] = {10000.0, 2000.0, -3.0, 50.0, 3.0, 10.44};
    for (size_t i = 0; i < 6u; i++) {
        pipe_msg_t sample;
        pipe_msg_init_scalar(&sample, tags[i], values[i], uv_hrtime());
        assert_int_equal(port->write(port->ctx, &sample), 0);
    }
    seed_observe_fire_tags(app);

    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);
    const iems_observe_ctx_t *obs = iems_app_get_observe(app);
    assert_non_null(obs);
    obs_exec_t exec = {0};
    assert_int_equal(iems_node_set_execution_port(
                         node, (iems_execution_port_t){.ctx = &exec, .write_tag = obs_fake_write}),
                     0);
    assert_int_equal(iems_node_set_safety_route(node, 0, 7, "ModbusRTU"), 0);

    uint64_t deadline = uv_now(&loop) + 6000u;
    while (obs->counters.sample_invalid == 0u && uv_now(&loop) < deadline) {
        seed_observe_fire_tags(app);
        run_loop_for(&loop, 100);
    }
    assert_true(obs->counters.sample_ok >= 1u);
    assert_true(obs->counters.sample_invalid >= 1u);
    assert_true(exec.calls >= 1);
    assert_int_equal(exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(exec.value, 0.0, 1e-9);
    assert_false(iems_node_write_enabled(node));

    /* Edge-latched: a further invalid beat must not resend SAFETY 0. */
    const int calls_at_trip = exec.calls;
    seed_observe_fire_tags(app);
    run_loop_for(&loop, 200);
    assert_int_equal(exec.calls, calls_at_trip);

    iems_app_destroy(app);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    close_loop(&loop);
}

int main(void) {
    (void)iems_target_config_load(0, NULL, NULL, 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_a8_app_assembly_zero_write_sentinel, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a9_bad_ems_refuses_boot, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a9_host_create_failure_leaves_no_host, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_a9_ems_absent_disables_observe, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c14_app_both_keys, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c14_app_absent_keys_keep_defaults, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c14_app_only_min, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c14_app_only_max, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c14_app_explicit_zero, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c14_app_invalid_bounds_refuse_boot, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c17_app_golden_envelope, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a1_app_rating_from_config, setup, teardown),
        cmocka_unit_test_setup_teardown(test_a1_app_rating_capped_at_8005_max, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c17_app_v3_site_config, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c17_app_absent_keeps_startup, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c17_app_configured_pcs_limits, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c17_app_above_hardware_clamps, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c17_app_explicit_zero_pcs, setup, teardown),
        cmocka_unit_test_setup_teardown(test_c17_app_invalid_power_refuses_boot, setup, teardown),
        cmocka_unit_test_setup_teardown(test_observe_sample_expiry_issues_safety_zero, setup,
                                        teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
