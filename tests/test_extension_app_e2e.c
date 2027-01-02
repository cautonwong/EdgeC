/**
 * @file test_extension_app_e2e.c
 * @brief EAP-6 real end-to-end test: signed native .eapp packages launched by
 *        edgeos-launcher under edge_app_mgr and real host ports.
 *
 * The reference driver/connector ELF payloads are packaged with app.yaml
 * manifests, signed, verified, installed through edge_app_mgr, and started by
 * app_host_runtime through the real edgeos-launcher. Covers AC-4 batching,
 * AC-6 kill -9 crash isolation and autonomous restart without health_tick(),
 * AC-7 durable stream redelivery plus app-scoped secret_get, and AC-9 private
 * data_dir SQLite persistence across .eapp upgrade plus isolation/quota.
 */

#define _GNU_SOURCE

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <openssl/evp.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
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
#include "edge_app_data.h"
#include "edge_crypto_openssl.h"
#include "edge_launcher_client.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_secret.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_eapp.h"
#include "iems_app_profile.h"
#include "iems_device_io.h"
#include "point_store.h"
#include "sqlite_service.h"

#define APP_BASE 16u
#define APP_CAP 4096u
#define DRIVER_ID "ref-driver"
#define CONNECTOR_ID "ref-connector"
#define CLOUD_SECRET "s3cr3t-v1"
#define DRIVER_SECRET "driver-only"

#ifndef EDGEC_REF_DRIVER_MANIFEST_PATH
#define EDGEC_REF_DRIVER_MANIFEST_PATH ""
#endif
#ifndef EDGEC_REF_CONNECTOR_MANIFEST_PATH
#define EDGEC_REF_CONNECTOR_MANIFEST_PATH ""
#endif

static const uint8_t kSeed[32] = {9,  8,  7,  6,  5,  4,  3,  2,  1,  0,  11, 12,
                                  13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24,
                                  25, 26, 27, 28, 29, 30, 31, 32};

typedef struct {
    uv_loop_t loop;
    char root[160];
    char apps_dir[220];
    char data_root[220];
    char cgroup_root[220];
    char launcher_socket[240];
    char pubkey_path[240];
    char peers_path[240];
    char device_key_path[240];
    char stream_path[240];
    char app_host_path[512];
    char launcher_path[512];
    char driver_bin[512];
    char connector_bin[512];
    char driver_manifest[512];
    char connector_manifest[512];
    pid_t launcher_pid;
    sqlite_svc_t *db;
    edge_app_mgr_t *mgr;
    void *mgr_mem;
    edge_secret_sqlite_storage_t secret_storage;
    edge_secret_store_t secrets;
    app_host_runtime_t *runtime;
    point_slot_t *slots;
    point_store_t store;
    app_grant_cache_t *grants;
    void *grants_mem;
    product_profile_t profile;
    app_host_tag_t tags[2];
    app_host_product_ports_t product;
    sqlite3 *stream_db;
    int driver_logs;
    int connector_logs;
    int publish_calls;
    double last_published;
    int last_log_count;
    char last_log[512];
    int fault_count;
    int64_t last_fault_status;
    int last_fault_signal;
    int restart_count;
    int auto_restart;
    uint32_t restart_delay_ms;
    int loop_ready;
    int command_submit_calls;
    int command_deny;
    uint32_t last_command_handle;
    double last_command_value;
    char last_command_req[64];
    int ptmx_fd;
    char fake_device[128];
    const char *device_allowlist[1];
    iems_device_io_policy_t device_policy;
    int device_open_attempts;
    size_t device_fd_count;
    int last_device_fds[APP_HOST_DEVICE_IO_MAX];
    int driver_device_logs;
} fixture_t;

typedef struct {
    uint8_t *payload;
    size_t payload_len;
    void *package;
    size_t package_len;
    edge_eapp_package_t verified;
    app_manifest_t manifest;
    char *manifest_json;
} built_app_t;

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

static int read_file_alloc(const char *path, uint8_t **out, size_t *out_len) {
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return -1;
    }
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return -1;
    }
    uint8_t *data = malloc((size_t)size + 1);
    if (!data) {
        fclose(file);
        return -1;
    }
    if (size > 0 && fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        fclose(file);
        return -1;
    }
    data[size] = '\0';
    fclose(file);
    *out = data;
    *out_len = (size_t)size;
    return 0;
}

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static void remove_tree(const char *path) {
    if (path && path[0]) nftw(path, remove_entry, 64, FTW_DEPTH | FTW_PHYS);
}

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

static pid_t start_launcher(const char *launcher, const char *socket_path, const char *apps_root,
                            const char *pubkey, const char *peers, const char *cgroup_root,
                            const char *data_root) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        (void)prctl(PR_SET_PDEATHSIG, SIGKILL);
        execl(launcher, "edgeos-launcher", "--socket", socket_path, "--peers-file", peers,
              "--pubkey", pubkey, "--apps-root", apps_root, "--cgroup-root", cgroup_root,
              "--data-root", data_root, "--allow-egress", "localhost", (char *)NULL);
        _exit(127);
    }
    if (wait_for_socket(socket_path, pid) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    return pid;
}

static void derive_public_key(uint8_t public_key[32]) {
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kSeed, sizeof(kSeed));
    assert_non_null(key);
    size_t len = 32;
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, public_key, &len), 1);
    assert_int_equal(len, 32);
    EVP_PKEY_free(key);
}

static void make_keyring(edge_eapp_key_t *ring) {
    memset(ring, 0, sizeof(*ring));
    snprintf(ring->publisher_id, sizeof(ring->publisher_id), "eap6-test");
    derive_public_key(ring->public_key);
    ring->trust_level = 2;
    ring->verified = true;
}

static void resolve_path(const char *env_name, const char *rel_from_exe, char *out, size_t cap) {
    const char *value = getenv(env_name);
    if (value && value[0]) {
        snprintf(out, cap, "%s", value);
        return;
    }
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    assert_true(n > 0);
    exe[n] = '\0';
    char *slash = strrchr(exe, '/');
    assert_non_null(slash);
    *slash = '\0';
    size_t elen = strlen(exe);
    size_t rlen = strlen(rel_from_exe);
    if (elen + 1 + rlen + 1 > cap) {
        out[0] = '\0';
        return;
    }
    memcpy(out, exe, elen);
    out[elen] = '/';
    memcpy(out + elen + 1, rel_from_exe, rlen + 1);
}

static void resolve_fixture_paths(fixture_t *f) {
    const char *manifest_driver = getenv("EDGEC_REF_DRIVER_MANIFEST");
    const char *manifest_connector = getenv("EDGEC_REF_CONNECTOR_MANIFEST");
    if (manifest_driver && manifest_driver[0]) {
        snprintf(f->driver_manifest, sizeof(f->driver_manifest), "%s", manifest_driver);
    } else {
        snprintf(f->driver_manifest, sizeof(f->driver_manifest), "%s",
                 EDGEC_REF_DRIVER_MANIFEST_PATH);
    }
    if (manifest_connector && manifest_connector[0]) {
        snprintf(f->connector_manifest, sizeof(f->connector_manifest), "%s", manifest_connector);
    } else {
        snprintf(f->connector_manifest, sizeof(f->connector_manifest), "%s",
                 EDGEC_REF_CONNECTOR_MANIFEST_PATH);
    }
    resolve_path("EDGEC_REF_DRIVER", "ext_ref_driver", f->driver_bin, sizeof(f->driver_bin));
    resolve_path("EDGEC_REF_CONNECTOR", "ext_ref_connector", f->connector_bin,
                 sizeof(f->connector_bin));
    resolve_path("EDGEC_APP_HOST_PATH", "../targets/app-host/app-host", f->app_host_path,
                 sizeof(f->app_host_path));
    resolve_path("EDGEC_LAUNCHER_PATH", "../targets/edgeos-launcher/edgeos-launcher",
                 f->launcher_path, sizeof(f->launcher_path));
    assert_true(access(f->driver_bin, X_OK) == 0);
    assert_true(access(f->connector_bin, X_OK) == 0);
    assert_true(access(f->app_host_path, X_OK) == 0);
    assert_true(access(f->launcher_path, X_OK) == 0);
    assert_true(access(f->driver_manifest, R_OK) == 0);
    assert_true(access(f->connector_manifest, R_OK) == 0);
}

/* ---- product ports ------------------------------------------------------- */

static int test_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    if (tag_id != 7 && tag_id != 8) return -1;
    *dense = tag_id - 7;
    return 0;
}

static int test_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample, char *reason,
                        size_t reason_size) {
    fixture_t *f = ctx;
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = sample->quality == APP_HOST_QUALITY_BAD
                       ? (uint8_t)EDGE_QUAL_BAD
                       : (sample->quality == APP_HOST_QUALITY_UNCERTAIN
                              ? (uint8_t)EDGE_QUAL_UNCERTAIN
                              : (uint8_t)EDGE_QUAL_GOOD);
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = sample->kind == APP_HOST_VALUE_INTEGER ? (double)sample->integer : sample->number;
    slot.source_ts_ns = sample->source_ts ? sample->source_ts * 1000000ULL : 0;
    slot.server_ts_ns = slot.source_ts_ns;
    if (point_store_write(&f->store, handle, &slot) != 0) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    f->publish_calls++;
    f->last_published = slot.val.f64;
    return 0;
}

static int test_command_submit(void *ctx, const char *app_id, uint32_t handle,
                               const app_host_sample_t *value, const char *req_id,
                               char *out_req_id, size_t out_cap, char *reason,
                               size_t reason_size) {
    fixture_t *f = ctx;
    (void)app_id;
    if (!f || !value || !req_id) {
        snprintf(reason, reason_size, "invalid");
        return -1;
    }
    if (f->command_deny) {
        snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    f->command_submit_calls++;
    f->last_command_handle = handle;
    f->last_command_value = value->kind == APP_HOST_VALUE_INTEGER
                                ? (double)value->integer
                                : value->number;
    snprintf(f->last_command_req, sizeof(f->last_command_req), "%s", req_id);
    if (out_req_id && out_cap) snprintf(out_req_id, out_cap, "%s", req_id);
    return 0;
}

static void test_log(void *ctx, const char *app_id, int level, const char *message) {
    (void)app_id;
    (void)level;
    fixture_t *f = ctx;
    f->last_log_count++;
    snprintf(f->last_log, sizeof(f->last_log), "%s", message ? message : "");
    if (!message) return;
    if (strstr(message, "ref-driver published 10 samples")) f->driver_logs++;
    if (strstr(message, "ref-driver device fd 4 ok")) f->driver_device_logs++;
    if (strstr(message, "ref-connector run pid=")) f->connector_logs++;
}

static const char *fixture_key_path(void *ctx) {
    fixture_t *f = ctx;
    return f->device_key_path;
}

static void wipe_bytes(void *ptr, size_t len) {
    volatile unsigned char *bytes = (volatile unsigned char *)ptr;
    while (len--) *bytes++ = 0;
}

static int test_secret_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                           char *reason, size_t reason_size) {
    fixture_t *f = ctx;
    if (!out || cap == 0) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    out[0] = '\0';
    size_t len = 0;
    edge_secret_result_t rc =
        edge_secret_get_for_app(&f->secrets, app_id, key, out, cap - 1, &len);
    if (rc == EDGE_SECRET_OK && len < cap) {
        out[len] = '\0';
        return 0;
    }
    wipe_bytes(out, cap);
    if (rc == EDGE_SECRET_TOO_LARGE || (rc == EDGE_SECRET_OK && len >= cap)) {
        snprintf(reason, reason_size, "too_large");
    } else if (rc == EDGE_SECRET_INVALID) {
        snprintf(reason, reason_size, "not_found");
    } else {
        snprintf(reason, reason_size, "internal");
    }
    return -1;
}

/* ---- stream SQLite backing (host product callback) ----------------------- */

static int stream_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    sqlite3_free(err);
    return rc == SQLITE_OK ? 0 : -1;
}

static int stream_open(fixture_t *f) {
    if (f->stream_db) return 0;
    if (sqlite3_open(f->stream_path, &f->stream_db) != SQLITE_OK) {
        sqlite3_close(f->stream_db);
        f->stream_db = NULL;
        return -1;
    }
    return stream_exec(f->stream_db,
                       "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;"
                       "CREATE TABLE IF NOT EXISTS stream_records("
                       "cursor INTEGER PRIMARY KEY, handle INTEGER, ts_ms INTEGER,"
                       "value REAL, quality TEXT, source_ts INTEGER);"
                       "CREATE TABLE IF NOT EXISTS stream_ack("
                       "app_id TEXT PRIMARY KEY, cursor INTEGER);");
}

static void stream_close(fixture_t *f) {
    if (f->stream_db) sqlite3_close(f->stream_db);
    f->stream_db = NULL;
}

static int stream_seed(fixture_t *f, int64_t cursor, int64_t handle, int64_t ts_ms,
                       double value) {
    if (stream_open(f) != 0) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(f->stream_db,
                           "INSERT OR REPLACE INTO stream_records"
                           "(cursor,handle,ts_ms,value,quality,source_ts) VALUES(?,?,?,?,?,?)",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, cursor);
    sqlite3_bind_int64(stmt, 2, handle);
    sqlite3_bind_int64(stmt, 3, ts_ms);
    sqlite3_bind_double(stmt, 4, value);
    sqlite3_bind_text(stmt, 5, "good", -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 6, ts_ms);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

static uint64_t stream_acked_cursor(fixture_t *f, const char *app_id) {
    if (!f->stream_db) return 0;
    sqlite3_stmt *stmt = NULL;
    uint64_t cursor = 0;
    if (sqlite3_prepare_v2(f->stream_db, "SELECT cursor FROM stream_ack WHERE app_id=?", -1,
                           &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
        if (sqlite3_step(stmt) == SQLITE_ROW) cursor = (uint64_t)sqlite3_column_int64(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return cursor;
}

static int allowed_handle(const uint32_t *allowed, size_t count, uint32_t handle) {
    for (size_t i = 0; i < count; i++) {
        if (allowed[i] == handle) return 1;
    }
    return 0;
}

static int test_stream_pull(void *ctx, const char *app_id, const uint32_t *allowed_handles,
                            size_t allowed_count, uint64_t after_cursor, uint32_t limit,
                            app_host_stream_record_t *records, size_t cap, size_t *count,
                            char *reason, size_t reason_size) {
    fixture_t *f = ctx;
    if (!f->stream_db || !records || !count || cap == 0) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    uint64_t acked = stream_acked_cursor(f, app_id);
    uint64_t floor = after_cursor > acked ? after_cursor : acked;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(f->stream_db,
                           "SELECT cursor,handle,ts_ms,value,source_ts FROM stream_records "
                           "WHERE cursor > ? ORDER BY cursor ASC",
                           -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)floor);
    size_t out = 0;
    while (out < cap && out < limit) {
        int step = sqlite3_step(stmt);
        if (step == SQLITE_DONE) break;
        if (step != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            snprintf(reason, reason_size, "internal");
            return -1;
        }
        uint32_t handle = (uint32_t)sqlite3_column_int64(stmt, 1);
        if (!allowed_handle(allowed_handles, allowed_count, handle)) continue;
        app_host_stream_record_t *rec = &records[out];
        memset(rec, 0, sizeof(*rec));
        rec->cursor = (uint64_t)sqlite3_column_int64(stmt, 0);
        rec->handle = handle;
        rec->ts_ms = (uint64_t)sqlite3_column_int64(stmt, 2);
        rec->sample.kind = APP_HOST_VALUE_FLOAT;
        rec->sample.number = sqlite3_column_double(stmt, 3);
        rec->sample.quality = APP_HOST_QUALITY_GOOD;
        rec->sample.source_ts = (uint64_t)sqlite3_column_int64(stmt, 4);
        out++;
    }
    sqlite3_finalize(stmt);
    *count = out;
    return 0;
}

static int test_stream_ack(void *ctx, const char *app_id, uint64_t cursor, char *reason,
                           size_t reason_size) {
    fixture_t *f = ctx;
    if (!f->stream_db) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    if (cursor == 0) return 0;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(f->stream_db,
                           "INSERT INTO stream_ack(app_id,cursor) VALUES(?,?) "
                           "ON CONFLICT(app_id) DO UPDATE SET cursor="
                           "CASE WHEN cursor < excluded.cursor THEN excluded.cursor ELSE cursor END",
                           -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)cursor);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    return 0;
}

/* ---- supervision callbacks ----------------------------------------------- */

static int test_prepare_data_dir(void *ctx, const char *data_root, const char *app_id, uint32_t uid,
                                 uint32_t gid) {
    (void)ctx;
    return edge_app_data_prepare(data_root, app_id, uid, gid);
}

static void test_on_fault(void *ctx, const char *app_id, int64_t status, int term_signal) {
    fixture_t *f = ctx;
    f->fault_count++;
    f->last_fault_status = status;
    f->last_fault_signal = term_signal;
    char reason[96];
    snprintf(reason, sizeof(reason), "app-host exit status=%lld signal=%d", (long long)status,
             term_signal);
    (void)edge_app_mgr_report_fault(f->mgr, app_id, reason);
    if (!f->auto_restart) return;
    app_manifest_t manifest;
    if (edge_app_mgr_get_app(f->mgr, app_id, &manifest) != 0) return;
    uint32_t heap_kb = manifest.heap_limit_kb ? manifest.heap_limit_kb : 64;
    (void)app_host_runtime_restart_later_ex(
        f->runtime, app_id, manifest.wasm_path, f->restart_delay_ms ? f->restart_delay_ms : 200,
        heap_kb, 64, 8, 0, 0, 0, 0, iems_app_profile_of(&manifest));
}

static void test_on_restarted(void *ctx, const char *app_id) {
    fixture_t *f = ctx;
    f->restart_count++;
    (void)edge_app_mgr_start(f->mgr, app_id);
}

/* ---- fixture setup / teardown -------------------------------------------- */

static void fixture_set_grants(fixture_t *f, int allow_command, int allow_device) {
    static const struct {
        const char *app_id;
        const char *capability;
        const char *scope;
        uint64_t granted_at;
    } spec[] = {
        {DRIVER_ID, "points.publish", "app.ref-driver.value", 1},
        {DRIVER_ID, "tags.read", "U_A", 1},
        {DRIVER_ID, "device_io", NULL, 1},
        {CONNECTOR_ID, "stream.read", "U_A", 1},
        {CONNECTOR_ID, "tags.read", "U_A", 1},
        {CONNECTOR_ID, "secrets.read", "cloud.token", 1},
        {CONNECTOR_ID, "secrets.read", "driver.secret", 1},
        {CONNECTOR_ID, "command.submit", "U_A", 2},
    };
    app_grant_cache_grant_t all[sizeof(spec) / sizeof(spec[0])];
    memset(all, 0, sizeof(all));
    for (size_t i = 0; i < sizeof(spec) / sizeof(spec[0]); i++) {
        snprintf(all[i].app_id, sizeof(all[i].app_id), "%s", spec[i].app_id);
        snprintf(all[i].capability, sizeof(all[i].capability), "%s", spec[i].capability);
        const char *scope = spec[i].scope ? spec[i].scope : f->fake_device;
        snprintf(all[i].scope, sizeof(all[i].scope), "%s", scope);
        all[i].granted_at = spec[i].granted_at;
    }
    app_grant_cache_grant_t selected[8];
    size_t count = 0;
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (!allow_command && strcmp(all[i].capability, "command.submit") == 0) continue;
        if (!allow_device && strcmp(all[i].capability, "device_io") == 0) continue;
        selected[count++] = all[i];
    }
    const app_grant_cache_point_t points[] = {
        {.app_id = DRIVER_ID, .name = "value", .slot = 0, .contract_version = 1, .retention = 0},
    };
    assert_int_equal(app_grant_cache_set(f->grants, selected, count, points,
                                         sizeof(points) / sizeof(points[0]), 1),
                     0);
}

static int fixture_device_open(void *ctx, const app_host_device_open_request_t *req,
                               int *out_fds, size_t max_fds, char *reason, size_t reason_size) {
    fixture_t *f = ctx;
    f->device_open_attempts++;
    int n = iems_device_open_port(&f->device_policy, req, out_fds, max_fds, reason, reason_size);
    if (n > 0) {
        f->device_fd_count = (size_t)n;
        for (int i = 0; i < n && i < APP_HOST_DEVICE_IO_MAX; i++) {
            f->last_device_fds[i] = out_fds[i];
        }
    }
    return n;
}

static void fixture_setup(fixture_t *f) {
    memset(f, 0, sizeof(*f));
    resolve_fixture_paths(f);
    char root_tmpl[] = "/tmp/edgec-eap6-e2e-XXXXXX";
    assert_non_null(mkdtemp(root_tmpl));
    assert_int_equal(chmod(root_tmpl, 0755), 0);
    snprintf(f->root, sizeof(f->root), "%s", root_tmpl);
    snprintf(f->apps_dir, sizeof(f->apps_dir), "%s/apps", f->root);
    snprintf(f->data_root, sizeof(f->data_root), "%s/data", f->root);
    snprintf(f->cgroup_root, sizeof(f->cgroup_root), "%s/cgroup", f->root);
    snprintf(f->launcher_socket, sizeof(f->launcher_socket), "%s/launcher.sock", f->root);
    snprintf(f->pubkey_path, sizeof(f->pubkey_path), "%s/launcher.pub", f->root);
    snprintf(f->peers_path, sizeof(f->peers_path), "%s/peers.conf", f->root);
    snprintf(f->device_key_path, sizeof(f->device_key_path), "%s/device.key", f->root);
    snprintf(f->stream_path, sizeof(f->stream_path), "%s/stream.db", f->root);
    assert_int_equal(mkdir(f->apps_dir, 0755), 0);
    assert_int_equal(mkdir(f->data_root, 0755), 0);
    assert_int_equal(mkdir(f->cgroup_root, 0755), 0);
    assert_int_equal(chmod(f->data_root, 0755), 0);

    uint8_t public_key[32];
    derive_public_key(public_key);
    assert_int_equal(write_file(f->pubkey_path, public_key, sizeof(public_key), 0644), 0);
    char peers[32];
    snprintf(peers, sizeof(peers), "%u\n", (unsigned)geteuid());
    assert_int_equal(write_file(f->peers_path, peers, strlen(peers), 0644), 0);
    f->launcher_pid = start_launcher(f->launcher_path, f->launcher_socket, f->apps_dir,
                                     f->pubkey_path, f->peers_path, f->cgroup_root,
                                     f->data_root);
    assert_true(f->launcher_pid > 0);

    assert_int_equal(uv_loop_init(&f->loop), 0);
    f->loop_ready = 1;
    char db_path[240];
    snprintf(db_path, sizeof(db_path), "%s/registry.db", f->root);
    sqlite_config_t db_cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    f->db = sqlite_svc_create(&f->loop, &db_cfg);
    assert_non_null(f->db);
    f->mgr_mem = malloc(edge_app_mgr_storage_size());
    assert_non_null(f->mgr_mem);
    edge_app_repo_t repo = app_repo_sqlite(f->db);
    f->mgr = edge_app_mgr_create_with_repo_in(f->mgr_mem, edge_app_mgr_storage_size(), &f->loop,
                                              &repo, NULL);
    assert_non_null(f->mgr);
    edge_app_mgr_set_apps_dir(f->mgr, f->apps_dir);

    uint8_t device_key[32];
    for (size_t i = 0; i < sizeof(device_key); i++) device_key[i] = (uint8_t)(0x40 + i);
    assert_int_equal(write_file(f->device_key_path, device_key, sizeof(device_key), 0600), 0);
    f->secrets = edge_secret_sqlite(f->db, fixture_key_path, f, &f->secret_storage);
    char secret_reason[128] = "";
    assert_int_equal(edge_secret_set(&f->secrets, CONNECTOR_ID, "cloud.token", CLOUD_SECRET,
                                     strlen(CLOUD_SECRET), secret_reason, sizeof(secret_reason)),
                     EDGE_SECRET_OK);
    assert_int_equal(edge_secret_set(&f->secrets, DRIVER_ID, "driver.secret", DRIVER_SECRET,
                                     strlen(DRIVER_SECRET), secret_reason, sizeof(secret_reason)),
                     EDGE_SECRET_OK);

    size_t total = APP_BASE + APP_CAP;
    assert_int_equal(posix_memalign((void **)&f->slots, 64, total * sizeof(point_slot_t)), 0);
    memset(f->slots, 0, total * sizeof(point_slot_t));
    assert_int_equal(point_store_init(&f->store, f->slots, APP_BASE, APP_CAP, NULL, NULL), 0);

    f->grants_mem = calloc(1, app_grant_cache_storage_size());
    assert_non_null(f->grants_mem);
    f->grants = app_grant_cache_init_in(f->grants_mem, app_grant_cache_storage_size());
    assert_non_null(f->grants);

    f->ptmx_fd = -1;
    int ptmx = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    assert_true(ptmx >= 0);
    assert_int_equal(grantpt(ptmx), 0);
    assert_int_equal(unlockpt(ptmx), 0);
    char *slave = ptsname(ptmx);
    assert_non_null(slave);
    int pn = snprintf(f->fake_device, sizeof(f->fake_device), "%s", slave);
    assert_true(pn > 0 && (size_t)pn < sizeof(f->fake_device));
    f->ptmx_fd = ptmx;
    f->device_allowlist[0] = f->fake_device;
    f->device_policy.allowlist = f->device_allowlist;
    f->device_policy.allowlist_count = 1;
    fixture_set_grants(f, 0, 1);
    assert_int_equal(write(f->ptmx_fd, "D\n", 2), 2);

    f->tags[0] = (app_host_tag_t){7, "U_A"};
    f->tags[1] = (app_host_tag_t){8, "U_B"};
    f->profile = (product_profile_t){.profile = "iems@1", .points = NULL, .count = 0};
    f->product = (app_host_product_ports_t){
        .ctx = f,
        .profile = &f->profile,
        .app_base = APP_BASE,
        .tags = f->tags,
        .tag_count = 2,
        .store = &f->store,
        .tag_map = test_tag_map,
        .publish = test_publish,
        .log = test_log,
        .stream_pull = test_stream_pull,
        .stream_ack = test_stream_ack,
        .secret_get = test_secret_get,
        .command_submit = test_command_submit,
    };

    app_host_runtime_config_t cfg = {
        .product = &f->product,
        .grants = f->grants,
        .app_host_path = f->app_host_path,
        .apps_root = f->apps_dir,
        .data_dir_root = f->data_root,
        .prepare_data_dir = test_prepare_data_dir,
        .device_open_port = fixture_device_open,
        .device_open_port_ctx = f,
        .launcher_socket = f->launcher_socket,
        .launcher_ops = &edge_launcher_client_ops,
        .use_launcher = 1,
        .require_isolation = 0,
        .on_fault = test_on_fault,
        .on_fault_ctx = f,
        .on_restarted = test_on_restarted,
        .on_restarted_ctx = f,
    };
    f->runtime = app_host_runtime_create(&f->loop, &cfg);
    assert_non_null(f->runtime);
    assert_int_equal(stream_open(f), 0);
}

static void fixture_close(fixture_t *f) {
    if (!f) return;
    if (f->runtime) {
        app_host_runtime_destroy(f->runtime);
        f->runtime = NULL;
    }
    if (f->loop_ready) {
        for (int i = 0; i < 50; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    }
    if (f->mgr) {
        edge_app_mgr_destroy(f->mgr);
        f->mgr = NULL;
    }
    free(f->mgr_mem);
    f->mgr_mem = NULL;
    if (f->db) {
        sqlite_svc_destroy(f->db);
        f->db = NULL;
    }
    stream_close(f);
    free(f->grants_mem);
    f->grants_mem = NULL;
    free(f->slots);
    f->slots = NULL;
    if (f->loop_ready) {
        for (int i = 0; i < 50; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
        (void)uv_loop_close(&f->loop);
        f->loop_ready = 0;
    }
    if (f->launcher_pid > 0) {
        int reaped = 0;
        (void)kill(f->launcher_pid, SIGTERM);
        for (int i = 0; i < 100; i++) {
            int status = 0;
            pid_t rc = waitpid(f->launcher_pid, &status, WNOHANG);
            if (rc == f->launcher_pid) {
                reaped = 1;
                break;
            }
            if (rc < 0) break;
            usleep(10000);
        }
        if (!reaped) {
            (void)kill(f->launcher_pid, SIGKILL);
            (void)waitpid(f->launcher_pid, NULL, 0);
        }
        f->launcher_pid = 0;
    }
    if (f->ptmx_fd >= 0) {
        close(f->ptmx_fd);
        f->ptmx_fd = -1;
    }
    if (f->root[0]) remove_tree(f->root);
}

static int fixture_cmocka_setup(void **state) {
    fixture_t *f = calloc(1, sizeof(*f));
    assert_non_null(f);
    *state = f;
    fixture_setup(f);
    return 0;
}

static int fixture_cmocka_teardown(void **state) {
    fixture_t *f = *(fixture_t **)state;
    if (f) {
        fixture_close(f);
        free(f);
    }
    *state = NULL;
    return 0;
}

/* ---- packaging / signing helpers ----------------------------------------- */

static void sha256_hex(const uint8_t *data, size_t len, char hex_out[65]) {
    uint8_t digest[32];
    unsigned int digest_len = 0;
    assert_int_equal(EVP_Digest(data, len, digest, &digest_len, EVP_sha256(), NULL), 1);
    assert_int_equal(digest_len, 32);
    for (size_t i = 0; i < sizeof(digest); i++) snprintf(hex_out + i * 2, 3, "%02x", digest[i]);
}

static char *manifest_with_version(const char *yaml_path, const char *version,
                                   const char *entry_sha256_hex) {
    uint8_t *text = NULL;
    size_t text_len = 0;
    assert_int_equal(read_file_alloc(yaml_path, &text, &text_len), 0);
    cJSON *root = cJSON_Parse((const char *)text);
    free(text);
    assert_non_null(root);
    cJSON_DeleteItemFromObjectCaseSensitive(root, "version");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "entry_sha256");
    cJSON_AddStringToObject(root, "version", version);
    cJSON_AddStringToObject(root, "entry_sha256", entry_sha256_hex);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    assert_non_null(json);
    return json;
}

static void build_native_app(const char *yaml_path, const char *version, const char *elf_path,
                             built_app_t *out) {
    memset(out, 0, sizeof(*out));
    assert_int_equal(read_file_alloc(elf_path, &out->payload, &out->payload_len), 0);
    assert_true(out->payload_len > 4);
    assert_memory_equal(out->payload, "\x7f" "ELF", 4);
    char sha[65];
    sha256_hex(out->payload, out->payload_len, sha);
    out->manifest_json = manifest_with_version(yaml_path, version, sha);
    char reason[EDGE_EAPP_REASON_SIZE];
    if (edge_app_manifest_validate_json(out->manifest_json, reason, sizeof(reason)) != 0) {
        fail_msg("manifest rejected: %s", reason);
        return;
    }
    assert_int_equal(edge_eapp_build(out->manifest_json, out->payload, out->payload_len, kSeed,
                                     &out->package, &out->package_len, reason, sizeof(reason)),
                     0);
    edge_eapp_key_t ring;
    make_keyring(&ring);
    assert_int_equal(edge_eapp_validate(out->package, out->package_len, &ring, 1,
                                        &out->verified, reason, sizeof(reason)),
                     0);
    assert_int_equal(out->verified.wasm_len, out->payload_len);
    assert_memory_equal(out->verified.wasm, out->payload, out->payload_len);
    assert_int_equal(edge_app_mgr_parse_manifest_json(out->manifest_json, &out->manifest), 0);
    assert_string_equal(out->manifest.execution_profile, "native");
    assert_string_equal(out->manifest.version, version);
}

static void built_app_free(built_app_t *app) {
    free(app->payload);
    free(app->package);
    free(app->manifest_json);
    edge_eapp_package_free(&app->verified);
    memset(app, 0, sizeof(*app));
}

static void package_path_for(const fixture_t *f, const char *app_id, char *out, size_t cap) {
    int n = snprintf(out, cap, "%s/%s/package.eapp", f->apps_dir, app_id);
    assert_true(n > 0 && (size_t)n < cap);
}

static void write_manifest_file(const fixture_t *f, const char *app_id, const char *json) {
    char path[320];
    int n = snprintf(path, sizeof(path), "%s/%s/manifest.json", f->apps_dir, app_id);
    assert_true(n > 0 && (size_t)n < sizeof(path));
    assert_int_equal(write_file(path, json, strlen(json), 0644), 0);
}

static void install_native_app(fixture_t *f, const char *app_id, built_app_t *app,
                               char *package_path, size_t cap) {
    assert_int_equal(edge_app_mgr_install(f->mgr, &app->manifest, app->verified.wasm,
                                          app->verified.wasm_len),
                     0);
    package_path_for(f, app_id, package_path, cap);
    assert_int_equal(write_file(package_path, app->package, app->package_len, 0644), 0);
    write_manifest_file(f, app_id, app->manifest_json);
}

static void upgrade_native_app(fixture_t *f, const char *app_id, built_app_t *app,
                               char *package_path, size_t cap) {
    char reason[200] = "";
    int rc = edge_app_mgr_upgrade(f->mgr, &app->manifest, app->verified.wasm,
                                  app->verified.wasm_len, NULL, 0, NULL, reason, sizeof(reason));
    if (rc != 0) fail_msg("upgrade failed: %s", reason);
    package_path_for(f, app_id, package_path, cap);
    assert_int_equal(write_file(package_path, app->package, app->package_len, 0644), 0);
    write_manifest_file(f, app_id, app->manifest_json);
}

/* ---- runtime / process helpers ------------------------------------------- */

static int start_ref_app(fixture_t *f, const char *app_id, const char *package_path) {
    app_manifest_t manifest;
    assert_int_equal(edge_app_mgr_get_app(f->mgr, app_id, &manifest), 0);
    return app_host_runtime_start_ex(f->runtime, app_id, package_path, 64, 64, 8, 0, 0, 0, 0,
                                     iems_app_profile_of(&manifest));
}

static void wait_no_running(fixture_t *f, const char *app_id) {
    for (int i = 0; i < 1500; i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
        if (!app_host_runtime_is_running(f->runtime, app_id)) return;
        usleep(10000);
    }
    fail_msg("%s still running after wait", app_id);
}

static void wait_driver_ready(fixture_t *f, int batches) {
    for (int i = 0; i < 2000; i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
        if (f->driver_logs >= batches && f->publish_calls >= batches * 10 &&
            app_host_runtime_is_running(f->runtime, DRIVER_ID)) {
            return;
        }
        usleep(10000);
    }
    fail_msg("driver wait timeout logs=%d publish=%d last=%s", f->driver_logs, f->publish_calls,
             f->last_log);
}

static void wait_connector_run(fixture_t *f, int runs, uint64_t expected_acked) {
    for (int i = 0; i < 2000; i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
        uint64_t acked = stream_acked_cursor(f, CONNECTOR_ID);
        if (f->connector_logs >= runs && acked >= expected_acked &&
            app_host_runtime_is_running(f->runtime, CONNECTOR_ID)) {
            return;
        }
        usleep(10000);
    }
    fail_msg("connector wait timeout logs=%d acked=%llu last=%s", f->connector_logs,
             (unsigned long long)stream_acked_cursor(f, CONNECTOR_ID), f->last_log);
}

static void wait_driver_restarted(fixture_t *f, pid_t old_pid) {
    for (int i = 0; i < 2500; i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
        if (f->restart_count >= 1 && app_host_runtime_is_running(f->runtime, DRIVER_ID) &&
            f->publish_calls >= 20) {
            pid_t pid = app_host_runtime_pid(f->runtime, DRIVER_ID);
            if (pid > 0 && pid != old_pid) return;
        }
        usleep(10000);
    }
    fail_msg("driver did not restart logs=%d publish=%d restarts=%d", f->driver_logs,
             f->publish_calls, f->restart_count);
}

static void stop_and_assert_grace(fixture_t *f, const char *app_id) {
    uint64_t s0 = 0, a0 = 0, e0 = 0;
    app_host_runtime_stop_counters(f->runtime, &s0, &a0, &e0);
    app_host_runtime_stop(f->runtime, app_id);
    wait_no_running(f, app_id);
    uint64_t s1 = 0, a1 = 0, e1 = 0;
    app_host_runtime_stop_counters(f->runtime, &s1, &a1, &e1);
    assert_int_equal(s1 - s0, 1);
    assert_int_equal(a1 - a0, 1);
    assert_int_equal(e1 - e0, 0);
}

static int process_uid(pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    FILE *file = fopen(path, "r");
    if (!file) return -1;
    char line[256];
    int uid = -1;
    while (fgets(line, sizeof(line), file)) {
        if (strncmp(line, "Uid:", 4) == 0) {
            (void)sscanf(line, "Uid:\t%d", &uid);
            break;
        }
    }
    fclose(file);
    return uid;
}

static void assert_launcher_uid(pid_t pid) {
    int uid = process_uid(pid);
    assert_true(uid >= (int)EDGEC_LAUNCH_UID_MIN && uid <= (int)EDGEC_LAUNCH_UID_MAX);
}

static void read_point_slot(fixture_t *f, uint32_t handle, point_slot_t *slot) {
    bool stale = false;
    assert_int_equal(point_store_read(&f->store, handle, slot, &stale), 0);
}

/* ---- connector data_dir inspection --------------------------------------- */

static uint64_t fnv1a64(const char *text) {
    uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)text; p && *p; p++) {
        hash ^= (uint64_t)*p;
        hash *= 1099511628211ULL;
    }
    return hash;
}

static int copy_if_present(const char *src, const char *dst) {
    uint8_t *data = NULL;
    size_t len = 0;
    if (read_file_alloc(src, &data, &len) != 0) return -1;
    int rc = write_file(dst, data, len, 0644);
    free(data);
    return rc;
}

static void open_connector_snapshot(fixture_t *f, sqlite3 **out_db) {
    char inspect[240];
    snprintf(inspect, sizeof(inspect), "%s/inspect", f->root);
    remove_tree(inspect);
    assert_int_equal(mkdir(inspect, 0755), 0);
    char src[300];
    char dst[300];
    char wal_dst[300];
    snprintf(src, sizeof(src), "%s/%s/connector.db", f->data_root, CONNECTOR_ID);
    snprintf(dst, sizeof(dst), "%s/connector.db", inspect);
    assert_int_equal(copy_if_present(src, dst), 0);
    snprintf(src, sizeof(src), "%s/%s/connector.db-wal", f->data_root, CONNECTOR_ID);
    snprintf(wal_dst, sizeof(wal_dst), "%s/connector.db-wal", inspect);
    (void)copy_if_present(src, wal_dst);
    sqlite3 *db = NULL;
    assert_int_equal(sqlite3_open_v2(dst, &db, SQLITE_OPEN_READWRITE, NULL), SQLITE_OK);
    assert_non_null(db);
    *out_db = db;
}

static void close_connector_snapshot(fixture_t *f, sqlite3 *db) {
    sqlite3_close(db);
    char inspect[240];
    snprintf(inspect, sizeof(inspect), "%s/inspect", f->root);
    remove_tree(inspect);
}

static int sql_int(sqlite3 *db, const char *sql) {
    sqlite3_stmt *stmt = NULL;
    int value = -1;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) value = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
    } else {
        fprintf(stderr, "sql_int prepare failed (%d): %s [%s]\n", rc, sqlite3_errmsg(db), sql);
    }
    return value;
}

static void connector_check(sqlite3 *db, const char *name, char *out, size_t cap) {
    sqlite3_stmt *stmt = NULL;
    out[0] = '\0';
    assert_int_equal(sqlite3_prepare_v2(db, "SELECT value FROM checks WHERE name=?1", -1, &stmt,
                                        NULL),
                     SQLITE_OK);
    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    snprintf(out, cap, "%s", (const char *)sqlite3_column_text(stmt, 0));
    sqlite3_finalize(stmt);
}

static void verify_connector_checks(sqlite3 *db, const char *expected_pulled,
                                    const char *expected_command) {
    char value[128];
    connector_check(db, "secret_cloud", value, sizeof(value));
    assert_string_equal(value, "ok");
    connector_check(db, "secret_cloud_hash", value, sizeof(value));
    char expected_hash[32];
    snprintf(expected_hash, sizeof(expected_hash), "%016llx",
             (unsigned long long)fnv1a64(CLOUD_SECRET));
    assert_string_equal(value, expected_hash);
    connector_check(db, "secret_cross_result", value, sizeof(value));
    assert_string_equal(value, "not_found");
    connector_check(db, "root_write_errno", value, sizeof(value));
    int root_errno = atoi(value);
    assert_true(root_errno == EROFS || root_errno == EACCES);
    connector_check(db, "sibling_read_errno", value, sizeof(value));
    assert_int_equal(atoi(value), EACCES);
    connector_check(db, "core_db_read_errno", value, sizeof(value));
    assert_int_equal(atoi(value), EACCES);
    connector_check(db, "stream_pull", value, sizeof(value));
    assert_string_equal(value, "ok");
    connector_check(db, "stream_pulled", value, sizeof(value));
    assert_string_equal(value, expected_pulled);
    connector_check(db, "egress_proxy", value, sizeof(value));
    assert_string_equal(value, "denied");
    connector_check(db, "egress_socket_errno", value, sizeof(value));
    assert_int_equal(atoi(value), EPERM);
    connector_check(db, "command_submit_result", value, sizeof(value));
    assert_string_equal(value, expected_command);
    if (strcmp(expected_command, "ok") == 0) {
        connector_check(db, "command_submit_req_id", value, sizeof(value));
        assert_string_equal(value, "connector-req-1");
    }
}

static int data_dir_contains(const char *data_dir, const char *needle) {
    const char *names[] = {"connector.db", "connector.db-wal", "connector.db-shm"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char path[320];
        snprintf(path, sizeof(path), "%s/%s", data_dir, names[i]);
        uint8_t *data = NULL;
        size_t len = 0;
        if (read_file_alloc(path, &data, &len) != 0) continue;
        int found = len >= strlen(needle) && memmem(data, len, needle, strlen(needle)) != NULL;
        free(data);
        if (found) return 1;
    }
    return 0;
}

/* ---- command_write observation ------------------------------------------- */

typedef struct {
    int done;
    int ok;
    char req_id[64];
    char code[64];
    char detail[128];
} command_obs_t;

static void on_command_done(void *ctx, const char *req_id, int ok, const char *code,
                            const char *detail) {
    command_obs_t *obs = ctx;
    obs->done = 1;
    obs->ok = ok;
    snprintf(obs->req_id, sizeof(obs->req_id), "%s", req_id ? req_id : "");
    snprintf(obs->code, sizeof(obs->code), "%s", code ? code : "");
    snprintf(obs->detail, sizeof(obs->detail), "%s", detail ? detail : "");
}

static void wait_command_done(fixture_t *f, command_obs_t *obs) {
    for (int i = 0; i < 1000; i++) {
        uv_run(&f->loop, UV_RUN_NOWAIT);
        if (obs->done) return;
        usleep(10000);
    }
    fail_msg("command_write ack timeout");
}

/* ---- tests --------------------------------------------------------------- */

static void test_driver_ac4_and_crash_ac6(void **state) {
    if (geteuid() != 0) {
        skip();
        return;
    }
    fixture_t *f = *(fixture_t **)state;
    pid_t core_pid = getpid();
    built_app_t driver;
    build_native_app(f->driver_manifest, "1.0.0", f->driver_bin, &driver);
    char package_path[300];
    install_native_app(f, DRIVER_ID, &driver, package_path, sizeof(package_path));
    built_app_free(&driver);

    app_manifest_t stored;
    assert_int_equal(edge_app_mgr_get_app(f->mgr, DRIVER_ID, &stored), 0);
    assert_string_equal(stored.version, "1.0.0");
    assert_string_equal(stored.execution_profile, "native");
    assert_int_equal(stored.state, APP_STATE_INSTALLED);

    assert_int_equal(edge_app_mgr_start(f->mgr, DRIVER_ID), 0);
    f->auto_restart = 1;
    f->restart_delay_ms = 300;
    assert_int_equal(start_ref_app(f, DRIVER_ID, package_path), 0);
    wait_driver_ready(f, 1);
    assert_int_equal(f->driver_device_logs, 1);
    assert_int_equal(f->device_open_attempts, 1);
    assert_int_equal(f->device_fd_count, 1);
    errno = 0;
    assert_int_equal(fcntl(f->last_device_fds[0], F_GETFD), -1);
    assert_int_equal(errno, EBADF);
    pid_t pid1 = app_host_runtime_pid(f->runtime, DRIVER_ID);
    assert_true(pid1 > 0);
    assert_launcher_uid(pid1);
    assert_string_equal(app_host_runtime_app_health(f->runtime, DRIVER_ID), "online");
    point_slot_t slot;
    read_point_slot(f, APP_BASE, &slot);
    assert_int_equal(slot.quality, (uint8_t)EDGE_QUAL_GOOD);
    assert_float_equal(slot.val.f64, 10.0, 0.0);
    assert_int_equal(f->publish_calls, 10);
    assert_int_equal(getpid(), core_pid);

    /* Core -> driver command_write settles through the app's command_ack. */
    command_obs_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    uint64_t deadline = app_host_product_now_ms() + 5000;
    assert_int_equal(app_host_runtime_send_command_write(f->runtime, DRIVER_ID, "e2e-cmd-1",
                                                         APP_BASE, 42.5, deadline,
                                                         on_command_done, &cmd),
                     0);
    wait_command_done(f, &cmd);
    assert_int_equal(cmd.ok, 1);
    assert_string_equal(cmd.req_id, "e2e-cmd-1");
    assert_string_equal(cmd.detail, "driver applied");

    assert_int_equal(kill(pid1, SIGKILL), 0);
    wait_no_running(f, DRIVER_ID);
    assert_int_equal(f->fault_count, 1);
    assert_int_equal(f->last_fault_signal, SIGKILL);
    assert_int_equal(getpid(), core_pid);
    /* Offline marking happens on process exit; no manual health_tick() call. */
    read_point_slot(f, APP_BASE, &slot);
    assert_int_equal(slot.quality, (uint8_t)EDGE_QUAL_BAD);
    assert_float_equal(slot.val.f64, 10.0, 0.0);

    wait_driver_restarted(f, pid1);
    pid_t pid2 = app_host_runtime_pid(f->runtime, DRIVER_ID);
    assert_true(pid2 > 0 && pid2 != pid1);
    assert_launcher_uid(pid2);
    assert_true(f->publish_calls >= 20);
    read_point_slot(f, APP_BASE, &slot);
    assert_int_equal(slot.quality, (uint8_t)EDGE_QUAL_GOOD);
    assert_float_equal(slot.val.f64, 10.0, 0.0);
    assert_string_equal(app_host_runtime_app_health(f->runtime, DRIVER_ID), "online");
    assert_int_equal(edge_app_mgr_get_app(f->mgr, DRIVER_ID, &stored), 0);
    assert_int_equal(stored.state, APP_STATE_RUNNING);
    assert_true(stored.restart_count >= 1);
    assert_true(stored.last_fault_ms != 0);
    assert_int_equal(getpid(), core_pid);

    stop_and_assert_grace(f, DRIVER_ID);
    assert_int_equal(f->fault_count, 1);
}

static void prepare_connector_fixtures(fixture_t *f) {
    char sibling_dir[260];
    char sibling_file[300];
    snprintf(sibling_dir, sizeof(sibling_dir), "%s/ref-other", f->data_root);
    snprintf(sibling_file, sizeof(sibling_file), "%s/secret.txt", sibling_dir);
    assert_int_equal(mkdir(sibling_dir, 0700), 0);
    assert_int_equal(chmod(sibling_dir, 0700), 0);
    assert_int_equal(write_file(sibling_file, "sibling-secret", 14, 0600), 0);
    char core_db[260];
    snprintf(core_db, sizeof(core_db), "%s/core.db", f->root);
    assert_int_equal(write_file(core_db, "core-secret", 11, 0600), 0);
    assert_int_equal(stream_seed(f, 1, 7, 1720000000000LL, 1.5), 0);
    assert_int_equal(stream_seed(f, 2, 7, 1720000001000LL, 2.5), 0);
    assert_int_equal(stream_seed(f, 3, 7, 1720000002000LL, 3.5), 0);
    assert_int_equal(stream_seed(f, 4, 8, 1720000003000LL, 4.5), 0);
}

static void verify_connector_data_dir(fixture_t *f, int expected_runs, const char *pulled,
                                      const char *expected_command) {
    char data_dir[260];
    snprintf(data_dir, sizeof(data_dir), "%s/%s", f->data_root, CONNECTOR_ID);
    struct stat st;
    assert_int_equal(stat(data_dir, &st), 0);
    assert_true(S_ISDIR(st.st_mode));
    assert_int_equal(st.st_mode & 0777, 0700);
    assert_true((int)st.st_uid >= (int)EDGEC_LAUNCH_UID_MIN);
    uint64_t usage = 0;
    assert_int_equal(edge_app_data_usage(f->data_root, CONNECTOR_ID, &usage), 0);
    assert_true(usage > 0);
    assert_int_equal(data_dir_contains(data_dir, CLOUD_SECRET), 0);
    assert_int_equal(data_dir_contains(data_dir, DRIVER_SECRET), 0);

    sqlite3 *db = NULL;
    open_connector_snapshot(f, &db);
    assert_int_equal(sql_int(db, "SELECT COUNT(*) FROM runs"), expected_runs);
    assert_int_equal(sql_int(db, "SELECT COUNT(*) FROM deliveries"), 3);
    verify_connector_checks(db, pulled, expected_command);
    close_connector_snapshot(f, db);
}

static void test_connector_ac7_ac9_upgrade(void **state) {
    if (geteuid() != 0) {
        skip();
        return;
    }
    fixture_t *f = *(fixture_t **)state;
    pid_t core_pid = getpid();
    prepare_connector_fixtures(f);
    f->auto_restart = 0;

    built_app_t connector_v1;
    build_native_app(f->connector_manifest, "1.0.0", f->connector_bin, &connector_v1);
    char package_path[300];
    install_native_app(f, CONNECTOR_ID, &connector_v1, package_path, sizeof(package_path));
    built_app_free(&connector_v1);
    app_manifest_t stored;
    assert_int_equal(edge_app_mgr_get_app(f->mgr, CONNECTOR_ID, &stored), 0);
    assert_string_equal(stored.version, "1.0.0");
    assert_string_equal(stored.execution_profile, "native");

    /* Run 1: persist records and secrets in data_dir, then die by kill -9
     * before acking the stream. command_submit is core-gated (no grant yet)
     * and the unallowlisted egress probe is denied through the live broker. */
    assert_int_equal(edge_app_mgr_start(f->mgr, CONNECTOR_ID), 0);
    assert_int_equal(start_ref_app(f, CONNECTOR_ID, package_path), 0);
    wait_connector_run(f, 1, 0);
    pid_t pid1 = app_host_runtime_pid(f->runtime, CONNECTOR_ID);
    assert_true(pid1 > 0);
    assert_launcher_uid(pid1);
    assert_int_equal(stream_acked_cursor(f, CONNECTOR_ID), 0);
    assert_int_equal(kill(pid1, SIGKILL), 0);
    wait_no_running(f, CONNECTOR_ID);
    assert_int_equal(f->fault_count, 1);
    assert_int_equal(f->last_fault_signal, SIGKILL);
    assert_int_equal(getpid(), core_pid);
    assert_int_equal(stream_acked_cursor(f, CONNECTOR_ID), 0);
    assert_int_equal(edge_app_mgr_get_app(f->mgr, CONNECTOR_ID, &stored), 0);
    assert_int_equal(stored.state, APP_STATE_FAULTED);
    assert_true(stored.restart_count >= 1);
    {
        char data_dir[260];
        snprintf(data_dir, sizeof(data_dir), "%s/%s", f->data_root, CONNECTOR_ID);
        sqlite3 *db = NULL;
        open_connector_snapshot(f, &db);
        assert_int_equal(sql_int(db, "SELECT COUNT(*) FROM runs"), 1);
        assert_int_equal(sql_int(db, "SELECT COUNT(*) FROM deliveries"), 3);
        verify_connector_checks(db, "3", "denied_not_granted");
        close_connector_snapshot(f, db);
    }

    /* Grant command.submit before run 2; the next run must reach the core gate. */
    fixture_set_grants(f, 1, 1);

    /* Run 2: unacked records redeliver and the durable cursor advances to 3. */
    char ack_path[320];
    snprintf(ack_path, sizeof(ack_path), "%s/%s/ack_now", f->data_root, CONNECTOR_ID);
    assert_int_equal(write_file(ack_path, "1", 1, 0644), 0);
    assert_int_equal(edge_app_mgr_start(f->mgr, CONNECTOR_ID), 0);
    assert_int_equal(start_ref_app(f, CONNECTOR_ID, package_path), 0);
    wait_connector_run(f, 2, 3);
    pid_t pid2 = app_host_runtime_pid(f->runtime, CONNECTOR_ID);
    assert_true(pid2 > 0 && pid2 != pid1);
    assert_launcher_uid(pid2);
    assert_int_equal(stream_acked_cursor(f, CONNECTOR_ID), 3);
    assert_true(f->command_submit_calls >= 1);
    assert_int_equal(f->last_command_handle, 7);
    assert_float_equal(f->last_command_value, 12.5, 0.0);
    assert_string_equal(f->last_command_req, "connector-req-1");
    stop_and_assert_grace(f, CONNECTOR_ID);
    assert_int_equal(f->fault_count, 1);
    assert_int_equal(edge_app_mgr_stop(f->mgr, CONNECTOR_ID), 0);
    verify_connector_data_dir(f, 2, "3", "ok");

    /* Upgrade to 2.0.0 while stopped; data_dir must survive the .eapp swap. */
    built_app_t connector_v2;
    build_native_app(f->connector_manifest, "2.0.0", f->connector_bin, &connector_v2);
    upgrade_native_app(f, CONNECTOR_ID, &connector_v2, package_path, sizeof(package_path));
    built_app_free(&connector_v2);
    assert_int_equal(edge_app_mgr_get_app(f->mgr, CONNECTOR_ID, &stored), 0);
    assert_string_equal(stored.version, "2.0.0");
    assert_string_equal(stored.prev_version, "1.0.0");
    assert_string_equal(stored.execution_profile, "native");

    /* Run 3 under the upgraded package still sees the same private DB. */
    assert_int_equal(edge_app_mgr_start(f->mgr, CONNECTOR_ID), 0);
    assert_int_equal(start_ref_app(f, CONNECTOR_ID, package_path), 0);
    wait_connector_run(f, 3, 3);
    pid_t pid3 = app_host_runtime_pid(f->runtime, CONNECTOR_ID);
    assert_true(pid3 > 0 && pid3 != pid2);
    assert_launcher_uid(pid3);
    assert_true(f->command_submit_calls >= 2);
    stop_and_assert_grace(f, CONNECTOR_ID);
    assert_int_equal(edge_app_mgr_stop(f->mgr, CONNECTOR_ID), 0);
    verify_connector_data_dir(f, 3, "0", "ok");
    assert_int_equal(getpid(), core_pid);

    /* AC-9 quota: exceeding limits.storage_kb refuses a new launch. */
    char big_path[320];
    snprintf(big_path, sizeof(big_path), "%s/%s/oversize.bin", f->data_root, CONNECTOR_ID);
    uint8_t *big = malloc(512 * 1024);
    assert_non_null(big);
    memset(big, 'q', 512 * 1024);
    assert_int_equal(write_file(big_path, big, 512 * 1024, 0644), 0);
    free(big);
    uint64_t usage = 0;
    assert_int_equal(edge_app_data_usage(f->data_root, CONNECTOR_ID, &usage), 0);
    assert_true(usage > 256 * 1024);
    assert_int_not_equal(start_ref_app(f, CONNECTOR_ID, package_path), 0);
    int logs_before = f->connector_logs;
    for (int i = 0; i < 20; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    assert_int_equal(app_host_runtime_is_running(f->runtime, CONNECTOR_ID), 0);
    assert_int_equal(f->connector_logs, logs_before);
    assert_int_equal(unlink(big_path), 0);
}

static void test_device_io_denied_fails_closed(void **state) {
    if (geteuid() != 0) {
        skip();
        return;
    }
    fixture_t *f = *(fixture_t **)state;
    fixture_set_grants(f, 0, 0);
    built_app_t driver;
    build_native_app(f->driver_manifest, "1.0.0", f->driver_bin, &driver);
    char package_path[300];
    install_native_app(f, DRIVER_ID, &driver, package_path, sizeof(package_path));
    built_app_free(&driver);
    assert_int_not_equal(start_ref_app(f, DRIVER_ID, package_path), 0);
    for (int i = 0; i < 20; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    assert_int_equal(app_host_runtime_is_running(f->runtime, DRIVER_ID), 0);
    assert_int_equal(app_host_runtime_pid(f->runtime, DRIVER_ID), -1);
    assert_int_equal(f->device_open_attempts, 1);
    assert_int_equal(f->device_fd_count, 0);
    assert_int_equal(f->driver_logs, 0);
    assert_int_equal(f->driver_device_logs, 0);
}

static void test_device_io_revoked_on_restart_fails_closed(void **state) {
    if (geteuid() != 0) {
        skip();
        return;
    }
    fixture_t *f = *(fixture_t **)state;
    built_app_t driver;
    build_native_app(f->driver_manifest, "1.0.0", f->driver_bin, &driver);
    char package_path[300];
    install_native_app(f, DRIVER_ID, &driver, package_path, sizeof(package_path));
    built_app_free(&driver);
    assert_int_equal(edge_app_mgr_start(f->mgr, DRIVER_ID), 0);
    assert_int_equal(start_ref_app(f, DRIVER_ID, package_path), 0);
    wait_driver_ready(f, 1);
    assert_int_equal(f->device_open_attempts, 1);
    assert_int_equal(f->device_fd_count, 1);
    assert_int_equal(f->driver_device_logs, 1);
    stop_and_assert_grace(f, DRIVER_ID);
    assert_int_equal(edge_app_mgr_stop(f->mgr, DRIVER_ID), 0);

    fixture_set_grants(f, 0, 0);
    f->device_fd_count = 0;
    int attempts_before = f->device_open_attempts;
    int logs_before = f->driver_logs;
    int device_logs_before = f->driver_device_logs;
    assert_int_equal(edge_app_mgr_start(f->mgr, DRIVER_ID), 0);
    assert_int_not_equal(start_ref_app(f, DRIVER_ID, package_path), 0);
    for (int i = 0; i < 20; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    assert_int_equal(app_host_runtime_is_running(f->runtime, DRIVER_ID), 0);
    assert_int_equal(app_host_runtime_pid(f->runtime, DRIVER_ID), -1);
    assert_int_equal(f->device_open_attempts, attempts_before + 1);
    assert_int_equal(f->device_fd_count, 0);
    assert_int_equal(f->driver_logs, logs_before);
    assert_int_equal(f->driver_device_logs, device_logs_before);
}

int main(void) {
    assert_int_equal(edge_crypto_openssl_register(), 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_driver_ac4_and_crash_ac6, fixture_cmocka_setup,
                                        fixture_cmocka_teardown),
        cmocka_unit_test_setup_teardown(test_connector_ac7_ac9_upgrade, fixture_cmocka_setup,
                                        fixture_cmocka_teardown),
        cmocka_unit_test_setup_teardown(test_device_io_denied_fails_closed, fixture_cmocka_setup,
                                        fixture_cmocka_teardown),
        cmocka_unit_test_setup_teardown(test_device_io_revoked_on_restart_fails_closed,
                                        fixture_cmocka_setup, fixture_cmocka_teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
