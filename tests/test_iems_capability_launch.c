/* G2: strict launch config parsing and startup old/shadow/new wiring.
 *
 * Expected values come from docs/evidence/IEMS-G2/spec.md (rules 1-2). A
 * missing launch.json is all old; only `new` allows downlink control. */

extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason,
                                                  unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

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

#include "edge_api.h"
#include "iems_app.h"
#include "iems_capability_launch.h"
#include "iems_node.h"

#ifndef IEMS_CONFIG_GOLDEN_DIR
#error "IEMS_CONFIG_GOLDEN_DIR must point at tools/migration/golden"
#endif

#define SENTINEL_COUNT 7u

static char g_root[256];
static int g_write_calls;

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

int __wrap_edge_api_write_tag_ex(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                                 uint32_t physical_tag_id, double value, const void *point_desc,
                                 size_t point_desc_len, legacy_on_complete_cb cb,
                                 void *user_data);
int __wrap_edge_api_write_tag_ex(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                                 uint32_t physical_tag_id, double value, const void *point_desc,
                                 size_t point_desc_len, legacy_on_complete_cb cb,
                                 void *user_data) {
    (void)api;
    (void)bus_id;
    (void)protocol;
    (void)slave_id;
    (void)physical_tag_id;
    (void)value;
    (void)point_desc;
    (void)point_desc_len;
    (void)cb;
    (void)user_data;
    g_write_calls++;
    return 0;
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
    FILE *file = fopen(path, "wb");
    if (!file) return -1;
    size_t len = strlen(text);
    int rc = fwrite(text, 1, len, file) == len ? 0 : -1;
    fclose(file);
    return rc;
}

static int launch_path(char *buf, size_t cap) {
    return snprintf(buf, cap, "%s/launch.json", g_root) < (int)cap ? 0 : -1;
}

static void write_launch(const char *json) {
    char path[300];
    assert_int_equal(launch_path(path, sizeof(path)), 0);
    assert_int_equal(write_text(path, json), 0);
}

/* Write-enabled site config: the new-state control path now needs write_enable
 * true in system_cfg.json (including the required fire input tag list). */
static void write_site_write_enabled(void) {
    char path[300];
    snprintf(path, sizeof(path), "%s/system_cfg.json", g_root);
    assert_int_equal(
        write_text(path,
                   "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":true,"
                   "\"bess_cabinet_count\":1,\"fire_input_tags\":[7001,7002,7003,7004,7005,"
                   "7006,7007,7008,7009,7010,9001,9002,9003,9004,9005,2001,2002,3001,4001,"
                   "4002]}"),
        0);
}

static int setup(void **state) {
    (void)state;
    snprintf(g_root, sizeof(g_root), "/tmp/g2_cap_launch_%d", (int)getpid());
    remove_tree(g_root);
    char lc[512];
    snprintf(lc, sizeof(lc), "%s/lc", g_root);
    if (mkdir(g_root, 0755) != 0 && errno != EEXIST) return -1;
    if (mkdir(lc, 0755) != 0 && errno != EEXIST) return -1;
    char dst[512];
    snprintf(dst, sizeof(dst), "%s/device_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/port_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/ems_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/ems/ems_cfg.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/lc/lc_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/alarminfo", g_root);
    if (mkdir(dst, 0755) != 0 && errno != EEXIST) return -1;
    snprintf(dst, sizeof(dst), "%s/alarminfo/zh_CN", g_root);
    if (mkdir(dst, 0755) != 0 && errno != EEXIST) return -1;
    snprintf(dst, sizeof(dst), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    if (write_text(dst, "{\"lang\":\"zh_CN\",\"vendor_models\":[]}") != 0) return -1;

    char appctl[300];
    snprintf(appctl, sizeof(appctl), "%s/appctl.sock", g_root);
    assert_int_equal(setenv("EDGEC_APPCTL_SOCK", appctl, 1), 0);
    assert_int_equal(setenv("EDGE_UDS_SOCK", appctl, 1), 0);
    assert_int_equal(setenv("IEMS_IEC104_HOST", "127.0.0.1", 1), 0);
    assert_int_equal(setenv("IEMS_IEC104_PORT", "0", 1), 0);
    assert_int_equal(unsetenv("OMNIS_BUS_0_DEV"), 0);
    (void)iems_target_config_load(0, NULL, NULL, 0);
    return 0;
}

static int teardown(void **state) {
    (void)state;
    remove_tree(g_root);
    return 0;
}

static iems_app_t *assemble_app(uv_loop_t *loop, const char *tag) {
    char db[300], wal[300], snap[300], ui[300], north[300], shm[64];
    snprintf(db, sizeof(db), "%s/%s.db", g_root, tag);
    snprintf(wal, sizeof(wal), "%s/%s_wal.log", g_root, tag);
    snprintf(snap, sizeof(snap), "%s/%s_snap.bin", g_root, tag);
    snprintf(ui, sizeof(ui), "%s/%s_ui.sock", g_root, tag);
    snprintf(north, sizeof(north), "%s/%s_north.sock", g_root, tag);
    snprintf(shm, sizeof(shm), "g2cap_%d_%s", (int)getpid(), tag);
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

static void test_missing_file_is_all_old(void **state) {
    (void)state;
    char path[300];
    assert_int_equal(launch_path(path, sizeof(path)), 0);
    unlink(path);

    iems_capability_launch_t launch;
    launch.count = SENTINEL_COUNT;
    char err[256];
    assert_int_equal(iems_capability_launch_load_dir(g_root, &launch, err, sizeof(err)), 0);
    assert_int_equal(launch.count, 0u);
    assert_int_equal(iems_capability_launch_state(&launch, IEMS_CAPABILITY_PCS_CONTROL),
                     IEMS_CAPABILITY_OLD);

    launch.count = SENTINEL_COUNT;
    assert_int_equal(iems_capability_launch_load_dir(NULL, &launch, err, sizeof(err)), 0);
    assert_int_equal(launch.count, 0u);
    assert_int_equal(iems_capability_launch_state(NULL, IEMS_CAPABILITY_PCS_CONTROL),
                     IEMS_CAPABILITY_OLD);
}

static void test_parses_states_and_g5_derived_flags(void **state) {
    (void)state;
    write_launch(
        "{\"schema\":\"iems-g5-launch/v1\",\"generated_at\":\"2026-12-12T00:00:00Z\","
        "\"mode\":\"shadow\","
        "\"services\":{\"old\":{\"enabled\":true,\"release_dir\":\"/tmp/a\"},"
        "\"new\":{\"enabled\":true,\"release_dir\":\"/tmp/b\"}},"
        "\"capabilities\":{"
        "\"pcs_control\":{\"state\":\"shadow\",\"authority\":\"old\","
        "\"old_write_enable\":true,\"new_write_enable\":false,\"new_read_only\":true},"
        "\"bms_aggregate\":{\"state\":\"old\"},"
        "\"soc_policy\":{\"state\":\"new\",\"authority\":\"new\","
        "\"old_write_enable\":false,\"new_write_enable\":true,\"new_read_only\":false}}}");
    iems_capability_launch_t launch;
    char err[256];
    assert_int_equal(iems_capability_launch_load_dir(g_root, &launch, err, sizeof(err)), 0);
    assert_int_equal(launch.count, 3u);
    assert_int_equal(iems_capability_launch_state(&launch, "pcs_control"), IEMS_CAPABILITY_SHADOW);
    assert_int_equal(iems_capability_launch_state(&launch, "bms_aggregate"), IEMS_CAPABILITY_OLD);
    assert_int_equal(iems_capability_launch_state(&launch, "soc_policy"), IEMS_CAPABILITY_NEW);
    assert_int_equal(iems_capability_launch_state(&launch, "unknown"), IEMS_CAPABILITY_OLD);
}

static void test_rejects_invalid_configs(void **state) {
    (void)state;
    static const char *const bad[] = {
        /* not one of the exact literals */
        "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{\"pcs_control\":"
        "{\"state\":\"NEW\"}}}",
        /* unknown top-level field */
        "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{\"pcs_control\":"
        "{\"state\":\"new\"}},\"extra\":1}",
        /* unknown capability field */
        "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{\"pcs_control\":"
        "{\"state\":\"new\",\"typo\":true}}}",
        /* derived flag disagrees with state */
        "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{\"pcs_control\":"
        "{\"state\":\"new\",\"new_write_enable\":false}}}",
        /* wrong schema */
        "{\"schema\":\"iems-g5-launch/v2\",\"capabilities\":{\"pcs_control\":"
        "{\"state\":\"new\"}}}",
        /* capabilities missing */
        "{\"schema\":\"iems-g5-launch/v1\"}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        write_launch(bad[i]);
        iems_capability_launch_t launch;
        launch.count = SENTINEL_COUNT;
        char err[256];
        assert_int_equal(iems_capability_launch_load_dir(g_root, &launch, err, sizeof(err)), -1);
        assert_int_equal(launch.count, SENTINEL_COUNT); /* untouched on failure */
        printf("reject %zu: %s\n", i, err);
    }
}

static void test_startup_state_and_coverage(void **state) {
    (void)state;
    write_launch(
        "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{"
        "\"pcs_control\":{\"state\":\"shadow\"},"
        "\"bms_aggregate\":{\"state\":\"old\"},"
        "\"soc_policy\":{\"state\":\"new\"}}}");
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "state");
    assert_non_null(app);
    assert_int_equal(iems_app_get_capability_state(app, IEMS_CAPABILITY_PCS_CONTROL),
                     IEMS_CAPABILITY_SHADOW);
    assert_int_equal(iems_app_get_capability_state(app, "bms_aggregate"), IEMS_CAPABILITY_OLD);
    assert_int_equal(iems_app_get_capability_state(app, "soc_policy"), IEMS_CAPABILITY_NEW);
    iems_capability_coverage_t cov = iems_app_get_capability_coverage(app);
    assert_int_equal(cov.total, 3u);
    assert_int_equal(cov.old_count, 1u);
    assert_int_equal(cov.shadow_count, 1u);
    assert_int_equal(cov.new_count, 1u);
    iems_app_destroy(app);
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* Rule 1: a present but invalid launch config aborts boot (fail-closed). */
static void test_invalid_launch_aborts_boot(void **state) {
    (void)state;
    write_launch(
        "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{\"pcs_control\":"
        "{\"state\":\"NEW\"}}}");
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    assert_null(assemble_app(&loop, "invalid"));
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* Rule 2: old and shadow deny before the execution port; new executes once. */
static void test_control_gate_three_paths(void **state) {
    (void)state;
    static const struct {
        const char *state;
        int expected_rc;
        int expected_writes;
    } cases[] = {
        {"old", IEMS_WRITE_DENIED_SHADOW, 0},
        {"shadow", IEMS_WRITE_DENIED_SHADOW, 0},
        {"new", 0, 1},
    };
    write_site_write_enabled();
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char json[220];
        snprintf(json, sizeof(json),
                 "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{\"pcs_control\":"
                 "{\"state\":\"%s\"}}}",
                 cases[i].state);
        write_launch(json);
        char tag[32];
        snprintf(tag, sizeof(tag), "gate%zu", i);
        char appctl[300];
        snprintf(appctl, sizeof(appctl), "%s/appctl_%zu.sock", g_root, i);
        assert_int_equal(setenv("EDGEC_APPCTL_SOCK", appctl, 1), 0);
        assert_int_equal(setenv("EDGE_UDS_SOCK", appctl, 1), 0);
        (void)iems_target_config_load(0, NULL, NULL, 0);
        iems_app_t *app = assemble_app(&loop, tag);
        assert_non_null(app);
        assert_int_equal(iems_app_get_capability_state(app, IEMS_CAPABILITY_PCS_CONTROL),
                         (iems_capability_state_t)(cases[i].state[0] == 'o'
                                                       ? IEMS_CAPABILITY_OLD
                                                       : cases[i].state[0] == 's'
                                                             ? IEMS_CAPABILITY_SHADOW
                                                             : IEMS_CAPABILITY_NEW));
        g_write_calls = 0;
        const int rc = iems_node_write_tag(iems_app_get_node(app), 0, 1, 0, 1003, 50.0, NULL,
                                           NULL, NULL);
        printf("state %s: rc=%d writes=%d\n", cases[i].state, rc, g_write_calls);
        assert_int_equal(rc, cases[i].expected_rc);
        assert_int_equal(g_write_calls, cases[i].expected_writes);
        iems_app_destroy(app);
    }
    assert_int_equal(uv_loop_close(&loop), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_missing_file_is_all_old, setup, teardown),
        cmocka_unit_test_setup_teardown(test_parses_states_and_g5_derived_flags, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rejects_invalid_configs, setup, teardown),
        cmocka_unit_test_setup_teardown(test_startup_state_and_coverage, setup, teardown),
        cmocka_unit_test_setup_teardown(test_invalid_launch_aborts_boot, setup, teardown),
        cmocka_unit_test_setup_teardown(test_control_gate_three_paths, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
