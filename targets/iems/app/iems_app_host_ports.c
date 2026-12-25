/**
 * @file iems_app_host_ports.c
 * @brief IEMS backends for the shared Host ABI ports (datahub, settings, KV).
 */

#include "iems_app_host_ports.h"

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <uv.h>

#include "app_grant_cache_sqlite.h"
#include "app_quota_sqlite.h"
#include "app_settings_sqlite.h"
#include "app_stream_sqlite.h"
#include "config_load.h"
#include "edge_log.h"
#include "edge_secret_sqlite.h"
#include "edge_time_trust.h"
#include "edgeos/app_secret.h"
#include "edgeos/point_history.h"
#include "iems_driver_adapter.h"
#include "iems_node.h"
#include "iems_point_model.h"
#include "iems_product_profile.h"
#include "sqlite_service.h"
#include "iems_task_loader.h"

#define IEMS_APP_BASE_DEFAULT 131072u

static int fail(char *reason, size_t cap, const char *code) {
    if (reason && cap) snprintf(reason, cap, "%s", code);
    return -1;
}

static void wipe_bytes(void *ptr, size_t len) {
    volatile unsigned char *bytes = (volatile unsigned char *)ptr;
    while (len--) *bytes++ = 0;
}

static int iems_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    uint32_t product_tag = 0;
    if (iems_product_native_tag((uint16_t)IEMS_NATIVE_KIND_REGISTER, tag_id, &product_tag) == 0) {
        tag_id = product_tag;
    }
    int mapped = iems_tag_map_fn(tag_id, 0);
    if (mapped < 0) return -1;
    *dense = (uint32_t)mapped;
    return 0;
}

static int iems_tag_id_by_name(void *ctx, const char *name, uint32_t *id) {
    (void)ctx;
    return iems_point_lookup_name(name, id) == 0 ? 0 : -1;
}

typedef struct {
    app_host_event_cb_t on_event;
    void *event_ctx;
    uint32_t handle; /**< handle the app resolved; product points map back from their tag */
} iems_sub_bridge_t;

static void on_point_event(datahub_t *hub, const pipe_msg_t *msg, void *user_ctx) {
    (void)hub;
    iems_sub_bridge_t *bridge = (iems_sub_bridge_t *)user_ctx;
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
    bridge->on_event(bridge->event_ctx, bridge->handle, &sample);
}

static int iems_subscribe(void *ctx_v, uint32_t handle, app_host_event_cb_t on_event,
                          void *event_ctx, int32_t *out_sub_id, char *reason,
                          size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx_v;
    if (!self || !self->hub || !on_event || !out_sub_id) {
        return fail(reason, reason_size, "internal");
    }
    size_t slot = IEMS_MAX_POINT_SUBSCRIPTIONS;
    for (size_t i = 0; i < IEMS_MAX_POINT_SUBSCRIPTIONS; i++) {
        if (!self->bridge_ptrs[i]) {
            slot = i;
            break;
        }
    }
    if (slot == IEMS_MAX_POINT_SUBSCRIPTIONS) return fail(reason, reason_size, "denied_quota");

    iems_sub_bridge_t *bridge = calloc(1, sizeof(*bridge));
    if (!bridge) return fail(reason, reason_size, "denied_quota");
    bridge->on_event = on_event;
    bridge->event_ctx = event_ctx;
    bridge->handle = handle;

    uint32_t subscription_tag = handle;
    uint32_t product_tag = 0;
    if (iems_product_native_tag((uint16_t)IEMS_NATIVE_KIND_REGISTER, handle, &product_tag) == 0) {
        subscription_tag = product_tag;
    }

    datahub_sub_filter_t filter = {
        .tag_id = subscription_tag,
        .tag_mask = 0,
        .domain_mask = 0,
        .device_id = 0,
        .notify_on_change_only = false,
        .deadband = 0.0,
    };
    int sub_id = datahub_subscribe_filtered(self->hub, &filter, on_point_event, bridge);
    if (sub_id < 1) {
        free(bridge);
        return fail(reason, reason_size, "denied_quota");
    }
    self->bridge_ids[slot] = sub_id;
    self->bridge_ptrs[slot] = bridge;
    *out_sub_id = sub_id;
    return 0;
}

static int iems_unsubscribe(void *ctx, int32_t sub_id) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->hub || sub_id <= 0) return -1;
    /* datahub_unsubscribe waits for in-flight callbacks; the bridge can be
     * freed only after it returns. */
    int rc = datahub_unsubscribe(self->hub, sub_id);
    for (size_t i = 0; i < IEMS_MAX_POINT_SUBSCRIPTIONS; i++) {
        if (self->bridge_ids[i] != sub_id) continue;
        free(self->bridge_ptrs[i]);
        self->bridge_ptrs[i] = NULL;
        self->bridge_ids[i] = 0;
        break;
    }
    return rc == 0 ? 0 : -1;
}

static int iems_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample,
                        char *reason, size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !sample || !self->hub) return fail(reason, reason_size, "internal");
    double value = sample->kind == APP_HOST_VALUE_INTEGER
                       ? (double)sample->integer
                       : (sample->kind == APP_HOST_VALUE_BOOLEAN ? (sample->boolean ? 1.0 : 0.0)
                                                                 : sample->number);
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, handle, value, uv_hrtime());
    msg.quality = sample->quality == APP_HOST_QUALITY_BAD
                      ? 1
                      : (sample->quality == APP_HOST_QUALITY_UNCERTAIN ? 2 : 0);
    if (self->latest_value.write &&
        self->latest_value.write(self->latest_value.ctx, &msg) != 0) {
        return fail(reason, reason_size, "internal");
    }
    (void)datahub_publish(self->hub, &msg);
    return 0;
}

static int iems_setting_get(void *ctx, const char *app_id, const char *key, char *out,
                            size_t cap, char *reason, size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->db || !key || !app_id) return fail(reason, reason_size, "internal");
    int rc = app_settings_value_get(self->db, app_id, key, out, cap, reason, reason_size);
    return rc == 1 ? 0 : -1;
}

static int iems_kv_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                       char *reason, size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !key || !out || cap == 0) {
        return fail(reason, reason_size, "internal");
    }
    size_t len = 0;
    int rc = app_kv_get(self->db, app_id, key, out, cap - 1, &len);
    if (rc != 1) return fail(reason, reason_size, rc == 0 ? "not_found" : "internal");
    if (len >= cap) return fail(reason, reason_size, "too_large");
    out[len] = '\0';
    return 0;
}

static int iems_kv_set(void *ctx, const char *app_id, const char *key, const char *value,
                       char *reason, size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !key || !value) {
        return fail(reason, reason_size, "internal");
    }
    return app_kv_put(self->db, app_id, key, value, strlen(value), reason, reason_size);
}

static int iems_kv_delete(void *ctx, const char *app_id, const char *key, char *reason,
                              size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !key || !key[0]) {
        return fail(reason, reason_size, "internal");
    }
    return app_kv_delete(self->db, app_id, key, reason, reason_size);
}

static void iems_log(void *ctx, const char *app_id, int level, const char *message) {
    (void)ctx;
    int log_level = level < 0 ? 0 : (level > 3 ? 3 : level);
    edge_log_out(NULL, LOG_CAT_CORE, log_level, "app=%s: %s", app_id ? app_id : "?",
                 message ? message : "");
}

static uint64_t iems_now_ms(void *ctx) {
    (void)ctx;
    return iems_app_host_now_ms();
}

static int iems_history_append(void *ctx, const char *app_id, const char *point_name,
                               const char *contract_version, int64_t source_ts, uint64_t seq,
                               double value, uint8_t quality) {
    return app_point_history_append((app_point_history_port_t *)ctx, app_id, point_name,
                                    contract_version, source_ts, seq, value, quality);
}

static int iems_sample_double(const app_host_sample_t *sample, double *out) {
    if (sample->kind == APP_HOST_VALUE_FLOAT) {
        *out = sample->number;
        return 0;
    }
    if (sample->kind == APP_HOST_VALUE_INTEGER) {
        *out = (double)sample->integer;
        return 0;
    }
    if (sample->kind == APP_HOST_VALUE_BOOLEAN) {
        *out = sample->boolean ? 1.0 : 0.0;
        return 0;
    }
    return -1;
}

static int iems_command_submit(void *ctx, const char *app_id, uint32_t handle,
                               const app_host_sample_t *value, const char *req_id,
                               char *out_req_id, size_t out_req_id_cap, char *reason,
                               size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    (void)app_id;
    if (!self || !self->node || !self->db || !value || !req_id || !req_id[0]) {
        return fail(reason, reason_size, "internal");
    }
    double target = 0.0;
    if (iems_sample_double(value, &target) != 0) return fail(reason, reason_size, "invalid");
    uint32_t tag_id = handle;
    uint32_t mapped = 0;
    if (iems_product_native_tag((uint16_t)IEMS_NATIVE_KIND_REGISTER, handle, &mapped) == 0) {
        tag_id = mapped;
    }
    iems_device_route_t route;
    memset(&route, 0, sizeof(route));
    if (iems_poll_task_route(self->db, tag_id, &route) != 0) {
        return fail(reason, reason_size, "denied_policy");
    }
    if (iems_node_submit_app_command(self->node, route.bus_id, route.slave_id, route.device_id,
                                     tag_id, target, route.protocol) != 0) {
        return fail(reason, reason_size, "denied_policy");
    }
    if (out_req_id && out_req_id_cap) snprintf(out_req_id, out_req_id_cap, "%s", req_id);
    return 0;
}

static uint32_t iems_stream_native_handle(uint32_t handle) {
    uint32_t native = 0;
    if (iems_product_native_tag((uint16_t)IEMS_NATIVE_KIND_REGISTER, handle, &native) == 0) {
        return native;
    }
    return handle;
}

static int iems_stream_pull(void *ctx, const char *app_id, const uint32_t *allowed_handles,
                            size_t allowed_count, uint64_t after_cursor, uint32_t limit,
                            app_host_stream_record_t *records, size_t cap, size_t *count,
                            char *reason, size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !records || !count || cap == 0 || limit == 0 ||
        limit > 64 || limit > cap || !allowed_handles || allowed_count == 0) {
        return fail(reason, reason_size, "invalid");
    }
    size_t row_bytes = limit * sizeof(app_stream_sqlite_row_t);
    size_t map_offset = (row_bytes + sizeof(uint32_t) - 1) & ~(sizeof(uint32_t) - 1);
    uint8_t *block = calloc(1, map_offset + allowed_count * sizeof(uint32_t));
    if (!block) return fail(reason, reason_size, "denied_quota");
    app_stream_sqlite_row_t *rows = (app_stream_sqlite_row_t *)block;
    uint32_t *native = (uint32_t *)(block + map_offset);
    for (size_t i = 0; i < allowed_count; i++) {
        native[i] = iems_stream_native_handle(allowed_handles[i]);
    }
    size_t total = 0;
    int rc = app_stream_sqlite_pull((sqlite3 *)sqlite_svc_get_db_handle(self->db),
                                    APP_STREAM_SCHEMA_SNF, native, allowed_count, app_id,
                                    after_cursor, limit, rows, limit, &total, reason, reason_size);
    if (rc != 0) {
        free(block);
        return -1;
    }
    for (size_t i = 0; i < total && i < cap; i++) {
        app_host_stream_record_t *rec = &records[i];
        memset(rec, 0, sizeof(*rec));
        rec->cursor = rows[i].cursor;
        rec->ts_ms = rows[i].ts_ms;
        rec->handle = rows[i].handle;
        for (size_t j = 0; j < allowed_count; j++) {
            if (native[j] != rows[i].handle) continue;
            if (allowed_handles[j] != native[j]) {
                rec->handle = allowed_handles[j];
                break;
            }
            rec->handle = allowed_handles[j];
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

static int iems_stream_ack(void *ctx, const char *app_id, uint64_t cursor, char *reason,
                           size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id) return fail(reason, reason_size, "internal");
    return app_stream_sqlite_ack((sqlite3 *)sqlite_svc_get_db_handle(self->db), app_id, cursor,
                                 reason, reason_size);
}

static const char *iems_device_key_path(void *ctx) {
    (void)ctx;
    return iems_config_get("EDGEC_DEVICE_KEY_PATH");
}

static int iems_secret_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                           char *reason, size_t reason_size) {
    if (out && cap) wipe_bytes(out, cap);
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !key || !out || cap == 0) {
        return fail(reason, reason_size, "internal");
    }
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store = edge_secret_sqlite(self->db, iems_device_key_path, NULL, &storage);
    size_t len = 0;
    edge_secret_result_t rc =
        edge_secret_get_for_app(&store, app_id, key, out, cap - 1, &len);
    if (rc == EDGE_SECRET_OK && len < cap) {
        out[len] = '\0';
        return 0;
    }
    wipe_bytes(out, cap);
    if (rc == EDGE_SECRET_TOO_LARGE || (rc == EDGE_SECRET_OK && len >= cap)) {
        return fail(reason, reason_size, "too_large");
    }
    if (rc == EDGE_SECRET_INVALID) return fail(reason, reason_size, "not_found");
    return fail(reason, reason_size, "internal");
}

static uint64_t iems_wall_ms(void *ctx) {
    (void)ctx;
    return edge_time_now_wall_ms();
}

static uint32_t iems_alarm_code_for(const char *code) {
    uint32_t value = 0;
    int numeric = code && code[0] != '\0';
    for (const char *p = code ? code : ""; *p; p++) {
        if (*p < '0' || *p > '9') {
            numeric = 0;
            break;
        }
        unsigned digit = (unsigned)(*p - '0');
        if (value > (UINT32_MAX - digit) / 10u) {
            numeric = 0;
            break;
        }
        value = value * 10u + digit;
    }
    if (numeric) return value;
    uint32_t hash = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)(code ? code : ""); *p; p++) {
        hash ^= (uint32_t)*p;
        hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

#define IEMS_APP_ALARM_MAX_ACTIVE 8u

static int iems_alarm_raise(void *ctx, const char *source, const char *code, const char *severity,
                            const char *detail, char *reason, size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->alarm_store) return fail(reason, reason_size, "not_supported");
    if (!source || !source[0] || !code || !code[0] || !severity || !severity[0]) {
        return fail(reason, reason_size, "invalid");
    }
    uint32_t code_num = iems_alarm_code_for(code);
    int active = 0;
    if (iems_alarm_store_code_active(self->alarm_store, source, code_num, &active) !=
        IEMS_ALARM_STORE_OK) {
        return fail(reason, reason_size, "internal");
    }
    if (!active) {
        uint32_t count = 0;
        if (iems_alarm_store_active_count_source(self->alarm_store, source, &count) !=
            IEMS_ALARM_STORE_OK) {
            return fail(reason, reason_size, "internal");
        }
        if (count >= IEMS_APP_ALARM_MAX_ACTIVE) {
            return fail(reason, reason_size, "denied_quota");
        }
    }
    char message[IEMS_ALARM_MGMT_MESSAGE_MAX];
    if (detail && detail[0]) {
        snprintf(message, sizeof(message), "code=%s %s", code, detail);
    } else {
        snprintf(message, sizeof(message), "code=%s", code);
    }
    int rc = iems_alarm_store_raise(self->alarm_store, source, code_num, severity, message,
                                    (int64_t)edge_time_now_wall_ms());
    if (rc == IEMS_ALARM_STORE_OK) return 0;
    return fail(reason, reason_size, rc == IEMS_ALARM_STORE_INVALID ? "invalid" : "internal");
}

static int iems_alarm_clear(void *ctx, const char *source, const char *code, char *reason,
                            size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (!self || !self->alarm_store) return fail(reason, reason_size, "not_supported");
    if (!source || !source[0] || !code || !code[0]) {
        return fail(reason, reason_size, "invalid");
    }
    int rc = iems_alarm_store_recover(self->alarm_store, source, iems_alarm_code_for(code),
                                      (int64_t)edge_time_now_wall_ms());
    if (rc == IEMS_ALARM_STORE_OK) return 0;
    return fail(reason, reason_size, rc == IEMS_ALARM_STORE_INVALID ? "invalid" : "internal");
}

static int iems_history_query(void *ctx, const char *app_id, uint32_t handle, const char *scope,
                              uint64_t start_ms, uint64_t end_ms, uint32_t max_rows,
                              app_host_history_row_t *rows, size_t cap, size_t *count,
                              char *reason, size_t reason_size) {
    iems_app_host_ctx_t *self = (iems_app_host_ctx_t *)ctx;
    if (count) *count = 0;
    if (!self || !self->db || !app_id || !scope || !rows || !count || max_rows == 0 ||
        max_rows > 500 || cap < max_rows || end_ms < start_ms) {
        return fail(reason, reason_size, "invalid");
    }
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(self->db);
    if (!db) return fail(reason, reason_size, "internal");
    edge_history_row_t *history = calloc(max_rows, sizeof(*history));
    if (!history) return fail(reason, reason_size, "denied_quota");
    app_stream_history_source_t storage;
    edge_history_source_t source;
    app_stream_sqlite_history_source(&storage, db, APP_STREAM_SCHEMA_SNF,
                                     iems_stream_native_handle(handle), &source);
    size_t found = 0;
    int rc = source.query(source.ctx, app_id, "1", scope, end_ms, max_rows, history, &found, NULL,
                          0);
    if (rc != 0) {
        free(history);
        return fail(reason, reason_size, "internal");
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

uint64_t iems_app_host_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

int iems_app_host_ports_refresh(iems_app_host_ctx_t *ctx) {
    if (!ctx || !ctx->grants || !ctx->db) return -1;
    return app_grant_cache_sqlite_load(ctx->db, ctx->grants);
}

void iems_app_host_product_init(iems_app_host_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->app_base == 0) ctx->app_base = IEMS_APP_BASE_DEFAULT;
    ctx->tag_count = 0;
    for (uint32_t i = 0; i < ctx->product_tag_count && ctx->tag_count < APP_HOST_MAX_TAGS; i++) {
        if (!ctx->product_tags[i].name) continue;
        ctx->tag_array[ctx->tag_count].id = ctx->product_tags[i].id;
        ctx->tag_array[ctx->tag_count].name = ctx->product_tags[i].name;
        ctx->tag_count++;
    }
    /* Profile points are addressed in app manifests by their full product
     * name; the tag id is the profile native id the resolver returns. */
    static const struct {
        uint32_t id;
        const char *name;
    } kProductTags[] = {
        {40001u, "product.iems.area.voltage.avg"},
        {40002u, "product.iems.area.power.avg"},
        {40003u, "product.iems.bms.soc.avg"},
    };
    for (size_t i = 0; i < sizeof(kProductTags) / sizeof(kProductTags[0]) &&
                       ctx->tag_count < APP_HOST_MAX_TAGS;
         i++) {
        ctx->tag_array[ctx->tag_count].id = kProductTags[i].id;
        ctx->tag_array[ctx->tag_count].name = kProductTags[i].name;
        ctx->tag_count++;
    }
    ctx->product = (app_host_product_ports_t){
        .ctx = ctx,
        .profile = &iems_product_profile_v1,
        .app_base = ctx->app_base,
        .store = ctx->store,
        .tags = ctx->tag_array,
        .tag_count = ctx->tag_count,
        .tag_map = iems_tag_map,
        .tag_id_by_name = iems_tag_id_by_name,
        .subscribe = iems_subscribe,
        .unsubscribe = iems_unsubscribe,
        .publish = iems_publish,
        .setting_get = iems_setting_get,
        .kv_get = iems_kv_get,
        .kv_set = iems_kv_set,
        .kv_delete = iems_kv_delete,
        .log = iems_log,
        .now_ms = iems_now_ms,
        .command_submit = iems_command_submit,
        .stream_pull = iems_stream_pull,
        .stream_ack = iems_stream_ack,
        .secret_get = iems_secret_get,
        .alarm_raise = iems_alarm_raise,
        .alarm_clear = iems_alarm_clear,
        .history_query = iems_history_query,
        .wall_ms = iems_wall_ms,
    };
    if (ctx->point_history) {
        ctx->product.history.ctx = ctx->point_history;
        ctx->product.history.append = iems_history_append;
    }
}

void iems_app_host_ports_init(app_host_ports_t *ports, iems_app_host_ctx_t *ctx) {
    if (!ports || !ctx) return;
    memset(ports, 0, sizeof(*ports));
    if (!ctx->grants) {
        ctx->grants = calloc(1, app_grant_cache_storage_size());
        if (!ctx->grants) return;
        if (!app_grant_cache_init_in(ctx->grants, app_grant_cache_storage_size())) return;
    }
    if (ctx->app_base == 0) ctx->app_base = IEMS_APP_BASE_DEFAULT;
    iems_app_host_product_init(ctx);
    ctx->shared = (app_host_product_ctx_t){
        .app_id = ctx->app_id,
        .product = &ctx->product,
        .grants = ctx->grants,
    };
    app_host_product_ports_init(ports, &ctx->shared);
    /* Warm the snapshot once; hosts refresh after every committed mutation. */
    if (ctx->db) (void)iems_app_host_ports_refresh(ctx);
}
