/**
 * @file edge_app_host_backend.c
 * @brief Shared Host ABI backend skeleton; see edge_app_host_backend.h.
 *
 * Lifted from the DCU/IEMS app_host_ports copies. Product differences that
 * remain in the wrappers: tag/native mapping, stream schema and DB
 * resolution, command/alarm semantics, and argument-validation order.
 */
#include "edge_app_host_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sqlite3.h>
#include <uv.h>

#include "app_quota_sqlite.h"
#include "app_settings_sqlite.h"
#include "edge_log.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "edgeos/point_history.h"
#include "sqlite_service.h"

int edge_app_host_backend_fail(char *reason, size_t cap, const char *code) {
    if (reason && cap) snprintf(reason, cap, "%s", code);
    return -1;
}

static void wipe_bytes(void *ptr, size_t len) {
    volatile unsigned char *bytes = (volatile unsigned char *)ptr;
    while (len--) *bytes++ = 0;
}

typedef struct {
    app_host_event_cb_t on_event;
    void *event_ctx;
    uint32_t handle; /**< reported handle when report_handle; else unused */
    bool report_handle;
} edge_sub_bridge_t;

static void on_point_event(datahub_t *hub, const pipe_msg_t *msg, void *user_ctx) {
    (void)hub;
    edge_sub_bridge_t *bridge = (edge_sub_bridge_t *)user_ctx;
    if (!bridge || !bridge->on_event || !msg || msg->type != PIPEMSG_TYPE_SCALAR) return;
    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.kind = APP_HOST_VALUE_FLOAT;
    sample.number = msg->payload.val.f;
    sample.quality = msg->quality == 1
                         ? APP_HOST_QUALITY_BAD
                         : (msg->quality == 2 ? APP_HOST_QUALITY_UNCERTAIN
                                              : APP_HOST_QUALITY_GOOD);
    sample.source_ts = msg->ts / 1000000ULL;
    bridge->on_event(bridge->event_ctx, bridge->report_handle ? bridge->handle : msg->tag_id,
                     &sample);
}

int edge_app_host_backend_subscribe(datahub_t *hub, int32_t *bridge_ids, void **bridge_ptrs,
                                    size_t bridge_cap, uint32_t handle,
                                    uint32_t subscription_tag, bool report_handle,
                                    app_host_event_cb_t on_event, void *event_ctx,
                                    int32_t *out_sub_id, char *reason, size_t reason_size) {
    if (!hub || !bridge_ids || !bridge_ptrs || !on_event || !out_sub_id) {
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    size_t slot = bridge_cap;
    for (size_t i = 0; i < bridge_cap; i++) {
        if (!bridge_ptrs[i]) {
            slot = i;
            break;
        }
    }
    if (slot == bridge_cap) return edge_app_host_backend_fail(reason, reason_size, "denied_quota");
    edge_sub_bridge_t *bridge = calloc(1, sizeof(*bridge));
    if (!bridge) return edge_app_host_backend_fail(reason, reason_size, "denied_quota");
    bridge->on_event = on_event;
    bridge->event_ctx = event_ctx;
    bridge->handle = handle;
    bridge->report_handle = report_handle;
    datahub_sub_filter_t filter = {
        .tag_id = subscription_tag,
        .tag_mask = 0,
        .domain_mask = 0,
        .device_id = 0,
        .notify_on_change_only = false,
        .deadband = 0.0,
    };
    int sub_id = datahub_subscribe_filtered(hub, &filter, on_point_event, bridge);
    if (sub_id < 1) {
        free(bridge);
        return edge_app_host_backend_fail(reason, reason_size, "denied_quota");
    }
    bridge_ids[slot] = sub_id;
    bridge_ptrs[slot] = bridge;
    *out_sub_id = sub_id;
    return 0;
}

int edge_app_host_backend_unsubscribe(datahub_t *hub, int32_t *bridge_ids, void **bridge_ptrs,
                                      size_t bridge_cap, int32_t sub_id) {
    if (!hub || !bridge_ids || !bridge_ptrs || sub_id <= 0) return -1;
    /* datahub_unsubscribe waits for in-flight callbacks; the bridge can be
     * freed only after it returns. */
    int rc = datahub_unsubscribe(hub, sub_id);
    for (size_t i = 0; i < bridge_cap; i++) {
        if (bridge_ids[i] != sub_id) continue;
        free(bridge_ptrs[i]);
        bridge_ptrs[i] = NULL;
        bridge_ids[i] = 0;
        break;
    }
    return rc == 0 ? 0 : -1;
}

int edge_app_host_backend_publish(datahub_t *hub, edge_latest_value_port_t latest_value,
                                  uint32_t handle, const app_host_sample_t *sample,
                                  char *reason, size_t reason_size) {
    if (!sample || !hub) return edge_app_host_backend_fail(reason, reason_size, "internal");
    double value = sample->kind == APP_HOST_VALUE_INTEGER
                       ? (double)sample->integer
                       : (sample->kind == APP_HOST_VALUE_BOOLEAN ? (sample->boolean ? 1.0 : 0.0)
                                                                 : sample->number);
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, handle, value, uv_hrtime());
    msg.quality = sample->quality == APP_HOST_QUALITY_BAD
                      ? 1
                      : (sample->quality == APP_HOST_QUALITY_UNCERTAIN ? 2 : 0);
    if (latest_value.write && latest_value.write(latest_value.ctx, &msg) != 0) {
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    (void)datahub_publish(hub, &msg);
    return 0;
}

int edge_app_host_backend_setting_get(sqlite_svc_t *db, const char *app_id, const char *key,
                                      char *out, size_t cap, char *reason, size_t reason_size) {
    if (!db || !key || !app_id) return edge_app_host_backend_fail(reason, reason_size, "internal");
    int rc = app_settings_value_get(db, app_id, key, out, cap, reason, reason_size);
    return rc == 1 ? 0 : -1;
}

int edge_app_host_backend_kv_get(sqlite_svc_t *db, const char *app_id, const char *key,
                                 char *out, size_t cap, char *reason, size_t reason_size) {
    if (!db || !app_id || !key || !out || cap == 0) {
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    size_t len = 0;
    int rc = app_kv_get(db, app_id, key, out, cap - 1, &len);
    if (rc != 1) {
        return edge_app_host_backend_fail(reason, reason_size, rc == 0 ? "not_found" : "internal");
    }
    if (len >= cap) return edge_app_host_backend_fail(reason, reason_size, "too_large");
    out[len] = '\0';
    return 0;
}

int edge_app_host_backend_kv_set(sqlite_svc_t *db, const char *app_id, const char *key,
                                 const char *value, char *reason, size_t reason_size) {
    if (!db || !app_id || !key || !value) {
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    return app_kv_put(db, app_id, key, value, strlen(value), reason, reason_size);
}

int edge_app_host_backend_kv_delete(sqlite_svc_t *db, const char *app_id, const char *key,
                                    char *reason, size_t reason_size) {
    if (!db || !app_id || !key || !key[0]) {
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    return app_kv_delete(db, app_id, key, reason, reason_size);
}

void edge_app_host_backend_log(void *ctx, const char *app_id, int level, const char *message) {
    (void)ctx;
    int log_level = level < 0 ? 0 : (level > 3 ? 3 : level);
    edge_log_out(NULL, LOG_CAT_CORE, log_level, "app=%s: %s", app_id ? app_id : "?",
                 message ? message : "");
}

static uint64_t clock_ms(clockid_t clock_id) {
    struct timespec ts;
    if (clock_gettime(clock_id, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

uint64_t edge_app_host_backend_now_ms(void *ctx) {
    (void)ctx;
    return clock_ms(CLOCK_MONOTONIC);
}

uint64_t edge_app_host_backend_wall_ms(void *ctx) {
    (void)ctx;
    return clock_ms(CLOCK_REALTIME);
}

int edge_app_host_backend_stream_pull(sqlite3 *db, app_stream_schema_t schema,
                                      edge_app_host_native_handle_fn native_handle,
                                      const char *app_id, const uint32_t *allowed_handles,
                                      size_t allowed_count, uint64_t after_cursor, uint32_t limit,
                                      app_host_stream_record_t *records, size_t cap,
                                      size_t *count, char *reason, size_t reason_size) {
    /* Identity mapping keeps the plain row allocation; a translating product
     * also needs the native-handle array in the same block. Allocation order
     * mirrors the product copies: quota failure leaves *count untouched, a
     * NULL db handle then fails as "invalid" with *count zeroed, exactly as
     * app_stream_sqlite_pull reported it. */
    size_t row_bytes = limit * sizeof(app_stream_sqlite_row_t);
    size_t map_offset = (row_bytes + sizeof(uint32_t) - 1) & ~(sizeof(uint32_t) - 1);
    uint8_t *block =
        calloc(1, native_handle ? map_offset + allowed_count * sizeof(uint32_t) : row_bytes);
    if (!block) return edge_app_host_backend_fail(reason, reason_size, "denied_quota");
    if (count) *count = 0;
    if (!db) {
        free(block);
        return edge_app_host_backend_fail(reason, reason_size, "invalid");
    }
    app_stream_sqlite_row_t *rows = (app_stream_sqlite_row_t *)block;
    const uint32_t *query_handles = allowed_handles;
    uint32_t *native = NULL;
    if (native_handle) {
        native = (uint32_t *)(block + map_offset);
        for (size_t i = 0; i < allowed_count; i++) {
            native[i] = native_handle(allowed_handles[i]);
        }
        query_handles = native;
    }
    size_t total = 0;
    int rc = app_stream_sqlite_pull(db, schema, query_handles, allowed_count, app_id,
                                    after_cursor, limit, rows, limit, &total, reason,
                                    reason_size);
    if (rc != 0) {
        free(block);
        return -1;
    }
    for (size_t i = 0; i < total && i < cap; i++) {
        app_host_stream_record_t *rec = &records[i];
        memset(rec, 0, sizeof(*rec));
        rec->cursor = rows[i].cursor;
        rec->handle = rows[i].handle;
        rec->ts_ms = rows[i].ts_ms;
        if (native) {
            for (size_t j = 0; j < allowed_count; j++) {
                if (native[j] != rows[i].handle) continue;
                if (allowed_handles[j] != native[j]) {
                    rec->handle = allowed_handles[j];
                    break;
                }
                rec->handle = allowed_handles[j];
            }
        }
        rec->sample.kind = APP_HOST_VALUE_FLOAT;
        rec->sample.number = rows[i].value;
        rec->sample.quality = rows[i].quality;
        rec->sample.source_ts = rows[i].source_ts;
    }
    free(block);
    *count = total < cap ? total : cap;
    return 0;
}

int edge_app_host_backend_stream_ack(sqlite3 *db, const char *app_id, uint64_t cursor,
                                     char *reason, size_t reason_size) {
    /* Wrappers pre-check a missing product ctx/db as "internal"; a NULL raw
     * handle or empty app_id reaches here and keeps the sqlite layer's
     * original "invalid" verdict. */
    if (!db || !app_id || !app_id[0]) {
        return edge_app_host_backend_fail(reason, reason_size, "invalid");
    }
    return app_stream_sqlite_ack(db, app_id, cursor, reason, reason_size);
}

int edge_app_host_backend_secret_get(sqlite_svc_t *db,
                                     const char *(*device_key_path)(void *ctx),
                                     const char *app_id, const char *key, char *out, size_t cap,
                                     char *reason, size_t reason_size) {
    if (out && cap) wipe_bytes(out, cap);
    if (!db || !app_id || !key || !out || cap == 0) {
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store = edge_secret_sqlite(db, device_key_path, NULL, &storage);
    size_t len = 0;
    edge_secret_result_t rc = edge_secret_get_for_app(&store, app_id, key, out, cap - 1, &len);
    if (rc == EDGE_SECRET_OK && len < cap) {
        out[len] = '\0';
        return 0;
    }
    wipe_bytes(out, cap);
    if (rc == EDGE_SECRET_TOO_LARGE || (rc == EDGE_SECRET_OK && len >= cap)) {
        return edge_app_host_backend_fail(reason, reason_size, "too_large");
    }
    if (rc == EDGE_SECRET_INVALID) {
        return edge_app_host_backend_fail(reason, reason_size, "not_found");
    }
    return edge_app_host_backend_fail(reason, reason_size, "internal");
}

int edge_app_host_backend_history_query(sqlite3 *db, app_stream_schema_t schema,
                                        uint32_t native_handle, const char *app_id,
                                        const char *scope, uint64_t start_ms, uint64_t end_ms,
                                        uint32_t max_rows, app_host_history_row_t *rows,
                                        size_t *count, char *reason,
                                        size_t reason_size) {
    if (!db) return edge_app_host_backend_fail(reason, reason_size, "internal");
    edge_history_row_t *history = calloc(max_rows, sizeof(*history));
    if (!history) return edge_app_host_backend_fail(reason, reason_size, "denied_quota");
    app_stream_history_source_t storage;
    edge_history_source_t source;
    app_stream_sqlite_history_source(&storage, db, schema, native_handle, &source);
    size_t found = 0;
    int rc = source.query(source.ctx, app_id, "1", scope, end_ms, max_rows, history, &found, NULL,
                          0);
    if (rc != 0) {
        free(history);
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    size_t kept = 0;
    for (size_t i = 0; i < found && kept < max_rows; i++) {
        int64_t ts = history[i].source_ts < 0 ? 0 : history[i].source_ts;
        if ((uint64_t)ts < start_ms) break;
        if ((uint64_t)ts > end_ms) continue;
        app_host_history_row_t *row = &rows[kept];
        memset(row, 0, sizeof(*row));
        row->ts_ms = (uint64_t)ts;
        row->sample.kind = APP_HOST_VALUE_FLOAT;
        row->sample.number = history[i].value;
        row->sample.quality = history[i].quality == 2
                                  ? APP_HOST_QUALITY_BAD
                                  : (history[i].quality == 1 ? APP_HOST_QUALITY_UNCERTAIN
                                                             : APP_HOST_QUALITY_GOOD);
        row->sample.source_ts = (uint64_t)ts;
        kept++;
    }
    free(history);
    *count = kept;
    return 0;
}
