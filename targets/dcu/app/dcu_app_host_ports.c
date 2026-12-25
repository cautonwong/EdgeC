/**
 * @file dcu_app_host_ports.c
 * @brief DCU backends for the shared Host ABI ports (datahub, settings, KV).
 */

#include "dcu_app_host_ports.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sqlite3.h>
#include <uv.h>

#include "app_grant_cache_sqlite.h"
#include "app_quota_sqlite.h"
#include "app_settings_sqlite.h"
#include "app_stream_sqlite.h"
#include "config_load.h"
#include "dcu_698_acl_gen.h"
#include "dcu_node.h"
#include "dcu_product_profile.h"
#include "dcu_relay_control.h"
#include "dcu_router.h"
#include "edge_log.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "edgeos/point_history.h"
#include "sqlite_service.h"

#define DCU_APP_BASE_DEFAULT (MAX_METERS * DCU_SLOTS_PER_DEVICE)

static int fail(char *reason, size_t cap, const char *code) {
    if (reason && cap) snprintf(reason, cap, "%s", code);
    return -1;
}

static void wipe_bytes(void *ptr, size_t len) {
    volatile unsigned char *bytes = (volatile unsigned char *)ptr;
    while (len--) *bytes++ = 0;
}

static void dcu_refresh_relay_tags(void *ctx) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self) return;
    self->tag_count = self->base_tag_count;
    const dcu_relay_map_t *map = self->node ? dcu_node_relay_map(self->node) : NULL;
    if (!map) return;
    for (size_t i = 0; i < map->count && self->tag_count < APP_HOST_MAX_TAGS &&
                       i < DCU_RELAY_MAP_CAPACITY;
         i++) {
        snprintf(self->relay_tag_names[i], sizeof(self->relay_tag_names[i]), "relay.0x%08x",
                 map->entries[i].relay_oad);
        self->tag_array[self->tag_count].id = map->entries[i].relay_oad;
        self->tag_array[self->tag_count].name = self->relay_tag_names[i];
        self->tag_count++;
    }
    self->product.tag_count = self->tag_count;
}

static int dcu_tag_scope(void *ctx, uint32_t handle, char *scope, size_t cap) {
    (void)ctx;
    /* Relay OADs live in the OI 8000 relay family; unmapped ones still need a
     * scope string so command.submit authz can deny explicitly. */
    if ((handle & 0xFFFFFF00u) != 0x20000400u) return -1;
    int n = snprintf(scope, cap, "relay.0x%08x", handle);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static int dcu_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    int mapped = dcu_tag_map_fn(tag_id, 0);
    if (mapped < 0) return -1;
    *dense = (uint32_t)mapped;
    return 0;
}

typedef struct {
    app_host_event_cb_t on_event;
    void *event_ctx;
} dcu_sub_bridge_t;

static void on_point_event(datahub_t *hub, const pipe_msg_t *msg, void *user_ctx) {
    (void)hub;
    dcu_sub_bridge_t *bridge = (dcu_sub_bridge_t *)user_ctx;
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
    bridge->on_event(bridge->event_ctx, msg->tag_id, &sample);
}

static int dcu_subscribe(void *ctx_v, uint32_t handle, app_host_event_cb_t on_event,
                         void *event_ctx, int32_t *out_sub_id, char *reason,
                         size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx_v;
    if (!self || !self->hub || !on_event || !out_sub_id) {
        return fail(reason, reason_size, "internal");
    }
    size_t slot = DCU_APP_HOST_SUBS;
    for (size_t i = 0; i < DCU_APP_HOST_SUBS; i++) {
        if (!self->bridge_ptrs[i]) {
            slot = i;
            break;
        }
    }
    if (slot == DCU_APP_HOST_SUBS) return fail(reason, reason_size, "denied_quota");
    dcu_sub_bridge_t *bridge = calloc(1, sizeof(*bridge));
    if (!bridge) return fail(reason, reason_size, "denied_quota");
    bridge->on_event = on_event;
    bridge->event_ctx = event_ctx;
    datahub_sub_filter_t filter = {
        .tag_id = handle,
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

static int dcu_unsubscribe(void *ctx, int32_t sub_id) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->hub || sub_id <= 0) return -1;
    int rc = datahub_unsubscribe(self->hub, sub_id);
    for (size_t i = 0; i < DCU_APP_HOST_SUBS; i++) {
        if (self->bridge_ids[i] != sub_id) continue;
        free(self->bridge_ptrs[i]);
        self->bridge_ptrs[i] = NULL;
        self->bridge_ids[i] = 0;
        break;
    }
    return rc == 0 ? 0 : -1;
}

static int dcu_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample,
                       char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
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

static int dcu_setting_get(void *ctx, const char *app_id, const char *key, char *out,
                           size_t cap, char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->db || !key || !app_id) return fail(reason, reason_size, "internal");
    int rc = app_settings_value_get(self->db, app_id, key, out, cap, reason, reason_size);
    return rc == 1 ? 0 : -1;
}

static int dcu_kv_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                      char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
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

static int dcu_kv_set(void *ctx, const char *app_id, const char *key, const char *value,
                      char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !key || !value) {
        return fail(reason, reason_size, "internal");
    }
    return app_kv_put(self->db, app_id, key, value, strlen(value), reason, reason_size);
}

static int dcu_kv_delete(void *ctx, const char *app_id, const char *key, char *reason,
                              size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !key || !key[0]) {
        return fail(reason, reason_size, "internal");
    }
    return app_kv_delete(self->db, app_id, key, reason, reason_size);
}

static void dcu_log(void *ctx, const char *app_id, int level, const char *message) {
    (void)ctx;
    int log_level = level < 0 ? 0 : (level > 3 ? 3 : level);
    edge_log_out(NULL, LOG_CAT_CORE, log_level, "app=%s: %s", app_id ? app_id : "?",
                 message ? message : "");
}

static uint64_t dcu_now_ms(void *ctx) {
    (void)ctx;
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int dcu_sample_truthy(const app_host_sample_t *sample, int *out) {
    if (sample->kind == APP_HOST_VALUE_BOOLEAN) {
        *out = sample->boolean != 0;
        return 0;
    }
    if (sample->kind == APP_HOST_VALUE_INTEGER) {
        *out = sample->integer != 0;
        return 0;
    }
    if (sample->kind == APP_HOST_VALUE_FLOAT && isfinite(sample->number)) {
        *out = sample->number != 0.0;
        return 0;
    }
    return -1;
}

static int dcu_acl_has_method(uint16_t oi, uint8_t method) {
    int idx = dcu_698_acl_find_index(oi);
    if (idx < 0) return 0;
    const acl_object_t *obj = dcu_698_acl_object_at((size_t)idx);
    if (!obj || !obj->methods) return 0;
    for (uint8_t i = 0; i < obj->n_methods; i++) {
        if (obj->methods[i] == method) return 1;
    }
    return 0;
}

static int dcu_command_submit(void *ctx, const char *app_id, uint32_t handle,
                              const app_host_sample_t *value, const char *req_id,
                              char *out_req_id, size_t out_req_cap, char *reason,
                              size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    (void)app_id;
    if (!self || !self->node || !value || !req_id || !req_id[0]) {
        return fail(reason, reason_size, "internal");
    }
    int trip = 0;
    if (dcu_sample_truthy(value, &trip) != 0) return fail(reason, reason_size, "invalid");
    uint8_t method = trip ? 129u : 131u;
    if (!dcu_acl_has_method((uint16_t)OI_REMOTE_CONTROL, method)) {
        return fail(reason, reason_size, "denied_policy");
    }
    const dcu_relay_entry_t *target = dcu_node_find_relay(self->node, handle);
    if (!target) return fail(reason, reason_size, "denied_policy");
    edge_relay_command_t command;
    if (dcu_relay_control_plan(method, handle, target->meter_addr, target->do_channel, &command) !=
        0) {
        return fail(reason, reason_size, "denied_policy");
    }
    if (dcu_node_execute_control(self->node, target->meter_addr, (uint16_t)OI_REMOTE_CONTROL, trip,
                                 NULL, NULL) != 0) {
        return fail(reason, reason_size, "denied_policy");
    }
    if (out_req_id && out_req_cap) snprintf(out_req_id, out_req_cap, "%s", req_id);
    return 0;
}

static sqlite3 *dcu_stream_db(dcu_app_host_ctx_t *self) {
    if (self && self->node) {
        dcu_storage_t *storage = dcu_node_get_storage(self->node);
        if (storage && storage->db) return storage->db;
    }
    return self && self->db ? (sqlite3 *)sqlite_svc_get_db_handle(self->db) : NULL;
}

static int dcu_stream_pull(void *ctx, const char *app_id, const uint32_t *allowed_handles,
                           size_t allowed_count, uint64_t after_cursor, uint32_t limit,
                           app_host_stream_record_t *records, size_t cap, size_t *count,
                           char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !app_id || !records || !count || cap == 0 || limit == 0 || limit > 64 ||
        limit > cap) {
        return fail(reason, reason_size, "invalid");
    }
    sqlite3 *stream_db = dcu_stream_db(self);
    if (!stream_db) return fail(reason, reason_size, "internal");
    app_stream_sqlite_row_t *rows = calloc(limit, sizeof(*rows));
    if (!rows) return fail(reason, reason_size, "denied_quota");
    size_t total = 0;
    int rc = app_stream_sqlite_pull(stream_db, APP_STREAM_SCHEMA_AUTO, allowed_handles,
                                    allowed_count, app_id, after_cursor, limit, rows, limit,
                                    &total, reason, reason_size);
    if (rc != 0) {
        free(rows);
        return -1;
    }
    for (size_t i = 0; i < total && i < cap; i++) {
        app_host_stream_record_t *rec = &records[i];
        memset(rec, 0, sizeof(*rec));
        rec->cursor = rows[i].cursor;
        rec->handle = rows[i].handle;
        rec->ts_ms = rows[i].ts_ms;
        rec->sample.kind = APP_HOST_VALUE_FLOAT;
        rec->sample.number = rows[i].value;
        rec->sample.quality = rows[i].quality;
        rec->sample.source_ts = rows[i].source_ts;
    }
    free(rows);
    *count = total < cap ? total : cap;
    return 0;
}

static int dcu_stream_ack(void *ctx, const char *app_id, uint64_t cursor, char *reason,
                          size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !app_id) return fail(reason, reason_size, "internal");
    sqlite3 *stream_db = dcu_stream_db(self);
    if (!stream_db) return fail(reason, reason_size, "internal");
    return app_stream_sqlite_ack(stream_db, app_id, cursor, reason, reason_size);
}

static const char *dcu_device_key_path(void *ctx) {
    (void)ctx;
    return dcu_config_get("EDGEC_DEVICE_KEY_PATH");
}

static int dcu_secret_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                          char *reason, size_t reason_size) {
    if (out && cap) wipe_bytes(out, cap);
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->db || !app_id || !key || !out || cap == 0) {
        return fail(reason, reason_size, "internal");
    }
    edge_secret_sqlite_storage_t storage;
    edge_secret_store_t store = edge_secret_sqlite(self->db, dcu_device_key_path, NULL, &storage);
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

static uint64_t dcu_wall_ms(void *ctx) {
    (void)ctx;
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int dcu_alarm_raise(void *ctx, const char *source, const char *code, const char *severity,
                           const char *detail, char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->node) return fail(reason, reason_size, "not_supported");
    if (!source || !source[0] || !code || !code[0] || !severity || !severity[0]) {
        return fail(reason, reason_size, "invalid");
    }
    int rc = dcu_node_app_alarm_raise(self->node, source, code, severity, detail ? detail : "",
                                      dcu_wall_ms(ctx));
    if (rc == DCU_APP_ALARM_ERR_QUOTA) return fail(reason, reason_size, "denied_quota");
    if (rc != 0) return fail(reason, reason_size, "invalid");
    return 0;
}

static int dcu_alarm_clear(void *ctx, const char *source, const char *code, char *reason,
                           size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->node) return fail(reason, reason_size, "not_supported");
    if (!source || !source[0] || !code || !code[0]) return fail(reason, reason_size, "invalid");
    if (dcu_node_app_alarm_clear(self->node, source, code, dcu_wall_ms(ctx)) != 0) {
        return fail(reason, reason_size, "invalid");
    }
    return 0;
}

static int dcu_history_query(void *ctx, const char *app_id, uint32_t handle, const char *scope,
                             uint64_t start_ms, uint64_t end_ms, uint32_t max_rows,
                             app_host_history_row_t *rows, size_t cap, size_t *count, char *reason,
                             size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (count) *count = 0;
    if (!self || !app_id || !scope || !rows || !count || max_rows == 0 || max_rows > 500 ||
        cap < max_rows || end_ms < start_ms) {
        return fail(reason, reason_size, "invalid");
    }
    sqlite3 *db = dcu_stream_db(self);
    if (!db) return fail(reason, reason_size, "internal");
    edge_history_row_t *history = calloc(max_rows, sizeof(*history));
    if (!history) return fail(reason, reason_size, "denied_quota");
    app_stream_history_source_t storage;
    edge_history_source_t source;
    app_stream_sqlite_history_source(&storage, db, APP_STREAM_SCHEMA_AUTO, handle, &source);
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

void dcu_app_host_product_init(dcu_app_host_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->app_base == 0) ctx->app_base = DCU_APP_BASE_DEFAULT;

    /* The three v1 aggregate points resolve through the static product
     * profile; the tag table maps their native OAD to the dense store row. */
    static const struct {
        uint32_t native_id;
        const char *name;
    } kProductTags[] = {
        {0x20010200u, "product.dcu.area.voltage.min"},
        {0x20010201u, "product.dcu.area.voltage.avg"},
        {0x20010202u, "product.dcu.area.voltage.max"},
    };
    ctx->tag_count = 0;
    for (size_t i = 0; i < sizeof(kProductTags) / sizeof(kProductTags[0]) &&
                       ctx->tag_count < APP_HOST_MAX_TAGS;
         i++) {
        ctx->tag_array[ctx->tag_count].id = kProductTags[i].native_id;
        ctx->tag_array[ctx->tag_count].name = kProductTags[i].name;
        ctx->tag_count++;
    }
    ctx->base_tag_count = ctx->tag_count;

    ctx->product = (app_host_product_ports_t){
        .ctx = ctx,
        .profile = &dcu_product_profile_v1,
        .app_base = ctx->app_base,
        .store = ctx->store,
        .tags = ctx->tag_array,
        .tag_count = ctx->tag_count,
        .tag_map = dcu_tag_map,
        .refresh_tags = dcu_refresh_relay_tags,
        .tag_scope = dcu_tag_scope,
        .subscribe = dcu_subscribe,
        .unsubscribe = dcu_unsubscribe,
        .publish = dcu_publish,
        .setting_get = dcu_setting_get,
        .kv_get = dcu_kv_get,
        .kv_set = dcu_kv_set,
        .kv_delete = dcu_kv_delete,
        .log = dcu_log,
        .now_ms = dcu_now_ms,
        .command_submit = dcu_command_submit,
        .stream_pull = dcu_stream_pull,
        .stream_ack = dcu_stream_ack,
        .secret_get = dcu_secret_get,
        .alarm_raise = dcu_alarm_raise,
        .alarm_clear = dcu_alarm_clear,
        .history_query = dcu_history_query,
        .wall_ms = dcu_wall_ms,
    };
    dcu_refresh_relay_tags(ctx);
}

void dcu_app_host_ports_init(app_host_ports_t *ports, dcu_app_host_ctx_t *ctx) {
    if (!ports || !ctx) return;
    memset(ports, 0, sizeof(*ports));
    dcu_app_host_product_init(ctx);
    ctx->shared = (app_host_product_ctx_t){
        .app_id = ctx->app_id,
        .product = &ctx->product,
        .grants = ctx->grants,
    };
    app_host_product_ports_init(ports, &ctx->shared);
}
