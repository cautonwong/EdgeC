/**
 * @file test_iems_vendor_product.c
 * @brief Product-level vendor set/get through the OPC UA expert methods.
 *
 * Uses the real iems_app_assemble()/iems_app_start() lifecycle with a temp
 * EDGE_CONFIG_DIR and a real UA_Client. The aggregate root's execution port is
 * replaced by a recorder so the test can assert the exact template tag/value
 * the adapter asked to write without a simulator. Gates under test:
 *   - new + write_enable: adapter dispatch and one aggregate-root write;
 *   - shadow/old: set denied before the adapter runs, get stays readable;
 *   - write_enable=false: set denied;
 *   - unknown vendor: boot fails closed.
 */

extern int iems_target_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int iems_target_config_load(int argc, char **argv, char *reason,
                                                  unsigned long reason_size) {
    (void)argc;
    (void)argv;
    (void)reason;
    (void)reason_size;
    return 0;
}

#include <cmocka.h>
#include <dirent.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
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

#include <open62541/client.h>
#include <open62541/client_config_default.h>
#include <open62541/client_highlevel.h>
#include <open62541/types.h>

#include "iems_app.h"
#include "iems_node.h"
#include "iems_vendor_control.h"
#include "pipe_msg.h"

#ifndef IEMS_CONFIG_GOLDEN_DIR
#error "IEMS_CONFIG_GOLDEN_DIR must point at tools/migration/golden"
#endif

#define MAX_WRITES 8

typedef struct {
    int count;
    uint32_t tag_id[MAX_WRITES];
    double value[MAX_WRITES];
} write_recorder_t;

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

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    assert_non_null(f);
    assert_true(fputs(text, f) >= 0);
    fclose(f);
}

static void write_vendor_cfg(const char *adapter, int bus) {
    char path[320];
    snprintf(path, sizeof(path), "%s/vendor_cfg.json", g_root);
    char text[512];
    snprintf(text, sizeof(text),
             "{\"schema_version\":\"1.0.0\",\"enabled\":true,\"devices\":["
             "{\"device\":\"VEND\",\"adapter\":\"%s\",\"bus\":%d}]}",
             adapter, bus);
    write_text(path, text);
}

static void write_launch(const char *state) {
    char path[320];
    snprintf(path, sizeof(path), "%s/launch.json", g_root);
    char text[256];
    snprintf(text, sizeof(text),
             "{\"schema\":\"iems-g5-launch/v1\",\"capabilities\":{"
             "\"pcs_control\":{\"state\":\"%s\"}}}",
             state);
    write_text(path, text);
}

static const uint32_t k_fire_tags[20] = {7001, 7002, 7003, 7004, 7005, 7006, 7007,
                                         7008, 7009, 7010, 9001, 9002, 9003, 9004,
                                         9005, 2001, 2002, 3001, 4001, 4002};

static void write_site(bool write_enable) {
    char path[320];
    snprintf(path, sizeof(path), "%s/system_cfg.json", g_root);
    char text[512];
    snprintf(text, sizeof(text),
             "{\"schema_version\":\"1.0.0\",\"pcs_write_enable\":%s,\"bess_cabinet_count\":1,"
             "\"fire_input_tags\":[7001,7002,7003,7004,7005,7006,7007,7008,7009,7010,9001,9002,"
             "9003,9004,9005,2001,2002,3001,4001,4002]}",
             write_enable ? "true" : "false");
    write_text(path, text);
}

static void write_device_config(const char *template_name) {
    char path[320];
    snprintf(path, sizeof(path), "%s/device_config.json", g_root);
    char text[512];
    snprintf(text, sizeof(text),
             "{\"schema_version\":\"1.0.0\",\"dev_class\":[{\"type\":\"PCS\",\"devs\":[{"
             "\"no\":\"VEND\",\"name\":\"VendorSim\",\"channel\":\"127.0.0.1:1502\","
             "\"protocol\":\"modbus_tcp\",\"template\":\"%s\",\"addr\":\"1\","
             "\"user_def\":\"\"}]}]}",
             template_name);
    write_text(path, text);
}

static void write_template(const char *name, const char *body) {
    char path[320];
    snprintf(path, sizeof(path), "%s/template/%s", g_root, name);
    write_text(path, body);
}

static void write_opcua_cfg(bool write_enable) {
    char path[320];
    snprintf(path, sizeof(path), "%s/opcua_cfg.json", g_root);
    char text[256];
    snprintf(text, sizeof(text),
             "{\"schema_version\":\"1.0.0\",\"enabled\":true,\"port\":0,"
             "\"history\":false,\"write_enable\":%s,\"points\":[1001]}",
             write_enable ? "true" : "false");
    write_text(path, text);
}

static const char *k_feilton_template =
    "{\"info\":{\"adapter\":\"feilton\"},"
    "\"read_reg\":["
    "{\"tag\":\"SetPwrMode\",\"prot\":[3,\"0\",\"uint\",\"AB\"]},"
    "{\"tag\":\"StartReady\",\"prot\":[3,\"1\",\"uint\",\"AB\"]},"
    "{\"tag\":\"StopState\",\"prot\":[3,\"2\",\"uint\",\"AB\"]}],"
    "\"write_reg\":["
    "{\"tag\":\"WrtActPowSet\",\"prot\":[3,\"10\",\"float\",\"ABCD\"]},"
    "{\"tag\":\"Stop\",\"prot\":[3,\"12\",\"uint\",\"AB\"]},"
    "{\"tag\":\"Start\",\"prot\":[3,\"13\",\"uint\",\"AB\"]}]}";

static const char *k_xiankong_template =
    "{\"info\":{\"adapter\":\"xiankong\"},"
    "\"read_reg\":["
    "{\"tag\":\"StartReady\",\"prot\":[3,\"0\",\"uint\",\"AB\"]},"
    "{\"tag\":\"ModeOnOffStatus\",\"prot\":[3,\"1\",\"uint\",\"AB\"]},"
    "{\"tag\":\"CurWorkMode\",\"prot\":[3,\"2\",\"uint\",\"AB\"]}],"
    "\"write_reg\":["
    "{\"tag\":\"ActPowSet\",\"prot\":[3,\"10\",\"uint\",\"AB\"]},"
    "{\"tag\":\"OnOffSet\",\"prot\":[3,\"12\",\"uint\",\"AB\"]},"
    "{\"tag\":\"WorkMode\",\"prot\":[3,\"13\",\"uint\",\"AB\"]}]}";

static const char *k_absolute_template =
    "{\"info\":{\"adapter\":\"absolute\"},"
    "\"read_reg\":[{\"tag\":\"ActivePower\",\"prot\":[3,\"0\",\"float\",\"ABCD\"]}],"
    "\"write_reg\":[{\"tag\":\"ActPowSet\",\"prot\":[3,\"10\",\"float\",\"ABCD\"]}],"
    "\"adapter\":[{\"function\":\"get_power\",\"tagname\":\"ActivePower\"},"
    "{\"function\":\"set_power\",\"tagname\":\"ActPowSet\"}]}";

static int setup(void **state) {
    (void)state;
    snprintf(g_root, sizeof(g_root), "/tmp/g3_vendor_%d", (int)getpid());
    remove_tree(g_root);
    char sub[512];
    snprintf(sub, sizeof(sub), "%s/lc", g_root);
    if (mkdir(g_root, 0755) != 0 || mkdir(sub, 0755) != 0) return -1;
    snprintf(sub, sizeof(sub), "%s/template", g_root);
    if (mkdir(sub, 0755) != 0) return -1;
    snprintf(sub, sizeof(sub), "%s/alarminfo", g_root);
    if (mkdir(sub, 0755) != 0) return -1;
    snprintf(sub, sizeof(sub), "%s/alarminfo/zh_CN", g_root);
    if (mkdir(sub, 0755) != 0) return -1;

    char dst[512];
    snprintf(dst, sizeof(dst), "%s/port_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    write_text(dst, "{\"lang\":\"zh_CN\",\"vendor_models\":[]}");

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

static int rec_write(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                     const char *proto, iems_write_done_fn on_done, void *on_done_user) {
    (void)bus_id;
    (void)slave_id;
    (void)proto;
    (void)on_done;
    (void)on_done_user;
    write_recorder_t *rec = (write_recorder_t *)ctx;
    if (rec->count < MAX_WRITES) {
        rec->tag_id[rec->count] = tag_id;
        rec->value[rec->count] = value;
    }
    rec->count++;
    return 0;
}

typedef struct {
    uv_loop_t loop;
    iems_app_t *app;
    write_recorder_t rec;
    struct {
        uv_loop_t *loop;
        atomic_bool stop;
        pthread_t tid;
    } pump;
} app_fixture_t;

static void seed_fire_inputs(app_fixture_t *f) {
    const edge_latest_value_port_t *lv =
        iems_node_get_latest_value_port(iems_app_get_node(f->app));
    if (!lv || !lv->write) return;
    const uint64_t ts = uv_hrtime();
    for (size_t i = 0; i < 20; i++) {
        pipe_msg_t msg;
        pipe_msg_init_scalar(&msg, k_fire_tags[i], 0.0, ts);
        (void)lv->write(lv->ctx, &msg);
    }
}

/* OPC UA write/method callbacks hand node access to the main loop, so the
 * fixture pumps the loop while the test thread talks to the UA client. Fresh
 * all-clear fire inputs keep the fail-closed fire tick from tripping during
 * otherwise-unrelated vendor tests. */
static void *_pump_loop(void *arg) {
    app_fixture_t *f = (app_fixture_t *)arg;
    unsigned tick = 0;
    while (!atomic_load(&f->pump.stop)) {
        if (++tick % 20u == 0u) seed_fire_inputs(f);
        uv_run(f->pump.loop, UV_RUN_NOWAIT);
        usleep(500);
    }
    return NULL;
}

static void fixture_start(app_fixture_t *f, const char *name) {
    memset(f, 0, sizeof(*f));
    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/%s.db", g_root, name);
    snprintf(wal, sizeof(wal), "%s/%s_wal.log", g_root, name);
    snprintf(snap, sizeof(snap), "%s/%s_snap.bin", g_root, name);
    snprintf(ui, sizeof(ui), "%s/%s_ui.sock", g_root, name);
    snprintf(north, sizeof(north), "%s/%s_north.sock", g_root, name);
    snprintf(shm, sizeof(shm), "g3vendor_%d_%s", (int)getpid(), name);
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    assert_int_equal(uv_loop_init(&f->loop), 0);
    f->app = iems_app_assemble(&f->loop, &cfg);
    assert_non_null(f->app);
    int configured = 0;
    assert_true(iems_app_connect_buses(f->app, &configured) >= 0);
    assert_int_equal(iems_app_start(f->app), 0);
    iems_node_t *node = iems_app_get_node(f->app);
    iems_execution_port_t port = {.ctx = &f->rec,
                                  .shadow_mode = iems_node_shadow_mode(node),
                                  .write_tag = rec_write};
    assert_int_equal(iems_node_set_execution_port(node, port), 0);
    atomic_init(&f->pump.stop, false);
    f->pump.loop = &f->loop;
    seed_fire_inputs(f);
    assert_int_equal(pthread_create(&f->pump.tid, NULL, _pump_loop, f), 0);
}

static void fixture_stop(app_fixture_t *f) {
    atomic_store(&f->pump.stop, true);
    assert_int_equal(pthread_join(f->pump.tid, NULL), 0);
    iems_app_destroy(f->app);
    int handles = 0;
    (void)handles;
    uv_run(&f->loop, UV_RUN_NOWAIT);
    uv_loop_close(&f->loop);
}

static UA_Client *connect_client(int port) {
    UA_Client *client = UA_Client_new();
    assert_non_null(client);
    UA_ClientConfig *cc = UA_Client_getConfig(client);
    assert_int_equal(UA_ClientConfig_setDefault(cc), UA_STATUSCODE_GOOD);
    cc->timeout = 2000;
    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", port);
    UA_StatusCode st = UA_STATUSCODE_BADINTERNALERROR;
    for (int i = 0; i < 30; i++) {
        st = UA_Client_connect(client, url);
        if (st == UA_STATUSCODE_GOOD) break;
        usleep(100000);
    }
    if (st != UA_STATUSCODE_GOOD) {
        UA_Client_delete(client);
        return NULL;
    }
    return client;
}

/* Call ns=2;s=Vendor/<method> with string inputs; returns the string output. */
static UA_StatusCode call_method(UA_Client *client, const char *method,
                                 const char *const *args, size_t arg_count, char *out,
                                 size_t out_size) {
    UA_Variant inputs[3];
    memset(inputs, 0, sizeof(inputs));
    for (size_t i = 0; i < arg_count; i++) {
        UA_String s = UA_STRING((char *)args[i]);
        UA_Variant_setScalarCopy(&inputs[i], &s, &UA_TYPES[UA_TYPES_STRING]);
    }
    UA_Variant *outputs = NULL;
    size_t nout = 0;
    UA_StatusCode st =
        UA_Client_call(client, UA_NODEID_STRING(2, "Vendor"),
                       UA_NODEID_STRING(2, (char *)method), arg_count, inputs, &nout, &outputs);
    if (out && out_size) out[0] = '\0';
    if (st == UA_STATUSCODE_GOOD && nout >= 1 && outputs &&
        UA_Variant_hasScalarType(&outputs[0], &UA_TYPES[UA_TYPES_STRING])) {
        UA_String *s = (UA_String *)outputs[0].data;
        size_t n = s->length < out_size - 1 ? s->length : out_size - 1;
        memcpy(out, s->data, n);
        out[n] = '\0';
    }
    for (size_t i = 0; i < arg_count; i++) UA_Variant_clear(&inputs[i]);
    if (outputs) UA_Array_delete(outputs, nout, &UA_TYPES[UA_TYPES_VARIANT]);
    return st;
}

static UA_StatusCode write_double(UA_Client *client, char *name, double value) {
    UA_NodeId node = UA_NODEID_STRING(2, name);
    UA_Variant variant;
    UA_Variant_init(&variant);
    UA_Variant_setScalarCopy(&variant, &value, &UA_TYPES[UA_TYPES_DOUBLE]);
    UA_StatusCode st = UA_Client_writeValueAttribute(client, node, &variant);
    UA_Variant_clear(&variant);
    return st;
}

static void seed(iems_app_t *app, const char *tag, double value) {
    assert_int_equal(iems_vendor_control_ingest(iems_app_get_vendor(app), "VEND", tag, value), 0);
}

static void test_feilton_product_set_get(void **state) {
    (void)state;
    write_launch("new");
    write_site(true);
    write_device_config("FEILTON_SIM.json");
    write_template("FEILTON_SIM.json", k_feilton_template);
    write_vendor_cfg("feilton", 0);
    write_opcua_cfg(true);

    app_fixture_t f;
    fixture_start(&f, "feilton");
    iems_node_t *node = iems_app_get_node(f.app);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);
    seed(f.app, "SetPwrMode", 0);
    seed(f.app, "StartReady", 1);
    seed(f.app, "StopState", 0);
    assert_non_null(iems_app_get_vendor(f.app));

    const int port = iems_app_get_opcua_port(f.app);
    assert_true(port > 0);
    UA_Client *client = connect_client(port);
    assert_non_null(client);
    char out[256];

    const char *set_power[] = {"VEND", "set_power", "120.5"};
    assert_int_equal(call_method(client, "ua_set_function", set_power, 3, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":0,\"info\":0}");
    assert_int_equal(f.rec.count, 1);
    uint32_t pwr_tag = 0;
    assert_int_equal(iems_vendor_control_tag_id(iems_app_get_vendor(f.app), "VEND",
                                                "WrtActPowSet", &pwr_tag),
                     0);
    assert_int_equal(f.rec.tag_id[0], pwr_tag);
    assert_true(f.rec.value[0] > 120.49 && f.rec.value[0] < 120.51);

    const char *set_on[] = {"VEND", "set_onoff", "1"};
    f.rec.count = 0;
    assert_int_equal(call_method(client, "ua_set_function", set_on, 3, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":0,\"info\":0}");
    assert_int_equal(f.rec.count, 1);
    uint32_t start_tag = 0;
    assert_int_equal(
        iems_vendor_control_tag_id(iems_app_get_vendor(f.app), "VEND", "Start", &start_tag), 0);
    assert_int_equal(f.rec.tag_id[0], start_tag);
    assert_true(f.rec.value[0] > 5395789.0 && f.rec.value[0] < 5395791.0);

    const char *get_on[] = {"VEND", "get_onoff"};
    assert_int_equal(call_method(client, "ua_get_function", get_on, 2, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":1.0,\"info\":0}");

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    fixture_stop(&f);
}

static void test_xiankong_product_set_get(void **state) {
    (void)state;
    write_launch("new");
    write_site(true);
    write_device_config("XK_SIM.json");
    write_template("XK_SIM.json", k_xiankong_template);
    write_vendor_cfg("xiankong", 0);
    write_opcua_cfg(true);

    app_fixture_t f;
    fixture_start(&f, "xiankong");
    iems_node_t *node = iems_app_get_node(f.app);
    assert_int_equal(iems_node_set_write_enable(node, true), 0);
    seed(f.app, "StartReady", 1);
    seed(f.app, "ModeOnOffStatus", 1);
    seed(f.app, "CurWorkMode", 2);

    UA_Client *client = connect_client(iems_app_get_opcua_port(f.app));
    assert_non_null(client);
    char out[256];

    const char *set_power[] = {"VEND", "set_power", "55.5"};
    assert_int_equal(call_method(client, "ua_set_function", set_power, 3, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":0,\"info\":0}");
    assert_int_equal(f.rec.count, 1);
    assert_true(f.rec.value[0] > 54.9 && f.rec.value[0] < 55.1);

    f.rec.count = 0;
    const char *set_on[] = {"VEND", "set_onoff", "1"};
    assert_int_equal(call_method(client, "ua_set_function", set_on, 3, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_int_equal(f.rec.count, 1);
    assert_true(f.rec.value[0] > 0.9 && f.rec.value[0] < 1.1);

    const char *get_connect[] = {"VEND", "get_connect"};
    assert_int_equal(call_method(client, "ua_get_function", get_connect, 2, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":1.0,\"info\":0}");

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    fixture_stop(&f);
}

static void test_forward_adapter_uses_template_alias(void **state) {
    (void)state;
    write_launch("new");
    write_site(true);
    write_device_config("ABS_SIM.json");
    write_template("ABS_SIM.json", k_absolute_template);
    write_vendor_cfg("absolute", 0);
    write_opcua_cfg(true);

    app_fixture_t f;
    fixture_start(&f, "absolute");
    assert_int_equal(iems_node_set_write_enable(iems_app_get_node(f.app), true), 0);
    seed(f.app, "ActivePower", 500.0);

    UA_Client *client = connect_client(iems_app_get_opcua_port(f.app));
    assert_non_null(client);
    char out[256];
    const char *set_power[] = {"VEND", "set_power", "60"};
    assert_int_equal(call_method(client, "ua_set_function", set_power, 3, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":0,\"info\":0}");
    assert_int_equal(f.rec.count, 1);
    assert_true(f.rec.value[0] > 59.9 && f.rec.value[0] < 60.1);

    const char *get_power[] = {"VEND", "get_power"};
    assert_int_equal(call_method(client, "ua_get_function", get_power, 2, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":500.0,\"info\":0}");

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    fixture_stop(&f);
}

static void test_shadow_denies_set_allows_get(void **state) {
    (void)state;
    write_launch("shadow");
    write_site(true);
    write_device_config("FEILTON_SIM.json");
    write_template("FEILTON_SIM.json", k_feilton_template);
    write_vendor_cfg("feilton", 0);
    write_opcua_cfg(true);

    app_fixture_t f;
    fixture_start(&f, "shadow");
    seed(f.app, "StartReady", 1);
    seed(f.app, "StopState", 0);

    UA_Client *client = connect_client(iems_app_get_opcua_port(f.app));
    assert_non_null(client);
    char out[256];
    const char *set_on[] = {"VEND", "set_onoff", "1"};
    assert_int_equal(call_method(client, "ua_set_function", set_on, 3, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":-100,\"info\":-100}");
    assert_int_equal(f.rec.count, 0);

    const char *get_on[] = {"VEND", "get_onoff"};
    assert_int_equal(call_method(client, "ua_get_function", get_on, 2, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":1.0,\"info\":0}");

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    fixture_stop(&f);
}

static void test_write_gate_closed_denies_set(void **state) {
    (void)state;
    write_launch("new");
    write_site(false);
    write_device_config("FEILTON_SIM.json");
    write_template("FEILTON_SIM.json", k_feilton_template);
    write_vendor_cfg("feilton", 0);
    write_opcua_cfg(true);

    app_fixture_t f;
    fixture_start(&f, "gate");
    seed(f.app, "SetPwrMode", 0);
    assert_false(iems_node_write_enabled(iems_app_get_node(f.app)));

    UA_Client *client = connect_client(iems_app_get_opcua_port(f.app));
    assert_non_null(client);
    char out[256];
    const char *set_power[] = {"VEND", "set_power", "10"};
    assert_int_equal(call_method(client, "ua_set_function", set_power, 3, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":-102,\"info\":-102}");
    assert_int_equal(f.rec.count, 0);

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    fixture_stop(&f);
}

typedef struct {
    UA_Client *client;
    bool ok;
} concurrent_client_t;

/* VEND (vendor methods) sits on a TCP endpoint and gets no poll route, so add a
 * metering device on RS485_1: tag 1001 then has one Modbus route for the write. */
static void write_write_enabled_device_config(void) {
    char path[320];
    snprintf(path, sizeof(path), "%s/device_config.json", g_root);
    write_text(path,
               "{\"schema_version\":\"1.0.0\",\"dev_class\":["
               "{\"type\":\"PCS\",\"devs\":[{\"no\":\"VEND\",\"name\":\"VendorSim\","
               "\"channel\":\"127.0.0.1:1502\",\"protocol\":\"modbus_tcp\","
               "\"template\":\"FEILTON_SIM.json\",\"addr\":\"1\",\"user_def\":\"\"}]},"
               "{\"type\":\"GRID\",\"devs\":[{\"no\":\"METER_A\",\"name\":\"siteA\","
               "\"channel\":\"RS485_1\",\"protocol\":\"modbus_rtu\","
               "\"template\":\"METER_96j_MODBUS.json\",\"addr\":\"1\",\"user_def\":\"\"}]}]}");
}

/* Write-enabled OPC UA path (point 1001 + expert methods on the vendor). */
static void start_write_enabled_fixture(app_fixture_t *f, const char *name) {
    write_launch("new");
    write_site(true);
    write_write_enabled_device_config();
    write_template("FEILTON_SIM.json", k_feilton_template);
    write_vendor_cfg("feilton", 0);
    char path[320];
    snprintf(path, sizeof(path), "%s/opcua_cfg.json", g_root);
    write_text(path, "{\"schema_version\":\"1.0.0\",\"enabled\":true,\"port\":0,"
                     "\"history\":false,\"write_enable\":true,\"points\":[1001]}");
    fixture_start(f, name);
    assert_int_equal(iems_node_set_write_enable(iems_app_get_node(f->app), true), 0);
    seed(f->app, "SetPwrMode", 0);
    seed(f->app, "StartReady", 1);
    seed(f->app, "StopState", 0);
}

static void *_concurrent_writer(void *arg) {
    concurrent_client_t *c = (concurrent_client_t *)arg;
    c->ok = true;
    for (int i = 0; i < 20 && c->ok; i++) {
        if (write_double(c->client, "VOLTAGE_PHASE_A", 10.0 + i) != UA_STATUSCODE_GOOD) {
            c->ok = false;
        }
    }
    return NULL;
}

static void *_concurrent_method(void *arg) {
    concurrent_client_t *c = (concurrent_client_t *)arg;
    char out[256];
    const char *args[] = {"VEND", "set_power", "20.5"};
    c->ok = true;
    for (int i = 0; i < 20 && c->ok; i++) {
        if (call_method(c->client, "ua_set_function", args, 3, out, sizeof(out)) !=
                UA_STATUSCODE_GOOD ||
            strcmp(out, "{\"data\":0,\"info\":0}") != 0) {
            c->ok = false;
        }
    }
    return NULL;
}

/* Cross-thread handoff under load: the main loop runs while two UA clients
 * write a point and call the expert method; the app must shut down cleanly. */
static void test_concurrent_write_and_method(void **state) {
    (void)state;
    app_fixture_t f;
    start_write_enabled_fixture(&f, "concurrent");

    UA_Client *writer = connect_client(iems_app_get_opcua_port(f.app));
    UA_Client *caller = connect_client(iems_app_get_opcua_port(f.app));
    assert_non_null(writer);
    assert_non_null(caller);
    concurrent_client_t cw = {.client = writer};
    concurrent_client_t cm = {.client = caller};
    pthread_t writer_tid, caller_tid;
    assert_int_equal(pthread_create(&writer_tid, NULL, _concurrent_writer, &cw), 0);
    assert_int_equal(pthread_create(&caller_tid, NULL, _concurrent_method, &cm), 0);
    assert_int_equal(pthread_join(writer_tid, NULL), 0);
    assert_int_equal(pthread_join(caller_tid, NULL), 0);
    assert_true(cw.ok);
    assert_true(cm.ok);
    assert_true(f.rec.count >= 20);

    UA_Client_disconnect(writer);
    UA_Client_delete(writer);
    UA_Client_disconnect(caller);
    UA_Client_delete(caller);
    fixture_stop(&f);
}

static void *_blocked_writer(void *arg) {
    concurrent_client_t *c = (concurrent_client_t *)arg;
    /* The main loop is stopped, so the server-side handoff must be cancelled
     * by destroy instead of waiting forever. GOOD would mean it slipped through. */
    c->ok = write_double(c->client, "VOLTAGE_PHASE_A", 42.0) != UA_STATUSCODE_GOOD;
    return NULL;
}

/* Shutdown with a stopped main loop and a write blocked in the handoff must not
 * deadlock: destroy cancels the waiter before joining the OPC UA thread. */
static void test_shutdown_cancels_pending_handoff(void **state) {
    (void)state;
    app_fixture_t f;
    start_write_enabled_fixture(&f, "shutdown");

    UA_Client *client = connect_client(iems_app_get_opcua_port(f.app));
    assert_non_null(client);
    /* Stop pumping: the OPC UA thread's handoff now has no loop to run it. */
    atomic_store(&f.pump.stop, true);
    assert_int_equal(pthread_join(f.pump.tid, NULL), 0);

    concurrent_client_t c = {.client = client};
    pthread_t tid;
    assert_int_equal(pthread_create(&tid, NULL, _blocked_writer, &c), 0);
    usleep(200000); /* let the write reach the handoff wait */
    iems_app_destroy(f.app); /* must cancel the waiter and return */
    assert_int_equal(pthread_join(tid, NULL), 0);
    assert_true(c.ok);

    UA_Client_disconnect(client);
    UA_Client_delete(client);
    int rc = uv_loop_close(&f.loop);
    for (int i = 0; i < 1000 && rc == UV_EBUSY; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        rc = uv_loop_close(&f.loop);
    }
    assert_int_equal(rc, 0);
}

static void test_unknown_vendor_fails_closed(void **state) {
    (void)state;
    write_launch("new");
    write_site(true);
    write_device_config("FEILTON_SIM.json");
    write_template("FEILTON_SIM.json", k_feilton_template);
    write_vendor_cfg("no_such_adapter", 0);
    write_opcua_cfg(false);

    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/unknown.db", g_root);
    snprintf(wal, sizeof(wal), "%s/unknown_wal.log", g_root);
    snprintf(snap, sizeof(snap), "%s/unknown_snap.bin", g_root);
    snprintf(ui, sizeof(ui), "%s/unknown_ui.sock", g_root);
    snprintf(north, sizeof(north), "%s/unknown_north.sock", g_root);
    snprintf(shm, sizeof(shm), "g3vendor_unknown_%d", (int)getpid());
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    assert_null(iems_app_assemble(&loop, &cfg));
    uv_loop_close(&loop);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_feilton_product_set_get, setup, teardown),
        cmocka_unit_test_setup_teardown(test_xiankong_product_set_get, setup, teardown),
        cmocka_unit_test_setup_teardown(test_forward_adapter_uses_template_alias, setup, teardown),
        cmocka_unit_test_setup_teardown(test_shadow_denies_set_allows_get, setup, teardown),
        cmocka_unit_test_setup_teardown(test_write_gate_closed_denies_set, setup, teardown),
        cmocka_unit_test_setup_teardown(test_concurrent_write_and_method, setup, teardown),
        cmocka_unit_test_setup_teardown(test_shutdown_cancels_pending_handoff, setup, teardown),
        cmocka_unit_test_setup_teardown(test_unknown_vendor_fails_closed, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
