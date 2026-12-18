/**
 * @file test_iems_opcua_wiring.c
 * @brief G3: OPC UA server wired through the iems product assembly path.
 *
 * Uses the real iems_app_assemble()/iems_app_start() lifecycle with a
 * temp EDGE_CONFIG_DIR:
 *   - opcua_cfg.json gates the server; port 0 becomes a kernel-assigned port
 *     read back through iems_app_get_opcua_port();
 *   - product tag values pushed into the latest-value port are readable on
 *     ns=2;s=<tag name> by a real UA_Client;
 *   - writes obey the product boundary: write_enable=false rejects every
 *     write, and write_enable=true still rejects a tag with no poll route
 *     (iems_control_submit_by_tag goes through the aggregate root).
 *
 * No field PKI: this test uses the plain endpoint. Encrypted-endpoint startup
 * is proven in test_opcua_server_e2e.c with self-signed certificates.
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
#include <errno.h>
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

#include "edge_latest_value_port.h"
#include "iems_app.h"
#include "iems_node.h"
#include "iems_vendor_control.h"
#include "pipe_msg.h"

#ifndef IEMS_CONFIG_GOLDEN_DIR
#error "IEMS_CONFIG_GOLDEN_DIR must point at tools/migration/golden"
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

static int setup(void **state) {
    (void)state;
    snprintf(g_root, sizeof(g_root), "/tmp/g3_opcua_%d", (int)getpid());
    remove_tree(g_root);
    char sub[512];
    snprintf(sub, sizeof(sub), "%s/lc", g_root);
    if (mkdir(g_root, 0755) != 0 || mkdir(sub, 0755) != 0) return -1;
    snprintf(sub, sizeof(sub), "%s/alarminfo", g_root);
    if (mkdir(sub, 0755) != 0) return -1;
    snprintf(sub, sizeof(sub), "%s/alarminfo/zh_CN", g_root);
    if (mkdir(sub, 0755) != 0) return -1;

    char dst[512];
    snprintf(dst, sizeof(dst), "%s/device_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/device/device_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/port_config.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/port/port_config.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/ems_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/ems/ems_cfg.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/lc/lc_cfg.json", g_root);
    if (copy_file(IEMS_CONFIG_GOLDEN_DIR "/lc/lc/lc_cfg.json", dst) != 0) return -1;
    snprintf(dst, sizeof(dst), "%s/alarminfo/zh_CN/alarm_def.json", g_root);
    FILE *alarm = fopen(dst, "wb");
    if (!alarm) return -1;
    int wrote = fputs("{\"lang\":\"zh_CN\",\"vendor_models\":[]}", alarm) >= 0 ? 0 : -1;
    fclose(alarm);
    if (wrote != 0) return -1;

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

static void write_opcua_cfg(const char *write_enable, const char *points,
                            const char *history_db) {
    char path[320];
    snprintf(path, sizeof(path), "%s/opcua_cfg.json", g_root);
    FILE *f = fopen(path, "wb");
    assert_non_null(f);
    int n;
    if (history_db) {
        n = fprintf(f,
                    "{\"schema_version\":\"1.0.0\",\"enabled\":true,\"port\":0,"
                    "\"history\":true,\"history_db\":\"%s\",\"write_enable\":%s,"
                    "\"points\":%s}",
                    history_db, write_enable, points);
    } else {
        n = fprintf(f,
                    "{\"schema_version\":\"1.0.0\",\"enabled\":true,\"port\":0,"
                    "\"history\":true,\"write_enable\":%s,\"points\":%s}",
                    write_enable, points);
    }
    assert_true(n > 0);
    fclose(f);
}

static void remove_opcua_cfg(void) {
    char path[320];
    snprintf(path, sizeof(path), "%s/opcua_cfg.json", g_root);
    (void)unlink(path);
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

/* OPC UA write callbacks hand node access to the main loop, so the test pumps
 * it while the UA client call blocks on the handoff. */
typedef struct {
    uv_loop_t *loop;
    atomic_bool stop;
    pthread_t tid;
} loop_pump_t;

static void *_pump_loop(void *arg) {
    loop_pump_t *pump = (loop_pump_t *)arg;
    while (!atomic_load(&pump->stop)) {
        uv_run(pump->loop, UV_RUN_NOWAIT);
        usleep(500);
    }
    return NULL;
}

static void pump_start(loop_pump_t *pump, uv_loop_t *loop) {
    pump->loop = loop;
    atomic_init(&pump->stop, false);
    assert_int_equal(pthread_create(&pump->tid, NULL, _pump_loop, pump), 0);
}

static void pump_stop(loop_pump_t *pump) {
    atomic_store(&pump->stop, true);
    assert_int_equal(pthread_join(pump->tid, NULL), 0);
}

static void count_handle(uv_handle_t *handle, void *arg) {
    (void)handle;
    int *count = (int *)arg;
    (*count)++;
}

static void assert_loop_closable(uv_loop_t *loop) {
    int handles = 0;
    uv_walk(loop, count_handle, &handles);
    assert_int_equal(handles, 0);
    assert_int_equal(uv_loop_close(loop), 0);
}

static void seed_latest(iems_app_t *app, uint32_t tag_id, double value) {
    const edge_latest_value_port_t *port =
        iems_node_get_latest_value_port(iems_app_get_node(app));
    assert_non_null(port);
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, tag_id, value, uv_hrtime());
    assert_int_equal(port->write(port->ctx, &msg), 0);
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
    /* A container/field DNS that does not answer PTR queries makes the OPC UA
     * listen-socket getnameinfo stall ~10s; retry well past that. */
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

static double read_double(UA_Client *client, char *name) {
    UA_NodeId node = UA_NODEID_STRING(2, name);
    UA_Variant value;
    UA_Variant_init(&value);
    assert_int_equal(UA_Client_readValueAttribute(client, node, &value), UA_STATUSCODE_GOOD);
    assert_true(UA_Variant_hasScalarType(&value, &UA_TYPES[UA_TYPES_DOUBLE]));
    double out = *(UA_Double *)value.data;
    UA_Variant_clear(&value);
    return out;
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

static void write_text_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    assert_non_null(f);
    assert_true(fputs(text, f) >= 0);
    fclose(f);
}

/* Enable vendor expert methods without touching the existing OPC UA config. */
static void write_vendor_fixture(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/template", g_root);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/template/FEILTON_SIM.json", g_root);
    write_text_file(
        path,
        "{\"info\":{\"adapter\":\"feilton\"},"
        "\"read_reg\":[{\"tag\":\"SetPwrMode\",\"prot\":[3,\"0\",\"uint\",\"AB\"]},"
        "{\"tag\":\"StartReady\",\"prot\":[3,\"1\",\"uint\",\"AB\"]},"
        "{\"tag\":\"StopState\",\"prot\":[3,\"2\",\"uint\",\"AB\"]}],"
        "\"write_reg\":[{\"tag\":\"WrtActPowSet\",\"prot\":[3,\"10\",\"float\",\"ABCD\"]},"
        "{\"tag\":\"Stop\",\"prot\":[3,\"12\",\"uint\",\"AB\"]},"
        "{\"tag\":\"Start\",\"prot\":[3,\"13\",\"uint\",\"AB\"]}]}");
    snprintf(path, sizeof(path), "%s/device_config.json", g_root);
    write_text_file(
        path,
        "{\"schema_version\":\"1.0.0\",\"dev_class\":[{\"type\":\"PCS\",\"devs\":[{"
        "\"no\":\"VEND\",\"name\":\"VendorSim\",\"channel\":\"127.0.0.1:1502\","
        "\"protocol\":\"modbus_tcp\",\"template\":\"FEILTON_SIM.json\",\"addr\":\"1\","
        "\"user_def\":\"\"}]}]}");
    snprintf(path, sizeof(path), "%s/vendor_cfg.json", g_root);
    write_text_file(path,
                    "{\"schema_version\":\"1.0.0\",\"enabled\":true,\"devices\":[{"
                    "\"device\":\"VEND\",\"adapter\":\"feilton\",\"bus\":0}]}");
}

/* Configured port 0 + product read path + write gate closed. */
static void test_read_and_write_gate_closed(void **state) {
    (void)state;
    write_opcua_cfg("false", "[1001,9005]", NULL);

    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/wiring.db", g_root);
    snprintf(wal, sizeof(wal), "%s/wiring_wal.log", g_root);
    snprintf(snap, sizeof(snap), "%s/wiring_snap.bin", g_root);
    snprintf(ui, sizeof(ui), "%s/wiring_ui.sock", g_root);
    snprintf(north, sizeof(north), "%s/wiring_north.sock", g_root);
    snprintf(shm, sizeof(shm), "g3opcua_a_%d", (int)getpid());
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);

    const int port = iems_app_get_opcua_port(app);
    assert_true(port > 0);
    seed_latest(app, 1001, 231.7);
    run_loop_for(&loop, 500);

    loop_pump_t pump;
    pump_start(&pump, &loop);
    UA_Client *client = connect_client(port);
    assert_non_null(client);
    double value = read_double(client, "VOLTAGE_PHASE_A");
    assert_true(value > 231.69 && value < 231.71);
    /* write_enable=false: the product boundary rejects, value stays put. */
    assert_int_not_equal(write_double(client, "VOLTAGE_PHASE_A", 12.0), UA_STATUSCODE_GOOD);
    double unchanged = read_double(client, "VOLTAGE_PHASE_A");
    assert_true(unchanged > 231.69 && unchanged < 231.71);
    UA_Client_disconnect(client);
    UA_Client_delete(client);

    pump_stop(&pump);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
}

/* write_enable=true still routes through the aggregate root: no poll route =
 * no write, so an unrouted product tag is rejected. */
static void test_write_through_aggregate_root_rejects_unrouted(void **state) {
    (void)state;
    write_opcua_cfg("true", "[1001,9005]", NULL);

    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/wiring_b.db", g_root);
    snprintf(wal, sizeof(wal), "%s/wiring_b_wal.log", g_root);
    snprintf(snap, sizeof(snap), "%s/wiring_b_snap.bin", g_root);
    snprintf(ui, sizeof(ui), "%s/wiring_b_ui.sock", g_root);
    snprintf(north, sizeof(north), "%s/wiring_b_north.sock", g_root);
    snprintf(shm, sizeof(shm), "g3opcua_b_%d", (int)getpid());
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);

    const int port = iems_app_get_opcua_port(app);
    assert_true(port > 0);
    loop_pump_t pump;
    pump_start(&pump, &loop);
    UA_Client *client = connect_client(port);
    assert_non_null(client);
    /* 9005 has product metadata but no Modbus poll route. */
    assert_int_not_equal(write_double(client, "EMS_SSD_HIGH", 1.0), UA_STATUSCODE_GOOD);
    assert_true(read_double(client, "EMS_SSD_HIGH") == 0.0);
    UA_Client_disconnect(client);
    UA_Client_delete(client);

    pump_stop(&pump);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
}

/* A missing opcua_cfg.json leaves the server disabled and boot unchanged. */
static void test_disabled_without_config(void **state) {
    (void)state;
    remove_opcua_cfg();

    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/wiring_c.db", g_root);
    snprintf(wal, sizeof(wal), "%s/wiring_c_wal.log", g_root);
    snprintf(snap, sizeof(snap), "%s/wiring_c_snap.bin", g_root);
    snprintf(ui, sizeof(ui), "%s/wiring_c_ui.sock", g_root);
    snprintf(north, sizeof(north), "%s/wiring_c_north.sock", g_root);
    snprintf(shm, sizeof(shm), "g3opcua_c_%d", (int)getpid());
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);
    assert_int_equal(iems_app_get_opcua_port(app), -1);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
}

/* A configured but corrupt history database refuses boot instead of silently
 * falling back to the memory backend. */
static void test_corrupt_history_db_aborts_boot(void **state) {
    (void)state;
    char corrupt[512];
    snprintf(corrupt, sizeof(corrupt), "%s/corrupt_history.db", g_root);
    FILE *f = fopen(corrupt, "wb");
    assert_non_null(f);
    for (int i = 0; i < 256; i++) assert_int_equal(fputc('X', f), 'X');
    assert_int_equal(fclose(f), 0);
    /* Relative to EDGE_CONFIG_DIR (g_root). */
    write_opcua_cfg("false", "[1001]", "corrupt_history.db");

    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/wiring_d.db", g_root);
    snprintf(wal, sizeof(wal), "%s/wiring_d_wal.log", g_root);
    snprintf(snap, sizeof(snap), "%s/wiring_d_snap.bin", g_root);
    snprintf(ui, sizeof(ui), "%s/wiring_d_ui.sock", g_root);
    snprintf(north, sizeof(north), "%s/wiring_d_north.sock", g_root);
    snprintf(shm, sizeof(shm), "g3opcua_d_%d", (int)getpid());
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_not_equal(iems_app_start(app), 0);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
}

/* Read-only OPC UA (write_enable=false) must not expose ua_set_function even
 * when vendor control is enabled; ua_get_function stays available. */
static void test_read_only_vendor_method_not_registered(void **state) {
    (void)state;
    write_vendor_fixture();
    write_opcua_cfg("false", "[1001]", NULL);

    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/wiring_v.db", g_root);
    snprintf(wal, sizeof(wal), "%s/wiring_v_wal.log", g_root);
    snprintf(snap, sizeof(snap), "%s/wiring_v_snap.bin", g_root);
    snprintf(ui, sizeof(ui), "%s/wiring_v_ui.sock", g_root);
    snprintf(north, sizeof(north), "%s/wiring_v_north.sock", g_root);
    snprintf(shm, sizeof(shm), "g3opcua_v_%d", (int)getpid());
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    assert_int_equal(iems_app_start(app), 0);

    iems_vendor_control_t *vendor = iems_app_get_vendor(app);
    assert_non_null(vendor);
    assert_int_equal(iems_vendor_control_ingest(vendor, "VEND", "StartReady", 1.0), 0);
    assert_int_equal(iems_vendor_control_ingest(vendor, "VEND", "StopState", 0.0), 0);

    loop_pump_t pump;
    pump_start(&pump, &loop);
    UA_Client *client = connect_client(iems_app_get_opcua_port(app));
    assert_non_null(client);
    char out[128];
    const char *set_power[] = {"VEND", "set_power", "10"};
    assert_int_not_equal(
        call_method(client, "ua_set_function", set_power, 3, out, sizeof(out)),
        UA_STATUSCODE_GOOD);
    const char *get_on[] = {"VEND", "get_onoff"};
    assert_int_equal(call_method(client, "ua_get_function", get_on, 2, out, sizeof(out)),
                     UA_STATUSCODE_GOOD);
    assert_string_equal(out, "{\"data\":1.0,\"info\":0}");
    UA_Client_disconnect(client);
    UA_Client_delete(client);

    pump_stop(&pump);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
}

static int boot_with_history_db(const char *tag, const char *history_db) {
    write_opcua_cfg("false", "[1001]", history_db);
    char db[320], wal[320], snap[320], ui[320], north[320], shm[64];
    snprintf(db, sizeof(db), "%s/%s.db", g_root, tag);
    snprintf(wal, sizeof(wal), "%s/%s_wal.log", g_root, tag);
    snprintf(snap, sizeof(snap), "%s/%s_snap.bin", g_root, tag);
    snprintf(ui, sizeof(ui), "%s/%s_ui.sock", g_root, tag);
    snprintf(north, sizeof(north), "%s/%s_north.sock", g_root, tag);
    snprintf(shm, sizeof(shm), "g3opcua_%s_%d", tag, (int)getpid());
    iems_app_config_t cfg = {.db_path = db,
                             .shm_name = shm,
                             .wal_path = wal,
                             .snap_path = snap,
                             .ui_sock = ui,
                             .north_sock = north,
                             .config_dir = g_root};
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    iems_app_t *app = iems_app_assemble(&loop, &cfg);
    assert_non_null(app);
    int configured = 0;
    assert_true(iems_app_connect_buses(app, &configured) >= 0);
    int rc = iems_app_start(app);
    iems_app_destroy(app);
    assert_loop_closable(&loop);
    return rc;
}

/* history_db must stay inside EDGE_CONFIG_DIR: absolute paths and ".." are
 * rejected at config load, before SQLite can touch any outside file. */
static void test_history_db_traversal_refused(void **state) {
    (void)state;
    char rel[128];
    snprintf(rel, sizeof(rel), "../escape_abs_%d.db", (int)getpid());
    char escape[512];
    snprintf(escape, sizeof(escape), "%s/%s", g_root, rel);
    (void)unlink(escape);
    assert_int_not_equal(boot_with_history_db("trav", rel), 0);
    assert_int_not_equal(access(escape, F_OK), 0);

    char abs_path[512];
    snprintf(abs_path, sizeof(abs_path), "/tmp/escape_opcua_%d.db", (int)getpid());
    (void)unlink(abs_path);
    assert_int_not_equal(boot_with_history_db("abs", abs_path), 0);
    assert_int_not_equal(access(abs_path, F_OK), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_read_and_write_gate_closed, setup, teardown),
        cmocka_unit_test_setup_teardown(test_write_through_aggregate_root_rejects_unrouted, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_disabled_without_config, setup, teardown),
        cmocka_unit_test_setup_teardown(test_corrupt_history_db_aborts_boot, setup, teardown),
        cmocka_unit_test_setup_teardown(test_read_only_vendor_method_not_registered, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_history_db_traversal_refused, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
