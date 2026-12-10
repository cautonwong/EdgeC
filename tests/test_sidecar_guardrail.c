#define _GNU_SOURCE

/**
 * @file test_sidecar_guardrail.c
 * @brief Reproducible ctest guardrail for the wasm (A) and sidecar (B) profiles.
 *
 * A: build+verify a wasm .eapp, start it through app_host_runtime with the real
 *    app-host and Host ABI server, complete real ABI calls, stop gracefully.
 * B: install sidecar .eapp packages through edge_app_mgr/SQLite, start each
 *    entry through app_host_runtime in direct-spawn mode, run 3 ticks with
 *    host calls, and stop gracefully. A launcher-spawned Python entry proves
 *    the signed payload extraction and hash check when run as root.
 */

#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <openssl/evp.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "app_grant_cache.h"
#include "app_host_product_ports.h"
#include "app_host_runtime.h"
#include "app_repo_sqlite.h"
#include "edge_crypto_openssl.h"
#include "edge_launcher_client.h"
#include "edgeos/app_manifest.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_eapp.h"
#include "point_store.h"
#include "sqlite_service.h"

#define APP_ID "demo"
#define APP_BASE 131072u
#define TICK_MS 50u

static const uint8_t kSeed[32] = {9,  8,  7,  6,  5,  4,  3,  2,  1,  0,  11, 12, 13, 14, 15, 16,
                                  17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};

static const product_point_t kPoints[] = {
    {.name = "U_A", .type = EDGE_VAL_F64, .unit = "V", .min = 0.0, .max = 1000.0, .scale = 1.0},
    {.name = "voltage", .type = EDGE_VAL_F64, .unit = "V", .min = 0.0, .max = 1000.0,
     .scale = 1.0},
};
static const product_profile_t kProfile = {"iems@1", kPoints, 2};
static const app_host_tag_t kTags[] = {{.id = 1001, .name = "U_A"}, {.id = 7, .name = "voltage"}};

static point_slot_t g_slots[3];
static point_store_t g_store;
static app_grant_cache_t *g_grants;
static void *g_grants_mem;
static int g_log_calls;
static int g_now_calls;
static int g_publish_calls;
static int g_saw_probe_done;
static int g_faults;
static char g_last_log[512];
static double g_published = -1.0;

static int fake_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    if (tag_id == 1001) *dense = 0;
    else if (tag_id == 7) *dense = 1;
    else return -1;
    return 0;
}

static int fake_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample, char *reason,
                        size_t reason_size) {
    (void)ctx;
    (void)handle;
    (void)reason;
    (void)reason_size;
    g_publish_calls++;
    if (sample && sample->kind == APP_HOST_VALUE_FLOAT) g_published = sample->number;
    return 0;
}

static int fake_subscribe(void *ctx, uint32_t handle, app_host_event_cb_t on_event,
                          void *event_ctx, int32_t *out_sub_id, char *reason,
                          size_t reason_size) {
    (void)ctx;
    (void)handle;
    (void)on_event;
    (void)event_ctx;
    (void)reason;
    (void)reason_size;
    if (out_sub_id) *out_sub_id = 1;
    return 0;
}

static int fake_unsubscribe(void *ctx, int32_t sub_id) {
    (void)ctx;
    (void)sub_id;
    return 0;
}

static void fake_log(void *ctx, const char *app_id, int level, const char *message) {
    (void)ctx;
    (void)app_id;
    (void)level;
    g_log_calls++;
    snprintf(g_last_log, sizeof(g_last_log), "%s", message ? message : "");
    if (message && strstr(message, "probe done")) g_saw_probe_done = 1;
}

static uint64_t fake_now(void *ctx) {
    (void)ctx;
    g_now_calls++;
    return 1720000000123ULL;
}

static void on_fault(void *ctx, const char *app_id, int64_t status, int term_signal) {
    (void)ctx;
    (void)app_id;
    (void)status;
    (void)term_signal;
    g_faults++;
}

static app_host_product_ports_t g_product;

static void plant_points(void) {
    memset(g_slots, 0, sizeof(g_slots));
    point_store_init(&g_store, g_slots, 2, 1, NULL, NULL);
    point_slot_t value;
    memset(&value, 0, sizeof(value));
    value.value_type = EDGE_VAL_F64;
    value.quality = EDGE_QUAL_GOOD;
    value.flags = EDGE_POINT_FLAG_VALID;
    value.val.f64 = 220.5;
    (void)point_store_write(&g_store, 0, &value);
    value.val.f64 = 224.0;
    (void)point_store_write(&g_store, 1, &value);
}

static void plant_grants(void) {
    app_grant_cache_grant_t grants[] = {
        {.app_id = APP_ID, .capability = "tags.read", .scope = "U_A", .granted_at = 1},
        {.app_id = APP_ID, .capability = "tags.read", .scope = "voltage", .granted_at = 1},
        {.app_id = APP_ID, .capability = "points.publish", .scope = "app.demo.value",
         .granted_at = 1},
    };
    app_grant_cache_point_t points[] = {
        {.app_id = APP_ID, .name = "value", .slot = 0},
    };
    assert_int_equal(app_grant_cache_set(g_grants, grants, 3, points, 1, 1), 0);
}

static void reset_observations(void) {
    g_log_calls = 0;
    g_now_calls = 0;
    g_publish_calls = 0;
    g_saw_probe_done = 0;
    g_faults = 0;
    g_published = -1.0;
    g_last_log[0] = '\0';
}

static app_host_runtime_t *make_runtime(uv_loop_t *loop, int use_launcher,
                                        const char *apps_root, const char *launcher_socket) {
    g_grants_mem = calloc(1, app_grant_cache_storage_size());
    assert_non_null(g_grants_mem);
    g_grants = app_grant_cache_init_in(g_grants_mem, app_grant_cache_storage_size());
    assert_non_null(g_grants);
    plant_grants();
    plant_points();
    memset(&g_product, 0, sizeof(g_product));
    g_product.ctx = NULL;
    g_product.profile = &kProfile;
    g_product.app_base = APP_BASE;
    g_product.tags = kTags;
    g_product.tag_count = sizeof(kTags) / sizeof(kTags[0]);
    g_product.store = &g_store;
    g_product.tag_map = fake_tag_map;
    g_product.publish = fake_publish;
    g_product.subscribe = fake_subscribe;
    g_product.unsubscribe = fake_unsubscribe;
    g_product.log = fake_log;
    g_product.now_ms = fake_now;

    app_host_runtime_config_t cfg = {
        .product = &g_product,
        .grants = g_grants,
        .app_host_path = getenv("EDGEC_APP_HOST_PATH"),
        .apps_root = apps_root,
        .launcher_socket = launcher_socket,
        .launcher_ops = use_launcher ? &edge_launcher_client_ops : NULL,
        .use_launcher = use_launcher,
        .require_isolation = 0,
        .on_fault = on_fault,
    };
    app_host_runtime_t *rt = app_host_runtime_create(loop, &cfg);
    assert_non_null(rt);
    return rt;
}

static void destroy_runtime(app_host_runtime_t *rt) {
    app_host_runtime_destroy(rt);
    free(g_grants_mem);
    g_grants = NULL;
    g_grants_mem = NULL;
}

static int read_file(const char *path, uint8_t **out, size_t *out_len) {
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return -1;
    }
    long size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return -1;
    }
    uint8_t *data = malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        fclose(file);
        return -1;
    }
    fclose(file);
    *out = data;
    *out_len = (size_t)size;
    return 0;
}

static int write_file(const char *path, const void *data, size_t len, mode_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    const uint8_t *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) {
            close(fd);
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    int rc = fchmod(fd, mode);
    close(fd);
    return rc;
}

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static void remove_tree(const char *path) {
    if (path && path[0]) nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

static void wasm_manifest_json(char *buf, size_t cap, const char *id) {
    snprintf(buf, cap,
             "{\"abi\":1,\"id\":\"%s\",\"version\":\"1.0.0\",\"language\":\"c\","
             "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
             "\"limits\":{\"heapKb\":64}}",
             id);
}

static void sidecar_manifest_json(char *buf, size_t cap, const char *id, const char *language) {
    snprintf(buf, cap,
             "{\"abi\":1,\"id\":\"%s\",\"version\":\"1.0.0\",\"language\":\"%s\","
             "\"execution_profile\":\"sidecar\",\"entry\":\"app\","
             "\"limits\":{\"heapKb\":64}}",
             id, language);
}

static void validate_package(const char *manifest_json, const void *payload, size_t payload_len,
                             edge_eapp_package_t *verified) {
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(manifest_json, payload, payload_len, kSeed, &package,
                                     &package_len, reason, sizeof(reason)),
                     0);
    edge_eapp_key_t ring;
    memset(&ring, 0, sizeof(ring));
    snprintf(ring.publisher_id, sizeof(ring.publisher_id), "test");
    uint8_t public_key[EDGE_EAPP_PUBLIC_KEY_LEN];
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kSeed,
                                                 sizeof(kSeed));
    size_t key_len = sizeof(public_key);
    assert_non_null(key);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, public_key, &key_len), 1);
    EVP_PKEY_free(key);
    memcpy(ring.public_key, public_key, sizeof(public_key));
    ring.trust_level = 2;
    ring.verified = true;
    assert_int_equal(edge_eapp_validate(package, package_len, &ring, 1, verified, reason,
                                        sizeof(reason)),
                     0);
    assert_int_equal(verified->wasm_len, payload_len);
    if (payload_len) assert_memory_equal(verified->wasm, payload, payload_len);
    free(package);
}

/* ---- A: wasm package through runtime + real app-host + ABI server ---------- */

static void test_wasm_profile_guardrail(void **state) {
    (void)state;
    const char *app_host = getenv("EDGEC_APP_HOST_PATH");
    const char *probe = getenv("EDGEC_ABI_PROBE_WASM");
    assert_non_null(app_host);
    assert_non_null(probe);

    uint8_t *wasm = NULL;
    size_t wasm_len = 0;
    assert_int_equal(read_file(probe, &wasm, &wasm_len), 0);
    char manifest[384];
    wasm_manifest_json(manifest, sizeof(manifest), APP_ID);
    edge_eapp_package_t verified;
    validate_package(manifest, wasm, wasm_len, &verified);

    char tmp[] = "/tmp/edgec-sidecar-wasm-XXXXXX";
    assert_non_null(mkdtemp(tmp));
    chmod(tmp, 0755);
    char wasm_path[256];
    snprintf(wasm_path, sizeof(wasm_path), "%s/app.wasm", tmp);
    assert_int_equal(write_file(wasm_path, verified.wasm, verified.wasm_len, 0644), 0);
    edge_eapp_package_free(&verified);
    free(wasm);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    reset_observations();
    app_host_runtime_t *rt = make_runtime(&loop, 0, tmp, NULL);
    assert_int_equal(app_host_runtime_start_ex(rt, APP_ID, wasm_path, 64, 64, 8, 0, 0, 0,
                                               TICK_MS, APP_EXECUTION_PROFILE_WASM),
                     0);
    int pid = app_host_runtime_pid(rt, APP_ID);
    assert_true(pid > 0);
    assert_int_equal(kill(pid, 0), 0);
    assert_int_equal(app_host_runtime_is_running(rt, APP_ID), 1);

    uint64_t ticks = 0;
    uint64_t skipped = 0;
    int saw_tick = 0;
    for (int i = 0; i < 500; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        if (app_host_runtime_tick_counters(rt, APP_ID, &ticks, &skipped) == 0 && ticks >= 1) {
            saw_tick = 1;
        }
        if (saw_tick && g_publish_calls >= 1 && g_log_calls >= 1) break;
        usleep(10000);
    }
    assert_int_equal(saw_tick, 1);
    assert_true(g_publish_calls >= 1);
    assert_true(g_published > 221.4 && g_published < 221.6);
    assert_int_equal(g_saw_probe_done, 1);

    app_host_runtime_stop(rt, APP_ID);
    for (int i = 0; i < 300 && app_host_runtime_is_running(rt, APP_ID); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    assert_int_equal(app_host_runtime_is_running(rt, APP_ID), 0);
    uint64_t sent = 0, acked = 0, expired = 0;
    app_host_runtime_stop_counters(rt, &sent, &acked, &expired);
    assert_int_equal(sent, 1);
    assert_int_equal(acked, 1);
    assert_int_equal(expired, 0);
    assert_int_equal(g_faults, 0);

    destroy_runtime(rt);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    remove_tree(tmp);
}

/* ---- B: installed sidecar package through runtime (direct spawn) ----------- */

static void run_sidecar_direct(const char *entry_path, const char *language) {
    const char *app_host = getenv("EDGEC_APP_HOST_PATH");
    assert_non_null(app_host);
    if (!entry_path || access(entry_path, R_OK) != 0) skip();
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    assert_int_equal(read_file(entry_path, &payload, &payload_len), 0);

    char manifest_json[384];
    sidecar_manifest_json(manifest_json, sizeof(manifest_json), APP_ID, language);
    edge_eapp_package_t verified;
    validate_package(manifest_json, payload, payload_len, &verified);

    char tmp[] = "/tmp/edgec-sidecar-direct-XXXXXX";
    assert_non_null(mkdtemp(tmp));
    chmod(tmp, 0755);
    char apps_dir[256];
    snprintf(apps_dir, sizeof(apps_dir), "%s/apps", tmp);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    char db_path[256];
    snprintf(db_path, sizeof(db_path), "%s/registry.db", tmp);
    sqlite_config_t db_cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &db_cfg);
    assert_non_null(db);
    app_manifest_t manifest;
    assert_int_equal(edge_app_mgr_parse_manifest_json(manifest_json, &manifest), 0);
    void *mgr_mem = malloc(edge_app_mgr_storage_size());
    assert_non_null(mgr_mem);
    edge_app_repo_t repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr =
        edge_app_mgr_create_with_repo_in(mgr_mem, edge_app_mgr_storage_size(), &loop, &repo, NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, apps_dir);
    assert_int_equal(edge_app_mgr_install(mgr, &manifest, verified.wasm, verified.wasm_len), 0);
    edge_eapp_package_free(&verified);

    app_manifest_t stored;
    assert_int_equal(edge_app_mgr_get_app(mgr, APP_ID, &stored), 0);
    assert_string_equal(stored.execution_profile, "sidecar");
    struct stat st;
    assert_int_equal(stat(stored.wasm_path, &st), 0);
    assert_true((st.st_mode & S_IXUSR) != 0);
    free(payload);

    reset_observations();
    app_host_runtime_t *rt = make_runtime(&loop, 0, apps_dir, NULL);
    assert_int_equal(app_host_runtime_start_ex(rt, APP_ID, stored.wasm_path, 64, 64, 8, 0, 0, 0,
                                               TICK_MS, APP_EXECUTION_PROFILE_SIDECAR),
                     0);
    int pid = app_host_runtime_pid(rt, APP_ID);
    assert_true(pid > 0);
    assert_int_equal(kill(pid, 0), 0);

    uint64_t ticks = 0;
    uint64_t skipped = 0;
    for (int i = 0; i < 600; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        (void)app_host_runtime_tick_counters(rt, APP_ID, &ticks, &skipped);
        if (ticks >= 3 && g_log_calls >= 3 && g_now_calls >= 3) break;
        usleep(10000);
    }
    assert_true(ticks >= 3);
    assert_true(g_log_calls >= 3);
    assert_true(g_now_calls >= 3);
    assert_non_null(strstr(g_last_log, "heartbeat"));
    assert_int_equal(kill(pid, 0), 0);

    app_host_runtime_stop(rt, APP_ID);
    for (int i = 0; i < 300 && app_host_runtime_is_running(rt, APP_ID); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    assert_int_equal(app_host_runtime_is_running(rt, APP_ID), 0);
    uint64_t sent = 0, acked = 0, expired = 0;
    app_host_runtime_stop_counters(rt, &sent, &acked, &expired);
    assert_int_equal(sent, 1);
    assert_int_equal(acked, 1);
    assert_int_equal(expired, 0);
    assert_int_equal(g_faults, 0);
    assert_int_equal(edge_app_mgr_get_app(mgr, APP_ID, &stored), 0);
    assert_string_equal(stored.execution_profile, "sidecar");

    destroy_runtime(rt);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    sqlite_svc_destroy(db);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    remove_tree(tmp);
}

static void test_sidecar_go_guardrail(void **state) {
    (void)state;
    run_sidecar_direct(getenv("EDGEC_SIDECAR_GO_ENTRY"), "go");
}

static void test_sidecar_python_guardrail(void **state) {
    (void)state;
    const char *python_entry = getenv("EDGEC_SIDECAR_PYTHON_ENTRY");
    if (!python_entry || access(python_entry, R_OK) != 0) skip();

    uint8_t *payload = NULL;
    size_t payload_len = 0;
    assert_int_equal(read_file(python_entry, &payload, &payload_len), 0);
    char manifest[384];
    sidecar_manifest_json(manifest, sizeof(manifest), APP_ID, "python");
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    /* Sidecar packages are ELF only now; a shebang entry must be refused. */
    assert_int_not_equal(edge_eapp_build(manifest, payload, payload_len, kSeed, &package,
                                         &package_len, reason, sizeof(reason)),
                         0);
    assert_non_null(strstr(reason, "ELF"));
    free(payload);
}

static void test_sidecar_quickjs_guardrail(void **state) {
    (void)state;
    run_sidecar_direct(getenv("EDGEC_SIDECAR_QUICKJS_ENTRY"), "js");
}

/* ---- B: launcher path (signed payload extraction + hash) ------------------ */

static int wait_for_socket(const char *path, pid_t pid) {
    for (int i = 0; i < 300; i++) {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode)) return 0;
        int status = 0;
        if (waitpid(pid, &status, WNOHANG) == pid) return -1;
        usleep(10000);
    }
    return -1;
}

static pid_t start_launcher(const char *socket_path, const char *apps_root, const char *pubkey,
                            const char *peers, const char *cgroup_root) {
    const char *launcher = getenv("EDGEC_LAUNCHER_PATH");
    if (!launcher || access(launcher, X_OK) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execl(launcher, "edgeos-launcher", "--socket", socket_path, "--peers-file", peers,
              "--pubkey", pubkey, "--apps-root", apps_root, "--cgroup-root", cgroup_root,
              "--allow-sidecar-experimental", (char *)NULL);
        _exit(127);
    }
    if (wait_for_socket(socket_path, pid) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    return pid;
}

static pid_t g_launcher_pid;
static char g_launcher_tmp[128];

static int launcher_teardown(void **state) {
    (void)state;
    if (g_launcher_pid > 0) {
        kill(g_launcher_pid, SIGKILL);
        waitpid(g_launcher_pid, NULL, 0);
        g_launcher_pid = 0;
    }
    if (g_launcher_tmp[0]) {
        remove_tree(g_launcher_tmp);
        g_launcher_tmp[0] = '\0';
    }
    return 0;
}

static void test_sidecar_launcher_guardrail(void **state) {
    (void)state;
    if (geteuid() != 0) skip();
    const char *sidecar_entry = getenv("EDGEC_SIDECAR_GO_ENTRY");
    if (!sidecar_entry || access(sidecar_entry, R_OK) != 0 ||
        !getenv("EDGEC_LAUNCHER_PATH")) {
        skip();
    }

    char tmp[] = "/tmp/edgec-sidecar-launcher-XXXXXX";
    assert_non_null(mkdtemp(tmp));
    chmod(tmp, 0755);
    snprintf(g_launcher_tmp, sizeof(g_launcher_tmp), "%s", tmp);
    g_launcher_pid = 0;
    char apps_dir[256];
    char cgroup_root[256];
    char socket_path[256];
    char pubkey_path[256];
    char peers_path[256];
    snprintf(apps_dir, sizeof(apps_dir), "%s/apps", tmp);
    snprintf(cgroup_root, sizeof(cgroup_root), "%s/cgroup", tmp);
    snprintf(socket_path, sizeof(socket_path), "%s/launcher.sock", tmp);
    snprintf(pubkey_path, sizeof(pubkey_path), "%s/launcher.pub", tmp);
    snprintf(peers_path, sizeof(peers_path), "%s/peers.conf", tmp);
    assert_int_equal(mkdir(apps_dir, 0755), 0);
    assert_int_equal(mkdir(cgroup_root, 0755), 0);

    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kSeed, sizeof(kSeed));
    assert_non_null(key);
    uint8_t public_key[32];
    size_t key_len = sizeof(public_key);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, public_key, &key_len), 1);
    EVP_PKEY_free(key);
    assert_int_equal(write_file(pubkey_path, public_key, sizeof(public_key), 0644), 0);
    char peers[32];
    snprintf(peers, sizeof(peers), "%u\n", (unsigned)geteuid());
    assert_int_equal(write_file(peers_path, peers, strlen(peers), 0644), 0);

    pid_t launcher = start_launcher(socket_path, apps_dir, pubkey_path, peers_path, cgroup_root);
    if (launcher <= 0) {
        remove_tree(tmp);
        fail_msg("launcher did not start");
        return;
    }
    g_launcher_pid = launcher;

    uint8_t *payload = NULL;
    size_t payload_len = 0;
    assert_int_equal(read_file(sidecar_entry, &payload, &payload_len), 0);
    char manifest_json[384];
    sidecar_manifest_json(manifest_json, sizeof(manifest_json), APP_ID, "go");
    edge_eapp_package_t verified;
    validate_package(manifest_json, payload, payload_len, &verified);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    char db_path[256];
    snprintf(db_path, sizeof(db_path), "%s/registry.db", tmp);
    sqlite_config_t db_cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &db_cfg);
    assert_non_null(db);
    app_manifest_t manifest;
    assert_int_equal(edge_app_mgr_parse_manifest_json(manifest_json, &manifest), 0);
    void *mgr_mem = malloc(edge_app_mgr_storage_size());
    assert_non_null(mgr_mem);
    edge_app_repo_t repo = app_repo_sqlite(db);
    edge_app_mgr_t *mgr =
        edge_app_mgr_create_with_repo_in(mgr_mem, edge_app_mgr_storage_size(), &loop, &repo, NULL);
    assert_non_null(mgr);
    edge_app_mgr_set_apps_dir(mgr, apps_dir);
    assert_int_equal(edge_app_mgr_install(mgr, &manifest, verified.wasm, verified.wasm_len), 0);

    char app_dir[320];
    char package_path[352];
    snprintf(app_dir, sizeof(app_dir), "%s/%s", apps_dir, APP_ID);
    snprintf(package_path, sizeof(package_path), "%s/package.eapp", app_dir);
    edge_eapp_package_free(&verified);

    /* Rebuild the signed package bytes for the launcher to verify. */
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(manifest_json, payload, payload_len, kSeed, &package,
                                     &package_len, reason, sizeof(reason)),
                     0);
    assert_int_equal(write_file(package_path, package, package_len, 0644), 0);
    free(package);
    free(payload);

    reset_observations();
    app_host_runtime_t *rt = make_runtime(&loop, 1, apps_dir, socket_path);
    assert_int_equal(app_host_runtime_start_ex(rt, APP_ID, package_path, 64, 64, 8, 0, 0, 0,
                                               TICK_MS, APP_EXECUTION_PROFILE_SIDECAR),
                     0);
    int pid = app_host_runtime_pid(rt, APP_ID);
    assert_true(pid > 0);
    assert_int_equal(kill(pid, 0), 0);

    uint64_t ticks = 0;
    uint64_t skipped = 0;
    for (int i = 0; i < 800; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        (void)app_host_runtime_tick_counters(rt, APP_ID, &ticks, &skipped);
        if (ticks >= 3 && g_log_calls >= 3 && g_now_calls >= 3) break;
        usleep(10000);
    }
    assert_true(ticks >= 3);
    assert_true(g_log_calls >= 3);
    assert_true(g_now_calls >= 3);
    char target[352];
    snprintf(target, sizeof(target), "%s/app.payload", app_dir);
    assert_int_equal(access(target, X_OK), 0);

    app_host_runtime_stop(rt, APP_ID);
    for (int i = 0; i < 300 && app_host_runtime_is_running(rt, APP_ID); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    assert_int_equal(app_host_runtime_is_running(rt, APP_ID), 0);
    uint64_t sent = 0, acked = 0, expired = 0;
    app_host_runtime_stop_counters(rt, &sent, &acked, &expired);
    assert_int_equal(sent, 1);
    assert_int_equal(acked, 1);
    assert_int_equal(expired, 0);

    destroy_runtime(rt);
    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    sqlite_svc_destroy(db);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    kill(launcher, SIGTERM);
    waitpid(launcher, NULL, 0);
    g_launcher_pid = 0;
    unlink(socket_path);
    remove_tree(tmp);
    g_launcher_tmp[0] = '\0';
}

int main(void) {
    assert_int_equal(edge_crypto_openssl_register(), 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_wasm_profile_guardrail),
        cmocka_unit_test(test_sidecar_go_guardrail),
        cmocka_unit_test(test_sidecar_python_guardrail),
        cmocka_unit_test(test_sidecar_quickjs_guardrail),
        cmocka_unit_test_setup_teardown(test_sidecar_launcher_guardrail, NULL, launcher_teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
