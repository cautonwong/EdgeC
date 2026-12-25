/**
 * @file test_iems_app_host_ports.c
 * @brief Host ports over real DataHub, app point slots and SQLite authz.
 */

#define _GNU_SOURCE

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "app_points_sqlite.h"
#include "app_settings_sqlite.h"
#include "datahub_priv.h"
#include "edge_app_host.h"
#include "edge_app_sdk.h"
#include "edge_authz_sqlite.h"
#include "edgeos/edge_authz.h"
#include "iems_app_host_ports.h"
#include "iems_app_manager_adapter.h"
#include "iems_driver_adapter.h"
#include "latest_value_fixture.h"
#include "pipe_msg.h"
#include "sqlite_service.h"

#define APP_BASE 131072u

static latest_value_fixture_t s_lv;

static int _iems_host_port_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return iems_tag_map_fn(tag_id, device_id);
}

static void _lv_begin(void) {
    latest_value_fixture_destroy(&s_lv);
    assert_int_equal(latest_value_fixture_init(&s_lv, APP_BASE, 4096u, _iems_host_port_map,
                                               NULL),
                     0);
}

static const edge_tag_meta_t kProductTags[] = {
    {.id = 1001, .name = "U_A", .type = "number", .unit = "V"},
};

static int run_loop_until(uv_loop_t *loop, pid_t pid, int timeout_ms) {
    int status = 0;
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        uv_run(loop, UV_RUN_NOWAIT);
        if (waitpid(pid, &status, WNOHANG) == pid) return status;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return -1;
}

static int run_loop_until_byte(uv_loop_t *loop, int fd, int timeout_ms) {
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        uv_run(loop, UV_RUN_NOWAIT);
        char byte = 0;
        if (read(fd, &byte, 1) == 1) return (unsigned char)byte;
        usleep(10000);
    }
    return -1;
}

static void child_phase_one(int fd) {
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) _exit(10);

    char setting[128];
    const char *err = edge_app_setting_get(sdk, "threshold", setting, sizeof(setting));
    if (err || strcmp(setting, "250") != 0) _exit(50);
    err = edge_app_setting_get(sdk, "mode", setting, sizeof(setting));
    if (err || strcmp(setting, "\"trip\"") != 0) _exit(51);
    err = edge_app_setting_get(sdk, "level", setting, sizeof(setting));
    if (err || strcmp(setting, "5") != 0) _exit(52);
    err = edge_app_setting_get(sdk, "optional", setting, sizeof(setting));
    if (!err || strcmp(err, "not_set") != 0) _exit(53);
    err = edge_app_setting_get(sdk, "missing", setting, sizeof(setting));
    if (!err || strcmp(err, "not_found") != 0) _exit(54);

    uint32_t handle = 0;
    const char *access = NULL;
    err = edge_app_point_resolve(sdk, "U_A", &handle, &access);
    if (err || handle != 1001 || strcmp(access, "read") != 0) _exit(11);

    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    err = edge_app_point_read(sdk, 1001, &sample);
    if (err || sample.value.number != 220.5 || strcmp(sample.quality, "good") != 0) _exit(12);
    if (sample.source_ts != 5000ULL) _exit(13);

    err = edge_app_point_resolve(sdk, "app.demo.value", &handle, &access);
    if (err || handle != APP_BASE || strcmp(access, "publish") != 0) _exit(14);

    edge_app_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.value.kind = EDGE_APP_VALUE_FLOAT;
    publish.value.number = 42.25;
    publish.quality = "good";
    err = edge_app_point_publish(sdk, APP_BASE, &publish);
    if (err) _exit(15);

    err = edge_app_point_publish(sdk, 1001, &publish);
    if (!err || strcmp(err, "denied_scope") != 0) _exit(16);

    err = edge_app_point_read(sdk, APP_BASE, &sample);
    if (!err || strcmp(err, "denied_scope") != 0) _exit(17);

    err = edge_app_point_resolve(sdk, "app.demo.nope", &handle, &access);
    if (!err || strcmp(err, "not_found") != 0) _exit(18);

    edge_app_sdk_destroy(sdk);
    _exit(0);
}

static void child_phase_two(int fd) {
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) _exit(20);

    uint32_t handle = 0;
    const char *access = NULL;
    const char *err = edge_app_point_resolve(sdk, "U_A", &handle, &access);
    if (err || handle != 1001) _exit(21);

    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    /* Resolved after the revoke: the capability is simply not granted. The
     * stale-handle denied_revoked path is covered by the pre-revoke handle in
     * test_app_grant_cache_zero_sql. */
    err = edge_app_point_read(sdk, 1001, &sample);
    if (!err || strcmp(err, "denied_not_granted") != 0) _exit(22);

    edge_app_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.value.kind = EDGE_APP_VALUE_FLOAT;
    publish.value.number = 1.0;
    /* The handle was resolved before the revoke by phase one, so it is stale:
     * publishing it reports the revocation, not "never granted". */
    err = edge_app_point_publish(sdk, APP_BASE, &publish);
    if (!err || strcmp(err, "denied_revoked") != 0) _exit(23);

    edge_app_sdk_destroy(sdk);
    _exit(0);
}

static void child_subscribe(int fd, int sync_fd) {
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) _exit(30);

    uint32_t handle = 0;
    const char *access = NULL;
    const char *err = edge_app_point_resolve(sdk, "U_A", &handle, &access);
    if (err || handle != 1001) _exit(31);

    uint32_t sub = 0;
    err = edge_app_point_subscribe(sdk, 1001, 0.0, 0, 1000, &sub);
    if (err || sub == 0) _exit(32);
    char byte = 'S';
    if (write(sync_fd, &byte, 1) != 1) _exit(33);

    char frame[4096];
    if (edge_app_sdk_next_frame(sdk, frame, sizeof(frame)) != 0) _exit(34);
    cJSON *root = cJSON_Parse(frame);
    if (!root) _exit(35);
    const cJSON *fn = cJSON_GetObjectItemCaseSensitive(root, "fn");
    const cJSON *args = cJSON_GetObjectItemCaseSensitive(root, "args");
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(args, "kind");
    const cJSON *point = cJSON_GetObjectItemCaseSensitive(args, "point");
    const cJSON *payload_text = cJSON_GetObjectItemCaseSensitive(args, "payload");
    int ok = cJSON_IsString(fn) && strcmp(fn->valuestring, "app_on_event") == 0 &&
             cJSON_IsString(kind) && strcmp(kind->valuestring, "point_change") == 0 &&
             cJSON_IsNumber(point) && (uint32_t)point->valuedouble == 1001 &&
             cJSON_IsString(payload_text);
    if (ok) {
        cJSON *payload = cJSON_Parse(payload_text->valuestring);
        ok = payload != NULL;
        if (ok) {
            const cJSON *value = cJSON_GetObjectItemCaseSensitive(payload, "value");
            const cJSON *number = cJSON_GetObjectItemCaseSensitive(value, "float");
            const cJSON *reason = cJSON_GetObjectItemCaseSensitive(payload, "reason");
            ok = cJSON_IsNumber(number) && number->valuedouble == 244.75 &&
                 cJSON_IsString(reason) && strcmp(reason->valuestring, "change") == 0;
            cJSON_Delete(payload);
        }
    }
    cJSON_Delete(root);
    if (!ok) _exit(36);

    char response[256];
    if (edge_app_sdk_dispatch(sdk, frame, response, sizeof(response)) != 0) _exit(37);
    if (edge_app_sdk_send_frame(sdk, response) != 0) _exit(38);
    byte = 'A';
    if (write(sync_fd, &byte, 1) != 1) _exit(39);

    /* The parent revokes tags.read and publishes again; the queued change fails
     * the allow re-check, so grant_changed arrives before the subscription drops. */
    struct timeval timeout = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    if (edge_app_sdk_next_frame(sdk, frame, sizeof(frame)) != 0) _exit(42);
    cJSON *revoked_root = cJSON_Parse(frame);
    if (!revoked_root) _exit(43);
    const cJSON *revoked_fn = cJSON_GetObjectItemCaseSensitive(revoked_root, "fn");
    const cJSON *revoked_args = cJSON_GetObjectItemCaseSensitive(revoked_root, "args");
    const cJSON *revoked_kind = cJSON_GetObjectItemCaseSensitive(revoked_args, "kind");
    const cJSON *revoked_point = cJSON_GetObjectItemCaseSensitive(revoked_args, "point");
    const cJSON *revoked_payload_text = cJSON_GetObjectItemCaseSensitive(revoked_args, "payload");
    ok = cJSON_IsString(revoked_fn) && strcmp(revoked_fn->valuestring, "app_on_event") == 0 &&
         cJSON_IsString(revoked_kind) &&
         strcmp(revoked_kind->valuestring, "grant_changed") == 0 && cJSON_IsNull(revoked_point) &&
         cJSON_IsString(revoked_payload_text);
    if (ok) {
        cJSON *payload = cJSON_Parse(revoked_payload_text->valuestring);
        ok = payload != NULL;
        if (ok) {
            const cJSON *handle_item = cJSON_GetObjectItemCaseSensitive(payload, "handle");
            const cJSON *why = cJSON_GetObjectItemCaseSensitive(payload, "reason");
            ok = cJSON_IsNumber(handle_item) && (uint32_t)handle_item->valuedouble == 1001 &&
                 cJSON_IsString(why) && strcmp(why->valuestring, "denied_revoked") == 0;
            cJSON_Delete(payload);
        }
    }
    cJSON_Delete(revoked_root);
    if (!ok) _exit(44);

    if (edge_app_sdk_dispatch(sdk, frame, response, sizeof(response)) != 0) _exit(45);
    if (edge_app_sdk_send_frame(sdk, response) != 0) _exit(46);
    byte = 'B';
    if (write(sync_fd, &byte, 1) != 1) _exit(47);

    /* The revoked grant must not produce point events after grant_changed. */
    timeout.tv_sec = 0;
    timeout.tv_usec = 200 * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    if (edge_app_sdk_next_frame(sdk, frame, sizeof(frame)) == 0) _exit(48);
    byte = 'C';
    if (write(sync_fd, &byte, 1) != 1) _exit(49);

    /* Wait for teardown to close the host end. */
    timeout.tv_sec = 2;
    timeout.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)edge_app_sdk_next_frame(sdk, frame, sizeof(frame));
    edge_app_sdk_destroy(sdk);
    _exit(0);
}

static void child_settings_watch(int fd, int sync_fd, int watch, int expect_event) {
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) _exit(60);
    if (watch) {
        const char *err = edge_app_setting_watch(sdk);
        if (err) _exit(61);
        /* The watch is idempotent per connection. */
        err = edge_app_setting_watch(sdk);
        if (err) _exit(61);
    }
    char byte = watch ? 'W' : 'N';
    if (write(sync_fd, &byte, 1) != 1) _exit(62);

    struct timeval timeout = {0, 500 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    char frame[4096];
    int got = edge_app_sdk_next_frame(sdk, frame, sizeof(frame)) == 0;
    if (!expect_event) {
        if (got) _exit(63);
        byte = 'X';
        if (write(sync_fd, &byte, 1) != 1) _exit(64);
        edge_app_sdk_destroy(sdk);
        _exit(0);
    }
    if (!got) _exit(65);

    cJSON *root = cJSON_Parse(frame);
    if (!root) _exit(66);
    const cJSON *fn = cJSON_GetObjectItemCaseSensitive(root, "fn");
    const cJSON *args = cJSON_GetObjectItemCaseSensitive(root, "args");
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(args, "kind");
    const cJSON *point = cJSON_GetObjectItemCaseSensitive(args, "point");
    const cJSON *payload_text = cJSON_GetObjectItemCaseSensitive(args, "payload");
    int ok = cJSON_IsString(fn) && strcmp(fn->valuestring, "app_on_event") == 0 &&
             cJSON_IsString(kind) && strcmp(kind->valuestring, "settings_changed") == 0 &&
             cJSON_IsNull(point) && cJSON_IsString(payload_text);
    if (ok) {
        cJSON *payload = cJSON_Parse(payload_text->valuestring);
        ok = payload != NULL && cJSON_GetArraySize(payload) == 1;
        if (ok) {
            const cJSON *key = cJSON_GetObjectItemCaseSensitive(payload, "key");
            ok = cJSON_IsString(key) && strcmp(key->valuestring, "threshold") == 0;
        }
        cJSON_Delete(payload);
    }
    cJSON_Delete(root);
    if (!ok) _exit(67);

    char response[256];
    if (edge_app_sdk_dispatch(sdk, frame, response, sizeof(response)) != 0) _exit(68);
    if (edge_app_sdk_send_frame(sdk, response) != 0) _exit(69);
    byte = 'A';
    if (write(sync_fd, &byte, 1) != 1) _exit(70);
    edge_app_sdk_destroy(sdk);
    _exit(0);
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

static void grant(sqlite_svc_t *db, const char *capability, const char *scope_json) {
    grant_app(db, "demo", capability, scope_json);
}

static void port_event(void *event_ctx, uint32_t handle, const app_host_sample_t *sample) {
    (void)event_ctx;
    (void)handle;
    (void)sample;
}

static void hub_event(datahub_t *hub, const pipe_msg_t *msg, void *user_ctx) {
    (void)hub;
    (void)msg;
    (void)user_ctx;
}

/* Authz loop-block probe: real app-host IPC frames on the loop, a vtable wrapper
 * times the port call inside the read callback, and a direct engine loop times
 * the same SQLite check without the pipe/cJSON overhead. A sample whose thread
 * was preempted (involuntary context switch) is reported apart because the wall
 * time then measures the scheduler, not the call. */
#define MEASURE_WARMUP 100
#define MEASURE_READS 1000
#define MEASURE_AUTHZ_ITERS 2000
#define MEASURE_MAX_SAMPLES MEASURE_AUTHZ_ITERS

typedef struct {
    uint64_t wall_ns;
    uint64_t cpu_ns;
    int preempted;
} timing_sample_t;

typedef struct {
    const app_host_ports_t *inner;
    iems_app_host_ctx_t *inner_ctx;
    pthread_t loop_thread;
    timing_sample_t samples[MEASURE_READS];
    int count;
} read_probe_t;

static int compare_u64(const void *lhs, const void *rhs) {
    uint64_t a = *(const uint64_t *)lhs;
    uint64_t b = *(const uint64_t *)rhs;
    return (a > b) - (a < b);
}

static uint64_t percentile_sorted(const uint64_t *sorted, int count, int pct) {
    long idx = ((long)count * pct + 99) / 100 - 1;
    if (idx < 0) idx = 0;
    if (idx >= count) idx = count - 1;
    return sorted[idx];
}

static uint64_t thread_cpu_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t print_timing_stats(const char *label, timing_sample_t *samples, int count) {
    uint64_t wall[MEASURE_MAX_SAMPLES];
    uint64_t cpu[MEASURE_MAX_SAMPLES];
    uint64_t clean[MEASURE_MAX_SAMPLES];
    int preempted = 0;
    int clean_count = 0;
    for (int i = 0; i < count; i++) {
        wall[i] = samples[i].wall_ns;
        cpu[i] = samples[i].cpu_ns;
        if (samples[i].preempted) {
            preempted++;
        } else {
            clean[clean_count++] = samples[i].wall_ns;
        }
    }
    qsort(wall, (size_t)count, sizeof(wall[0]), compare_u64);
    qsort(clean, (size_t)clean_count, sizeof(clean[0]), compare_u64);
    qsort(cpu, (size_t)count, sizeof(cpu[0]), compare_u64);
    uint64_t clean_p99 =
        clean_count > 0 ? percentile_sorted(clean, clean_count, 99) : UINT64_MAX;
    printf("MEASURE %-24s n=%d preempted=%d wall p50=%.4f p99=%.4f max=%.4f ms; "
           "cpu p50=%.4f p99=%.4f max=%.4f ms; clean p99=%.4f ms\n",
           label, count, preempted, (double)percentile_sorted(wall, count, 50) / 1e6,
           (double)percentile_sorted(wall, count, 99) / 1e6, (double)wall[count - 1] / 1e6,
           (double)percentile_sorted(cpu, count, 50) / 1e6,
           (double)percentile_sorted(cpu, count, 99) / 1e6, (double)cpu[count - 1] / 1e6,
           (double)clean_p99 / 1e6);
    return clean_p99;
}

static int preempted_since(const struct rusage *before) {
    struct rusage after;
    getrusage(RUSAGE_THREAD, &after);
    return after.ru_nivcsw != before->ru_nivcsw;
}

static int probe_read(void *ctx, uint32_t handle, app_host_sample_t *out, char *reason,
                      size_t reason_size) {
    read_probe_t *probe = (read_probe_t *)ctx;
    struct rusage usage_before;
    getrusage(RUSAGE_THREAD, &usage_before);
    uint64_t cpu_start = thread_cpu_ns();
    uint64_t start = uv_hrtime();
    int rc = probe->inner->read(probe->inner_ctx, handle, out, reason, reason_size);
    uint64_t elapsed = uv_hrtime() - start;
    uint64_t cpu = thread_cpu_ns() - cpu_start;
    int preempted = preempted_since(&usage_before);
    if (probe->count < MEASURE_READS) {
        timing_sample_t *sample = &probe->samples[probe->count];
        sample->wall_ns = elapsed;
        sample->cpu_ns = cpu;
        sample->preempted = preempted;
    }
    probe->count++;
    assert_true(pthread_equal(pthread_self(), probe->loop_thread));
    return rc;
}

static int write_full(int fd, uv_loop_t *loop, const void *data, size_t len) {
    const uint8_t *bytes = (const uint8_t *)data;
    size_t written = 0;
    uint64_t deadline = uv_hrtime() + 2000000000ULL;
    while (written < len) {
        ssize_t n = write(fd, bytes + written, len - written);
        if (n > 0) {
            written += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            uv_run(loop, UV_RUN_NOWAIT);
            if (uv_hrtime() > deadline) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int read_full(int fd, uv_loop_t *loop, void *data, size_t len) {
    uint8_t *bytes = (uint8_t *)data;
    size_t received = 0;
    uint64_t deadline = uv_hrtime() + 2000000000ULL;
    while (received < len) {
        ssize_t n = read(fd, bytes + received, len - received);
        if (n > 0) {
            received += (size_t)n;
            continue;
        }
        if (n == 0) return -1;
        if (errno != EAGAIN && errno != EINTR) return -1;
        uv_run(loop, UV_RUN_NOWAIT);
        if (uv_hrtime() > deadline) return -1;
    }
    return 0;
}

static int write_frame(int fd, uv_loop_t *loop, const char *json) {
    size_t len = strlen(json);
    uint8_t frame[256];
    if (len + 4 > sizeof(frame)) return -1;
    frame[0] = (uint8_t)(len >> 24);
    frame[1] = (uint8_t)(len >> 16);
    frame[2] = (uint8_t)(len >> 8);
    frame[3] = (uint8_t)len;
    memcpy(frame + 4, json, len);
    return write_full(fd, loop, frame, len + 4);
}

static int read_frame(int fd, uv_loop_t *loop, char *out, size_t cap) {
    uint8_t header[4];
    if (read_full(fd, loop, header, sizeof(header)) != 0) return -1;
    size_t len = ((size_t)header[0] << 24) | ((size_t)header[1] << 16) |
                 ((size_t)header[2] << 8) | (size_t)header[3];
    if (len >= cap) return -1;
    if (read_full(fd, loop, out, len) != 0) return -1;
    out[len] = '\0';
    return 0;
}

static int request_point_read(int fd, uv_loop_t *loop, char *response, size_t cap, int id) {
    char request[128];
    int len = snprintf(request, sizeof(request),
                       "{\"id\":%d,\"fn\":\"point_read\",\"args\":{\"handle\":1001}}", id);
    assert_true(len > 0 && (size_t)len < sizeof(request));
    if (write_frame(fd, loop, request) != 0) return -1;
    return read_frame(fd, loop, response, cap);
}

static void measure_authz_check(sqlite_svc_t *db, const char *app_id, timing_sample_t *out,
                                int count) {
    edge_authz_repo_t repo = edge_authz_sqlite(db);
    edge_authz_engine_t engine;
    edge_authz_engine_init(&engine, &repo);
    edge_authz_engine_set_enforcement(&engine, true);
    for (int i = 0; i < count; i++) {
        struct rusage usage_before;
        getrusage(RUSAGE_THREAD, &usage_before);
        uint64_t cpu_start = thread_cpu_ns();
        uint64_t start = uv_hrtime();
        edge_authz_result_t result =
            edge_authz_check(&engine, app_id, "tags.read", "U_A", (uint64_t)time(NULL));
        out[i].wall_ns = uv_hrtime() - start;
        out[i].cpu_ns = thread_cpu_ns() - cpu_start;
        out[i].preempted = preempted_since(&usage_before);
        assert_int_equal(result, EDGE_AUTHZ_OK);
    }
}

static void test_host_quota_denies_beyond_hub_capacity(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    const char *db_path = "test_iems_app_host_ports_quota.db";
    unlink(db_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(
                         raw,
                         "INSERT INTO app_registry(id, version, state) VALUES('demo','1.0.0',1);",
                         -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
    grant(db, "tags.read", "[\"U_A\"]");

    datahub_t hub;
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_host_quota_%d", (int)getpid());
    assert_int_equal(datahub_init(&hub, NULL, shm_name, 64, NULL, 0, NULL),
                     0);

    _lv_begin();
    iems_app_host_ctx_t ctx = {
        .app_id = "demo",
        .hub = &hub,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = db,
        .product_tags = kProductTags,
        .product_tag_count = 1,
        .app_base = APP_BASE,
    };
    app_host_ports_t ports;
    iems_app_host_ports_init(&ports, &ctx);

    int32_t ids[DATAHUB_MAX_SUBSCRIBERS];
    char reason[160];
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        assert_int_equal(ports.subscribe(ports.ctx, 1001, port_event, &ctx, &ids[i], reason,
                                         sizeof(reason)),
                         0);
        assert_true(ids[i] > 0);
    }
    int32_t denied = 0;
    assert_int_equal(
        ports.subscribe(ports.ctx, 1001, port_event, &ctx, &denied, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_quota");
    assert_int_equal(denied, 0);

    /* Releasing one app slot frees a hub slot for a direct subscriber. */
    assert_int_equal(ports.unsubscribe(ports.ctx, ids[DATAHUB_MAX_SUBSCRIBERS - 1]), 0);
    int extra = datahub_subscribe_tag(&hub, 1001, hub_event, &ctx);
    assert_true(extra > 0);
    assert_int_equal(datahub_unsubscribe(&hub, extra), 0);

    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS - 1; i++)
        assert_int_equal(ports.unsubscribe(ports.ctx, ids[i]), 0);
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) assert_false(hub.subscribers[i].active);

    datahub_destroy(&hub);
    sqlite_svc_destroy(db);
    unlink(db_path);
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* P1-06b A1-A3：两个应用各 DATAHUB_MAX_SUBSCRIBERS/2 个订阅正好填满
 * DataHub 的 64 槽；第三个应用第一次订阅就被拒，原因必须是 hub 满
 * （denied_quota），且它自己的记录槽仍空；前两个应用全部退订后槽可回收，
 * 第三个应用能再订阅成功。 */
static void test_two_apps_fill_hub_then_third_denied(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    const char *db_path = "test_iems_app_host_ports_two_apps.db";
    unlink(db_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    grant_app(db, "app_a", "tags.read", "[\"U_A\"]");
    grant_app(db, "app_b", "tags.read", "[\"U_A\"]");
    grant_app(db, "app_c", "tags.read", "[\"U_A\"]");

    datahub_t hub;
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_host_two_apps_%d", (int)getpid());
    assert_int_equal(datahub_init(&hub, NULL, shm_name, 64, NULL, 0, NULL),
                     0);

    iems_app_host_ctx_t ctx_a = {
        .app_id = "app_a",
        .hub = &hub,
        .db = db,
        .product_tags = kProductTags,
        .product_tag_count = 1,
        .app_base = APP_BASE,
    };
    iems_app_host_ctx_t ctx_b = ctx_a;
    ctx_b.app_id = "app_b";
    iems_app_host_ctx_t ctx_c = ctx_a;
    ctx_c.app_id = "app_c";

    app_host_ports_t ports_a, ports_b, ports_c;
    iems_app_host_ports_init(&ports_a, &ctx_a);
    iems_app_host_ports_init(&ports_b, &ctx_b);
    iems_app_host_ports_init(&ports_c, &ctx_c);

    char reason[160];
    int32_t ids_a[IEMS_MAX_POINT_SUBSCRIPTIONS];
    int32_t ids_b[IEMS_MAX_POINT_SUBSCRIPTIONS];
    const int half = DATAHUB_MAX_SUBSCRIBERS / 2;
    for (int i = 0; i < half; i++) {
        assert_int_equal(ports_a.subscribe(ports_a.ctx, 1001, port_event, &ctx_a, &ids_a[i], reason,
                                           sizeof(reason)),
                         0);
        assert_true(ids_a[i] > 0);
    }
    for (int i = 0; i < half; i++) {
        assert_int_equal(ports_b.subscribe(ports_b.ctx, 1001, port_event, &ctx_b, &ids_b[i], reason,
                                           sizeof(reason)),
                         0);
        assert_true(ids_b[i] > 0);
    }
    int active = 0;
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        if (hub.subscribers[i].active) active++;
    }
    assert_int_equal(active, DATAHUB_MAX_SUBSCRIBERS);

    /* 第三个应用：第一次订阅即被拒，原因是 hub 满而不是它自己的 32 槽满。 */
    int32_t denied = 0;
    assert_int_equal(
        ports_c.subscribe(ports_c.ctx, 1001, port_event, &ctx_c, &denied, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_quota");
    assert_int_equal(denied, 0);
    for (uint32_t i = 0; i < IEMS_MAX_POINT_SUBSCRIPTIONS; i++) {
        assert_int_equal(ctx_c.shared.subscriptions[i].sub_id, 0);
    }

    for (int i = 0; i < half; i++) {
        assert_int_equal(ports_a.unsubscribe(ports_a.ctx, ids_a[i]), 0);
        assert_int_equal(ports_b.unsubscribe(ports_b.ctx, ids_b[i]), 0);
    }
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) assert_false(hub.subscribers[i].active);

    int32_t sub_c = 0;
    assert_int_equal(
        ports_c.subscribe(ports_c.ctx, 1001, port_event, &ctx_c, &sub_c, reason, sizeof(reason)), 0);
    assert_true(sub_c > 0);
    assert_int_equal(ports_c.unsubscribe(ports_c.ctx, sub_c), 0);

    datahub_destroy(&hub);
    sqlite_svc_destroy(db);
    unlink(db_path);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_host_ports_end_to_end(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    const char *db_path = "test_iems_app_host_ports.db";
    unlink(db_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);

    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(
                         raw, "INSERT INTO app_registry(id, version, state) VALUES('demo','1.0.0',1);",
                         -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);

    app_point_spec_t point;
    memset(&point, 0, sizeof(point));
    snprintf(point.name, sizeof(point.name), "value");
    point.type = APP_POINT_NUMBER;
    point.contract_version = 1;
    char reason[160];
    assert_int_equal(app_points_sync(db, "demo", &point, 1, reason, sizeof(reason)), 0);
    grant(db, "tags.read", "[\"U_A\"]");
    grant(db, "points.publish", "[\"app.demo.value\"]");
    grant(db, "kv", "[\"\"]");

    static const char *settings_schema =
        "{\"schemaVersion\":1,\"fields\":{"
        "\"threshold\":{\"type\":\"number\",\"default\":240},"
        "\"mode\":{\"type\":\"string\",\"enum\":[\"warn\",\"trip\"],\"default\":\"warn\"},"
        "\"level\":{\"type\":\"integer\",\"default\":5},"
        "\"optional\":{\"type\":\"string\"}}}";
    assert_int_equal(app_settings_schema_save(db, "demo", settings_schema), 0);
    assert_int_equal(app_settings_value_set(db, "demo", "threshold", "250", reason,
                                            sizeof(reason)),
                     0);
    assert_int_equal(app_settings_value_set(db, "demo", "mode", "\"trip\"", reason,
                                            sizeof(reason)),
                     0);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_host_ports_%d", (int)getpid());
    char shm_path[96];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", shm_name);
    shm_unlink(shm_path);
    assert_int_equal(datahub_init(hub, &loop, shm_name, 64, NULL, 0, NULL),
                     0);
    _lv_begin();
    pipe_msg_t seed;
    pipe_msg_init_scalar(&seed, 1001, 220.5, 5000000000ULL);
    assert_int_equal(latest_value_fixture_write(&s_lv, &seed), 0);

    iems_app_host_ctx_t ctx = {
        .app_id = "demo",
        .hub = hub,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = db,
        .product_tags = kProductTags,
        .product_tag_count = 1,
        .app_base = APP_BASE,
    };
    app_host_ports_t ports;
    iems_app_host_ports_init(&ports, &ctx);

    /* Oversized legacy KV rows fail closed on kv_get instead of overflowing. */
    sqlite3_stmt *kv_big_stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(
                         raw,
                         "INSERT OR REPLACE INTO app_kv(app_id,key,value,updated_at) "
                         "VALUES(?,?,?,1);",
                         -1, &kv_big_stmt, NULL),
                     SQLITE_OK);
    char *kv_big_blob = malloc(4096);
    assert_non_null(kv_big_blob);
    memset(kv_big_blob, 'z', 4096);
    sqlite3_bind_text(kv_big_stmt, 1, "demo", -1, SQLITE_STATIC);
    sqlite3_bind_text(kv_big_stmt, 2, "legacy_big", -1, SQLITE_STATIC);
    sqlite3_bind_blob(kv_big_stmt, 3, kv_big_blob, 4096, SQLITE_STATIC);
    assert_int_equal(sqlite3_step(kv_big_stmt), SQLITE_DONE);
    sqlite3_finalize(kv_big_stmt);
    free(kv_big_blob);
    char kv_tiny[16];
    memset(kv_tiny, 0x5a, sizeof(kv_tiny));
    char kv_reason[APP_HOST_REASON_SIZE];
    assert_int_equal(ports.kv_get(ports.ctx, "legacy_big", kv_tiny, sizeof(kv_tiny), kv_reason,
                                  sizeof(kv_reason)),
                     -1);
    assert_string_equal(kv_reason, "too_large");

    int fds[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    app_host_server_t *server = app_host_server_create(&loop, fds[0], &ports);
    assert_non_null(server);

    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        child_phase_one(fds[1]);
    }
    close(fds[1]);
    int status = run_loop_until(&loop, pid, 5000);
    assert_true(status != -1);
    assert_int_equal(WEXITSTATUS(status), 0);

    pipe_msg_t published;
    memset(&published, 0, sizeof(published));
    assert_int_equal(latest_value_fixture_read(&s_lv, APP_BASE, &published), 0);
    assert_true(published.payload.val.f == 42.25);

    /* Subscribe through the real port, publish through DataHub, ack the event. */
    int sub_fds[2];
    int sync[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, sub_fds), 0);
    assert_int_equal(pipe(sync), 0);
    int sync_flags = fcntl(sync[0], F_GETFL, 0);
    assert_true(sync_flags >= 0);
    assert_int_equal(fcntl(sync[0], F_SETFL, sync_flags | O_NONBLOCK), 0);
    app_host_server_t *sub_server = app_host_server_create(&loop, sub_fds[0], &ports);
    assert_non_null(sub_server);

    pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(sub_fds[0]);
        close(sync[0]);
        child_subscribe(sub_fds[1], sync[1]);
    }
    close(sub_fds[1]);
    close(sync[1]);

    assert_int_equal(run_loop_until_byte(&loop, sync[0], 5000), 'S');
    pipe_msg_t change;
    pipe_msg_init_scalar(&change, 1001, 244.75, uv_hrtime());
    assert_int_equal(latest_value_fixture_write(&s_lv, &change), 0);
    datahub_publish(hub, &change);
    assert_int_equal(run_loop_until_byte(&loop, sync[0], 5000), 'A');

    /* Revoking tags.read must stop delivery and release the DataHub slot. */
    edge_authz_store_t store = edge_authz_sqlite_store(db);
    assert_int_equal(edge_authz_revoke_grant(&store, "demo", "tags.read", 3000), EDGE_AUTHZ_OK);
    assert_int_equal(iems_app_host_ports_refresh(&ctx), 0);
    assert_int_equal(iems_app_host_ports_refresh(&ctx), 0);
    pipe_msg_t revoked;
    pipe_msg_init_scalar(&revoked, 1001, 250.0, uv_hrtime());
    assert_int_equal(latest_value_fixture_write(&s_lv, &revoked), 0);
    datahub_publish(hub, &revoked);
    assert_int_equal(run_loop_until_byte(&loop, sync[0], 5000), 'B');
    assert_int_equal(run_loop_until_byte(&loop, sync[0], 5000), 'C');

    app_host_server_destroy(sub_server);
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        assert_false(hub->subscribers[i].active);
    }
    status = run_loop_until(&loop, pid, 5000);
    assert_true(status != -1);
    assert_int_equal(WEXITSTATUS(status), 0);
    close(sync[0]);

    pipe_msg_t after;
    pipe_msg_init_scalar(&after, 1001, 250.0, uv_hrtime());
    assert_int_equal(latest_value_fixture_write(&s_lv, &after), 0);

    assert_int_equal(edge_authz_revoke_grant(&store, "demo", "points.publish", 2000),
                     EDGE_AUTHZ_OK);
    assert_int_equal(iems_app_host_ports_refresh(&ctx), 0);

    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    app_host_server_t *server2 = app_host_server_create(&loop, fds[0], &ports);
    assert_non_null(server2);

    pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        child_phase_two(fds[1]);
    }
    close(fds[1]);
    status = run_loop_until(&loop, pid, 5000);
    assert_true(status != -1);
    assert_int_equal(WEXITSTATUS(status), 0);

    /* settings_changed: watched + successful write, unwatched, and a failed write. */
    static const struct {
        int watch;
        int expect_event;
        int fail_write;
    } cases[] = {{1, 1, 0}, {0, 0, 0}, {1, 0, 1}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int settings_fds[2];
        int settings_sync[2];
        assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, settings_fds), 0);
        assert_int_equal(pipe(settings_sync), 0);
        int flags = fcntl(settings_sync[0], F_GETFL, 0);
        assert_true(flags >= 0);
        assert_int_equal(fcntl(settings_sync[0], F_SETFL, flags | O_NONBLOCK), 0);
        app_host_server_t *settings_server = app_host_server_create(&loop, settings_fds[0], &ports);
        assert_non_null(settings_server);

        pid = fork();
        assert_true(pid >= 0);
        if (pid == 0) {
            close(settings_fds[0]);
            close(settings_sync[0]);
            child_settings_watch(settings_fds[1], settings_sync[1], cases[i].watch,
                                 cases[i].expect_event);
        }
        close(settings_fds[1]);
        close(settings_sync[1]);

        assert_int_equal(run_loop_until_byte(&loop, settings_sync[0], 5000),
                         cases[i].watch ? 'W' : 'N');
        int write_rc = app_settings_value_set(db, "demo", "threshold",
                                              cases[i].fail_write ? "\"oops\"" : "251", reason,
                                              sizeof(reason));
        assert_int_equal(write_rc, cases[i].fail_write ? -1 : 0);
        if (write_rc == 0) {
            assert_int_equal(app_host_server_post_settings_changed(settings_server, "threshold"),
                             cases[i].watch ? 0 : -1);
        }
        assert_int_equal(run_loop_until_byte(&loop, settings_sync[0], 5000),
                         cases[i].expect_event ? 'A' : 'X');
        app_host_server_destroy(settings_server);
        status = run_loop_until(&loop, pid, 5000);
        assert_true(status != -1);
        assert_int_equal(WEXITSTATUS(status), 0);
        close(settings_sync[0]);
    }

    app_host_server_destroy(server);
    app_host_server_destroy(server2);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    datahub_destroy(hub);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    free(hub);
    sqlite_svc_destroy(db);
    unlink(db_path);
    assert_int_equal(uv_loop_close(&loop), 0);
}

/* P1-04a 切片 1：旧名只读解析。期望值来自 iems_point_model.c 的 27 条名表与
 * iems_v3 dev.node 规则（tag-config-map.md §1.1）：5 个健康旧名 9001..9005，
 * 8 条旧名样例 tag_id=NONE 不可读，匹配按字节精确、不做归一化。 */
static void test_host_ports_old_name_resolution(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    const char *db_path = "test_iems_app_host_ports_old_name.db";
    unlink(db_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(
                         raw,
                         "INSERT INTO app_registry(id, version, state) VALUES('demo','1.0.0',1);",
                         -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
    grant(db, "tags.read",
          "[\"EMS_POWER\",\"EMS_CPU_HIGH\",\"EMS_MEM_HIGH\",\"EMS_EMMC_HIGH\",\"EMS_SSD_HIGH\"]");

    datahub_t hub;
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_host_old_name_%d", (int)getpid());
    char shm_path[96];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", shm_name);
    shm_unlink(shm_path);
    assert_int_equal(datahub_init(&hub, NULL, shm_name, 64, NULL, 0, NULL),
                     0);

    uint32_t tag_count = 0;
    const edge_tag_meta_t *product_tags = iems_get_tag_metadata(&tag_count);
    _lv_begin();
    iems_app_host_ctx_t ctx = {
        .app_id = "demo",
        .hub = &hub,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = db,
        .product_tags = product_tags,
        .product_tag_count = tag_count,
        .app_base = APP_BASE,
    };
    app_host_ports_t ports;
    iems_app_host_ports_init(&ports, &ctx);

    static const struct {
        const char *name;
        uint32_t tag_id;
        double value;
    } health[] = {
        {"EMS.EMSPower", IEMS_TAG_EMS_POWER, 1.0},
        {"EMS.EMSCpuHigh", IEMS_TAG_EMS_CPU_HIGH, 2.0},
        {"EMS.EMSMemHigh", IEMS_TAG_EMS_MEM_HIGH, 3.0},
        {"EMS.EmmcDiskHigh", IEMS_TAG_EMS_EMMC_HIGH, 4.0},
        {"EMS.SsdDiskHigh", IEMS_TAG_EMS_SSD_HIGH, 5.0},
    };
    char reason[160];
    for (size_t i = 0; i < sizeof(health) / sizeof(health[0]); i++) {
        pipe_msg_t seed;
        pipe_msg_init_scalar(&seed, health[i].tag_id, health[i].value,
                             7000000000ULL + (uint64_t)i * 1000000ULL);
        assert_int_equal(latest_value_fixture_write(&s_lv, &seed), 0);
    }
    for (size_t i = 0; i < sizeof(health) / sizeof(health[0]); i++) {
        uint32_t handle = 0;
        uint8_t access = 0;
        assert_int_equal(ports.resolve(ports.ctx, health[i].name, &handle, &access, reason,
                                       sizeof(reason)),
                         0);
        assert_int_equal(handle, health[i].tag_id);
        assert_int_equal(access, APP_HOST_ACCESS_READ);

        app_host_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        assert_int_equal(ports.read(ports.ctx, handle, &sample, reason, sizeof(reason)), 0);
        assert_float_equal(sample.number, health[i].value, 0.0);
        assert_int_equal(sample.quality, APP_HOST_QUALITY_GOOD);
        assert_int_equal(sample.source_ts, 7000ULL + i);
    }

    /* 14 条 canonical 短名解析优先级与 handle 不变。 */
    static const struct {
        const char *name;
        uint32_t tag_id;
    } short_names[] = {
        {"VOLTAGE_PHASE_A", 1001},   {"CURRENT_PHASE_A", 1002}, {"GRID_POWER", 1003},
        {"GRID_FREQUENCY", 1004},    {"ADC_RAW_DATA", 2001},    {"ADC_VOLTAGE_RMS", 2002},
        {"ENERGY_ACTIVE_IMP", 3001}, {"BATTERY_SOC", 4001},     {"BATTERY_CURRENT", 4002},
        {"BATTERY_POWER", 4003},     {"SOLAR_POWER", 8001},     {"SOLAR_VOLTS", 8003},
        {"SOLAR_RELAY", 8004},       {"PCS_CONTROL", 8005},
    };
    for (size_t i = 0; i < sizeof(short_names) / sizeof(short_names[0]); i++) {
        uint32_t handle = 0;
        uint8_t access = 0;
        assert_int_equal(ports.resolve(ports.ctx, short_names[i].name, &handle, &access, reason,
                                       sizeof(reason)),
                         0);
        assert_int_equal(handle, short_names[i].tag_id);
        assert_int_equal(access, APP_HOST_ACCESS_READ);
    }

    /* 旧名 handle 只读：publish 仍 denied_scope。 */
    app_host_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.kind = APP_HOST_VALUE_FLOAT;
    publish.number = 1.0;
    assert_int_equal(ports.publish(ports.ctx, IEMS_TAG_EMS_POWER, &publish, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_scope");

    /* 8 条未映射旧名、未知名与大小写/空格/点号变体都 not_found，且不写输出。 */
    static const char *not_found[] = {
        "LC1.PCS.SmokeDetectStatus", "EMS.EMS.DcTotalVolUnusual", "EMS.ActivePower",
        "EMS.SetConnect",            "PCS.AphaseApparentPower",  "PCS_METER.AphaseActivePower",
        "EMS.EnIoProtect",           "pcs456.constant vol_chg_vol_setting",
        "EMS.NotARealPoint",         "ems.emspower",             "EMS.EMSPower ",
        " EMS.EMSPower",             "EMS_EMSPower",             "EMS EMSPower",
    };
    for (size_t i = 0; i < sizeof(not_found) / sizeof(not_found[0]); i++) {
        uint32_t handle = 0xDEADBEEFu;
        uint8_t access = 0xFF;
        assert_int_equal(ports.resolve(ports.ctx, not_found[i], &handle, &access, reason,
                                       sizeof(reason)),
                         -1);
        assert_string_equal(reason, "not_found");
        assert_int_equal(handle, 0xDEADBEEFu);
        assert_int_equal(access, 0xFF);
    }

    /* tag 在点模型里可查但产品元数据不存在时也不返回 handle。 */
    static const edge_tag_meta_t kUnrelatedTag[] = {{.id = 9999, .name = "OTHER"}};
    iems_app_host_ctx_t limited = ctx;
    limited.product_tags = kUnrelatedTag;
    limited.product_tag_count = 1;
    limited.grants = NULL; /* do not share the first ctx's cache pointer */
    app_host_ports_t limited_ports;
    iems_app_host_ports_init(&limited_ports, &limited);
    uint32_t handle = 0xDEADBEEFu;
    uint8_t access = 0xFF;
    assert_int_equal(limited_ports.resolve(limited_ports.ctx, "VOLTAGE_PHASE_A", &handle, &access,
                                           reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "not_found");
    assert_int_equal(handle, 0xDEADBEEFu);
    assert_int_equal(access, 0xFF);

    datahub_destroy(&hub);
    sqlite_svc_destroy(db);
    unlink(db_path);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_host_ports_authz_loop_measure(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    const char *db_path = "test_iems_app_host_ports_authz_measure.db";
    unlink(db_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    /* Rows in all three authz tables make the check run its full three SELECTs. */
    assert_int_equal(sqlite3_exec(raw,
                                  "INSERT INTO app_registry(id, version, state) "
                                  "VALUES('demo','1.0.0',1);"
                                  "INSERT INTO point_profile(scope, sensitivity) VALUES('U_A', 0);"
                                  "INSERT INTO publisher_trust(publisher_id, trust_level, verified) "
                                  "VALUES('demo', 2, 1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    grant(db, "tags.read", "[\"U_A\"]");
    grant(db, "points.publish", "[\"app.demo.value\"]");

    app_point_spec_t point;
    memset(&point, 0, sizeof(point));
    snprintf(point.name, sizeof(point.name), "value");
    point.type = APP_POINT_NUMBER;
    point.contract_version = 1;
    char reason[160];
    assert_int_equal(app_points_sync(db, "demo", &point, 1, reason, sizeof(reason)), 0);

    datahub_t hub;
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_host_authz_measure_%d", (int)getpid());
    assert_int_equal(datahub_init(&hub, NULL, shm_name, 64, NULL, 0, NULL),
                     0);
    _lv_begin();
    pipe_msg_t seed;
    pipe_msg_init_scalar(&seed, 1001, 220.5, 5000000000ULL);
    assert_int_equal(latest_value_fixture_write(&s_lv, &seed), 0);

    iems_app_host_ctx_t ctx = {
        .app_id = "demo",
        .hub = &hub,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = db,
        .product_tags = kProductTags,
        .product_tag_count = 1,
        .app_base = APP_BASE,
    };
    app_host_ports_t ports;
    iems_app_host_ports_init(&ports, &ctx);

    read_probe_t probe = {
        .inner = &ports,
        .inner_ctx = ports.ctx,
        .loop_thread = pthread_self(),
    };
    app_host_ports_t probe_ports = ports;
    probe_ports.ctx = &probe;
    probe_ports.read = probe_read;

    int fds[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    int flags = fcntl(fds[1], F_GETFL, 0);
    assert_true(flags >= 0);
    assert_int_equal(fcntl(fds[1], F_SETFL, flags | O_NONBLOCK), 0);
    app_host_server_t *server = app_host_server_create(&loop, fds[0], &probe_ports);
    assert_non_null(server);

    char response[1024];
    for (int i = 0; i < MEASURE_WARMUP; i++) {
        assert_int_equal(request_point_read(fds[1], &loop, response, sizeof(response), i + 1), 0);
        assert_non_null(strstr(response, "\"ok\":true"));
    }

    probe.count = 0;
    for (int i = 0; i < MEASURE_READS; i++) {
        assert_int_equal(
            request_point_read(fds[1], &loop, response, sizeof(response), MEASURE_WARMUP + i + 1),
            0);
        assert_non_null(strstr(response, "\"ok\":true"));
        assert_non_null(strstr(response, "220.5"));
    }
    assert_int_equal(probe.count, MEASURE_READS);

    app_host_server_destroy(server);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    close(fds[1]);

    timing_sample_t authz[MEASURE_AUTHZ_ITERS];
    measure_authz_check(db, "demo", authz, MEASURE_AUTHZ_ITERS);

    uint64_t port_clean_p99 =
        print_timing_stats("port read (IPC callback)", probe.samples, MEASURE_READS);
    print_timing_stats("authz_check (3 SELECTs)", authz, MEASURE_AUTHZ_ITERS);
    printf("MEASURE port read ran on loop thread: %d/%d calls\n", probe.count, MEASURE_READS);
    assert_true(port_clean_p99 < 1000000ULL);

    edge_authz_store_t store = edge_authz_sqlite_store(db);
    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    assert_int_equal(edge_authz_revoke_grant(&store, "demo", "tags.read", 3000), EDGE_AUTHZ_OK);
    assert_int_equal(iems_app_host_ports_refresh(&ctx), 0);
    assert_int_equal(iems_app_host_ports_refresh(&ctx), 0);
    reason[0] = '\0';
    assert_int_equal(ports.read(ports.ctx, 1001, &sample, reason, sizeof(reason)), -1);
    printf("MEASURE denied read after revoke: %s\n", reason);
    /* This handle was never resolved, so it carries no older generation; the
     * stale-handle denied_revoked path is proven in
     * test_app_grant_cache_zero_sql (resolve -> revoke -> read). */
    assert_string_equal(reason, "denied_not_granted");

    app_host_product_ctx_t stranger = {
        .app_id = "stranger",
        .product = &ctx.product,
        .grants = ctx.grants,
    };
    reason[0] = '\0';
    assert_int_equal(ports.read(&stranger, 1001, &sample, reason, sizeof(reason)), -1);
    printf("MEASURE denied read without grant: %s\n", reason);
    assert_string_equal(reason, "denied_not_granted");

    assert_int_equal(edge_authz_revoke_grant(&store, "demo", "points.publish", 3000),
                     EDGE_AUTHZ_OK);
    assert_int_equal(iems_app_host_ports_refresh(&ctx), 0);
    app_host_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.kind = APP_HOST_VALUE_FLOAT;
    publish.number = 1.0;
    reason[0] = '\0';
    assert_int_equal(ports.publish(ports.ctx, APP_BASE, &publish, reason, sizeof(reason)), -1);
    printf("MEASURE denied publish after revoke: %s\n", reason);
    /* APP_BASE was never resolved in this test, so its handle carries the
     * current generation; revocation is a plain not-granted here. */
    assert_string_equal(reason, "denied_not_granted");

    datahub_destroy(&hub);
    sqlite_svc_destroy(db);
    unlink(db_path);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_host_now_ms_is_monotonic_not_wall_clock(void **state) {
    (void)state;
    uint64_t first = iems_app_host_now_ms();
    usleep(2000);
    uint64_t second = iems_app_host_now_ms();
    assert_true(second >= first);
    /* Independent expectation: CLOCK_MONOTONIC is uptime, far below the
     * 2001-09-09 epoch-ms value. A time(NULL)*1000 regression lands above it. */
    assert_true(first < 1000000000000ULL);
}

static void record_app_point(void *ctx, uint32_t handle, const point_slot_t *slot) {
    int *calls = (int *)ctx;
    assert_int_equal(handle, APP_BASE);
    assert_int_equal(slot->handle, handle);
    (*calls)++;
}

/* App points share the product store: a platform consumer can subscribe to the
 * dirty handle and the management read returns the same value. */
static void test_app_point_visible_to_platform_consumers(void **state) {
    (void)state;
    _lv_begin();
    int calls = 0;
    int token = point_store_subscribe(s_lv.store, record_app_point, &calls);
    assert_true(token > 0);

    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, APP_BASE, 12.5, 1000000ULL);
    assert_int_equal(latest_value_fixture_write(&s_lv, &msg), 0);
    assert_int_equal(point_store_drain_dirty(s_lv.store), 1);
    assert_int_equal(calls, 1);

    iems_control_ctx_t control = {.store = s_lv.store};
    char *json = iems_control_points_latest_json(&control, "131072,131073");
    assert_non_null(json);
    cJSON *root = cJSON_Parse(json);
    assert_non_null(root);
    cJSON *items = cJSON_GetObjectItem(root, "items");
    assert_true(cJSON_IsArray(items));
    cJSON *first = cJSON_GetArrayItem(items, 0);
    assert_true(cJSON_IsTrue(cJSON_GetObjectItem(first, "found")));
    assert_float_equal(cJSON_GetObjectItem(first, "value")->valuedouble, 12.5, 0.001);
    cJSON *second = cJSON_GetArrayItem(items, 1);
    assert_false(cJSON_IsTrue(cJSON_GetObjectItem(second, "found")));
    cJSON_Delete(root);
    free(json);

    assert_int_equal(point_store_unsubscribe(s_lv.store, token), 0);
    latest_value_fixture_destroy(&s_lv);
}

/* Host point_publish queues latest+history points into the history database;
 * a latest-only point must not create history rows. */
static void test_host_ports_publish_writes_history(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    const char *db_path = "test_iems_app_host_history.db";
    const char *history_path = "test_iems_app_host_history.db.history";
    unlink(db_path);
    unlink(history_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t *db = sqlite_svc_create(&loop, &cfg);
    assert_non_null(db);
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(
                         raw, "INSERT INTO app_registry(id, version, state) VALUES('demo','1.0.0',1);",
                         -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);

    app_point_spec_t points[2];
    memset(points, 0, sizeof(points));
    snprintf(points[0].name, sizeof(points[0].name), "hist");
    points[0].type = APP_POINT_NUMBER;
    points[0].contract_version = 7;
    points[0].retention = APP_POINT_LATEST_HISTORY;
    snprintf(points[1].name, sizeof(points[1].name), "latest");
    points[1].type = APP_POINT_NUMBER;
    points[1].contract_version = 7;
    points[1].retention = APP_POINT_LATEST;
    char reason[160];
    assert_int_equal(app_points_sync(db, "demo", points, 2, reason, sizeof(reason)), 0);
    grant(db, "points.publish", "[\"app.demo.hist\",\"app.demo.latest\"]");

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "test_host_history_%d", (int)getpid());
    char shm_path[96];
    snprintf(shm_path, sizeof(shm_path), "/edgeos_shadow_%s", shm_name);
    shm_unlink(shm_path);
    assert_int_equal(datahub_init(hub, &loop, shm_name, 64, NULL, 0, NULL), 0);
    _lv_begin();

    app_point_history_port_t *history = NULL;
    assert_int_equal(app_point_history_sqlite_open(history_path, NULL, &history, reason,
                                                   sizeof(reason)),
                     0);
    iems_app_host_ctx_t ctx = {
        .app_id = "demo",
        .hub = hub,
        .store = s_lv.store,
        .latest_value = s_lv.port,
        .db = db,
        .point_history = history,
        .app_base = APP_BASE,
    };
    app_host_ports_t ports;
    iems_app_host_ports_init(&ports, &ctx);

    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.kind = APP_HOST_VALUE_FLOAT;
    sample.number = 42.5;
    sample.quality = APP_HOST_QUALITY_GOOD;
    sample.source_ts = 123456;
    assert_int_equal(ports.publish(ports.ctx, APP_BASE, &sample, reason, sizeof(reason)), 0);

    app_host_sample_t latest;
    memset(&latest, 0, sizeof(latest));
    latest.kind = APP_HOST_VALUE_FLOAT;
    latest.number = 1.0;
    latest.source_ts = 123457;
    assert_int_equal(ports.publish(ports.ctx, APP_BASE + 1, &latest, reason, sizeof(reason)), 0);

    assert_int_equal(app_point_history_flush(history), 0);
    edge_history_source_t source;
    app_point_history_source(history, &source);
    edge_history_row_t rows[4];
    size_t count = 0;
    char cursor[64] = "";
    assert_int_equal(source.query(source.ctx, "demo", "7", NULL, 200000, 4, rows, &count, cursor,
                                  sizeof(cursor)),
                     0);
    assert_int_equal(count, 1);
    assert_string_equal(rows[0].point, "hist");
    assert_float_equal(rows[0].value, 42.5, 0.0);
    assert_int_equal(rows[0].source_ts, 123456);

    app_point_history_sqlite_close(history);
    free(ctx.grants);
    datahub_destroy(hub);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    free(hub);
    latest_value_fixture_destroy(&s_lv);
    sqlite_svc_destroy(db);
    unlink(db_path);
    unlink(history_path);
    assert_int_equal(uv_loop_close(&loop), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_host_now_ms_is_monotonic_not_wall_clock),
        cmocka_unit_test(test_host_quota_denies_beyond_hub_capacity),
        cmocka_unit_test(test_two_apps_fill_hub_then_third_denied),
        cmocka_unit_test(test_host_ports_old_name_resolution),
        cmocka_unit_test(test_host_ports_end_to_end),
        cmocka_unit_test(test_host_ports_authz_loop_measure),
        cmocka_unit_test(test_app_point_visible_to_platform_consumers),
        cmocka_unit_test(test_host_ports_publish_writes_history),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
