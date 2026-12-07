extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

/**
 * @file test_iems_alarm_startup.c
 * @brief P5-04a-1: IEMS assembly loads alarminfo/<lang>/alarm_def.json from
 *        the site config root. Missing, malformed, or unsupported-language
 *        input aborts assembly (fail closed).
 */

#include <cmocka.h>
#include <dirent.h>
#include <errno.h>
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

#include "iems_app.h"

#ifndef IEMS_CONFIG_GOLDEN_DIR
#error "IEMS_CONFIG_GOLDEN_DIR must point at tools/migration/golden"
#endif
#ifndef IEMS_ALARM_REAL_DIR
#error "IEMS_ALARM_REAL_DIR must point at tests/fixtures"
#endif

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
    FILE *file = fopen(path, "wb");
    if (!file) return -1;
    size_t len = strlen(text);
    int rc = fwrite(text, 1, len, file) == len ? 0 : -1;
    fclose(file);
    return rc;
}

static int make_dir(const char *path) {
    return mkdir(path, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static int setup(void **state) {
    (void)state;
    snprintf(g_root, sizeof(g_root), "/tmp/p5_04a1_alarm_%d", (int)getpid());
    remove_tree(g_root);
    char path[512];
    snprintf(path, sizeof(path), "%s/lc", g_root);
    if (make_dir(g_root) != 0 || make_dir(path) != 0) return -1;

    char dst[512];
    snprintf(dst, sizeof(dst), "%s/device_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/port_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/ems_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/ems/ems_cfg.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/lc/lc_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", dst) != 0) return -1;

    snprintf(path, sizeof(path), "%s/alarminfo", g_root);
    if (make_dir(path) != 0) return -1;
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN", g_root);
    if (make_dir(path) != 0) return -1;
    snprintf(path, sizeof(path), "%s/alarminfo/en_US", g_root);
    if (make_dir(path) != 0) return -1;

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
    return 0;
}

static int teardown(void **state) {
    (void)state;
    remove_tree(g_root);
    return 0;
}

static iems_app_t *assemble_app(uv_loop_t *loop, const char *tag, const char *alarm_lang) {
    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/%s.db", g_root, tag);
    snprintf(wal, sizeof(wal), "%s/%s_wal.log", g_root, tag);
    snprintf(snap, sizeof(snap), "%s/%s_snap.bin", g_root, tag);
    snprintf(ui, sizeof(ui), "%s/%s_ui.sock", g_root, tag);
    snprintf(north, sizeof(north), "%s/%s_north.sock", g_root, tag);
    snprintf(shm, sizeof(shm), "P504A1_%d_%s", (int)getpid(), tag);
    iems_app_config_t cfg = {
        .db_path = db,
        .shm_name = shm,
        .wal_path = wal,
        .snap_path = snap,
        .ui_sock = ui,
        .north_sock = north,
        .config_dir = g_root,
        .alarm_lang = alarm_lang,
    };
    return iems_app_assemble(loop, &cfg);
}

static void close_live_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static void close_loop(uv_loop_t *loop) {
    uv_walk(loop, close_live_handle, NULL);
    for (int i = 0; i < 200 && uv_loop_alive(loop); i++) uv_run(loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(loop), 0);
}

/* The product path aborts boot when the selected language has no readable
 * alarm_def.json. On the pre-change tree assemble ignores alarminfo and
 * returns an app, so this is the red assertion. */
static void test_startup_refuses_missing_alarm(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "missing", NULL);
    if (app) iems_app_destroy(app);
    close_loop(&loop);
    assert_null(app);
}

static void test_startup_refuses_bad_alarm(void **state) {
    (void)state;
    char path[512];
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    assert_int_equal(write_text(path, "{\"lang\":"), 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "bad", NULL);
    if (app) iems_app_destroy(app);
    close_loop(&loop);
    assert_null(app);
}

static void test_startup_refuses_unknown_language(void **state) {
    (void)state;
    char path[512];
    snprintf(path, sizeof(path), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    assert_int_equal(write_text(path, "{\"lang\":\"zh_CN\",\"vendor_models\":[]}"), 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "lang", "fr_FR");
    if (app) iems_app_destroy(app);
    close_loop(&loop);
    assert_null(app);
}

static void test_startup_loads_zh_cn_real_file(void **state) {
    (void)state;
    char dst[512];
    snprintf(dst, sizeof(dst), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    assert_int_equal(copy_file(IEMS_ALARM_REAL_DIR "/alarm_def.json", dst), 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "zhcn", NULL);
    assert_non_null(app);
    const iems_alarm_registry_t *reg = iems_app_get_alarm_registry(app);
    assert_non_null(reg);
    print_message("startup zh_CN: lang=%s defs=%u arena_used=%zu\n", reg->lang, reg->def_count,
                  reg->arena_used);
    assert_string_equal(reg->lang, "zh_CN");
    assert_int_equal(reg->def_count, 3821);
    iems_app_destroy(app);
    close_loop(&loop);
}

static void test_startup_loads_en_us_real_file(void **state) {
    (void)state;
    char dst[512];
    snprintf(dst, sizeof(dst), "%s/alarminfo/en_US/alarm_def.json", g_root);
    assert_int_equal(copy_file(IEMS_ALARM_REAL_DIR "/en_US/alarm_def.json", dst), 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = assemble_app(&loop, "enus", "en_US");
    assert_non_null(app);
    const iems_alarm_registry_t *reg = iems_app_get_alarm_registry(app);
    assert_non_null(reg);
    print_message("startup en_US: lang=%s defs=%u arena_used=%zu\n", reg->lang, reg->def_count,
                  reg->arena_used);
    assert_string_equal(reg->lang, "en_US");
    assert_int_equal(reg->def_count, 3705);
    iems_app_destroy(app);
    close_loop(&loop);
}

int main(void) {
    (void)iems_target_config_load(0, NULL, NULL, 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_startup_loads_zh_cn_real_file, setup, teardown),
        cmocka_unit_test_setup_teardown(test_startup_loads_en_us_real_file, setup, teardown),
        cmocka_unit_test_setup_teardown(test_startup_refuses_missing_alarm, setup, teardown),
        cmocka_unit_test_setup_teardown(test_startup_refuses_bad_alarm, setup, teardown),
        cmocka_unit_test_setup_teardown(test_startup_refuses_unknown_language, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
