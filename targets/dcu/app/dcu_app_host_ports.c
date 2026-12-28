/**
 * @file dcu_app_host_ports.c
 * @brief DCU backends for the shared Host ABI ports (datahub, settings, KV).
 */

#include "dcu_app_host_ports.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sqlite3.h>

#include "app_stream_sqlite.h"
#include "config_load.h"
#include "dcu_698_acl_gen.h"
#include "dcu_node.h"
#include "dcu_product_profile.h"
#include "dcu_relay_control.h"
#include "dcu_router.h"
#include "edge_app_host_backend.h"
#include "sqlite_service.h"

#define DCU_APP_BASE_DEFAULT (MAX_METERS * DCU_SLOTS_PER_DEVICE)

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

/* Thin product wrappers over the shared backend skeleton
 * (targets/common/product_skeleton): they bind this product's ctx and
 * validation order; the mechanics live in edge_app_host_backend.c. */

static int dcu_subscribe(void *ctx_v, uint32_t handle, app_host_event_cb_t on_event,
                         void *event_ctx, int32_t *out_sub_id, char *reason,
                         size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx_v;
    if (!self) return edge_app_host_backend_fail(reason, reason_size, "internal");
    return edge_app_host_backend_subscribe(self->hub, self->bridge_ids, self->bridge_ptrs,
                                           DCU_APP_HOST_SUBS, handle, handle, false, on_event,
                                           event_ctx, out_sub_id, reason, reason_size);
}

static int dcu_unsubscribe(void *ctx, int32_t sub_id) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self) return -1;
    return edge_app_host_backend_unsubscribe(self->hub, self->bridge_ids, self->bridge_ptrs,
                                             DCU_APP_HOST_SUBS, sub_id);
}

static int dcu_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample,
                       char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self) return edge_app_host_backend_fail(reason, reason_size, "internal");
    return edge_app_host_backend_publish(self->hub, self->latest_value, handle, sample, reason,
                                         reason_size);
}

static int dcu_setting_get(void *ctx, const char *app_id, const char *key, char *out,
                           size_t cap, char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    return edge_app_host_backend_setting_get(self ? self->db : NULL, app_id, key, out, cap,
                                             reason, reason_size);
}

static int dcu_kv_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                      char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    return edge_app_host_backend_kv_get(self ? self->db : NULL, app_id, key, out, cap, reason,
                                        reason_size);
}

static int dcu_kv_set(void *ctx, const char *app_id, const char *key, const char *value,
                      char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    return edge_app_host_backend_kv_set(self ? self->db : NULL, app_id, key, value, reason,
                                        reason_size);
}

static int dcu_kv_delete(void *ctx, const char *app_id, const char *key, char *reason,
                         size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    return edge_app_host_backend_kv_delete(self ? self->db : NULL, app_id, key, reason,
                                           reason_size);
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
        return edge_app_host_backend_fail(reason, reason_size, "internal");
    }
    int trip = 0;
    if (dcu_sample_truthy(value, &trip) != 0) return edge_app_host_backend_fail(reason, reason_size,
        "invalid");
    uint8_t method = trip ? 129u : 131u;
    if (!dcu_acl_has_method((uint16_t)OI_REMOTE_CONTROL, method)) {
        return edge_app_host_backend_fail(reason, reason_size, "denied_policy");
    }
    const dcu_relay_entry_t *target = dcu_node_find_relay(self->node, handle);
    if (!target) return edge_app_host_backend_fail(reason, reason_size, "denied_policy");
    edge_relay_command_t command;
    if (dcu_relay_control_plan(method, handle, target->meter_addr, target->do_channel, &command) !=
        0) {
        return edge_app_host_backend_fail(reason, reason_size, "denied_policy");
    }
    if (dcu_node_execute_control(self->node, target->meter_addr, (uint16_t)OI_REMOTE_CONTROL, trip,
                                 NULL, NULL) != 0) {
        return edge_app_host_backend_fail(reason, reason_size, "denied_policy");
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
        return edge_app_host_backend_fail(reason, reason_size, "invalid");
    }
    sqlite3 *stream_db = dcu_stream_db(self);
    if (!stream_db) return edge_app_host_backend_fail(reason, reason_size, "internal");
    return edge_app_host_backend_stream_pull(stream_db, APP_STREAM_SCHEMA_AUTO, NULL, app_id,
                                             allowed_handles, allowed_count, after_cursor, limit,
                                             records, cap, count, reason, reason_size);
}

static int dcu_stream_ack(void *ctx, const char *app_id, uint64_t cursor, char *reason,
                          size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !app_id) return edge_app_host_backend_fail(reason, reason_size, "internal");
    sqlite3 *stream_db = dcu_stream_db(self);
    if (!stream_db) return edge_app_host_backend_fail(reason, reason_size, "internal");
    return edge_app_host_backend_stream_ack(stream_db, app_id, cursor, reason, reason_size);
}

static const char *dcu_device_key_path(void *ctx) {
    (void)ctx;
    return dcu_config_get("EDGEC_DEVICE_KEY_PATH");
}

static int dcu_secret_get(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                          char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    return edge_app_host_backend_secret_get(self ? self->db : NULL, dcu_device_key_path, app_id,
                                            key, out, cap, reason, reason_size);
}

static int dcu_alarm_raise(void *ctx, const char *source, const char *code, const char *severity,
                           const char *detail, char *reason, size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->node) return edge_app_host_backend_fail(reason, reason_size,
        "not_supported");
    if (!source || !source[0] || !code || !code[0] || !severity || !severity[0]) {
        return edge_app_host_backend_fail(reason, reason_size, "invalid");
    }
    int rc = dcu_node_app_alarm_raise(self->node, source, code, severity, detail ? detail : "",
                                      edge_app_host_backend_wall_ms(ctx));
    if (rc == DCU_APP_ALARM_ERR_QUOTA) return edge_app_host_backend_fail(reason, reason_size,
        "denied_quota");
    if (rc != 0) return edge_app_host_backend_fail(reason, reason_size, "invalid");
    return 0;
}

static int dcu_alarm_clear(void *ctx, const char *source, const char *code, char *reason,
                           size_t reason_size) {
    dcu_app_host_ctx_t *self = (dcu_app_host_ctx_t *)ctx;
    if (!self || !self->node) return edge_app_host_backend_fail(reason, reason_size,
        "not_supported");
    if (!source || !source[0] || !code || !code[0]) {
        return edge_app_host_backend_fail(reason, reason_size, "invalid");
    }
    if (dcu_node_app_alarm_clear(self->node, source, code, edge_app_host_backend_wall_ms(ctx)) !=
        0) {
        return edge_app_host_backend_fail(reason, reason_size, "invalid");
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
        return edge_app_host_backend_fail(reason, reason_size, "invalid");
    }
    sqlite3 *db = dcu_stream_db(self);
    if (!db) return edge_app_host_backend_fail(reason, reason_size, "internal");
    return edge_app_host_backend_history_query(db, APP_STREAM_SCHEMA_AUTO, handle, app_id, scope,
                                               start_ms, end_ms, max_rows, rows, count, reason,
                                               reason_size);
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
        .log = edge_app_host_backend_log,
        .now_ms = edge_app_host_backend_now_ms,
        .command_submit = dcu_command_submit,
        .stream_pull = dcu_stream_pull,
        .stream_ack = dcu_stream_ack,
        .secret_get = dcu_secret_get,
        .alarm_raise = dcu_alarm_raise,
        .alarm_clear = dcu_alarm_clear,
        .history_query = dcu_history_query,
        .wall_ms = edge_app_host_backend_wall_ms,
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
