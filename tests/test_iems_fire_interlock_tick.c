extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

/**
 * @file test_iems_fire_interlock_tick.c
 * @brief D-51 tick wiring: v3 boolean fire inputs, immediate trip, fail-safe.
 */

#include <cmocka.h>
#include <dirent.h>
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uv.h>

#include "iems_app.h"
#include "iems_driver_adapter.h"
#include "iems_fire_safety_interlock.h"
#include "iems_node.h"
#include "pipe_msg.h"

#define STEP_MS 100u

static void tick_masks(iems_fire_safety_interlock_t *fire, uint64_t *now_ms, uint32_t valid,
                       uint32_t active) {
    iems_fire_inputs_t in = {.valid_mask = valid, .active_mask = active};
    *now_ms += STEP_MS;
    assert_int_equal(iems_fire_interlock_tick(fire, &in, *now_ms), 0);
}

static void test_tick_rejects_null_and_zero_time(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_inputs_t in = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL, .active_mask = 0};
    iems_fire_interlock_init(&fire);

    assert_int_equal(iems_fire_interlock_tick(NULL, &in, 100), -1);
    assert_int_equal(iems_fire_interlock_tick(&fire, NULL, 100), -1);
    assert_int_equal(iems_fire_interlock_tick(&fire, &in, 0), -1);
    assert_int_equal(fire.tick_count, 0u);
}

/* Fail-closed policy (replaces the old fail-open assertion): an incomplete
 * valid set is tolerated for IEMS_FIRE_UNAVAILABLE_MAX_TICKS ticks, then the
 * tick controller latches the PCS emergency stop. */
static void test_tick_all_inputs_unavailable_fails_closed(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (uint32_t i = 1; i <= IEMS_FIRE_UNAVAILABLE_MAX_TICKS; i++) {
        tick_masks(&fire, &now, 0, 0);
        assert_false(fire.is_pcs_emergency_stop);
        assert_int_equal(fire.unavailable_ticks, i);
    }
    tick_masks(&fire, &now, 0, 0);
    assert_true(fire.is_pcs_emergency_stop);
    assert_false(fire.is_gas_released);

    for (int i = 0; i < 396; i++) {
        tick_masks(&fire, &now, 0, 0);
        assert_true(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
    }
    assert_int_equal(fire.tick_count, 400u);
    assert_int_equal(fire.unavailable_ticks, 400u);
}

static void test_tick_stale_active_bits_cannot_trip(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    /* A stale true reading is not evidence: the valid bit is clear, so the
     * first 3 ticks cannot trip on active_mask; the 4th trips only via the
     * unavailable-sensor fail-closed policy. */
    for (uint32_t i = 1; i <= IEMS_FIRE_UNAVAILABLE_MAX_TICKS; i++) {
        tick_masks(&fire, &now, 0, IEMS_FIRE_INPUT_MASK_ALL);
        assert_false(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
    }
    for (int i = 0; i < 397; i++) {
        tick_masks(&fire, &now, 0, IEMS_FIRE_INPUT_MASK_ALL);
        assert_true(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
    }
    assert_int_equal(fire.unavailable_ticks, 400u);
}

static void test_tick_unavailable_recovers_on_full_valid_clear(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (uint32_t i = 1; i <= IEMS_FIRE_UNAVAILABLE_MAX_TICKS + 1; i++) {
        tick_masks(&fire, &now, 0, 0);
    }
    assert_true(fire.is_pcs_emergency_stop);
    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    assert_false(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.unavailable_ticks, 0u);
}

static void test_tick_does_not_auto_clear_stage2_or_gas_release(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    fire.current_stage = FIRE_STAGE_2_ALARM;
    fire.is_pcs_emergency_stop = true;
    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    assert_true(fire.is_pcs_emergency_stop);

    iems_fire_interlock_init(&fire);
    fire.is_gas_released = true;
    fire.is_pcs_emergency_stop = true;
    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    assert_true(fire.is_pcs_emergency_stop);
}

static void test_tick_all_valid_false_no_trip(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (int i = 0; i < 400; i++) {
        tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
        assert_false(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
    }
    assert_int_equal(fire.unavailable_ticks, 0u);
}

static void test_tick_any_valid_danger_trips_same_tick(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    /* LC10 temp, the highest input bit, is enough on its own. */
    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u << 19);
    assert_true(fire.is_pcs_emergency_stop);
    assert_false(fire.is_gas_released);
    assert_false(fire.is_hv_breaker_tripped);
    assert_false(fire.is_fire_damper_closed);
    assert_false(fire.is_ventilation_fan_on);
    assert_false(fire.is_sound_light_alarm);
    assert_int_equal(fire.unavailable_ticks, 0u);
}

static void test_tick_danger_gone_resets_trip(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
    assert_true(fire.is_pcs_emergency_stop);

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    assert_false(fire.is_pcs_emergency_stop);
    assert_false(fire.is_gas_released);
}

static void test_tick_never_sets_gas_released(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    for (int i = 0; i < 400; i++) {
        tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
        assert_true(fire.is_pcs_emergency_stop);
        assert_false(fire.is_gas_released);
        assert_false(fire.is_hv_breaker_tripped);
        assert_false(fire.is_fire_damper_closed);
        assert_false(fire.is_ventilation_fan_on);
        assert_false(fire.is_sound_light_alarm);
    }
}

static void test_tick_clock_regression_skips_without_trip_change(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    const uint64_t last = now;

    /* A regression carrying danger must not be evaluated. */
    iems_fire_inputs_t danger = {.valid_mask = IEMS_FIRE_INPUT_MASK_ALL,
                                 .active_mask = IEMS_FIRE_INPUT_MASK_ALL};
    assert_int_equal(iems_fire_interlock_tick(&fire, &danger, last), 0);
    assert_false(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.clock_regressions, 1u);

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
    assert_true(fire.is_pcs_emergency_stop);

    /* A regression while tripped leaves the trip unchanged. */
    const uint64_t tripped_at = now;
    assert_int_equal(iems_fire_interlock_tick(&fire, &danger, tripped_at - STEP_MS), 0);
    assert_true(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.clock_regressions, 2u);

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 0);
    assert_false(fire.is_pcs_emergency_stop);
}

static void test_tick_valid_danger_wins_over_missing_inputs(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, 0x1u, 0x1u);
    assert_true(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.unavailable_ticks, 1u);

    /* Sensor loss after the trip must not clear it (fail safe). */
    tick_masks(&fire, &now, 0, 0);
    assert_true(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.unavailable_ticks, 2u);
}

static void test_tick_unavailable_keeps_trip_latched(void **state) {
    (void)state;
    iems_fire_safety_interlock_t fire;
    iems_fire_interlock_init(&fire);
    uint64_t now = 0;

    tick_masks(&fire, &now, IEMS_FIRE_INPUT_MASK_ALL, 1u);
    assert_true(fire.is_pcs_emergency_stop);

    tick_masks(&fire, &now, 0, IEMS_FIRE_INPUT_MASK_ALL);
    assert_true(fire.is_pcs_emergency_stop);
    assert_int_equal(fire.unavailable_ticks, 1u);

}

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

static int write_text_file(const char *path, const char *text) {
    FILE *out = fopen(path, "wb");
    if (!out) return -1;
    const size_t len = strlen(text);
    const int rc = fwrite(text, 1, len, out) == len ? 0 : -1;
    fclose(out);
    return rc;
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

static void close_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static void on_stop_handle_close(uv_handle_t *handle) {
    free(handle);
}

typedef struct {
    iems_app_t *app;
    uint32_t min_ticks;
    bool require_emergency_stop;
    uint64_t deadline_ms;
} fire_tick_stop_watch_t;

static void stop_loop_on_fire_tick(uv_timer_t *timer) {
    fire_tick_stop_watch_t *watch = (fire_tick_stop_watch_t *)timer->data;
    iems_fire_safety_interlock_t *fire =
        iems_node_get_fire_safety(iems_app_get_node(watch->app));
    bool done = fire && fire->tick_count >= watch->min_ticks &&
                (!watch->require_emergency_stop || fire->is_pcs_emergency_stop);
    if (done || uv_now(timer->loop) >= watch->deadline_ms) uv_stop(timer->loop);
}

typedef struct {
    int calls;
    uint32_t tag_id;
    double value;
} fire_exec_t;

static int fire_fake_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                           const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    fire_exec_t *exec = ctx;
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

/* No EMS/PCS config means observe_host is NULL; the fire tick must still run. */
static void test_fire_tick_runs_without_observe_host(void **state) {
    (void)state;
    char root[] = "/tmp/iems_fire_noems_XXXXXX";
    assert_non_null(mkdtemp(root));
    char path[512];
    snprintf(path, sizeof(path), "%s/alarminfo", root);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN", root);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN/alarm_def.json", root);
    assert_int_equal(write_text_file(path, "{\"lang\":\"zh_CN\",\"vendor_models\":[]}"), 0);
    snprintf(path, sizeof(path), "%s/device_config.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", path), 0);
    snprintf(path, sizeof(path), "%s/port_config.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", path), 0);
    snprintf(path, sizeof(path), "%s/lc", root);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/lc/lc_cfg.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", path), 0);

    char appctl[512], ui[512], north[512];
    snprintf(appctl, sizeof(appctl), "%s/appctl.sock", root);
    snprintf(ui, sizeof(ui), "%s/ui.sock", root);
    snprintf(north, sizeof(north), "%s/north.sock", root);
    assert_int_equal(setenv("EDGEC_APPCTL_SOCK", appctl, 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(setenv("EDGE_UDS_SOCK", appctl, 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(setenv("IEMS_IEC104_HOST", "127.0.0.1", 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    assert_int_equal(setenv("IEMS_IEC104_PORT", "0", 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    char db[512], wal[512], snap[512], shm[64];
    snprintf(db, sizeof(db), "%s/iems.db", root);
    snprintf(wal, sizeof(wal), "%s/wal.log", root);
    snprintf(snap, sizeof(snap), "%s/snap.bin", root);
    snprintf(shm, sizeof(shm), "IEMS_FIRE_NOEMS_%d", (int)getpid());
    iems_app_config_t cfg = {
        .db_path = db,
        .shm_name = shm,
        .wal_path = wal,
        .snap_path = snap,
        .ui_sock = ui,
        .north_sock = north,
        .config_dir = root,
    };
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    assert_null(iems_app_get_observe(app));

    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);
    /* P0-2: fire input loss must issue SAFETY zero on the same fault edge. */
    iems_node_t *node = iems_app_get_node(app);
    fire_exec_t exec = {0};
    assert_int_equal(iems_node_set_execution_port(
                         node, (iems_execution_port_t){.ctx = &exec, .write_tag = fire_fake_write}),
                     0);
    assert_int_equal(iems_node_set_safety_route(node, 0, 7, "ModbusRTU"), 0);

    uv_update_time(&loop);
    fire_tick_stop_watch_t watch = {
        .app = app,
        .min_ticks = 20u,
        .require_emergency_stop = true,
        .deadline_ms = uv_now(&loop) + 5000u,
    };
    uv_timer_t *stop = malloc(sizeof(*stop));
    assert_non_null(stop);
    assert_int_equal(uv_timer_init(&loop, stop), 0);
    stop->data = &watch;
    assert_int_equal(uv_timer_start(stop, stop_loop_on_fire_tick, 25, 25), 0);
    uv_run(&loop, UV_RUN_DEFAULT);
    uv_close((uv_handle_t *)stop, on_stop_handle_close);
    uv_run(&loop, UV_RUN_NOWAIT);

    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(iems_app_get_node(app));
    assert_non_null(fire);
    assert_true(fire->tick_count >= 20u);
    /* No fire_input_tags configured: the tick fails closed instead of allowing
     * an unmonitored PCS to keep running. */
    assert_true(fire->is_pcs_emergency_stop);
    /* SAFETY zero was sent once on the unavailable edge (latched, no spam). */
    assert_int_equal(exec.calls, 1);
    assert_int_equal(exec.tag_id, IEMS_TAG_PCS_CONTROL);
    assert_float_equal(exec.value, 0.0, 1e-9);
    assert_false(iems_node_write_enabled(node));

    iems_app_destroy(app);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    uv_walk(&loop, close_handle, NULL);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    remove_tree(root);
}

static const uint32_t k_wired_fire_tags[IEMS_FIRE_INPUT_COUNT] = {
    7001, 7002, 7003, 7004, 7005, 7006, 7007, 7008, 7009, 7010,
    9001, 9002, 9003, 9004, 9005, 2001, 2002, 3001, 4001, 4002};

static void seed_wired_fire_tags(iems_app_t *app, uint32_t active_index) {
    const edge_latest_value_port_t *port =
        iems_node_get_latest_value_port(iems_app_get_node(app));
    assert_non_null(port);
    const uint64_t ts = uv_hrtime();
    for (uint32_t i = 0; i < IEMS_FIRE_INPUT_COUNT; i++) {
        pipe_msg_t msg;
        pipe_msg_init_scalar(&msg, k_wired_fire_tags[i], i == active_index ? 1.0 : 0.0, ts);
        assert_int_equal(port->write(port->ctx, &msg), 0);
    }
}

static void on_fire_danger(uv_timer_t *timer) {
    iems_app_t *app = (iems_app_t *)timer->data;
    seed_wired_fire_tags(app, 0u);
}

/* Item 2 regression: system_cfg.json fire_input_tags drive the live tick;
 * fresh all-clear inputs stay untripped and an active bit trips the PCS. */
static void test_fire_tick_reads_site_config_tags(void **state) {
    (void)state;
    char root[] = "/tmp/iems_fire_wired_XXXXXX";
    assert_non_null(mkdtemp(root));
    char path[512];
    snprintf(path, sizeof(path), "%s/alarminfo", root);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN", root);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN/alarm_def.json", root);
    assert_int_equal(write_text_file(path, "{\"lang\":\"zh_CN\",\"vendor_models\":[]}"), 0);
    snprintf(path, sizeof(path), "%s/device_config.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", path), 0);
    snprintf(path, sizeof(path), "%s/port_config.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", path), 0);
    snprintf(path, sizeof(path), "%s/lc", root);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/lc/lc_cfg.json", root);
    assert_int_equal(copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", path), 0);
    snprintf(path, sizeof(path), "%s/system_cfg.json", root);
    assert_int_equal(
        write_text_file(path,
                        "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":false,"
                        "\"fire_input_tags\":[7001,7002,7003,7004,7005,7006,7007,7008,7009,"
                        "7010,9001,9002,9003,9004,9005,2001,2002,3001,4001,4002]}"),
        0);

    char appctl[512], ui[512], north[512];
    snprintf(appctl, sizeof(appctl), "%s/appctl.sock", root);
    snprintf(ui, sizeof(ui), "%s/ui.sock", root);
    snprintf(north, sizeof(north), "%s/north.sock", root);
    assert_int_equal(setenv("EDGEC_APPCTL_SOCK", appctl, 1), 0);
    assert_int_equal(setenv("EDGE_UDS_SOCK", appctl, 1), 0);
    assert_int_equal(setenv("IEMS_IEC104_HOST", "127.0.0.1", 1), 0);
    assert_int_equal(setenv("IEMS_IEC104_PORT", "0", 1), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    char db[512], wal[512], snap[512], shm[64];
    snprintf(db, sizeof(db), "%s/iems.db", root);
    snprintf(wal, sizeof(wal), "%s/wal.log", root);
    snprintf(snap, sizeof(snap), "%s/snap.bin", root);
    snprintf(shm, sizeof(shm), "IEMS_FIRE_WIRED_%d", (int)getpid());
    iems_app_config_t cfg = {
        .db_path = db,
        .shm_name = shm,
        .wal_path = wal,
        .snap_path = snap,
        .ui_sock = ui,
        .north_sock = north,
        .config_dir = root,
    };
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);
    seed_wired_fire_tags(app, UINT32_MAX);

    uv_update_time(&loop);
    fire_tick_stop_watch_t watch = {
        .app = app,
        .min_ticks = 5u,
        .require_emergency_stop = true,
        .deadline_ms = uv_now(&loop) + 3000u,
    };
    uv_timer_t *danger = malloc(sizeof(*danger));
    uv_timer_t *stop = malloc(sizeof(*stop));
    assert_non_null(danger);
    assert_non_null(stop);
    assert_int_equal(uv_timer_init(&loop, danger), 0);
    danger->data = app;
    assert_int_equal(uv_timer_start(danger, on_fire_danger, 300, 0), 0);
    assert_int_equal(uv_timer_init(&loop, stop), 0);
    stop->data = &watch;
    assert_int_equal(uv_timer_start(stop, stop_loop_on_fire_tick, 25, 25), 0);
    uv_run(&loop, UV_RUN_DEFAULT);
    uv_close((uv_handle_t *)danger, on_stop_handle_close);
    uv_close((uv_handle_t *)stop, on_stop_handle_close);
    uv_run(&loop, UV_RUN_NOWAIT);

    iems_fire_safety_interlock_t *fire = iems_node_get_fire_safety(iems_app_get_node(app));
    assert_non_null(fire);
    assert_true(fire->tick_count >= 5u);
    assert_int_equal(fire->last_valid_mask, IEMS_FIRE_INPUT_MASK_ALL);
    assert_true(fire->is_pcs_emergency_stop);
    assert_false(iems_node_write_enabled(iems_app_get_node(app)));

    iems_app_destroy(app);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    uv_walk(&loop, close_handle, NULL);
    for (int i = 0; i < 500 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    remove_tree(root);
}

int main(void) {
    (void)iems_target_config_load(0, NULL, NULL, 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_tick_rejects_null_and_zero_time),
        cmocka_unit_test(test_tick_all_inputs_unavailable_fails_closed),
        cmocka_unit_test(test_tick_stale_active_bits_cannot_trip),
        cmocka_unit_test(test_tick_unavailable_recovers_on_full_valid_clear),
        cmocka_unit_test(test_tick_does_not_auto_clear_stage2_or_gas_release),
        cmocka_unit_test(test_tick_all_valid_false_no_trip),
        cmocka_unit_test(test_tick_any_valid_danger_trips_same_tick),
        cmocka_unit_test(test_tick_danger_gone_resets_trip),
        cmocka_unit_test(test_tick_never_sets_gas_released),
        cmocka_unit_test(test_tick_clock_regression_skips_without_trip_change),
        cmocka_unit_test(test_tick_valid_danger_wins_over_missing_inputs),
        cmocka_unit_test(test_tick_unavailable_keeps_trip_latched),
        cmocka_unit_test(test_fire_tick_runs_without_observe_host),
        cmocka_unit_test(test_fire_tick_reads_site_config_tags),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
