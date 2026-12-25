/**
 * @file test_extension_app_host_v2.c
 * @brief EAP-3 unit verification for edgeos:app@2.0.0 host handlers.
 *
 * Covers AC-4 (point_publish_batch), AC-5 (command_submit/command_ack/
 * command_write virtual-clock fail-closed) and AC-7 (durable SQLite-backed
 * stream_pull/stream_ack + app-scoped secret_get).
 */

#define _POSIX_C_SOURCE 200809L

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "app_grant_cache.h"
#include "app_host_mcp.h"
#include "app_host_product_ports.h"
#include "app_host_schedule.h"
#include "edge_app_host.h"
#include "edgeos/app_secret.h"
#include "edgeos/edge_mcp_bus.h"
#include "edgeos/edge_mcp_dispatcher.h"
#include "point_store.h"

#define APP_BASE 16u
#define APP_CAP 4096u
#define TEST_STREAM_DB "test_extension_app_host_v2_stream.db"
#define TEST_SECRET_MAX 8
#define TEST_MAX_PENDING_COMMANDS 16

static const product_point_t kNoPoints[1] = {{0}};

typedef struct {
    char app_id[EDGE_SECRET_APP_ID_SIZE];
    char name[EDGE_SECRET_NAME_SIZE];
    char value[256];
    size_t len;
} test_secret_entry_t;

typedef struct {
    uv_loop_t loop;
    point_store_t store;
    point_slot_t *slots;
    app_grant_cache_t *grants;
    product_profile_t profile;
    app_host_tag_t tags[2];
    app_host_product_ports_t product;
    app_host_product_ctx_t ctx;
    app_host_ports_t ports;
    int fire_tripped;
    int driver_frames;
    int publish_calls;
    int log_count;
    uint64_t now_ms;
    int now_calls;
    int stream_pull_calls;
    sqlite3 *stream_db;
    char stream_path[256];
    test_secret_entry_t secrets[TEST_SECRET_MAX];
    size_t secret_count;
    edge_secret_store_t secret_port;
    int secret_logs;
    int alarm_raise_calls;
    int alarm_clear_calls;
    char alarm_source[96];
    char alarm_code[64];
    char alarm_severity[16];
    char alarm_detail[128];
    char alarm_cleared[64];
    char alarm_clear_source[96];
    int history_calls;
    uint32_t history_handle;
    char history_scope[128];
    uint64_t history_start;
    uint64_t history_end;
    uint32_t history_max;
    int action_ack_calls;
    int action_ack_ok;
    char action_ack_req[64];
    char action_ack_result[128];
    char action_ack_code[64];
    uint64_t wall_ms;
    char kv_key[64];
    char kv_value[APP_HOST_KV_VALUE_MAX + 1];
    int kv_present;
} fixture_t;

typedef struct {
    int calls;
    int ok;
    char req_id[64];
    char code[APP_HOST_REASON_SIZE];
    char detail[128];
} command_obs_t;

static int test_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    if (tag_id != 7 && tag_id != 8) return -1;
    *dense = tag_id - 7;
    return 0;
}

static uint64_t fixture_now_ms(void *ctx) {
    fixture_t *f = ctx;
    f->now_calls++;
    return f->now_ms;
}

static uint64_t fixture_wall_ms(void *ctx) {
    fixture_t *f = ctx;
    return f->wall_ms ? f->wall_ms : f->now_ms;
}

static int test_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample, char *reason,
                        size_t reason_size) {
    fixture_t *f = ctx;
    if (sample->kind == APP_HOST_VALUE_TEXT) {
        snprintf(reason, reason_size, "invalid");
        return -1;
    }
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = sample->quality == APP_HOST_QUALITY_BAD
                       ? (uint8_t)EDGE_QUAL_BAD
                       : (sample->quality == APP_HOST_QUALITY_UNCERTAIN
                              ? (uint8_t)EDGE_QUAL_UNCERTAIN
                              : (uint8_t)EDGE_QUAL_GOOD);
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = sample->kind == APP_HOST_VALUE_INTEGER ? (double)sample->integer
                   : sample->kind == APP_HOST_VALUE_BOOLEAN ? (sample->boolean ? 1.0 : 0.0)
                                                             : sample->number;
    slot.source_ts_ns = sample->source_ts ? sample->source_ts * 1000000ULL : f->now_ms * 1000000ULL;
    slot.server_ts_ns = slot.source_ts_ns;
    if (point_store_write(&f->store, handle, &slot) != 0) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    f->publish_calls++;
    return 0;
}

static int test_command_submit(void *ctx, const char *app_id, uint32_t handle,
                               const app_host_sample_t *value, const char *req_id,
                               char *out_req_id, size_t out_cap, char *reason,
                               size_t reason_size) {
    fixture_t *f = ctx;
    (void)app_id;
    (void)handle;
    (void)value;
    if (f->fire_tripped) {
        snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    f->driver_frames++;
    if (out_req_id && out_cap) snprintf(out_req_id, out_cap, "%s", req_id);
    return 0;
}

static int stream_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) fprintf(stderr, "stream sqlite: %s\n", err ? err : sql);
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

static int stream_seed(fixture_t *f, int64_t cursor, int64_t handle, int64_t ts_ms, double value) {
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
    if (stream_open(f) != 0) return 0;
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

static int test_stream_pull(void *ctx, const char *app_id, const uint32_t *allowed_handles,
                            size_t allowed_count, uint64_t after_cursor, uint32_t limit,
                            app_host_stream_record_t *records, size_t cap, size_t *count,
                            char *reason, size_t reason_size) {
    (void)allowed_handles;
    (void)allowed_count;
    fixture_t *f = ctx;
    f->stream_pull_calls++;
    if (stream_open(f) != 0) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    uint64_t acked = stream_acked_cursor(f, app_id);
    uint64_t floor = after_cursor > acked ? after_cursor : acked;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(f->stream_db,
                           "SELECT cursor,handle,ts_ms,value,source_ts FROM stream_records "
                           "WHERE cursor > ? ORDER BY cursor ASC LIMIT ?",
                           -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(reason, reason_size, "internal");
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)floor);
    sqlite3_bind_int(stmt, 2, (int)limit);
    size_t out = 0;
    while (out < cap && sqlite3_step(stmt) == SQLITE_ROW) {
        app_host_stream_record_t *rec = &records[out];
        memset(rec, 0, sizeof(*rec));
        rec->cursor = (uint64_t)sqlite3_column_int64(stmt, 0);
        rec->handle = (uint32_t)sqlite3_column_int64(stmt, 1);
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
    if (stream_open(f) != 0) {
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

static test_secret_entry_t *secret_find(fixture_t *f, const char *app_id, const char *name) {
    for (size_t i = 0; i < f->secret_count; i++) {
        if (strcmp(f->secrets[i].app_id, app_id) == 0 && strcmp(f->secrets[i].name, name) == 0) {
            return &f->secrets[i];
        }
    }
    return NULL;
}

static int secret_get_cb(void *ctx, const char *app_id, const char *name, void *out, size_t cap,
                         size_t *len) {
    fixture_t *f = ctx;
    test_secret_entry_t *entry = secret_find(f, app_id, name);
    if (!entry) return 0;
    if (len) *len = entry->len;
    if (out && cap > 0) memcpy(out, entry->value, entry->len < cap ? entry->len : cap);
    return 1;
}

static int secret_put_cb(void *ctx, const char *app_id, const char *name, const void *value,
                         size_t len) {
    fixture_t *f = ctx;
    test_secret_entry_t *entry = secret_find(f, app_id, name);
    if (!entry) {
        if (f->secret_count >= TEST_SECRET_MAX) return -1;
        entry = &f->secrets[f->secret_count++];
        memset(entry, 0, sizeof(*entry));
        snprintf(entry->app_id, sizeof(entry->app_id), "%s", app_id);
        snprintf(entry->name, sizeof(entry->name), "%s", name);
    }
    if (len > sizeof(entry->value)) return -1;
    memcpy(entry->value, value, len);
    entry->len = len;
    return 0;
}

static int secret_remove_cb(void *ctx, const char *app_id, const char *name) {
    fixture_t *f = ctx;
    test_secret_entry_t *entry = secret_find(f, app_id, name);
    if (!entry) return 0;
    size_t index = (size_t)(entry - f->secrets);
    f->secrets[index] = f->secrets[--f->secret_count];
    return 0;
}

static int secret_list_cb(void *ctx, const char *app_id, char names[][EDGE_SECRET_NAME_SIZE],
                          size_t max, size_t *count) {
    fixture_t *f = ctx;
    size_t out = 0;
    for (size_t i = 0; i < f->secret_count && out < max; i++) {
        if (strcmp(f->secrets[i].app_id, app_id) == 0) {
            snprintf(names[out++], EDGE_SECRET_NAME_SIZE, "%s", f->secrets[i].name);
        }
    }
    if (count) *count = out;
    return 0;
}

static int secret_count_cb(void *ctx, const char *app_id, size_t *count) {
    fixture_t *f = ctx;
    size_t total = 0;
    for (size_t i = 0; i < f->secret_count; i++) {
        if (strcmp(f->secrets[i].app_id, app_id) == 0) total++;
    }
    if (count) *count = total;
    return 0;
}

static int test_secret_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                           char *reason, size_t reason_size) {
    fixture_t *f = ctx;
    size_t len = 0;
    edge_secret_result_t rc = edge_secret_get_for_app(&f->secret_port, app_id, key, out, cap, &len);
    if (rc == EDGE_SECRET_OK) {
        if (len >= cap) {
            snprintf(reason, reason_size, "too_large");
            return -1;
        }
        out[len] = '\0';
        return 0;
    }
    if (rc == EDGE_SECRET_TOO_LARGE) {
        snprintf(reason, reason_size, "too_large");
    } else if (rc == EDGE_SECRET_INVALID) {
        snprintf(reason, reason_size, "not_found");
    } else {
        snprintf(reason, reason_size, "internal");
    }
    return -1;
}

static int test_alarm_raise(void *ctx, const char *source, const char *code,
                            const char *severity, const char *detail, char *reason,
                            size_t reason_size) {
    (void)reason;
    (void)reason_size;
    fixture_t *f = ctx;
    f->alarm_raise_calls++;
    snprintf(f->alarm_source, sizeof(f->alarm_source), "%s", source ? source : "");
    snprintf(f->alarm_code, sizeof(f->alarm_code), "%s", code ? code : "");
    snprintf(f->alarm_severity, sizeof(f->alarm_severity), "%s", severity ? severity : "");
    snprintf(f->alarm_detail, sizeof(f->alarm_detail), "%s", detail ? detail : "");
    return 0;
}

static int test_alarm_clear(void *ctx, const char *source, const char *code, char *reason,
                            size_t reason_size) {
    (void)reason;
    (void)reason_size;
    fixture_t *f = ctx;
    f->alarm_clear_calls++;
    snprintf(f->alarm_clear_source, sizeof(f->alarm_clear_source), "%s", source ? source : "");
    snprintf(f->alarm_cleared, sizeof(f->alarm_cleared), "%s", code ? code : "");
    return 0;
}

static int test_history_query(void *ctx, const char *app_id, uint32_t handle, const char *scope,
                              uint64_t start_ms, uint64_t end_ms, uint32_t max_rows,
                              app_host_history_row_t *rows, size_t cap, size_t *count,
                              char *reason, size_t reason_size) {
    (void)app_id;
    (void)reason;
    (void)reason_size;
    fixture_t *f = ctx;
    f->history_calls++;
    f->history_handle = handle;
    snprintf(f->history_scope, sizeof(f->history_scope), "%s", scope ? scope : "");
    f->history_start = start_ms;
    f->history_end = end_ms;
    f->history_max = max_rows;
    size_t n = max_rows < 2 ? max_rows : 2;
    if (n > cap) n = cap;
    for (size_t i = 0; i < n; i++) {
        memset(&rows[i], 0, sizeof(rows[i]));
        rows[i].ts_ms = start_ms + (uint64_t)i * 1000u;
        rows[i].sample.kind = APP_HOST_VALUE_FLOAT;
        rows[i].sample.number = 10.5 + (double)i;
        rows[i].sample.quality = APP_HOST_QUALITY_GOOD;
    }
    *count = n;
    return 0;
}

static int test_action_ack(void *ctx, const char *app_id, const char *req_id, int ok,
                           const char *result_json, const char *code, char *reason,
                           size_t reason_size) {
    (void)app_id;
    (void)reason;
    (void)reason_size;
    fixture_t *f = ctx;
    f->action_ack_calls++;
    f->action_ack_ok = ok;
    snprintf(f->action_ack_req, sizeof(f->action_ack_req), "%s", req_id ? req_id : "");
    snprintf(f->action_ack_result, sizeof(f->action_ack_result), "%s",
             result_json ? result_json : "");
    snprintf(f->action_ack_code, sizeof(f->action_ack_code), "%s", code ? code : "");
    return 0;
}

static int test_kv_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                       char *reason, size_t reason_size) {
    fixture_t *f = ctx;
    (void)app_id;
    if (!f->kv_present || strcmp(f->kv_key, key) != 0) {
        snprintf(reason, reason_size, "not_found");
        return -1;
    }
    size_t len = strlen(f->kv_value);
    if (len + 1 > cap) {
        snprintf(reason, reason_size, "too_large");
        return -1;
    }
    memcpy(out, f->kv_value, len + 1);
    return 0;
}

static int test_kv_set(void *ctx, const char *app_id, const char *key, const char *value,
                       char *reason, size_t reason_size) {
    fixture_t *f = ctx;
    (void)app_id;
    if (strlen(key) >= sizeof(f->kv_key) || strlen(value) >= sizeof(f->kv_value)) {
        snprintf(reason, reason_size, "too_large");
        return -1;
    }
    snprintf(f->kv_key, sizeof(f->kv_key), "%s", key);
    snprintf(f->kv_value, sizeof(f->kv_value), "%s", value);
    f->kv_present = 1;
    return 0;
}

static int test_kv_delete(void *ctx, const char *app_id, const char *key, char *reason,
                          size_t reason_size) {
    fixture_t *f = ctx;
    (void)app_id;
    (void)reason;
    (void)reason_size;
    if (f->kv_present && strcmp(f->kv_key, key) == 0) f->kv_present = 0;
    return 0;
}

static void test_log(void *ctx, const char *app_id, int level, const char *message) {
    fixture_t *f = ctx;
    (void)app_id;
    (void)level;
    (void)message;
    f->log_count++;
}

static void fixture_init(fixture_t *f, const char *db_path) {
    memset(f, 0, sizeof(*f));
    assert_int_equal(uv_loop_init(&f->loop), 0);
    size_t total = APP_BASE + APP_CAP;
    assert_int_equal(posix_memalign((void **)&f->slots, 64, total * sizeof(point_slot_t)), 0);
    memset(f->slots, 0, total * sizeof(point_slot_t));
    assert_int_equal(point_store_init(&f->store, f->slots, APP_BASE, APP_CAP, NULL, NULL), 0);

    f->grants = malloc(app_grant_cache_storage_size());
    assert_non_null(f->grants);
    assert_non_null(app_grant_cache_init_in(f->grants, app_grant_cache_storage_size()));
    const app_grant_cache_grant_t grants[] = {
        {"demo", "points.publish", "app.demo.value", 1},
        {"demo", "command.submit", "U_A", 1},
        {"demo", "stream.read", "", 1},
        {"demo", "tags.read", "U_A", 1},
        {"demo", "secrets.read", "vendor.token", 1},
        {"demo", "alarms.emit", "app.alarm.1", 1},
        {"demo", "alarms.emit", "core.alarm", 1},
        {"demo", "history.read", "U_A", 1},
        {"demo", "schedule.cron", "task-daily", 1},
        {"demo", "mcp.tools", "app.demo.app_tool_write", 1},
        {"demo", "kv", "", 1},
    };
    const app_grant_cache_point_t points[] = {
        {"demo", "value", 0, 1, 0},
        {"other", "secret", 1, 1, 0},
    };
    assert_int_equal(app_grant_cache_set(f->grants, grants,
                                         sizeof(grants) / sizeof(grants[0]), points,
                                         sizeof(points) / sizeof(points[0]), 1),
                     0);

    f->tags[0] = (app_host_tag_t){7, "U_A"};
    f->tags[1] = (app_host_tag_t){8, "U_B"};
    f->profile = (product_profile_t){.profile = "test@1", .points = kNoPoints, .count = 0};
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
        .now_ms = fixture_now_ms,
        .command_submit = test_command_submit,
        .stream_pull = test_stream_pull,
        .stream_ack = test_stream_ack,
        .kv_get = test_kv_get,
        .kv_set = test_kv_set,
        .kv_delete = test_kv_delete,
        .secret_get = test_secret_get,
        .wall_ms = fixture_wall_ms,
        .alarm_raise = test_alarm_raise,
        .alarm_clear = test_alarm_clear,
        .history_query = test_history_query,
        .action_ack = test_action_ack,
    };
    f->ctx = (app_host_product_ctx_t){
        .app_id = "demo",
        .product = &f->product,
        .grants = f->grants,
    };
    app_host_product_ports_init(&f->ports, &f->ctx);
    f->ctx.health_timeout_ms = 1000;
    f->now_ms = 1000;

    f->secret_port = (edge_secret_store_t){
        .ctx = f,
        .get = secret_get_cb,
        .put = secret_put_cb,
        .remove = secret_remove_cb,
        .list_names = secret_list_cb,
        .count = secret_count_cb,
    };
    snprintf(f->stream_path, sizeof(f->stream_path), "%s",
             db_path ? db_path : TEST_STREAM_DB);
    if (!db_path) {
        unlink(f->stream_path);
        unlink("test_extension_app_host_v2_stream.db-wal");
        unlink("test_extension_app_host_v2_stream.db-shm");
    }
    assert_int_equal(stream_open(f), 0);
}

static void fixture_close(fixture_t *f) {
    stream_close(f);
    if (f->stream_path[0]) {
        unlink(f->stream_path);
        char side[320];
        snprintf(side, sizeof(side), "%s-wal", f->stream_path);
        unlink(side);
        snprintf(side, sizeof(side), "%s-shm", f->stream_path);
        unlink(side);
    }
    for (int i = 0; i < 20; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&f->loop), 0);
    free(f->slots);
    free(f->grants);
}

static int send_frame_fd(int fd, const char *json) {
    uint32_t len = (uint32_t)strlen(json);
    unsigned char hdr[4] = {(unsigned char)(len >> 24), (unsigned char)(len >> 16),
                            (unsigned char)(len >> 8), (unsigned char)len};
    size_t sent = 0;
    while (sent < 4) {
        ssize_t n = write(fd, hdr + sent, 4 - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        sent += (size_t)n;
    }
    sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, json + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

static int read_exact_loop(uv_loop_t *loop, int fd, unsigned char *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n == 0) return -1;
        if (errno != EAGAIN && errno != EINTR) return -1;
        uv_run(loop, UV_RUN_NOWAIT);
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        (void)poll(&pfd, 1, 1);
    }
    return 0;
}

static int read_frame_loop(uv_loop_t *loop, int fd, char *out, size_t cap) {
    unsigned char hdr[4];
    if (read_exact_loop(loop, fd, hdr, 4) != 0) return -1;
    uint32_t len = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) |
                   ((uint32_t)hdr[2] << 8) | (uint32_t)hdr[3];
    if ((size_t)len + 1 > cap) return -1;
    if (len > 0 && read_exact_loop(loop, fd, (unsigned char *)out, len) != 0) return -1;
    out[len] = '\0';
    return (int)len;
}

static app_host_server_t *start_server_ex(fixture_t *f, int sockets[2],
                                          app_host_closed_cb_t cb, void *ctx) {
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), 0);
    int flags = fcntl(sockets[1], F_GETFL, 0);
    assert_true(flags >= 0);
    assert_int_equal(fcntl(sockets[1], F_SETFL, flags | O_NONBLOCK), 0);
    app_host_server_t *srv =
        app_host_server_create_ex(&f->loop, sockets[0], &f->ports, cb, ctx);
    assert_non_null(srv);
    return srv;
}

static app_host_server_t *start_server(fixture_t *f, int sockets[2]) {
    return start_server_ex(f, sockets, NULL, NULL);
}

static void stop_server(app_host_server_t *srv, fixture_t *f, int app_fd, int host_fd) {
    (void)host_fd;
    if (srv) app_host_server_destroy(srv);
    for (int i = 0; i < 30; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    if (app_fd >= 0) close(app_fd);
}

static int app_call(fixture_t *f, int fd, int *next_id, const char *fn, const char *args,
                    char *resp, size_t cap) {
    int id = (*next_id)++;
    size_t args_len = strlen(args ? args : "{}");
    size_t request_cap = args_len + 256;
    char *request = malloc(request_cap);
    assert_non_null(request);
    int n = snprintf(request, request_cap, "{\"id\":%d,\"fn\":\"%s\",\"args\":%s}", id, fn,
                     args ? args : "{}");
    assert_true(n > 0 && (size_t)n < request_cap);
    int rc = send_frame_fd(fd, request);
    free(request);
    assert_int_equal(rc, 0);
    for (int tries = 0; tries < 100; tries++) {
        if (read_frame_loop(&f->loop, fd, resp, cap) < 0) return -1;
        cJSON *root = cJSON_Parse(resp);
        if (!root) return -1;
        cJSON *rfn = cJSON_GetObjectItem(root, "fn");
        cJSON *rid = cJSON_GetObjectItem(root, "id");
        if (cJSON_IsString(rfn) && strcmp(rfn->valuestring, "app_on_event") == 0) {
            cJSON_Delete(root);
            continue;
        }
        int ok = cJSON_IsNumber(rid) && (int)rid->valuedouble == id;
        cJSON_Delete(root);
        if (ok) return 0;
    }
    return -1;
}

static void assert_success(cJSON *root) {
    assert_true(cJSON_IsTrue(cJSON_GetObjectItem(root, "ok")));
}

static void assert_error(cJSON *root, const char *code) {
    assert_true(cJSON_IsFalse(cJSON_GetObjectItem(root, "ok")));
    cJSON *item = cJSON_GetObjectItem(root, "code");
    assert_true(cJSON_IsString(item));
    assert_string_equal(item->valuestring, code);
}


static void put_slot(fixture_t *f, uint32_t dense, double value, uint64_t ts_ms) {
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.handle = dense;
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = value;
    slot.source_ts_ns = ts_ms * 1000000ULL;
    assert_int_equal(point_store_write(&f->store, dense, &slot), 0);
}

static void test_v21_batch_list_kv(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    put_slot(&f, 0, 42.5, 1720000000123ULL);
    put_slot(&f, APP_BASE, 3.5, 1720000000456ULL);
    put_slot(&f, APP_BASE + 1, 7.25, 1720000000789ULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[4096];

    /* point_read_batch: one authorized product point. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch",
                              "{\"handles\":[7]}", resp, sizeof(resp)),
                     0);
    cJSON *root = cJSON_Parse(resp);
    assert_success(root);
    cJSON *items = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "items");
    assert_int_equal(cJSON_GetArraySize(items), 1);
    cJSON *entry = cJSON_GetArrayItem(items, 0);
    assert_int_equal(cJSON_GetObjectItem(entry, "handle")->valueint, 7);
    cJSON *sample = cJSON_GetObjectItem(entry, "sample");
    assert_string_equal(cJSON_GetObjectItem(sample, "quality")->valuestring, "good");
    assert_int_equal((uint64_t)cJSON_GetObjectItem(sample, "source_ts")->valuedouble,
                     1720000000123ULL);
    assert_true(cJSON_IsObject(cJSON_GetObjectItem(sample, "value")));
    cJSON_Delete(root);

    /* Duplicate handles return one item each; bad bounds/args are invalid. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch",
                              "{\"handles\":[7,7]}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    assert_int_equal(cJSON_GetArraySize(
                         cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "items")),
                     2);
    cJSON_Delete(root);
    const char *bad_batches[] = {"{}", "{\"handles\":[]}", "{\"handles\":[\"x\"]}"};
    for (size_t i = 0; i < sizeof(bad_batches) / sizeof(bad_batches[0]); i++) {
        assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch", bad_batches[i], resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }
    cJSON *big = cJSON_CreateObject();
    cJSON *big_handles = cJSON_AddArrayToObject(big, "handles");
    for (int i = 0; i < 65; i++) cJSON_AddItemToArray(big_handles, cJSON_CreateNumber(7));
    char *big_text = cJSON_PrintUnformatted(big);
    cJSON_Delete(big);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch", big_text, resp,
                              sizeof(resp)),
                     0);
    free(big_text);
    root = cJSON_Parse(resp);
    assert_error(root, "invalid");
    cJSON_Delete(root);

    /* Unauthorized scope and own write-only app slot fail closed. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch",
                              "{\"handles\":[8]}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    char own_batch[64];
    snprintf(own_batch, sizeof(own_batch), "{\"handles\":[%u]}", APP_BASE);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch", own_batch, resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);

    /* point_list: only granted tags.read scopes plus the app's own slot. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_list",
                              "{\"offset\":0,\"limit\":10}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON *points = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "points");
    assert_int_equal(cJSON_GetArraySize(points), 2);
    cJSON *first = cJSON_GetArrayItem(points, 0);
    assert_int_equal(cJSON_GetObjectItem(first, "handle")->valueint, 7);
    assert_string_equal(cJSON_GetObjectItem(first, "name")->valuestring, "U_A");
    assert_string_equal(cJSON_GetObjectItem(first, "access")->valuestring, "read");
    cJSON *second = cJSON_GetArrayItem(points, 1);
    assert_int_equal(cJSON_GetObjectItem(second, "handle")->valueint, (int)APP_BASE);
    assert_string_equal(cJSON_GetObjectItem(second, "name")->valuestring, "app.demo.value");
    assert_string_equal(cJSON_GetObjectItem(second, "access")->valuestring, "publish");
    cJSON_Delete(root);

    assert_int_equal(app_call(&f, app_fd, &next_id, "point_list",
                              "{\"offset\":1,\"limit\":1}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    points = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "points");
    assert_int_equal(cJSON_GetArraySize(points), 1);
    assert_int_equal(cJSON_GetObjectItem(cJSON_GetArrayItem(points, 0), "handle")->valueint,
                     (int)APP_BASE);
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_list",
                              "{\"offset\":2,\"limit\":1}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    points = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "points");
    assert_int_equal(cJSON_GetArraySize(points), 0);
    cJSON_Delete(root);
    const char *bad_lists[] = {"{}", "{\"offset\":0,\"limit\":0}", "{\"offset\":0,\"limit\":65}",
                               "{\"offset\":-1,\"limit\":1}"};
    for (size_t i = 0; i < sizeof(bad_lists) / sizeof(bad_lists[0]); i++) {
        assert_int_equal(app_call(&f, app_fd, &next_id, "point_list", bad_lists[i], resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }

    /* Revoking points.publish hides the app's own publish slot from point_list. */
    const app_grant_cache_grant_t revoked_publish[] = {
        {"demo", "tags.read", "U_A", 1},
        {"demo", "kv", "", 1},
    };
    const app_grant_cache_point_t slot_rows[] = {
        {"demo", "value", 0, 1, 0},
        {"other", "secret", 1, 1, 0},
    };
    assert_int_equal(app_grant_cache_set(f.grants, revoked_publish, 2, slot_rows, 2, 2), 0);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_list",
                              "{\"offset\":0,\"limit\":10}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    points = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "points");
    assert_int_equal(cJSON_GetArraySize(points), 1);
    assert_string_equal(cJSON_GetObjectItem(cJSON_GetArrayItem(points, 0), "name")->valuestring,
                        "U_A");
    cJSON_Delete(root);

    /* Granting tags.read for another app's point exposes it read-only. */
    const app_grant_cache_grant_t grants[] = {
        {"demo", "tags.read", "U_A", 1},
        {"demo", "tags.read", "app.other.secret", 1},
        {"demo", "points.publish", "app.demo.value", 1},
        {"demo", "kv", "", 1},
    };
    const app_grant_cache_point_t points_rows[] = {
        {"demo", "value", 0, 1, 0},
        {"other", "secret", 1, 1, 0},
    };
    assert_int_equal(app_grant_cache_set(f.grants, grants, 4, points_rows, 2, 3), 0);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_list",
                              "{\"offset\":0,\"limit\":10}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    points = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "points");
    assert_int_equal(cJSON_GetArraySize(points), 3);
    cJSON *third = cJSON_GetArrayItem(points, 2);
    assert_int_equal(cJSON_GetObjectItem(third, "handle")->valueint, (int)(APP_BASE + 1));
    assert_string_equal(cJSON_GetObjectItem(third, "name")->valuestring, "app.other.secret");
    assert_string_equal(cJSON_GetObjectItem(third, "access")->valuestring, "read");
    cJSON_Delete(root);

    char batch[80];
    snprintf(batch, sizeof(batch), "{\"handles\":[7,%u]}", APP_BASE + 1);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch", batch, resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    items = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "items");
    assert_int_equal(cJSON_GetArraySize(items), 2);
    sample = cJSON_GetObjectItem(cJSON_GetArrayItem(items, 1), "sample");
    assert_int_equal((uint64_t)cJSON_GetObjectItem(sample, "source_ts")->valuedouble,
                     1720000000789ULL);
    cJSON_Delete(root);

    /* KV: get missing, set/get roundtrip with escaping, delete idempotent. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_get", "{\"key\":\"k1\"}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "not_found");
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_set",
                              "{\"key\":\"k1\",\"value\":\"hello \\\"world\\\"\\n\"}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_get", "{\"key\":\"k1\"}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    assert_string_equal(
        cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "value")->valuestring,
        "hello \"world\"\n");
    cJSON_Delete(root);
    const char *bad_kv[] = {"{}", "{\"key\":\"\"}", "{\"key\":\"k1\"}"};
    for (size_t i = 0; i < sizeof(bad_kv) / sizeof(bad_kv[0]); i++) {
        assert_int_equal(app_call(&f, app_fd, &next_id, "kv_set", bad_kv[i], resp, sizeof(resp)), 0);
        root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_delete", "{\"key\":\"k1\"}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_get", "{\"key\":\"k1\"}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "not_found");
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_delete", "{\"key\":\"missing\"}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);

    /* Oversize KV values are rejected consistently (max 2047 bytes). */
    char big_value[APP_HOST_KV_VALUE_MAX + 2];
    memset(big_value, 'a', APP_HOST_KV_VALUE_MAX + 1);
    big_value[APP_HOST_KV_VALUE_MAX + 1] = '\0';
    cJSON *big_kv = cJSON_CreateObject();
    cJSON_AddStringToObject(big_kv, "key", "big");
    cJSON_AddStringToObject(big_kv, "value", big_value);
    char *big_kv_text = cJSON_PrintUnformatted(big_kv);
    cJSON_Delete(big_kv);
    assert_non_null(big_kv_text);
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_set", big_kv_text, resp, sizeof(resp)), 0);
    free(big_kv_text);
    root = cJSON_Parse(resp);
    assert_error(root, "too_large");
    cJSON_Delete(root);

    /* KV requires the kv grant; missing, scoped miss and revoked are denied. */
    const app_grant_cache_grant_t no_kv[] = {
        {"demo", "tags.read", "U_A", 1},
    };
    assert_int_equal(app_grant_cache_set(f.grants, no_kv, 1, points_rows, 2, 4), 0);
    const char *kv_calls[][2] = {
        {"kv_get", "{\"key\":\"k1\"}"},
        {"kv_set", "{\"key\":\"k1\",\"value\":\"x\"}"},
        {"kv_delete", "{\"key\":\"k1\"}"},
    };
    for (size_t i = 0; i < sizeof(kv_calls) / sizeof(kv_calls[0]); i++) {
        assert_int_equal(app_call(&f, app_fd, &next_id, kv_calls[i][0], kv_calls[i][1], resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "denied_not_granted");
        cJSON_Delete(root);
    }
    const app_grant_cache_grant_t scoped_kv[] = {
        {"demo", "kv", "k1", 1},
    };
    assert_int_equal(app_grant_cache_set(f.grants, scoped_kv, 1, points_rows, 2, 5), 0);
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_set",
                              "{\"key\":\"k1\",\"value\":\"x\"}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    const char *kv_miss[][2] = {
        {"kv_get", "{\"key\":\"k2\"}"},
        {"kv_set", "{\"key\":\"k2\",\"value\":\"x\"}"},
        {"kv_delete", "{\"key\":\"k2\"}"},
    };
    for (size_t i = 0; i < sizeof(kv_miss) / sizeof(kv_miss[0]); i++) {
        assert_int_equal(app_call(&f, app_fd, &next_id, kv_miss[i][0], kv_miss[i][1], resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "denied_scope");
        cJSON_Delete(root);
    }
    const app_grant_cache_grant_t revoked_kv[] = {
        {"demo", "tags.read", "U_A", 1},
    };
    assert_int_equal(app_grant_cache_set(f.grants, revoked_kv, 1, points_rows, 2, 6), 0);
    assert_int_equal(app_call(&f, app_fd, &next_id, "kv_get", "{\"key\":\"k1\"}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_not_granted");
    cJSON_Delete(root);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

static void test_publish_batch_ac4(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[4096];

    /* 10 valid samples -> count 10, last sample committed to point_store. */
    cJSON *args = cJSON_CreateObject();
    cJSON *items = cJSON_AddArrayToObject(args, "items");
    for (int i = 0; i < 10; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "handle", (double)(APP_BASE + 0));
        cJSON *sample = cJSON_AddObjectToObject(item, "sample");
        cJSON *value = cJSON_AddObjectToObject(sample, "value");
        cJSON_AddNumberToObject(value, "float", (double)(i + 1) * 1.5);
        cJSON_AddStringToObject(sample, "quality", "good");
        cJSON_AddNumberToObject(sample, "source_ts", 1720000000000.0);
        cJSON_AddItemToArray(items, item);
    }
    char *args_text = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", args_text, resp,
                              sizeof(resp)),
                     0);
    free(args_text);
    cJSON *root = cJSON_Parse(resp);
    assert_success(root);
    assert_int_equal(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "count")->valueint,
                     10);
    cJSON_Delete(root);

    point_slot_t slot;
    bool stale = false;
    assert_int_equal(point_store_read(&f.store, APP_BASE + 0, &slot, &stale), 0);
    assert_float_equal(slot.val.f64, 15.0, 0.0);
    assert_int_equal(f.publish_calls, 10);

    /* 0 items -> invalid; 65 items -> invalid; no extra mutation. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", "{\"items\":[]}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "invalid");
    cJSON_Delete(root);
    cJSON *big = cJSON_CreateObject();
    cJSON *big_items = cJSON_AddArrayToObject(big, "items");
    for (int i = 0; i < 65; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "handle", (double)APP_BASE);
        cJSON *sample = cJSON_AddObjectToObject(item, "sample");
        cJSON *value = cJSON_AddObjectToObject(sample, "value");
        cJSON_AddNumberToObject(value, "float", 1.0);
        cJSON_AddStringToObject(sample, "quality", "good");
        cJSON_AddNumberToObject(sample, "source_ts", 1.0);
        cJSON_AddItemToArray(big_items, item);
    }
    char *big_text = cJSON_PrintUnformatted(big);
    cJSON_Delete(big);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", big_text, resp,
                              sizeof(resp)),
                     0);
    free(big_text);
    root = cJSON_Parse(resp);
    assert_error(root, "invalid");
    cJSON_Delete(root);

    /* Unauthorized handle (owned by another app) -> denied_scope, slot untouched. */
    args = cJSON_CreateObject();
    items = cJSON_AddArrayToObject(args, "items");
    cJSON *unauth = cJSON_CreateObject();
    cJSON_AddNumberToObject(unauth, "handle", (double)(APP_BASE + 1));
    cJSON *sample = cJSON_AddObjectToObject(unauth, "sample");
    cJSON *value = cJSON_AddObjectToObject(sample, "value");
    cJSON_AddNumberToObject(value, "float", 9.0);
    cJSON_AddStringToObject(sample, "quality", "good");
    cJSON_AddNumberToObject(sample, "source_ts", 1.0);
    cJSON_AddItemToArray(items, unauth);
    char *unauth_text = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", unauth_text, resp,
                              sizeof(resp)),
                     0);
    free(unauth_text);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    assert_int_not_equal(point_store_read(&f.store, APP_BASE + 1, &slot, &stale), 0);
    assert_int_equal(f.publish_calls, 10);

    const char *bad_handles[] = {"-1", "1.5", "4294967296", "1e300"};
    for (size_t i = 0; i < sizeof(bad_handles) / sizeof(bad_handles[0]); i++) {
        char bad_args[256];
        snprintf(bad_args, sizeof(bad_args),
                 "{\"items\":[{\"handle\":%s,\"sample\":{\"value\":{\"float\":2.0},"
                 "\"quality\":\"good\",\"source_ts\":1}}]}",
                 bad_handles[i]);
        assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", bad_args, resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }
    assert_int_equal(f.publish_calls, 10);

    /* health_report offline / expiry marks owned app points QUALITY_BAD. */
    f.ctx.health_timeout_ms = 30;
    assert_int_equal(app_call(&f, app_fd, &next_id, "health_report",
                              "{\"status\":\"online\",\"error_count\":0,\"detail\":null}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(point_store_read(&f.store, APP_BASE + 0, &slot, &stale), 0);
    assert_int_equal(slot.quality, (uint8_t)EDGE_QUAL_GOOD);
    /* Idle timer expiry: no follow-up frame, virtual clock passes the deadline. */
    f.now_ms = 1030;
    bool expired = false;
    for (int i = 0; i < 500 && !expired; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (point_store_read(&f.store, APP_BASE + 0, &slot, &stale) == 0 &&
            slot.quality == (uint8_t)EDGE_QUAL_BAD) {
            expired = true;
        } else {
            usleep(1000);
        }
    }
    assert_true(expired);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

static void on_command_done(void *ctx, const char *req_id, int ok, const char *code,
                            const char *detail) {
    command_obs_t *obs = ctx;
    obs->calls++;
    obs->ok = ok;
    snprintf(obs->req_id, sizeof(obs->req_id), "%s", req_id);
    snprintf(obs->code, sizeof(obs->code), "%s", code ? code : "");
    snprintf(obs->detail, sizeof(obs->detail), "%s", detail ? detail : "");
}

static void read_event_and_ack(fixture_t *f, int fd, const char *want_kind, const char *want_req,
                               uint64_t *out_id) {
    char frame[4096];
    assert_true(read_frame_loop(&f->loop, fd, frame, sizeof(frame)) > 0);
    cJSON *root = cJSON_Parse(frame);
    assert_non_null(root);
    assert_string_equal(cJSON_GetObjectItem(root, "fn")->valuestring, "app_on_event");
    cJSON *args = cJSON_GetObjectItem(root, "args");
    assert_string_equal(cJSON_GetObjectItem(args, "kind")->valuestring, want_kind);
    cJSON *payload = cJSON_GetObjectItem(args, "payload");
    assert_true(cJSON_IsString(payload));
    cJSON *inner = cJSON_Parse(payload->valuestring);
    assert_non_null(inner);
    assert_string_equal(cJSON_GetObjectItem(inner, "req_id")->valuestring, want_req);
    assert_true(cJSON_IsNumber(cJSON_GetObjectItem(inner, "handle")));
    assert_true(cJSON_IsObject(cJSON_GetObjectItem(inner, "value")));
    assert_true(cJSON_IsNumber(cJSON_GetObjectItem(inner, "deadline_ms")));
    uint64_t event_id = (uint64_t)cJSON_GetObjectItem(root, "id")->valuedouble;
    cJSON_Delete(inner);
    cJSON_Delete(root);
    char ack[64];
    snprintf(ack, sizeof(ack), "{\"id\":%llu}", (unsigned long long)event_id);
    assert_int_equal(send_frame_fd(fd, ack), 0);
    for (int i = 0; i < 5; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
    if (out_id) *out_id = event_id;
}

static void test_command_gating_ac5(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[4096];

    const char *bad_handles[] = {"-1", "1.5", "4294967296", "1e300"};
    for (size_t i = 0; i < sizeof(bad_handles) / sizeof(bad_handles[0]); i++) {
        char bad_args[256];
        snprintf(bad_args, sizeof(bad_args),
                 "{\"handle\":%s,\"value\":{\"float\":230.25},\"req_id\":\"req-bad\"}",
                 bad_handles[i]);
        assert_int_equal(app_call(&f, app_fd, &next_id, "command_submit", bad_args, resp,
                                  sizeof(resp)),
                         0);
        cJSON *bad_root = cJSON_Parse(resp);
        assert_error(bad_root, "invalid");
        cJSON_Delete(bad_root);
    }
    assert_int_equal(f.driver_frames, 0);

    /* Fire interlock tripped -> core blocks before any driver frame. */
    f.fire_tripped = 1;
    assert_int_equal(app_call(&f, app_fd, &next_id, "command_submit",
                              "{\"handle\":7,\"value\":{\"float\":230.25},\"req_id\":\"req-1\"}",
                              resp, sizeof(resp)),
                     0);
    cJSON *root = cJSON_Parse(resp);
    assert_error(root, "denied_policy");
    cJSON_Delete(root);
    assert_int_equal(f.driver_frames, 0);

    /* Safe state + core acceptance settles with the request id. */
    f.fire_tripped = 0;
    assert_int_equal(app_call(&f, app_fd, &next_id, "command_submit",
                              "{\"handle\":7,\"value\":{\"float\":230.25},\"req_id\":\"req-1\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    assert_string_equal(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "req_id")->valuestring,
                        "req-1");
    cJSON_Delete(root);
    assert_int_equal(f.driver_frames, 1);

    /* Core -> driver command_write: ok=true ack settles; ok=false fails closed. */
    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.kind = APP_HOST_VALUE_FLOAT;
    sample.number = 230.25;
    sample.quality = APP_HOST_QUALITY_GOOD;

    command_obs_t obs;
    memset(&obs, 0, sizeof(obs));
    f.now_ms = 1000;
    assert_int_equal(app_host_server_send_command_write(srv, "req-2", 7, &sample, 1500,
                                                        on_command_done, &obs),
                     0);
    read_event_and_ack(&f, app_fd, "command_write", "req-2", NULL);
    assert_int_equal(app_call(&f, app_fd, &next_id, "command_ack",
                              "{\"ack\":{\"req_id\":\"req-2\",\"ok\":true,\"code\":null,"
                              "\"detail\":\"applied\"}}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(obs.calls, 1);
    assert_int_equal(obs.ok, 1);
    assert_string_equal(obs.req_id, "req-2");

    memset(&obs, 0, sizeof(obs));
    assert_int_equal(app_host_server_send_command_write(srv, "req-3", 7, &sample, 1500,
                                                        on_command_done, &obs),
                     0);
    read_event_and_ack(&f, app_fd, "command_write", "req-3", NULL);
    assert_int_equal(app_call(&f, app_fd, &next_id, "command_ack",
                              "{\"ack\":{\"req_id\":\"req-3\",\"ok\":false,"
                              "\"code\":\"denied_policy\",\"detail\":null}}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(obs.calls, 1);
    assert_int_equal(obs.ok, 0);
    assert_string_equal(obs.code, "denied_policy");

    /* Virtual-clock deadline expiry settles fail-closed via the timer. */
    memset(&obs, 0, sizeof(obs));
    f.now_ms = 1000;
    assert_int_equal(app_host_server_send_command_write(srv, "req-4", 7, &sample, 1030,
                                                        on_command_done, &obs),
                     0);
    read_event_and_ack(&f, app_fd, "command_write", "req-4", NULL);
    f.now_ms = 1030;
    for (int i = 0; i < 500 && obs.calls == 0; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (obs.calls == 0) usleep(1000);
    }
    assert_int_equal(obs.calls, 1);
    assert_int_equal(obs.ok, 0);
    assert_string_equal(obs.code, "stale");

    /* Disconnect while a command is in flight fails closed. */
    memset(&obs, 0, sizeof(obs));
    f.now_ms = 1300;
    assert_int_equal(app_host_server_send_command_write(srv, "req-5", 7, &sample, 5000,
                                                        on_command_done, &obs),
                     0);
    read_event_and_ack(&f, app_fd, "command_write", "req-5", NULL);
    close(app_fd);
    app_fd = -1;
    for (int i = 0; i < 50 && obs.calls == 0; i++) uv_run(&f.loop, UV_RUN_NOWAIT);
    assert_int_equal(obs.calls, 1);
    assert_int_equal(obs.ok, 0);
    assert_string_equal(obs.code, "stale");
    assert_string_equal(obs.detail, "disconnected");

    stop_server(srv, &f, -1, sockets[0]);
    fixture_close(&f);
}

static void test_disconnect_marks_owned_points_bad(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[4096];
    char args[256];
    snprintf(args, sizeof(args),
             "{\"handle\":%u,\"sample\":{\"value\":{\"float\":12.5},\"quality\":\"good\","
             "\"source_ts\":1}}",
             APP_BASE);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish", args, resp, sizeof(resp)),
                     0);
    cJSON *root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    point_slot_t slot;
    bool stale = false;
    assert_int_equal(point_store_read(&f.store, APP_BASE, &slot, &stale), 0);
    assert_int_equal(slot.quality, (uint8_t)EDGE_QUAL_GOOD);

    close(app_fd);
    app_fd = -1;
    bool marked = false;
    for (int i = 0; i < 500 && !marked; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (point_store_read(&f.store, APP_BASE, &slot, &stale) == 0 &&
            slot.quality == (uint8_t)EDGE_QUAL_BAD) {
            marked = true;
        } else {
            usleep(1000);
        }
    }
    assert_true(marked);
    stop_server(srv, &f, -1, sockets[0]);
    fixture_close(&f);
}

static void test_stream_and_secret_ac7(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    assert_int_equal(stream_seed(&f, 1, 7, 1720000000000LL, 1.5), 0);
    assert_int_equal(stream_seed(&f, 2, 7, 1720000001000LL, 2.5), 0);
    assert_int_equal(stream_seed(&f, 3, 7, 1720000002000LL, 3.5), 0);
    assert_int_equal(stream_seed(&f, 4, 8, 1720000003000LL, 4.5), 0); /* unauthorized handle */

    char reason[160];
    assert_int_equal(edge_secret_set(&f.secret_port, "demo", "vendor.token", "s3cr3t", 6,
                                     reason, sizeof(reason)),
                     EDGE_SECRET_OK);

    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[8192];

    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_pull",
                              "{\"after_cursor\":0,\"limit\":64}", resp, sizeof(resp)),
                     0);
    cJSON *root = cJSON_Parse(resp);
    assert_success(root);
    cJSON *records = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "records");
    assert_true(cJSON_IsArray(records));
    assert_int_equal(cJSON_GetArraySize(records), 3); /* handles 7 only */
    cJSON *first = cJSON_GetArrayItem(records, 0);
    assert_int_equal(cJSON_GetObjectItem(first, "cursor")->valueint, 1);
    assert_int_equal(cJSON_GetObjectItem(first, "handle")->valueint, 7);
    assert_float_equal(cJSON_GetObjectItem(cJSON_GetObjectItem(first, "sample"), "value")
                           ->child->valuedouble,
                       1.5, 0.0);
    cJSON_Delete(root);

    /* Ack cursor 2 durably; simulate connector kill -9 by closing DB and reopening. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_ack", "{\"cursor\":2}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    stop_server(srv, &f, app_fd, sockets[0]);
    stream_close(&f);

    assert_int_equal(stream_open(&f), 0);
    assert_int_equal(stream_acked_cursor(&f, "demo"), 2);
    srv = start_server(&f, sockets);
    app_fd = sockets[1];
    next_id = 1;
    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_pull",
                              "{\"after_cursor\":0,\"limit\":64}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    records = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "records");
    assert_int_equal(cJSON_GetArraySize(records), 1);
    assert_int_equal(cJSON_GetObjectItem(cJSON_GetArrayItem(records, 0), "cursor")->valueint, 3);
    cJSON_Delete(root);

    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_ack", "{\"cursor\":3}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_pull",
                              "{\"after_cursor\":0,\"limit\":64}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    assert_int_equal(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"),
                                                           "records")),
                     0);
    cJSON_Delete(root);

    /* stream_ack requires stream.read; removing it leaves the durable cursor intact. */
    assert_int_equal(f.stream_pull_calls, 3);
    f.product.stream_pull = NULL;
    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_pull",
                              "{\"after_cursor\":0,\"limit\":4}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "not_supported");
    cJSON_Delete(root);
    f.product.stream_pull = test_stream_pull;
    const app_grant_cache_grant_t restricted[] = {
        {"demo", "points.publish", "app.demo.value", 1},
        {"demo", "command.submit", "U_A", 1},
        {"demo", "tags.read", "U_A", 1},
        {"demo", "secrets.read", "vendor.token", 1},
    };
    const app_grant_cache_point_t points[] = {
        {"demo", "value", 0, 1, 0},
        {"other", "secret", 1, 1, 0},
    };
    assert_int_equal(app_grant_cache_set(f.grants, restricted, 4, points, 2, 2), 0);
    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_pull",
                              "{\"after_cursor\":0,\"limit\":4}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_not_granted");
    cJSON_Delete(root);
    assert_int_equal(f.stream_pull_calls, 3); /* pre-SQL ACL: callback never ran */
    assert_int_equal(app_call(&f, app_fd, &next_id, "stream_ack", "{\"cursor\":99}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_not_granted");
    cJSON_Delete(root);
    assert_int_equal(stream_acked_cursor(&f, "demo"), 3);

    /* secret_get returns the app-scoped provisioned value and blocks other keys. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "secret_get", "{\"key\":\"vendor.token\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    assert_string_equal(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "value")->valuestring,
                        "s3cr3t");
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "secret_get",
                              "{\"key\":\"other.app.token\"}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    assert_int_equal(f.log_count, 0);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
    assert_int_equal(app_host_product_now_ms() > 0, 1);
}

static void test_command_cap_ac5(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    app_host_sample_t sample = {.kind = APP_HOST_VALUE_FLOAT, .number = 1.0};
    command_obs_t obs[TEST_MAX_PENDING_COMMANDS + 1];
    memset(obs, 0, sizeof(obs));
    for (int i = 0; i <= TEST_MAX_PENDING_COMMANDS; i++) {
        char req[32];
        snprintf(req, sizeof(req), "cap-%d", i);
        int rc = app_host_server_send_command_write(
            srv, req, 7, &sample, 5000, on_command_done,
            &obs[i]);
        if (i < TEST_MAX_PENDING_COMMANDS) {
            assert_int_equal(rc, 0);
        } else {
            assert_int_equal(rc, -2);
        }
    }
    for (int i = 0; i < TEST_MAX_PENDING_COMMANDS; i++) assert_int_equal(obs[i].calls, 0);
    assert_int_equal(obs[TEST_MAX_PENDING_COMMANDS].calls, 0);
    stop_server(srv, &f, app_fd, sockets[0]);
    for (int i = 0; i < TEST_MAX_PENDING_COMMANDS; i++) {
        assert_int_equal(obs[i].calls, 1);
        assert_int_equal(obs[i].ok, 0);
        assert_string_equal(obs[i].code, "stale");
        assert_string_equal(obs[i].detail, "disconnected");
    }
    assert_int_equal(obs[TEST_MAX_PENDING_COMMANDS].calls, 0);
    fixture_close(&f);
}

static char *make_batch_args(int count) {
    cJSON *args = cJSON_CreateObject();
    cJSON *items = cJSON_AddArrayToObject(args, "items");
    for (int i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "handle", (double)APP_BASE);
        cJSON *sample = cJSON_AddObjectToObject(item, "sample");
        cJSON *value = cJSON_AddObjectToObject(sample, "value");
        cJSON_AddNumberToObject(value, "float", (double)(i + 1));
        cJSON_AddStringToObject(sample, "quality", "good");
        cJSON_AddNumberToObject(sample, "source_ts", 1.0);
        cJSON_AddItemToArray(items, item);
    }
    char *text = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    assert_non_null(text);
    return text;
}

static void test_batch_rate_limit_ac4(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    f.ports.calls_per_sec = 10;
    f.ports.publish_per_sec = 3;
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[4096];

    char *batch = make_batch_args(4);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", batch, resp,
                              sizeof(resp)),
                     0);
    free(batch);
    cJSON *root = cJSON_Parse(resp);
    assert_error(root, "rate_limited");
    cJSON_Delete(root);
    assert_int_equal(f.publish_calls, 0);

    batch = make_batch_args(2);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", batch, resp,
                              sizeof(resp)),
                     0);
    free(batch);
    root = cJSON_Parse(resp);
    assert_success(root);
    assert_int_equal(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "count")->valueint,
                     2);
    cJSON_Delete(root);
    assert_int_equal(f.publish_calls, 2);

    batch = make_batch_args(2);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", batch, resp,
                              sizeof(resp)),
                     0);
    free(batch);
    root = cJSON_Parse(resp);
    assert_error(root, "rate_limited");
    cJSON_Delete(root);
    assert_int_equal(f.publish_calls, 2);

    const char *pub_args =
        "{\"handle\":16,\"sample\":{\"value\":{\"float\":2.0},\"quality\":\"good\","
        "\"source_ts\":1}}";
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish", pub_args, resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.publish_calls, 3);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish", pub_args, resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "rate_limited");
    cJSON_Delete(root);
    assert_int_equal(f.publish_calls, 3);

    f.now_ms = 2000;
    batch = make_batch_args(1);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish_batch", batch, resp,
                              sizeof(resp)),
                     0);
    free(batch);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.publish_calls, 4);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

static void test_read_batch_rate_limit_debit(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    put_slot(&f, 0, 42.5, 1720000000123ULL);
    f.ports.calls_per_sec = 5;
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[4096];
    cJSON *root;

    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch",
                              "{\"handles\":[7,7,7]}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);

    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch",
                              "{\"handles\":[7,7,7]}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "rate_limited");
    cJSON_Delete(root);

    f.now_ms = 2001;
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_read_batch",
                              "{\"handles\":[7]}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

static void test_keepalive_overflow_ac5(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    f.now_ms = 0;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    usleep(2000);
    uv_run(&f.loop, UV_RUN_NOWAIT);
    app_host_sample_t sample = {.kind = APP_HOST_VALUE_FLOAT, .number = 1.0};
    command_obs_t obs;
    memset(&obs, 0, sizeof(obs));
    assert_int_equal(app_host_server_send_command_write(srv, "far", 7, &sample, UINT64_MAX,
                                                        on_command_done, &obs),
                     0);
    int calls_after_send = f.now_calls;
    assert_true(calls_after_send >= 1 && calls_after_send <= 3);
    for (int i = 0; i < 30; i++) {
        usleep(1000);
        uv_run(&f.loop, UV_RUN_NOWAIT);
    }
    assert_int_equal(obs.calls, 0);
    assert_int_equal(f.now_calls, calls_after_send);
    stop_server(srv, &f, app_fd, sockets[0]);
    assert_int_equal(obs.calls, 1);
    assert_int_equal(obs.ok, 0);
    assert_string_equal(obs.code, "stale");
    fixture_close(&f);
}

typedef struct {
    command_obs_t obs;
    app_host_server_t *srv;
} destroy_obs_t;

static void on_command_done_destroy(void *ctx, const char *req_id, int ok, const char *code,
                                    const char *detail) {
    destroy_obs_t *d = ctx;
    on_command_done(&d->obs, req_id, ok, code, detail);
    if (d->srv) {
        app_host_server_t *srv = d->srv;
        d->srv = NULL;
        app_host_server_destroy(srv);
    }
}

static void test_destroy_inside_expire_commands_ac5(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    app_host_sample_t sample = {.kind = APP_HOST_VALUE_FLOAT, .number = 1.0};
    destroy_obs_t d;
    memset(&d, 0, sizeof(d));
    d.srv = srv;
    assert_int_equal(app_host_server_send_command_write(srv, "req-exp", 7, &sample, 1030,
                                                        on_command_done_destroy, &d),
                     0);
    read_event_and_ack(&f, app_fd, "command_write", "req-exp", NULL);
    f.now_ms = 1030;
    for (int i = 0; i < 500 && d.obs.calls == 0; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (d.obs.calls == 0) usleep(1000);
    }
    assert_int_equal(d.obs.calls, 1);
    assert_int_equal(d.obs.ok, 0);
    assert_string_equal(d.obs.code, "stale");
    for (int i = 0; i < 100; i++) uv_run(&f.loop, UV_RUN_NOWAIT);
    close(app_fd);
    fixture_close(&f);
}

static void test_destroy_inside_command_ack_ac5(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    app_host_sample_t sample = {.kind = APP_HOST_VALUE_FLOAT, .number = 1.0};
    destroy_obs_t d;
    memset(&d, 0, sizeof(d));
    d.srv = srv;
    assert_int_equal(app_host_server_send_command_write(srv, "req-ack", 7, &sample, 5000,
                                                        on_command_done_destroy, &d),
                     0);
    read_event_and_ack(&f, app_fd, "command_write", "req-ack", NULL);
    const char *frame =
        "{\"id\":100,\"fn\":\"command_ack\",\"args\":{\"ack\":{\"req_id\":\"req-ack\","
        "\"ok\":true,\"code\":null,\"detail\":\"applied\"}}}";
    assert_int_equal(send_frame_fd(app_fd, frame), 0);
    for (int i = 0; i < 500 && d.obs.calls == 0; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (d.obs.calls == 0) usleep(1000);
    }
    assert_int_equal(d.obs.calls, 1);
    assert_int_equal(d.obs.ok, 1);
    assert_string_equal(d.obs.req_id, "req-ack");
    for (int i = 0; i < 100; i++) uv_run(&f.loop, UV_RUN_NOWAIT);
    close(app_fd);
    fixture_close(&f);
}

static cJSON *read_plain_event_timeout(fixture_t *f, int fd, const char *want_kind,
                                      int timeout_ms) {
    char frame[32768];
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int pr = poll(&pfd, 1, 0);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            if (read_frame_loop(&f->loop, fd, frame, sizeof(frame)) <= 0) return NULL;
            cJSON *root = cJSON_Parse(frame);
            if (!root) return NULL;
            cJSON *fn = cJSON_GetObjectItem(root, "fn");
            cJSON *args = cJSON_GetObjectItem(root, "args");
            cJSON *kind = args ? cJSON_GetObjectItem(args, "kind") : NULL;
            cJSON *payload = args ? cJSON_GetObjectItem(args, "payload") : NULL;
            cJSON *id = cJSON_GetObjectItem(root, "id");
            if (!cJSON_IsString(fn) || strcmp(fn->valuestring, "app_on_event") != 0 ||
                !cJSON_IsString(kind) || !cJSON_IsString(payload) || !cJSON_IsNumber(id)) {
                cJSON_Delete(root);
                return NULL;
            }
            if (want_kind && strcmp(kind->valuestring, want_kind) != 0) {
                cJSON_Delete(root);
                return NULL;
            }
            uint64_t event_id = (uint64_t)id->valuedouble;
            cJSON *inner = cJSON_Parse(payload->valuestring);
            cJSON_Delete(root);
            if (!inner) return NULL;
            char ack[64];
            snprintf(ack, sizeof(ack), "{\"id\":%llu}", (unsigned long long)event_id);
            assert_int_equal(send_frame_fd(fd, ack), 0);
            for (int i = 0; i < 5; i++) uv_run(&f->loop, UV_RUN_NOWAIT);
            return inner;
        }
        uv_run(&f->loop, UV_RUN_NOWAIT);
        usleep(1000);
        elapsed++;
    }
    return NULL;
}

static void assert_no_event(fixture_t *f, int fd) {
    cJSON *event = read_plain_event_timeout(f, fd, NULL, 60);
    if (event) cJSON_Delete(event);
    assert_null(event);
}

static cJSON *read_plain_event_no_ack(fixture_t *f, int fd, const char *want_kind,
                                      int timeout_ms, uint64_t *event_id_out) {
    char frame[32768];
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int pr = poll(&pfd, 1, 0);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            if (read_frame_loop(&f->loop, fd, frame, sizeof(frame)) <= 0) return NULL;
            cJSON *root = cJSON_Parse(frame);
            if (!root) return NULL;
            cJSON *fn = cJSON_GetObjectItem(root, "fn");
            cJSON *args = cJSON_GetObjectItem(root, "args");
            cJSON *kind = args ? cJSON_GetObjectItem(args, "kind") : NULL;
            cJSON *payload = args ? cJSON_GetObjectItem(args, "payload") : NULL;
            cJSON *id = cJSON_GetObjectItem(root, "id");
            if (!cJSON_IsString(fn) || strcmp(fn->valuestring, "app_on_event") != 0 ||
                !cJSON_IsString(kind) || !cJSON_IsString(payload) || !cJSON_IsNumber(id)) {
                cJSON_Delete(root);
                return NULL;
            }
            if (want_kind && strcmp(kind->valuestring, want_kind) != 0) {
                cJSON_Delete(root);
                return NULL;
            }
            if (event_id_out) *event_id_out = (uint64_t)id->valuedouble;
            cJSON *inner = cJSON_Parse(payload->valuestring);
            cJSON_Delete(root);
            return inner;
        }
        uv_run(&f->loop, UV_RUN_NOWAIT);
        usleep(1000);
        elapsed++;
    }
    return NULL;
}

static void test_alarm_history_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[8192];
    cJSON *root = NULL;

    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_raise",
                              "{\"code\":\"app.alarm.1\",\"severity\":\"critical\","
                              "\"detail\":\"over temp\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.alarm_raise_calls, 1);
    assert_string_equal(f.alarm_source, "app.demo");
    assert_string_equal(f.alarm_code, "app.alarm.1");
    assert_string_equal(f.alarm_severity, "critical");
    assert_string_equal(f.alarm_detail, "over temp");

    /* Even with an explicit alarms.emit grant for core.alarm the host layer
     * refuses the core namespace and never calls the product backend. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_raise",
                              "{\"code\":\"core.alarm\",\"severity\":\"error\","
                              "\"detail\":\"spoof\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    assert_int_equal(f.alarm_raise_calls, 1);

    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_raise",
                              "{\"code\":\"app.alarm.1\",\"severity\":\"fatal\",\"detail\":\"x\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "invalid");
    cJSON_Delete(root);

    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_clear",
                              "{\"code\":\"app.alarm.1\"}", resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.alarm_clear_calls, 1);
    assert_string_equal(f.alarm_clear_source, "app.demo");
    assert_string_equal(f.alarm_cleared, "app.alarm.1");

    for (int i = 0; i < 2; i++) {
        assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_clear",
                                  "{\"code\":\"core.alarm\"}", resp, sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "denied_scope");
        cJSON_Delete(root);
    }
    assert_int_equal(f.alarm_clear_calls, 1);

    assert_int_equal(app_call(&f, app_fd, &next_id, "point_history_query",
                              "{\"handle\":7,\"start_ms\":1000,\"end_ms\":5000,\"max_rows\":2}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON *rows = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "rows");
    assert_true(cJSON_IsArray(rows));
    assert_int_equal(cJSON_GetArraySize(rows), 2);
    assert_int_equal((uint64_t)cJSON_GetObjectItem(cJSON_GetArrayItem(rows, 0), "ts_ms")->valuedouble,
                     1000);
    assert_float_equal(cJSON_GetObjectItem(cJSON_GetArrayItem(rows, 0), "value")->child->valuedouble,
                       10.5, 0.0);
    assert_string_equal(cJSON_GetObjectItem(cJSON_GetArrayItem(rows, 0), "quality")->valuestring,
                        "good");
    cJSON_Delete(root);
    assert_int_equal(f.history_calls, 1);
    assert_int_equal(f.history_handle, 7u);
    assert_string_equal(f.history_scope, "U_A");
    assert_int_equal(f.history_start, 1000);
    assert_int_equal(f.history_end, 5000);
    assert_int_equal(f.history_max, 2);

    const char *bad_history[] = {
        "{\"handle\":7,\"start_ms\":1000,\"end_ms\":5000,\"max_rows\":501}",
        "{\"handle\":7,\"start_ms\":1000,\"end_ms\":5000,\"max_rows\":0}",
        "{\"handle\":7,\"start_ms\":5000,\"end_ms\":1000,\"max_rows\":2}",
        "{\"handle\":\"7\",\"start_ms\":1000,\"end_ms\":5000,\"max_rows\":2}",
    };
    for (size_t i = 0; i < sizeof(bad_history) / sizeof(bad_history[0]); i++) {
        assert_int_equal(app_call(&f, app_fd, &next_id, "point_history_query", bad_history[i], resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }
    assert_int_equal(f.history_calls, 1);

    assert_int_equal(app_call(&f, app_fd, &next_id, "point_history_query",
                              "{\"handle\":8,\"start_ms\":1000,\"end_ms\":5000,\"max_rows\":2}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    assert_int_equal(f.history_calls, 1);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

static void test_boolean_scope_grants_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    const app_grant_cache_grant_t grants[] = {
        {"demo", "tags.read", "U_A", 1},
        {"demo", "alarms.emit", "", 1},
        {"demo", "history.read", "", 1},
    };
    assert_int_equal(app_grant_cache_set(f.grants, grants, 3, NULL, 0, 2), 0);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[8192];
    cJSON *root = NULL;

    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_raise",
                              "{\"code\":\"app.boolean\",\"severity\":\"warn\",\"detail\":\"ok\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.alarm_raise_calls, 1);
    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_raise",
                              "{\"code\":\"core.alarm\",\"severity\":\"critical\",\"detail\":\"x\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_clear", "{\"code\":\"app.boolean\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.alarm_clear_calls, 1);
    assert_int_equal(app_call(&f, app_fd, &next_id, "alarm_clear", "{\"code\":\"core.alarm\"}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    assert_int_equal(f.alarm_clear_calls, 1);

    /* Boolean history.read grant works, but exact tags.read handle ACL remains. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_history_query",
                              "{\"handle\":7,\"start_ms\":1000,\"end_ms\":5000,\"max_rows\":2}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.history_calls, 1);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_history_query",
                              "{\"handle\":8,\"start_ms\":1000,\"end_ms\":5000,\"max_rows\":2}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "denied_scope");
    cJSON_Delete(root);
    assert_int_equal(f.history_calls, 1);
    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

static void test_action_invoke_ack_cross_settlement_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[8192];
    app_host_sample_t sample = {.kind = APP_HOST_VALUE_FLOAT, .number = 230.25};
    command_obs_t cobs;
    command_obs_t aobs;
    memset(&cobs, 0, sizeof(cobs));
    memset(&aobs, 0, sizeof(aobs));
    f.now_ms = 1000;
    assert_int_equal(app_host_server_send_command_write(srv, "cmd-1", 7, &sample, 5000,
                                                        on_command_done, &cobs),
                     0);
    cJSON *inner = read_plain_event_timeout(&f, app_fd, "command_write", 500);
    assert_non_null(inner);
    cJSON_Delete(inner);
    assert_int_equal(app_host_server_send_action_invoke(srv, "act-1", "act-req-1", "{\"k\":\"v\"}",
                                                        5000, on_command_done, &aobs),
                     0);
    inner = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(inner);
    assert_string_equal(cJSON_GetObjectItem(inner, "action_id")->valuestring, "act-1");
    assert_string_equal(cJSON_GetObjectItem(inner, "req_id")->valuestring, "act-req-1");
    assert_string_equal(cJSON_GetObjectItem(cJSON_GetObjectItem(inner, "args"), "k")->valuestring,
                        "v");
    assert_int_equal((int)cJSON_GetObjectItem(inner, "deadline_ms")->valuedouble, 5000);
    cJSON_Delete(inner);

    /* Wrong-kind settlements are rejected without touching the other slot. */
    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack",
                              "{\"ack\":{\"req_id\":\"cmd-1\",\"ok\":true,"
                              "\"result_json\":null,\"code\":null}}",
                              resp, sizeof(resp)),
                     0);
    cJSON *root = cJSON_Parse(resp);
    assert_error(root, "invalid");
    cJSON_Delete(root);
    assert_int_equal(cobs.calls, 0);
    assert_int_equal(aobs.calls, 0);

    assert_int_equal(app_call(&f, app_fd, &next_id, "command_ack",
                              "{\"ack\":{\"req_id\":\"act-req-1\",\"ok\":true,"
                              "\"code\":null,\"detail\":null}}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_error(root, "invalid");
    cJSON_Delete(root);
    assert_int_equal(cobs.calls, 0);
    assert_int_equal(aobs.calls, 0);

    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack",
                              "{\"ack\":{\"req_id\":\"act-req-1\",\"ok\":true,"
                              "\"result_json\":\"{\\\"done\\\":1}\",\"code\":null}}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(aobs.calls, 1);
    assert_int_equal(aobs.ok, 1);
    assert_string_equal(aobs.req_id, "act-req-1");
    assert_string_equal(aobs.detail, "{\"done\":1}");
    assert_int_equal(f.action_ack_calls, 1);
    assert_int_equal(f.action_ack_ok, 1);
    assert_string_equal(f.action_ack_req, "act-req-1");
    assert_string_equal(f.action_ack_result, "{\"done\":1}");
    assert_int_equal(cobs.calls, 0);

    assert_int_equal(app_call(&f, app_fd, &next_id, "command_ack",
                              "{\"ack\":{\"req_id\":\"cmd-1\",\"ok\":true,\"code\":null,"
                              "\"detail\":\"applied\"}}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(cobs.calls, 1);
    assert_int_equal(aobs.calls, 1);

    /* Rejection ack settles fail-closed with its code. */
    memset(&aobs, 0, sizeof(aobs));
    assert_int_equal(app_host_server_send_action_invoke(srv, "act-1", "act-req-2", "{}", 5000,
                                                        on_command_done, &aobs),
                     0);
    inner = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(inner);
    cJSON_Delete(inner);
    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack",
                              "{\"ack\":{\"req_id\":\"act-req-2\",\"ok\":false,"
                              "\"result_json\":null,\"code\":\"denied_policy\"}}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(aobs.calls, 1);
    assert_int_equal(aobs.ok, 0);
    assert_string_equal(aobs.code, "denied_policy");

    /* Large action args (> old 256 byte payload limit) fit cleanly. */
    char *wide_args = malloc(2048);
    assert_non_null(wide_args);
    size_t off = (size_t)snprintf(wide_args, 2048, "{\"blob\":\"");
    for (int i = 0; i < 1200; i++) wide_args[off++] = 'x';
    snprintf(wide_args + off, 2048 - off, "\"}");
    memset(&aobs, 0, sizeof(aobs));
    assert_int_equal(app_host_server_send_action_invoke(srv, "act-wide", "req-wide", wide_args,
                                                        5000, on_command_done, &aobs),
                     0);
    free(wide_args);
    inner = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(inner);
    assert_string_equal(cJSON_GetObjectItem(inner, "req_id")->valuestring, "req-wide");
    assert_true(strlen(cJSON_GetObjectItem(cJSON_GetObjectItem(inner, "args"), "blob")
                           ->valuestring) == 1200);
    cJSON_Delete(inner);
    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack",
                              "{\"ack\":{\"req_id\":\"req-wide\",\"ok\":true}}", resp,
                              sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(aobs.calls, 1);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

static void test_action_timeout_and_keepalive_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    command_obs_t obs;
    memset(&obs, 0, sizeof(obs));
    assert_int_equal(app_host_server_send_action_invoke(srv, "act-1", "act-slow", "{}", 1200,
                                                        on_command_done, &obs),
                     0);
    cJSON *inner = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(inner);
    assert_int_equal((int)cJSON_GetObjectItem(inner, "deadline_ms")->valuedouble, 1200);
    cJSON_Delete(inner);
    /* The action deadline is armed through keepalive_rearm (virtual clock). */
    f.now_ms = 1300;
    for (int i = 0; i < 500 && obs.calls == 0; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (obs.calls == 0) usleep(1000);
    }
    assert_int_equal(obs.calls, 1);
    assert_int_equal(obs.ok, 0);
    assert_string_equal(obs.code, "stale");
    assert_string_equal(obs.req_id, "act-slow");

    /* UINT64_MAX deadline must not overflow keepalive_rearm's saturating add. */
    memset(&obs, 0, sizeof(obs));
    f.now_ms = 0;
    f.now_calls = 0;
    assert_int_equal(app_host_server_send_action_invoke(srv, "act-1", "act-far", "{}", UINT64_MAX,
                                                        on_command_done, &obs),
                     0);
    inner = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(inner);
    cJSON_Delete(inner);
    int calls_after_send = f.now_calls;
    assert_true(calls_after_send >= 1 && calls_after_send <= 8);
    for (int i = 0; i < 30; i++) {
        usleep(1000);
        uv_run(&f.loop, UV_RUN_NOWAIT);
    }
    assert_int_equal(obs.calls, 0);
    assert_int_equal(f.now_calls, calls_after_send);
    stop_server(srv, &f, app_fd, sockets[0]);
    assert_int_equal(obs.calls, 1);
    assert_int_equal(obs.ok, 0);
    assert_string_equal(obs.code, "stale");
    fixture_close(&f);
}

static void test_action_ack_destroy_closing_guard_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    destroy_obs_t d;
    memset(&d, 0, sizeof(d));
    d.srv = srv;
    assert_int_equal(app_host_server_send_action_invoke(srv, "act-1", "act-destroy", "{}", 5000,
                                                        on_command_done_destroy, &d),
                     0);
    cJSON *inner = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(inner);
    cJSON_Delete(inner);
    const char *frame =
        "{\"id\":100,\"fn\":\"action_ack\",\"args\":{\"ack\":{\"req_id\":\"act-destroy\","
        "\"ok\":true,\"result_json\":null,\"code\":null}}}";
    assert_int_equal(send_frame_fd(app_fd, frame), 0);
    for (int i = 0; i < 500 && d.obs.calls == 0; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (d.obs.calls == 0) usleep(1000);
    }
    assert_int_equal(d.obs.calls, 1);
    assert_int_equal(d.obs.ok, 1);
    assert_string_equal(d.obs.req_id, "act-destroy");
    for (int i = 0; i < 100; i++) uv_run(&f.loop, UV_RUN_NOWAIT);
    close(app_fd);
    fixture_close(&f);
}

static void test_cron_parser_regressions_ac8(void **state) {
    (void)state;
    const int64_t monday = 1797856200000LL; /* 2026-12-21 12:30:00 UTC Monday */
    struct tm tm;
    time_t sec = (time_t)(monday / 1000);
    assert_non_null(gmtime_r(&sec, &tm));
    assert_int_equal(tm.tm_wday, 1);
    const int64_t friday = monday - 3LL * 86400000LL;
    const int64_t saturday = monday - 2LL * 86400000LL;
    const int64_t sunday = monday - 86400000LL;
    const int64_t thursday = monday - 4LL * 86400000LL;

    assert_int_equal(app_host_cron_validate("30 12 * * *"), 0);
    assert_int_equal(app_host_cron_validate("*/15 * * * *"), 0);
    assert_int_equal(app_host_cron_validate("30 12 * * 5-7"), 0);
    assert_int_equal(app_host_cron_validate("/5 * * * *"), -1);
    assert_int_equal(app_host_cron_validate("30,bogus * * * *"), -1);
    assert_int_equal(app_host_cron_validate("30, * * * *"), -1);
    assert_int_equal(app_host_cron_validate("60 12 * * *"), -1);
    assert_int_equal(app_host_cron_validate("30 24 * * *"), -1);
    assert_int_equal(app_host_cron_validate("30 12 * * 8"), -1);
    assert_int_equal(app_host_cron_validate("30 12 * * * extra"), -1);

    assert_int_equal(app_host_cron_matches("/5 * * * *", monday), 0);
    assert_int_equal(app_host_cron_matches("30,bogus * * * *", monday), 0);
    assert_int_equal(app_host_cron_matches("30 12 * * *", monday), 1);
    assert_int_equal(app_host_cron_matches("30 12 * * 1", monday), 1);
    assert_int_equal(app_host_cron_matches("*/15 * * * *", monday), 1);
    assert_int_equal(app_host_cron_matches("*/15 * * * *", monday + 60000), 0);
    assert_int_equal(app_host_cron_matches("30 12 * * 5-7", friday), 1);
    assert_int_equal(app_host_cron_matches("30 12 * * 5-7", saturday), 1);
    assert_int_equal(app_host_cron_matches("30 12 * * 5-7", sunday), 1);
    assert_int_equal(app_host_cron_matches("30 12 * * 5-7", monday), 0);
    assert_int_equal(app_host_cron_matches("30 12 * * 5-7", thursday), 0);
    assert_int_equal(app_host_cron_matches("30 12 * * 7", sunday), 1);
    assert_int_equal(app_host_cron_matches("30 12 * * 7", monday), 0);
    assert_int_equal(app_host_cron_matches("30 12 * * 0", sunday), 1);
    assert_int_equal(app_host_cron_matches("30 12 * * 2", monday), 0);
    assert_int_equal(app_host_cron_matches("0 12 * * *", monday), 0);
    assert_int_equal(app_host_cron_matches("bad expr", monday), 0);
    assert_int_equal(app_host_cron_should_fire("30 12 * * *", monday - 60000, monday), 1);
    assert_int_equal(app_host_cron_should_fire("30 12 * * *", monday, monday + 30000), 0);
    /* Backward NTP jump must not double-fire the same UTC minute. */
    assert_int_equal(app_host_cron_should_fire("30 12 * * *", monday, monday - 60000), 0);
    assert_int_equal(app_host_cron_should_fire("30 12 * * *", monday, monday), 0);

    char payload[192];
    assert_int_equal(app_host_schedule_fire_payload("task-daily", (uint64_t)monday, payload,
                                                    sizeof(payload)),
                     0);
    cJSON *sched = cJSON_Parse(payload);
    assert_non_null(sched);
    assert_string_equal(cJSON_GetObjectItem(sched, "task_id")->valuestring, "task-daily");
    assert_int_equal((int64_t)cJSON_GetObjectItem(sched, "wall_ms")->valuedouble, monday);
    cJSON_Delete(sched);
    assert_int_equal(app_host_schedule_fire_payload("bad\"id", (uint64_t)monday, payload,
                                                    sizeof(payload)),
                     -1);
    assert_int_equal(app_host_schedule_fire_payload("", (uint64_t)monday, payload,
                                                    sizeof(payload)),
                     -1);
}

static void test_schedule_timer_ac8(void **state) {
    (void)state;
    const int64_t monday = 1797856200000LL; /* 2026-12-21 12:30:00 UTC Monday */
    fixture_t f;
    fixture_init(&f, NULL);
    f.wall_ms = (uint64_t)(monday - 60000);
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];

    assert_int_equal(app_host_server_add_schedule(srv, "task-daily", "30 12 * * 1"), 0);
    assert_int_equal(app_host_server_add_schedule(srv, "task-daily", "30 12 * * 1"), -1);
    assert_int_equal(app_host_server_add_schedule(srv, "task-denied", "30 12 * * 1"), -1);
    assert_int_equal(app_host_server_add_schedule(srv, "task-bad", "/5 * * * *"), -1);

    /* Advancing the virtual wall clock across the minute boundary lets the
     * real libuv scheduler timer drive app_host_server_send_schedule_fire(). */
    f.wall_ms = (uint64_t)monday;
    cJSON *inner = read_plain_event_timeout(&f, app_fd, "schedule_fire", 1000);
    assert_non_null(inner);
    assert_string_equal(cJSON_GetObjectItem(inner, "task_id")->valuestring, "task-daily");
    assert_int_equal((int64_t)cJSON_GetObjectItem(inner, "wall_ms")->valuedouble, monday);
    cJSON_Delete(inner);

    /* Same UTC minute must not fire twice. */
    assert_null(read_plain_event_timeout(&f, app_fd, "schedule_fire", 250));
    /* A backward wall-clock jump must not re-arm the same minute. */
    f.wall_ms = (uint64_t)(monday - 60000);
    for (int i = 0; i < 250; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        usleep(1000);
    }
    assert_null(read_plain_event_timeout(&f, app_fd, "schedule_fire", 40));
    f.wall_ms = (uint64_t)monday;
    assert_null(read_plain_event_timeout(&f, app_fd, "schedule_fire", 250));
    /* The timer is still alive and fires on the next matching Monday. */
    f.wall_ms = (uint64_t)(monday + 7LL * 86400000LL);
    cJSON *next = read_plain_event_timeout(&f, app_fd, "schedule_fire", 1000);
    assert_non_null(next);
    assert_int_equal((int64_t)cJSON_GetObjectItem(next, "wall_ms")->valuedouble,
                     monday + 7LL * 86400000LL);
    cJSON_Delete(next);
    assert_int_equal(app_host_server_remove_schedule(srv, "task-daily"), 0);
    assert_int_equal(app_host_server_remove_schedule(srv, "task-daily"), -1);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

typedef struct {
    mcp_bus_safety_state_t state;
    int fail_read;
} test_safety_t;

static int test_read_safety(void *ctx, mcp_bus_safety_state_t *out) {
    test_safety_t *s = ctx;
    if (s->fail_read) return -1;
    *out = s->state;
    return 0;
}

static int test_verify_supervisor(void *ctx, const char *operator_id, const char *token) {
    (void)ctx;
    (void)operator_id;
    return token && strcmp(token, "supervisor-ok") == 0 ? 1 : 0;
}

static char *mcp_call_json(mcp_bus_hub_t *hub, const char *tool, const char *args_json,
                           mcp_security_level_t level, const char *token) {
    mcp_security_context_t sec = {.client_id = "test",
                                  .operator_id = "op",
                                  .supervisor_token = token ? token : "",
                                  .role_level = level,
                                  .request_timestamp_ns = 1};
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":"
                     "{\"name\":\"%s\",\"arguments\":%s}}",
                     tool, args_json ? args_json : "{}");
    assert_true(n > 0 && (size_t)n < sizeof(req));
    return mcp_bus_dispatch_with_security(hub, req, &sec);
}

static int mcp_error_code(cJSON *root) {
    cJSON *err = cJSON_GetObjectItem(root, "error");
    cJSON *code = err ? cJSON_GetObjectItem(err, "code") : NULL;
    return cJSON_IsNumber(code) ? code->valueint : 0;
}

static void test_mcp_actions_l0_five_anti_and_ack_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[8192];

    test_safety_t safety;
    memset(&safety, 0, sizeof(safety));
    safety.state.valid_mask = MCP_SAFETY_LOAD_CURRENT;
    safety.state.load_current_a = 0.1;
    edge_mcp_env_t env;
    memset(&env, 0, sizeof(env));
    mcp_bus_security_port_t security = {
        .ctx = &safety,
        .read_safety_state = test_read_safety,
        .verify_supervisor = test_verify_supervisor,
    };
    mcp_bus_hub_t *hub = mcp_bus_hub_create_with_security(&env, &security);
    assert_non_null(hub);

    app_spec_t spec;
    memset(&spec, 0, sizeof(spec));
    spec.capabilities.mcp_tools = 1;
    spec.mcp_tools_count = 2;
    snprintf(spec.mcp_tools[0].name, sizeof(spec.mcp_tools[0].name), "%s",
             "app.demo.app_tool_write");
    snprintf(spec.mcp_tools[0].description, sizeof(spec.mcp_tools[0].description), "%s",
             "app write action");
    snprintf(spec.mcp_tools[0].input_schema, sizeof(spec.mcp_tools[0].input_schema), "%s",
             "{\"type\":\"object\"}");
    snprintf(spec.mcp_tools[0].action_id, sizeof(spec.mcp_tools[0].action_id), "%s", "act-write");
    spec.mcp_tools[0].security_level = 2;
    spec.mcp_tools[0].interlock_rule = 1;
    snprintf(spec.mcp_tools[1].name, sizeof(spec.mcp_tools[1].name), "%s",
             "app.demo.app_tool_unapproved");
    snprintf(spec.mcp_tools[1].action_id, sizeof(spec.mcp_tools[1].action_id), "%s", "act-no");
    spec.mcp_tools[1].security_level = 2;
    spec.mcp_tools[1].interlock_rule = 0;

    assert_int_equal(app_host_mcp_register_from_spec(hub, srv, "demo", f.grants, &spec), 0);

    /* L0 caller cannot reach an L2 tool; action_invoke never reaches the app. */
    char *resp_str = mcp_call_json(hub, "app.demo.app_tool_write", "{\"value\":1}",
                                   MCP_SEC_L0_SAFE_READ, NULL);
    assert_non_null(resp_str);
    cJSON *root = cJSON_Parse(resp_str);
    assert_non_null(root);
    assert_int_equal(mcp_error_code(root), -32002);
    cJSON_Delete(root);
    free(resp_str);
    assert_no_event(&f, app_fd);

    /* L2 caller blocked by five-anti preflight when load current exceeds 0.5 A. */
    safety.state.load_current_a = 1.0;
    resp_str = mcp_call_json(hub, "app.demo.app_tool_write", "{\"value\":1}",
                             MCP_SEC_L2_CRITICAL_ACTION, NULL);
    assert_non_null(resp_str);
    root = cJSON_Parse(resp_str);
    assert_non_null(root);
    assert_int_equal(mcp_error_code(root), -32001);
    cJSON_Delete(root);
    free(resp_str);
    assert_no_event(&f, app_fd);

    /* Unapproved (ungranted) contributed tool is not registered at all. */
    safety.state.load_current_a = 0.1;
    resp_str = mcp_call_json(hub, "app.demo.app_tool_unapproved", "{}",
                             MCP_SEC_L2_CRITICAL_ACTION, NULL);
    assert_non_null(resp_str);
    root = cJSON_Parse(resp_str);
    assert_non_null(root);
    assert_int_equal(mcp_error_code(root), MCP_RPC_METHOD_NOT_FOUND);
    cJSON_Delete(root);
    free(resp_str);
    assert_no_event(&f, app_fd);

    /* Approved L2 call queues action_invoke and returns pending, not accepted. */
    resp_str = mcp_call_json(hub, "app.demo.app_tool_write", "{\"value\":1}",
                             MCP_SEC_L2_CRITICAL_ACTION, NULL);
    assert_non_null(resp_str);
    root = cJSON_Parse(resp_str);
    assert_non_null(root);
    assert_int_equal(mcp_error_code(root), 0);
    cJSON *result = cJSON_GetObjectItem(root, "result");
    cJSON *content = result ? cJSON_GetObjectItem(result, "content") : NULL;
    cJSON *text = content ? cJSON_GetObjectItem(cJSON_GetArrayItem(content, 0), "text") : NULL;
    assert_true(cJSON_IsString(text));
    char *inner_text = strdup(text->valuestring);
    cJSON_Delete(root);
    free(resp_str);
    assert_non_null(inner_text);
    cJSON *inner_result = cJSON_Parse(inner_text);
    assert_non_null(inner_result);
    char req_id[64];
    snprintf(req_id, sizeof(req_id), "%s", cJSON_GetObjectItem(inner_result, "req_id")->valuestring);
    assert_string_equal(cJSON_GetObjectItem(inner_result, "action_id")->valuestring, "act-write");
    assert_string_equal(cJSON_GetObjectItem(inner_result, "status")->valuestring, "pending");
    assert_null(cJSON_GetObjectItem(inner_result, "accepted"));
    cJSON_Delete(inner_result);
    free(inner_text);

    cJSON *event = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(event);
    assert_string_equal(cJSON_GetObjectItem(event, "action_id")->valuestring, "act-write");
    assert_string_equal(cJSON_GetObjectItem(event, "req_id")->valuestring, req_id);
    assert_int_equal((int)cJSON_GetObjectItem(cJSON_GetObjectItem(event, "args"), "value")
                         ->valuedouble,
                     1);
    cJSON_Delete(event);

    char ack_args[256];
    snprintf(ack_args, sizeof(ack_args),
             "{\"ack\":{\"req_id\":\"%s\",\"ok\":true,\"result_json\":\"{\\\"done\\\":1}\","
             "\"code\":null}}",
             req_id);
    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack", ack_args, resp, sizeof(resp)), 0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.action_ack_calls, 1);
    assert_int_equal(f.action_ack_ok, 1);
    assert_string_equal(f.action_ack_req, req_id);
    assert_string_equal(f.action_ack_result, "{\"done\":1}");
    mcp_app_action_result_t action_result;
    assert_int_equal(mcp_bus_get_app_action_result(hub, req_id, &action_result), 0);
    assert_int_equal(action_result.status, MCP_APP_ACTION_COMPLETED);
    assert_true(action_result.ok);
    assert_string_equal(action_result.result_json, "{\"done\":1}");

    /* action_ack(ok:false) settles the exact failed terminal state. */
    resp_str = mcp_call_json(hub, "app.demo.app_tool_write", "{\"value\":2}",
                             MCP_SEC_L2_CRITICAL_ACTION, NULL);
    assert_non_null(resp_str);
    root = cJSON_Parse(resp_str);
    cJSON *result2 = cJSON_GetObjectItem(root, "result");
    cJSON *content2 = result2 ? cJSON_GetObjectItem(result2, "content") : NULL;
    cJSON *text2 = content2 ? cJSON_GetObjectItem(cJSON_GetArrayItem(content2, 0), "text")
                            : NULL;
    assert_true(cJSON_IsString(text2));
    char *inner_text2 = strdup(text2->valuestring);
    cJSON_Delete(root);
    free(resp_str);
    cJSON *inner2 = cJSON_Parse(inner_text2);
    assert_non_null(inner2);
    char req_id2[64];
    snprintf(req_id2, sizeof(req_id2), "%s",
             cJSON_GetObjectItem(inner2, "req_id")->valuestring);
    cJSON_Delete(inner2);
    free(inner_text2);
    cJSON *event2 = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(event2);
    assert_string_equal(cJSON_GetObjectItem(event2, "req_id")->valuestring, req_id2);
    cJSON_Delete(event2);
    char ack_args2[256];
    snprintf(ack_args2, sizeof(ack_args2),
             "{\"ack\":{\"req_id\":\"%s\",\"ok\":false,\"result_json\":\"{\\\"why\\\":1}\","
             "\"code\":\"denied_policy\"}}",
             req_id2);
    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack", ack_args2, resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.action_ack_calls, 2);
    assert_int_equal(f.action_ack_ok, 0);
    assert_string_equal(f.action_ack_code, "denied_policy");
    assert_int_equal(mcp_bus_get_app_action_result(hub, req_id2, &action_result), 0);
    assert_int_equal(action_result.status, MCP_APP_ACTION_FAILED);
    assert_false(action_result.ok);
    assert_string_equal(action_result.code, "denied_policy");
    assert_string_equal(action_result.result_json, "{\"why\":1}");

    /* Unregister/disconnect while an action is pending settles disconnected. */
    resp_str = mcp_call_json(hub, "app.demo.app_tool_write", "{\"value\":3}",
                             MCP_SEC_L2_CRITICAL_ACTION, NULL);
    assert_non_null(resp_str);
    root = cJSON_Parse(resp_str);
    cJSON *result3 = cJSON_GetObjectItem(root, "result");
    cJSON *content3 = result3 ? cJSON_GetObjectItem(result3, "content") : NULL;
    cJSON *text3 = content3 ? cJSON_GetObjectItem(cJSON_GetArrayItem(content3, 0), "text")
                            : NULL;
    assert_true(cJSON_IsString(text3));
    char *inner_text3 = strdup(text3->valuestring);
    cJSON_Delete(root);
    free(resp_str);
    cJSON *inner3 = cJSON_Parse(inner_text3);
    assert_non_null(inner3);
    char req_id3[64];
    snprintf(req_id3, sizeof(req_id3), "%s",
             cJSON_GetObjectItem(inner3, "req_id")->valuestring);
    cJSON_Delete(inner3);
    free(inner_text3);
    cJSON *event3 = read_plain_event_timeout(&f, app_fd, "action_invoke", 500);
    assert_non_null(event3);
    cJSON_Delete(event3);
    app_host_mcp_unregister(hub, "demo");
    assert_int_equal(mcp_bus_get_app_action_result(hub, req_id3, &action_result), 0);
    assert_int_equal(action_result.status, MCP_APP_ACTION_DISCONNECTED);
    assert_false(action_result.ok);

    app_host_mcp_unregister(hub, "demo");
    stop_server(srv, &f, app_fd, sockets[0]);
    mcp_bus_hub_destroy(hub);
    fixture_close(&f);
}

static void test_mcp_action_timeout_result_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    f.now_ms = 1000;
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    app_spec_t spec;
    memset(&spec, 0, sizeof(spec));
    spec.capabilities.mcp_tools = 1;
    spec.mcp_tools_count = 1;
    snprintf(spec.mcp_tools[0].name, sizeof(spec.mcp_tools[0].name), "%s",
             "app.demo.app_tool_write");
    snprintf(spec.mcp_tools[0].action_id, sizeof(spec.mcp_tools[0].action_id), "%s",
             "act-write");
    snprintf(spec.mcp_tools[0].input_schema, sizeof(spec.mcp_tools[0].input_schema), "%s",
             "{\"type\":\"object\"}");
    spec.mcp_tools[0].security_level = 2;
    spec.mcp_tools[0].interlock_rule = 0;
    assert_int_equal(app_host_mcp_register_from_spec(hub, srv, "demo", f.grants, &spec), 0);
    char *resp_str = mcp_call_json(hub, "app.demo.app_tool_write", "{}",
                                   MCP_SEC_L2_CRITICAL_ACTION, NULL);
    assert_non_null(resp_str);
    cJSON *root = cJSON_Parse(resp_str);
    cJSON *text = cJSON_GetObjectItem(
        cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "content"),
                           0),
        "text");
    assert_true(cJSON_IsString(text));
    char *inner_text = strdup(text->valuestring);
    cJSON_Delete(root);
    free(resp_str);
    cJSON *inner = cJSON_Parse(inner_text);
    assert_non_null(inner);
    char req_id[64];
    snprintf(req_id, sizeof(req_id), "%s", cJSON_GetObjectItem(inner, "req_id")->valuestring);
    cJSON_Delete(inner);
    free(inner_text);
    uint64_t event_id = 0;
    cJSON *event = read_plain_event_no_ack(&f, app_fd, "action_invoke", 500, &event_id);
    assert_non_null(event);
    cJSON_Delete(event);
    /* Advance the virtual clock past the 5000ms MCP deadline before acking the
     * event; keepalive_rearm then arms with delay 0 and expires the action. */
    f.now_ms = 7000;
    char ack[64];
    snprintf(ack, sizeof(ack), "{\"id\":%llu}", (unsigned long long)event_id);
    assert_int_equal(send_frame_fd(app_fd, ack), 0);
    mcp_app_action_result_t result;
    memset(&result, 0, sizeof(result));
    for (int i = 0; i < 500; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        if (mcp_bus_get_app_action_result(hub, req_id, &result) == 0 &&
            result.status != MCP_APP_ACTION_PENDING) {
            break;
        }
        usleep(1000);
    }
    assert_int_equal(result.status, MCP_APP_ACTION_TIMED_OUT);
    assert_false(result.ok);
    app_host_mcp_unregister(hub, "demo");
    stop_server(srv, &f, app_fd, sockets[0]);
    mcp_bus_hub_destroy(hub);
    fixture_close(&f);
}

static void test_value_range_validation_ac4(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[4096];
    const char *bad_ints[] = {"1e300", "-1e300", "1.5", "9223372036854775808"};
    for (size_t i = 0; i < sizeof(bad_ints) / sizeof(bad_ints[0]); i++) {
        char args[256];
        snprintf(args, sizeof(args),
                 "{\"handle\":7,\"value\":{\"integer\":%s},\"req_id\":\"req-range\"}",
                 bad_ints[i]);
        assert_int_equal(app_call(&f, app_fd, &next_id, "command_submit", args, resp,
                                  sizeof(resp)),
                         0);
        cJSON *root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
        snprintf(args, sizeof(args),
                 "{\"handle\":16,\"sample\":{\"value\":{\"integer\":%s},\"quality\":\"good\","
                 "\"source_ts\":1}}",
                 bad_ints[i]);
        assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish", args, resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }
    const char *bad_floats[] = {"1e500", "-1e500"};
    for (size_t i = 0; i < sizeof(bad_floats) / sizeof(bad_floats[0]); i++) {
        char args[256];
        snprintf(args, sizeof(args),
                 "{\"handle\":7,\"value\":{\"float\":%s},\"req_id\":\"req-range\"}",
                 bad_floats[i]);
        assert_int_equal(app_call(&f, app_fd, &next_id, "command_submit", args, resp,
                                  sizeof(resp)),
                         0);
        cJSON *root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
        snprintf(args, sizeof(args),
                 "{\"handle\":16,\"sample\":{\"value\":{\"float\":%s},\"quality\":\"good\","
                 "\"source_ts\":1}}",
                 bad_floats[i]);
        assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish", args, resp,
                                  sizeof(resp)),
                         0);
        root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }
    const char *bad_ts[] = {"-1", "1.5", "-1e300", "1e300"};
    for (size_t i = 0; i < sizeof(bad_ts) / sizeof(bad_ts[0]); i++) {
        char args[256];
        snprintf(args, sizeof(args),
                 "{\"handle\":16,\"sample\":{\"value\":{\"float\":1.0},\"quality\":\"good\","
                 "\"source_ts\":%s}}",
                 bad_ts[i]);
        assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish", args, resp,
                                  sizeof(resp)),
                         0);
        cJSON *root = cJSON_Parse(resp);
        assert_error(root, "invalid");
        cJSON_Delete(root);
    }
    assert_int_equal(f.driver_frames, 0);
    assert_int_equal(f.publish_calls, 0);

    assert_int_equal(app_call(&f, app_fd, &next_id, "command_submit",
                              "{\"handle\":7,\"value\":{\"integer\":-5},\"req_id\":\"req-ok\"}",
                              resp, sizeof(resp)),
                     0);
    cJSON *root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.driver_frames, 1);
    assert_int_equal(app_call(&f, app_fd, &next_id, "point_publish",
                              "{\"handle\":16,\"sample\":{\"value\":{\"integer\":-5},"
                              "\"quality\":\"good\",\"source_ts\":1}}",
                              resp, sizeof(resp)),
                     0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(f.publish_calls, 1);

    stop_server(srv, &f, app_fd, sockets[0]);
    fixture_close(&f);
}

typedef struct {
    mcp_bus_hub_t *hub;
    const char *tool;
    const char *args;
    mcp_security_level_t level;
    char *response;
} off_loop_call_arg_t;

static void off_loop_mcp_worker(void *arg) {
    off_loop_call_arg_t *call = (off_loop_call_arg_t *)arg;
    call->response = mcp_call_json(call->hub, call->tool, call->args, call->level, NULL);
}

typedef struct {
    mcp_bus_hub_t *hub;
    app_host_server_t *srv;
    _Atomic int entered;
    int closed;
} mcp_close_ctx_t;

static void on_mcp_server_closed(void *ctx) {
    mcp_close_ctx_t *close_ctx = (mcp_close_ctx_t *)ctx;
    atomic_store(&close_ctx->entered, 1);
    app_host_mcp_unregister(close_ctx->hub, "demo");
    app_host_server_t *srv = close_ctx->srv;
    close_ctx->srv = NULL;
    if (srv) app_host_server_destroy(srv);
    close_ctx->closed = 1;
}

static void spec_one_tool(app_spec_t *spec, mcp_security_level_t level,
                          mcp_interlock_rule_t rule) {
    memset(spec, 0, sizeof(*spec));
    spec->capabilities.mcp_tools = 1;
    spec->mcp_tools_count = 1;
    snprintf(spec->mcp_tools[0].name, sizeof(spec->mcp_tools[0].name), "%s",
             "app.demo.app_tool_write");
    snprintf(spec->mcp_tools[0].action_id, sizeof(spec->mcp_tools[0].action_id), "%s",
             "act-write");
    snprintf(spec->mcp_tools[0].input_schema, sizeof(spec->mcp_tools[0].input_schema), "%s",
             "{\"type\":\"object\"}");
    spec->mcp_tools[0].security_level = (uint8_t)level;
    spec->mcp_tools[0].interlock_rule = (uint8_t)rule;
}

static void test_mcp_off_loop_live_server_ack_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    int sockets[2];
    app_host_server_t *srv = start_server(&f, sockets);
    int app_fd = sockets[1];
    int next_id = 1;
    char resp[8192];
    test_safety_t safety;
    memset(&safety, 0, sizeof(safety));
    safety.state.valid_mask = MCP_SAFETY_LOAD_CURRENT;
    safety.state.load_current_a = 0.1;
    edge_mcp_env_t env;
    memset(&env, 0, sizeof(env));
    mcp_bus_security_port_t security = {.ctx = &safety,
                                        .read_safety_state = test_read_safety,
                                        .verify_supervisor = test_verify_supervisor};
    mcp_bus_hub_t *hub = mcp_bus_hub_create_with_security(&env, &security);
    assert_non_null(hub);
    app_spec_t spec;
    spec_one_tool(&spec, MCP_SEC_L2_CRITICAL_ACTION, MCP_INTERLOCK_RULE_PREVENT_LOAD_DISCONNECT);
    assert_int_equal(app_host_mcp_register_from_spec(hub, srv, "demo", f.grants, &spec), 0);

    off_loop_call_arg_t call = {.hub = hub,
                                .tool = "app.demo.app_tool_write",
                                .args = "{\"value\":5}",
                                .level = MCP_SEC_L2_CRITICAL_ACTION,
                                .response = NULL};
    uv_thread_t tid;
    assert_int_equal(uv_thread_create(&tid, off_loop_mcp_worker, &call), 0);
    cJSON *event = read_plain_event_timeout(&f, app_fd, "action_invoke", 1000);
    assert_non_null(event);
    assert_string_equal(cJSON_GetObjectItem(event, "action_id")->valuestring, "act-write");
    char req_id[64];
    snprintf(req_id, sizeof(req_id), "%s",
             cJSON_GetObjectItem(event, "req_id")->valuestring);
    assert_int_equal((int)cJSON_GetObjectItem(cJSON_GetObjectItem(event, "args"), "value")
                         ->valuedouble,
                     5);
    cJSON_Delete(event);
    char ack_args[256];
    snprintf(ack_args, sizeof(ack_args),
             "{\"ack\":{\"req_id\":\"%s\",\"ok\":true,\"result_json\":\"{\\\"offloop\\\":\\\"ok\\\"}\","
             "\"code\":null}}",
             req_id);
    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack", ack_args, resp, sizeof(resp)), 0);
    cJSON *root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(uv_thread_join(&tid), 0);
    assert_non_null(call.response);
    assert_non_null(strstr(call.response, "offloop"));
    free(call.response);

    /* Off-loop await returns the app's failure code and error result. */
    call.args = "{\"value\":6}";
    call.response = NULL;
    assert_int_equal(uv_thread_create(&tid, off_loop_mcp_worker, &call), 0);
    event = read_plain_event_timeout(&f, app_fd, "action_invoke", 1000);
    assert_non_null(event);
    snprintf(req_id, sizeof(req_id), "%s",
             cJSON_GetObjectItem(event, "req_id")->valuestring);
    cJSON_Delete(event);
    snprintf(ack_args, sizeof(ack_args),
             "{\"ack\":{\"req_id\":\"%s\",\"ok\":false,\"result_json\":\"{\\\"why\\\":1}\","
             "\"code\":\"denied_policy\"}}",
             req_id);
    assert_int_equal(app_call(&f, app_fd, &next_id, "action_ack", ack_args, resp, sizeof(resp)), 0);
    root = cJSON_Parse(resp);
    assert_success(root);
    cJSON_Delete(root);
    assert_int_equal(uv_thread_join(&tid), 0);
    assert_non_null(call.response);
    assert_non_null(strstr(call.response, "denied_policy"));
    assert_non_null(strstr(call.response, "error"));
    free(call.response);
    app_host_mcp_unregister(hub, "demo");
    stop_server(srv, &f, app_fd, sockets[0]);
    mcp_bus_hub_destroy(hub);
    fixture_close(&f);
}

static void test_mcp_off_loop_live_server_disconnect_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    mcp_close_ctx_t close_ctx = {.hub = hub, .srv = NULL, .closed = 0};
    atomic_init(&close_ctx.entered, 0);
    int sockets[2];
    app_host_server_t *srv = start_server_ex(&f, sockets, on_mcp_server_closed, &close_ctx);
    close_ctx.srv = srv;
    int app_fd = sockets[1];
    app_spec_t spec;
    spec_one_tool(&spec, MCP_SEC_L0_SAFE_READ, MCP_INTERLOCK_RULE_NONE);
    assert_int_equal(app_host_mcp_register_from_spec(hub, srv, "demo", f.grants, &spec), 0);
    off_loop_call_arg_t call = {.hub = hub,
                                .tool = "app.demo.app_tool_write",
                                .args = "{}",
                                .level = MCP_SEC_L0_SAFE_READ,
                                .response = NULL};
    uv_thread_t tid;
    assert_int_equal(uv_thread_create(&tid, off_loop_mcp_worker, &call), 0);
    cJSON *event = read_plain_event_timeout(&f, app_fd, "action_invoke", 1000);
    assert_non_null(event);
    cJSON_Delete(event);
    /* Peer closes while the worker is blocked awaiting action_ack. */
    close(app_fd);
    for (int i = 0; i < 2000 && !close_ctx.closed; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        usleep(1000);
    }
    assert_true(close_ctx.closed);
    assert_int_equal(uv_thread_join(&tid), 0);
    assert_non_null(call.response);
    assert_non_null(strstr(call.response, "disconnected"));
    assert_non_null(strstr(call.response, "error"));
    free(call.response);
    mcp_bus_hub_destroy(hub);
    fixture_close(&f);
}

typedef struct {
    app_host_server_t *srv;
    uv_mutex_t mu;
    uv_cond_t cv;
    int in_invoke;
    int release;
} gated_port_t;

static void gated_port_init(gated_port_t *g, app_host_server_t *srv) {
    memset(g, 0, sizeof(*g));
    g->srv = srv;
    uv_mutex_init(&g->mu);
    uv_cond_init(&g->cv);
}

static void gated_port_destroy(gated_port_t *g) {
    uv_cond_destroy(&g->cv);
    uv_mutex_destroy(&g->mu);
}

static uint64_t gated_now_ms(void *ctx) {
    (void)ctx;
    return (uint64_t)(uv_hrtime() / 1000000ULL);
}

static int gated_can_block(void *ctx) {
    (void)ctx;
    return 1;
}

static int gated_invoke(void *ctx, const char *app_id, const char *action_id,
                        const char *req_id, const char *args_json, uint64_t deadline_ms,
                        mcp_app_action_t *action, char *reason, size_t reason_size) {
    (void)app_id;
    (void)action;
    gated_port_t *g = (gated_port_t *)ctx;
    uv_mutex_lock(&g->mu);
    g->in_invoke = 1;
    uv_cond_broadcast(&g->cv);
    while (!g->release) uv_cond_wait(&g->cv, &g->mu);
    uv_mutex_unlock(&g->mu);
    int rc = app_host_server_send_action_invoke(g->srv, action_id, req_id, args_json, deadline_ms,
                                                NULL, NULL);
    if (rc != 0 && reason && reason_size) snprintf(reason, reason_size, "server closed");
    return rc;
}

static void gated_wait_invoke(gated_port_t *g) {
    uv_mutex_lock(&g->mu);
    while (!g->in_invoke) uv_cond_wait(&g->cv, &g->mu);
    uv_mutex_unlock(&g->mu);
}

typedef struct {
    gated_port_t *port;
    mcp_close_ctx_t *close_ctx;
} gated_release_arg_t;

static void gated_release_worker(void *arg) {
    gated_release_arg_t *r = (gated_release_arg_t *)arg;
    while (!atomic_load(&r->close_ctx->entered)) usleep(1000);
    usleep(20000);
    uv_mutex_lock(&r->port->mu);
    r->port->release = 1;
    uv_cond_broadcast(&r->port->cv);
    uv_mutex_unlock(&r->port->mu);
}

static void test_mcp_off_loop_close_during_invoke_ac8(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL);
    mcp_bus_hub_t *hub = mcp_bus_hub_create(NULL);
    assert_non_null(hub);
    mcp_close_ctx_t close_ctx = {.hub = hub, .srv = NULL, .closed = 0};
    atomic_init(&close_ctx.entered, 0);
    int sockets[2];
    app_host_server_t *srv = start_server_ex(&f, sockets, on_mcp_server_closed, &close_ctx);
    close_ctx.srv = srv;
    gated_port_t gated;
    gated_port_init(&gated, srv);
    mcp_app_action_port_t port = {.ctx = &gated,
                                  .now_ms = gated_now_ms,
                                  .can_block = gated_can_block,
                                  .invoke = gated_invoke};
    mcp_app_tool_t tool = {.name = "app.demo.gated", .description = "gated",
                           .input_schema_json = "{\"type\":\"object\"}",
                           .action_id = "act-gated",
                           .security_level = MCP_SEC_L0_SAFE_READ,
                           .interlock_rule = MCP_INTERLOCK_RULE_NONE};
    assert_int_equal(mcp_bus_register_app_tools(hub, "demo", &tool, 1, &port), 0);
    off_loop_call_arg_t call = {.hub = hub,
                                .tool = "app.demo.gated",
                                .args = "{}",
                                .level = MCP_SEC_L0_SAFE_READ,
                                .response = NULL};
    uv_thread_t worker_tid;
    assert_int_equal(uv_thread_create(&worker_tid, off_loop_mcp_worker, &call), 0);
    gated_wait_invoke(&gated);
    gated_release_arg_t rel = {.port = &gated, .close_ctx = &close_ctx};
    uv_thread_t release_tid;
    assert_int_equal(uv_thread_create(&release_tid, gated_release_worker, &rel), 0);
    /* Close while port.invoke() is active; the callback's unregister must wait
     * for active_calls and queue_lock must remain usable until after it. */
    close(sockets[1]);
    sockets[1] = -1;
    for (int i = 0; i < 2000 && !close_ctx.closed; i++) {
        uv_run(&f.loop, UV_RUN_NOWAIT);
        usleep(1000);
    }
    assert_true(close_ctx.closed);
    assert_int_equal(uv_thread_join(&release_tid), 0);
    assert_int_equal(uv_thread_join(&worker_tid), 0);
    assert_non_null(call.response);
    assert_non_null(strstr(call.response, "error"));
    free(call.response);
    gated_port_destroy(&gated);
    mcp_bus_hub_destroy(hub);
    fixture_close(&f);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_publish_batch_ac4),
        cmocka_unit_test(test_v21_batch_list_kv),
        cmocka_unit_test(test_command_gating_ac5),
        cmocka_unit_test(test_disconnect_marks_owned_points_bad),
        cmocka_unit_test(test_stream_and_secret_ac7),
        cmocka_unit_test(test_command_cap_ac5),
        cmocka_unit_test(test_batch_rate_limit_ac4),
        cmocka_unit_test(test_read_batch_rate_limit_debit),
        cmocka_unit_test(test_keepalive_overflow_ac5),
        cmocka_unit_test(test_destroy_inside_expire_commands_ac5),
        cmocka_unit_test(test_destroy_inside_command_ack_ac5),
        cmocka_unit_test(test_alarm_history_ac8),
        cmocka_unit_test(test_boolean_scope_grants_ac8),
        cmocka_unit_test(test_action_invoke_ack_cross_settlement_ac8),
        cmocka_unit_test(test_action_timeout_and_keepalive_ac8),
        cmocka_unit_test(test_action_ack_destroy_closing_guard_ac8),
        cmocka_unit_test(test_cron_parser_regressions_ac8),
        cmocka_unit_test(test_schedule_timer_ac8),
        cmocka_unit_test(test_mcp_actions_l0_five_anti_and_ack_ac8),
        cmocka_unit_test(test_mcp_action_timeout_result_ac8),
        cmocka_unit_test(test_mcp_off_loop_live_server_ack_ac8),
        cmocka_unit_test(test_mcp_off_loop_live_server_disconnect_ac8),
        cmocka_unit_test(test_mcp_off_loop_close_during_invoke_ac8),
        cmocka_unit_test(test_value_range_validation_ac4),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
