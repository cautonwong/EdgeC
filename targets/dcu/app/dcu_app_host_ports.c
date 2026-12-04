/**
 * @file dcu_app_host_ports.c
 * @brief DCU backends for the shared Host ABI ports (datahub, settings, KV).
 */

#include "dcu_app_host_ports.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <uv.h>

#include "app_grant_cache_sqlite.h"
#include "app_quota_sqlite.h"
#include "app_settings_sqlite.h"
#include "dcu_product_profile.h"
#include "dcu_router.h"
#include "edge_log.h"

#define DCU_APP_BASE_DEFAULT (MAX_METERS * DCU_SLOTS_PER_DEVICE)

static int fail(char *reason, size_t cap, const char *code) {
    if (reason && cap) snprintf(reason, cap, "%s", code);
    return -1;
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
    if (!self || !self->db || !app_id || !key || cap == 0) {
        return fail(reason, reason_size, "internal");
    }
    size_t len = 0;
    int rc = app_kv_get(self->db, app_id, key, out, cap - 1, &len);
    if (rc != 1) return fail(reason, reason_size, rc == 0 ? "not_found" : "internal");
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

    ctx->product = (app_host_product_ports_t){
        .ctx = ctx,
        .profile = &dcu_product_profile_v1,
        .app_base = ctx->app_base,
        .store = ctx->store,
        .tags = ctx->tag_array,
        .tag_count = ctx->tag_count,
        .tag_map = dcu_tag_map,
        .subscribe = dcu_subscribe,
        .unsubscribe = dcu_unsubscribe,
        .publish = dcu_publish,
        .setting_get = dcu_setting_get,
        .kv_get = dcu_kv_get,
        .kv_set = dcu_kv_set,
        .log = dcu_log,
        .now_ms = dcu_now_ms,
    };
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
