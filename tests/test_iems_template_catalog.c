/* IEMS-EDGEC-DIDO-ALARM stage 1: template-backed point catalog. */

#define _GNU_SOURCE

#include <cmocka.h>
#include <errno.h>
#include <ftw.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "iems_config_loader.h"
#include "iems_driver_adapter.h"
#include "iems_point_model.h"
#include "iems_template_catalog.h"

#define TMP_PREFIX "/tmp/iems_template_catalog_XXXXXX"
#define TEMPLATE_JSON_MAX 131072u

static const char *k_port_json =
    "{\"schema_version\":\"1.0.0\",\"dev_cfg\":{"
    "\"lan\":{\"attr\":[{\"ip\":\"10.0.0.1\"}]},"
    "\"uart\":{\"attr\":[{\"name\":\"RS485_1\","
    "\"baud\":9600,\"data_bit\":8,\"stop_bit\":1,\"parity\":\"N\"}]}}}";

static const char *k_dido_device_json =
    "{\"schema_version\":\"1.0.0\",\"dev_class\":[{\"type\":\"OTHERS\",\"devs\":[{\"no\":\"DIDO\","
    "\"name\":\"dido\",\"channel\":\"RS485_1\",\"template\":\"DIDO.json\","
    "\"protocol\":\"modbus_rtu\",\"addr\":\"1\"}]}]}";

static iems_config_file_source_t g_file_source;
static iems_template_catalog_t g_catalog;
static char g_template_buf[TEMPLATE_JSON_MAX];

/* ------------------------------------------------------------------ */
/* Temp tree helpers                                                  */
/* ------------------------------------------------------------------ */

static int _remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static void _rm_tree(const char *path) {
    if (path && path[0]) nftw(path, _remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

static void _make_root(char *root, size_t cap) {
    char template[] = TMP_PREFIX;
    assert_non_null(mkdtemp(template));
    snprintf(root, cap, "%s", template);
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/template", root);
    assert_int_equal(mkdir(dir, 0700), 0);
}

static void _write_file(const char *root, const char *rel, const char *content) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", root, rel);
    FILE *file = fopen(path, "wb");
    assert_non_null(file);
    size_t len = strlen(content);
    assert_int_equal(fwrite(content, 1, len, file), len);
    assert_int_equal(fclose(file), 0);
}

static size_t _append(char *buf, size_t cap, size_t used, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf + used, cap - used, fmt, args);
    va_end(args);
    assert_true(n > 0);
    assert_true(used + (size_t)n < cap);
    return used + (size_t)n;
}

/* Reg0..Reg<count-1>, all unknown to the static name table. */
static void _build_reg_template(char *buf, size_t cap, int count) {
    size_t used = 0;
    used = _append(buf, cap, used, "{\"info\":{\"protocol\":[\"modbus_tcp\"]},\"read_reg\":[");
    for (int i = 0; i < count; i++) {
        used = _append(buf, cap, used,
                       "%s{\"tag\":\"Reg%d\",\"name\":\"Reg%d\",\"property\":\"realdata\","
                       "\"scale\":1,\"prot\":[1,\"0x%02x\",\"bool\",\"A\",0,1,0]}",
                       i ? "," : "", i, i, 0x80 + i);
    }
    _append(buf, cap, used, "]}");
}

static const iems_config_point_catalog_t *_catalog_for_root(const char *root) {
    iems_config_file_source_init(&g_file_source, root);
    iems_config_source_t source = iems_config_file_source_port(&g_file_source);
    iems_template_catalog_init(&g_catalog, &source);
    return iems_template_catalog_port(&g_catalog);
}

static int _list_points(const iems_config_point_catalog_t *catalog, uint16_t device_id,
                        const char *template_name, iems_config_point_t *out, size_t cap, char *err,
                        size_t err_size) {
    err[0] = '\0';
    return catalog->list_points(catalog->ctx, device_id, "ModbusTCP", template_name, out, cap, err,
                                err_size);
}

/* ------------------------------------------------------------------ */
/* Catalog tests                                                      */
/* ------------------------------------------------------------------ */

static void test_reg_points_get_reserved_tags(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    _build_reg_template(g_template_buf, sizeof(g_template_buf), 10);
    _write_file(root, "template/DIDO.json", g_template_buf);
    const iems_config_point_catalog_t *catalog = _catalog_for_root(root);

    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];
    int count = _list_points(catalog, 5, "DIDO.json", out, 16, err, sizeof(err));
    _rm_tree(root);

    assert_int_equal(count, 10);
    assert_string_equal(err, "");
    for (int i = 0; i < 10; i++) {
        char name[16];
        snprintf(name, sizeof(name), "Reg%d", i);
        assert_int_equal(out[i].tag_id, 0x00010000u + 5u * 16u + (uint32_t)i);
        assert_int_equal(out[i].dense_idx, i);
        assert_int_equal(out[i].native_id, 0x80u + (uint32_t)i);
        assert_true(fabs(out[i].scale - 1.0) < 1e-9);
        assert_string_equal(out[i].name, name);
    }
}

static void test_template_trimmed_to_sixteen(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    _build_reg_template(g_template_buf, sizeof(g_template_buf), 20);
    _write_file(root, "template/DIDO.json", g_template_buf);
    const iems_config_point_catalog_t *catalog = _catalog_for_root(root);

    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];
    int count = _list_points(catalog, 3, "DIDO.json", out, 16, err, sizeof(err));
    _rm_tree(root);

    assert_int_equal(count, 16);
    assert_string_equal(err, "");
    for (int i = 0; i < 16; i++) {
        char name[16];
        snprintf(name, sizeof(name), "Reg%d", i);
        assert_int_equal(out[i].tag_id, IEMS_TEMPLATE_TAG_ID(3, (uint32_t)i));
        assert_int_equal(out[i].dense_idx, i);
        assert_string_equal(out[i].name, name);
    }
}

static void test_static_tag_reuse_and_slot_skip(void **state) {
    (void)state;
    static const char *template_json =
        "{\"info\":{\"protocol\":[\"modbus_tcp\"]},\"read_reg\":["
        "{\"tag\":\"Reg0\",\"name\":\"Reg0\",\"property\":\"realdata\",\"scale\":1,"
        "\"prot\":[1,\"0x90\",\"bool\",\"A\",0,1,0]},"
        "{\"tag\":\"VOLTAGE_PHASE_A\",\"name\":\"Voltage\",\"property\":\"realdata\",\"scale\":1,"
        "\"prot\":[1,\"0x91\",\"bool\",\"A\",0,1,0]},"
        "{\"tag\":\"SOLAR_POWER\",\"name\":\"Solar\",\"property\":\"realdata\",\"scale\":1,"
        "\"prot\":[1,\"0x92\",\"bool\",\"A\",0,1,0]}]}";
    char root[512];
    _make_root(root, sizeof(root));
    _write_file(root, "template/DIDO.json", template_json);
    const iems_config_point_catalog_t *catalog = _catalog_for_root(root);

    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];
    int count = _list_points(catalog, 2, "DIDO.json", out, 16, err, sizeof(err));
    _rm_tree(root);

    assert_int_equal(count, 2);
    assert_string_equal(err, "");
    assert_int_equal(out[0].tag_id, IEMS_TEMPLATE_TAG_ID(2, 0));
    assert_int_equal(out[0].dense_idx, 0);
    assert_string_equal(out[0].name, "Reg0");
    /* VOLTAGE_PHASE_A keeps static tag 1001 at dense 0, which Reg0 already
     * took, so it is skipped rather than duplicated. */
    assert_int_equal(out[1].tag_id, 8001); /* SOLAR_POWER keeps its static tag */
    assert_int_equal(out[1].dense_idx, 10);
    assert_string_equal(out[1].name, "SOLAR_POWER");
    assert_int_equal(out[1].native_id, 0x92);
}

static void test_duplicate_name_rejected(void **state) {
    (void)state;
    static const char *template_json =
        "{\"read_reg\":["
        "{\"tag\":\"Reg0\",\"name\":\"Reg0\",\"property\":\"realdata\",\"scale\":1,"
        "\"prot\":[1,\"0x80\",\"bool\",\"A\",0,1,0]},"
        "{\"tag\":\"Reg0\",\"name\":\"Reg0\",\"property\":\"realdata\",\"scale\":1,"
        "\"prot\":[1,\"0x81\",\"bool\",\"A\",0,1,0]}]}";
    char root[512];
    _make_root(root, sizeof(root));
    _write_file(root, "template/DIDO.json", template_json);
    const iems_config_point_catalog_t *catalog = _catalog_for_root(root);

    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];
    int count = _list_points(catalog, 1, "DIDO.json", out, 16, err, sizeof(err));
    _rm_tree(root);

    assert_int_equal(count, -1);
    assert_non_null(strstr(err, "TEMPLATE_DUPLICATE_NAME"));
    assert_non_null(strstr(err, "Reg0"));
}

static void test_missing_template_fails_closed(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    const iems_config_point_catalog_t *catalog = _catalog_for_root(root);

    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];
    int count = _list_points(catalog, 1, "NOPE.json", out, 16, err, sizeof(err));
    _rm_tree(root);

    assert_int_equal(count, -1);
    assert_non_null(strstr(err, "TEMPLATE_MISSING"));
    assert_non_null(strstr(err, "template/NOPE.json"));
}

static void test_over_capacity_template_rejected(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    _build_reg_template(g_template_buf, sizeof(g_template_buf),
                        (int)IEMS_TEMPLATE_MAX_READ_ENTRIES + 1);
    _write_file(root, "template/DIDO.json", g_template_buf);
    const iems_config_point_catalog_t *catalog = _catalog_for_root(root);

    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];
    int count = _list_points(catalog, 1, "DIDO.json", out, 16, err, sizeof(err));
    _rm_tree(root);

    assert_int_equal(count, -1);
    assert_non_null(strstr(err, "TEMPLATE_TOO_LARGE"));
}

/* ------------------------------------------------------------------ */
/* Loader integration                                                 */
/* ------------------------------------------------------------------ */

static void test_loader_end_to_end(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    _build_reg_template(g_template_buf, sizeof(g_template_buf), 10);
    _write_file(root, "template/DIDO.json", g_template_buf);
    _write_file(root, "port_config.json", k_port_json);
    _write_file(root, "device_config.json", k_dido_device_json);

    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, root);
    iems_config_source_t source = iems_config_file_source_port(&file_source);
    iems_template_catalog_init(&g_catalog, &source);
    iems_config_model_t *model = calloc(1, sizeof(*model));
    assert_non_null(model);
    char err[256];
    int rc =
        iems_config_load(&source, iems_template_catalog_port(&g_catalog), model, err, sizeof(err));
    _rm_tree(root);
    assert_int_equal(rc, 0);
    assert_string_equal(err, "");
    assert_int_equal(model->device_count, 1);
    const iems_config_device_t *device = &model->devices[0];
    assert_int_equal(device->device_id, 1);
    assert_int_equal(device->point_count, 10);
    for (int i = 0; i < 10; i++) {
        char name[16];
        snprintf(name, sizeof(name), "Reg%d", i);
        assert_int_equal(device->points[i].tag_id, IEMS_TEMPLATE_TAG_ID(1, (uint32_t)i));
        assert_int_equal(device->points[i].dense_idx, i);
        assert_int_equal(device->points[i].native_id, 0x80u + (uint32_t)i);
        assert_string_equal(device->points[i].name, name);
    }
    free(model);
}

static void test_loader_template_error_surfaces(void **state) {
    (void)state;
    static const char *template_json =
        "{\"read_reg\":["
        "{\"tag\":\"Reg0\",\"name\":\"Reg0\",\"property\":\"realdata\",\"scale\":1,"
        "\"prot\":[1,\"0x80\",\"bool\",\"A\",0,1,0]},"
        "{\"tag\":\"Reg0\",\"name\":\"Reg0\",\"property\":\"realdata\",\"scale\":1,"
        "\"prot\":[1,\"0x81\",\"bool\",\"A\",0,1,0]}]}";
    char root[512];
    _make_root(root, sizeof(root));
    _write_file(root, "template/DIDO.json", template_json);
    _write_file(root, "port_config.json", k_port_json);
    _write_file(root, "device_config.json", k_dido_device_json);

    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, root);
    iems_config_source_t source = iems_config_file_source_port(&file_source);
    iems_template_catalog_init(&g_catalog, &source);
    iems_config_model_t *model = calloc(1, sizeof(*model));
    assert_non_null(model);
    char err[256];
    int rc =
        iems_config_load(&source, iems_template_catalog_port(&g_catalog), model, err, sizeof(err));
    _rm_tree(root);
    free(model);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "TEMPLATE_DUPLICATE_NAME"));
}

static uint16_t g_seen_device_id;
static const char *g_seen_protocol;
static const char *g_seen_template;

static int _duplicate_dense_catalog(void *ctx, uint16_t device_id, const char *protocol,
                                    const char *template_name, iems_config_point_t *out, size_t cap,
                                    char *err, size_t err_size) {
    (void)ctx;
    (void)err;
    (void)err_size;
    g_seen_device_id = device_id;
    g_seen_protocol = protocol;
    g_seen_template = template_name;
    assert_true(cap >= 2);
    out[0] = (iems_config_point_t){
        .tag_id = 1, .name = "A", .dense_idx = 0, .native_id = 1, .scale = 1.0};
    out[1] = (iems_config_point_t){
        .tag_id = 2, .name = "B", .dense_idx = 0, .native_id = 2, .scale = 1.0};
    return 2;
}

static void test_loader_rejects_duplicate_dense(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    _write_file(root, "port_config.json", k_port_json);
    _write_file(root, "device_config.json", k_dido_device_json);

    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, root);
    iems_config_source_t source = iems_config_file_source_port(&file_source);
    iems_config_point_catalog_t catalog = {
        .list_points = _duplicate_dense_catalog,
        .ctx = NULL,
    };
    iems_config_model_t *model = calloc(1, sizeof(*model));
    assert_non_null(model);
    char err[256];
    int rc = iems_config_load(&source, &catalog, model, err, sizeof(err));
    _rm_tree(root);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "INVALID_POINT_CATALOG"));
    assert_int_equal(g_seen_device_id, 1);
    assert_string_equal(g_seen_protocol, "ModbusRTUHiCRC");
    assert_string_equal(g_seen_template, "DIDO.json");
    free(model);
}

static void test_static_catalog_unchanged(void **state) {
    (void)state;
    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];
    err[0] = '\0';
    const iems_config_point_catalog_t *catalog = iems_config_static_catalog();
    int count = catalog->list_points(catalog->ctx, 7, "ModbusRTUHiCRC", "IGNORED.json", out,
                                     IEMS_CONFIG_MAX_POINTS_PER_DEVICE, err, sizeof(err));
    assert_true(count > 0);
    assert_string_equal(err, "");
    int found = 0;
    for (int i = 0; i < count; i++) {
        if (out[i].tag_id != 1001) continue;
        found = 1;
        assert_int_equal(out[i].dense_idx, 0);
        assert_string_equal(out[i].name, "VOLTAGE_PHASE_A");
        assert_int_equal(out[i].native_id, iems_driver_adapter_native_id("ModbusRTUHiCRC", 1001));
        assert_true(fabs(out[i].scale - iems_driver_adapter_tag_scale("ModbusRTUHiCRC", 1001)) <
                    1e-6);
    }
    assert_int_equal(found, 1);
}

/* ------------------------------------------------------------------ */
/* Template-scoped selection over the static protocol tables          */
/* ------------------------------------------------------------------ */

static const char *k_scope_devices_json =
    "{\"schema_version\":\"1.0.0\",\"dev_class\":[{\"type\":\"METER\",\"devs\":["
    "{\"no\":\"A\",\"name\":\"dido_meter\",\"channel\":\"RS485_1\",\"template\":\"DIDO.json\","
    "\"protocol\":\"modbus_rtu\",\"addr\":\"1\"},"
    "{\"no\":\"B\",\"name\":\"plain_meter\",\"channel\":\"RS485_1\",\"template\":\"PLAIN.json\","
    "\"protocol\":\"modbus_rtu\",\"addr\":\"2\"}]}]}";

static const char *k_scope_dido_template =
    "{\"info\":{\"protocol\":[\"modbus_rtu\"]},\"read_reg\":["
    "{\"tag\":\"VOLTAGE_PHASE_A\",\"name\":\"Ua\",\"property\":\"realdata\",\"scale\":0.1,"
    "\"prot\":[3,\"0x0000\",\"u16\",\"V\",0,1,0]},"
    "{\"tag\":\"DIDO_REG0\",\"name\":\"DI0\",\"property\":\"realdata\",\"scale\":1,"
    "\"prot\":[3,\"0x9C40\",\"u16\",\"\",0,1,0]}]}";

static const char *k_scope_plain_template =
    "{\"info\":{\"protocol\":[\"modbus_rtu\"]},\"read_reg\":["
    "{\"tag\":\"VOLTAGE_PHASE_A\",\"name\":\"Ua\",\"property\":\"realdata\",\"scale\":0.1,"
    "\"prot\":[3,\"0x0000\",\"u16\",\"V\",0,1,0]}]}";

static iems_template_scope_t g_scope;

static const iems_config_point_catalog_t *_scope_for_root(const char *root) {
    iems_config_file_source_init(&g_file_source, root);
    iems_config_source_t source = iems_config_file_source_port(&g_file_source);
    iems_template_scope_init(&g_scope, &source);
    return iems_template_scope_port(&g_scope);
}

static const iems_config_point_t *_find_point(const iems_config_point_t *points, int count,
                                              uint32_t tag) {
    for (int i = 0; i < count; i++) {
        if (points[i].tag_id == tag) return &points[i];
    }
    return NULL;
}

static void test_scope_template_declares_dido(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    _write_file(root, "template/DIDO.json", k_scope_dido_template);
    _write_file(root, "template/PLAIN.json", k_scope_plain_template);
    _write_file(root, "template/BAD.json", "{not json");
    const iems_config_point_catalog_t *catalog = _scope_for_root(root);

    iems_config_point_t out[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
    char err[256];

    /* DIDO template: 10 measurements + the fixed 10-register wire block. */
    int count = _list_points(catalog, 1, "DIDO.json", out, IEMS_CONFIG_MAX_POINTS_PER_DEVICE,
                             err, sizeof(err));
    assert_int_equal(count, 20);
    assert_string_equal(err, "");
    for (uint32_t i = 0; i < 10; i++) {
        const iems_config_point_t *point = _find_point(out, count, IEMS_TAG_DIDO_REG0 + i);
        assert_non_null(point);
        assert_int_equal(point->dense_idx, IEMS_POINT_DENSE_NONE);
        assert_int_equal(point->native_id, MODBUS_NATIVE(40001u + i, 1));
        assert_true(fabs(point->scale - 1.0) < 1e-9);
    }
    assert_non_null(_find_point(out, count, IEMS_TAG_VOLTAGE_PHASE_A));

    /* Template without DIDO: measurements only, zero DIDO registers. */
    count = _list_points(catalog, 2, "PLAIN.json", out, IEMS_CONFIG_MAX_POINTS_PER_DEVICE, err,
                         sizeof(err));
    assert_int_equal(count, 10);
    assert_null(_find_point(out, count, IEMS_TAG_DIDO_REG0));

    /* DEC-05 template source absent: fail closed to zero DIDO, keep the rest. */
    count = _list_points(catalog, 3, "MISSING.json", out, IEMS_CONFIG_MAX_POINTS_PER_DEVICE, err,
                         sizeof(err));
    assert_int_equal(count, 10);
    assert_null(_find_point(out, count, IEMS_TAG_DIDO_REG0));

    /* Malformed template: same fail-closed selection. */
    count = _list_points(catalog, 4, "BAD.json", out, IEMS_CONFIG_MAX_POINTS_PER_DEVICE, err,
                         sizeof(err));
    assert_int_equal(count, 10);
    assert_null(_find_point(out, count, IEMS_TAG_DIDO_REG0));

    _rm_tree(root);
}

static void test_scope_loader_multi_device(void **state) {
    (void)state;
    char root[512];
    _make_root(root, sizeof(root));
    _write_file(root, "port_config.json", k_port_json);
    _write_file(root, "device_config.json", k_scope_devices_json);
    _write_file(root, "template/DIDO.json", k_scope_dido_template);
    _write_file(root, "template/PLAIN.json", k_scope_plain_template);

    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, root);
    iems_config_source_t source = iems_config_file_source_port(&file_source);
    iems_template_scope_t scope;
    iems_template_scope_init(&scope, &source);
    iems_config_model_t *model = calloc(1, sizeof(*model));
    assert_non_null(model);
    char err[256];
    int rc = iems_config_load(&source, iems_template_scope_port(&scope), model, err, sizeof(err));
    assert_int_equal(rc, 0);
    assert_string_equal(err, "");
    assert_int_equal(model->device_count, 2);

    const iems_config_device_t *dido = &model->devices[0];
    assert_int_equal(dido->point_count, 20);
    const iems_config_point_t *point = _find_point(dido->points, dido->point_count, 7001);
    assert_non_null(point);
    assert_int_equal(point->dense_idx, IEMS_POINT_DENSE_NONE);
    assert_int_equal(point->native_id, MODBUS_NATIVE(40001, 1));
    point = _find_point(dido->points, dido->point_count, 7010);
    assert_non_null(point);
    assert_int_equal(point->native_id, MODBUS_NATIVE(40010, 1));

    const iems_config_device_t *plain = &model->devices[1];
    assert_int_equal(plain->point_count, 10);
    assert_null(_find_point(plain->points, plain->point_count, 7001));

    free(model);
    _rm_tree(root);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_reg_points_get_reserved_tags),
        cmocka_unit_test(test_template_trimmed_to_sixteen),
        cmocka_unit_test(test_static_tag_reuse_and_slot_skip),
        cmocka_unit_test(test_duplicate_name_rejected),
        cmocka_unit_test(test_missing_template_fails_closed),
        cmocka_unit_test(test_over_capacity_template_rejected),
        cmocka_unit_test(test_loader_end_to_end),
        cmocka_unit_test(test_loader_template_error_surfaces),
        cmocka_unit_test(test_loader_rejects_duplicate_dense),
        cmocka_unit_test(test_static_catalog_unchanged),
        cmocka_unit_test(test_scope_template_declares_dido),
        cmocka_unit_test(test_scope_loader_multi_device),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
