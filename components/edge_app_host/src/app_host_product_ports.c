/**
 * @file app_host_product_ports.c
 * @brief Shared product-independent Host ABI v1 ports (IEMS + DCU).
 *
 * Hot path rule: point_read/point_publish/allow resolve owner, name and grant
 * from the in-memory app_grant_cache only. No SQLite call is made here.
 */

#include "app_host_product_ports.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "point_store.h"

static uint64_t host_now_ms(void *ctx_v);

static int fail(char *reason, size_t cap, const char *code) {
    if (reason && cap) snprintf(reason, cap, "%s", code);
    return -1;
}

static int64_t wall_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

/* Host sample quality order differs from the history/domain order. */
static uint8_t history_quality(uint8_t quality) {
    if (quality == APP_HOST_QUALITY_BAD) return 2;
    return quality == APP_HOST_QUALITY_UNCERTAIN ? 1 : 0;
}

/* Queue the published sample for a latest+history point; never runs SQL. */
static void write_history(app_host_product_ctx_t *ctx, uint32_t slot,
                          const app_host_sample_t *sample, const char *name) {
    const app_host_point_history_port_t *history = &ctx->product->history;
    if (!history->append) return;
    uint16_t contract_version = 0;
    uint8_t retention = 0;
    if (!app_grant_cache_point_meta(ctx->grants, slot, &contract_version, &retention) ||
        retention != APP_POINT_LATEST_HISTORY) {
        return;
    }
    char version[8];
    snprintf(version, sizeof(version), "%u", (unsigned)contract_version);
    double value = sample->kind == APP_HOST_VALUE_INTEGER
                       ? (double)sample->integer
                       : (sample->kind == APP_HOST_VALUE_BOOLEAN ? (sample->boolean ? 1.0 : 0.0)
                                                                 : sample->number);
    int64_t source_ts = sample->source_ts ? (int64_t)sample->source_ts : wall_ms();
    /* History is best effort: the live publish already succeeded. */
    (void)history->append(history->ctx, ctx->app_id, name, version, source_ts,
                          ++ctx->publish_seq, value, history_quality(sample->quality));
}

static const app_host_tag_t *product_tag_by_id(const app_host_product_ports_t *product,
                                               uint32_t id) {
    if (!product || !product->tags) return NULL;
    for (size_t i = 0; i < product->tag_count; i++) {
        if (product->tags[i].id == id) return &product->tags[i];
    }
    return NULL;
}

static const app_host_tag_t *product_tag_by_name(const app_host_product_ports_t *product,
                                                 const char *name) {
    if (!product || !product->tags || !name) return NULL;
    for (size_t i = 0; i < product->tag_count; i++) {
        if (product->tags[i].name && strcmp(product->tags[i].name, name) == 0) {
            return &product->tags[i];
        }
    }
    return NULL;
}

static void record_resolved(app_host_product_ctx_t *ctx, uint32_t handle) {
    uint64_t generation = app_grant_cache_generation(ctx->grants);
    for (size_t i = 0; i < APP_HOST_MAX_RESOLVED; i++) {
        if (ctx->resolved[i].used && ctx->resolved[i].handle == handle) {
            ctx->resolved[i].generation = generation;
            return;
        }
    }
    for (size_t i = 0; i < APP_HOST_MAX_RESOLVED; i++) {
        if (!ctx->resolved[i].used) {
            ctx->resolved[i].used = 1;
            ctx->resolved[i].handle = handle;
            ctx->resolved[i].generation = generation;
            return;
        }
    }
}

static uint64_t resolved_generation(const app_host_product_ctx_t *ctx, uint32_t handle) {
    for (size_t i = 0; i < APP_HOST_MAX_RESOLVED; i++) {
        if (ctx->resolved[i].used && ctx->resolved[i].handle == handle) {
            return ctx->resolved[i].generation;
        }
    }
    return app_grant_cache_generation(ctx->grants);
}

static int authz_check(app_host_product_ctx_t *ctx, const char *capability, const char *scope,
                       uint64_t generation, char *reason, size_t cap) {
    app_grant_cache_result_t result =
        app_grant_cache_check(ctx->grants, ctx->app_id, capability, scope, generation);
    switch (result) {
        case APP_GRANT_CACHE_OK: return 0;
        case APP_GRANT_CACHE_DENIED_SCOPE: return fail(reason, cap, "denied_scope");
        case APP_GRANT_CACHE_REVOKED: return fail(reason, cap, "denied_revoked");
        case APP_GRANT_CACHE_NOT_GRANTED:
        default: return fail(reason, cap, "denied_not_granted");
    }
}

static void refresh_tags(app_host_product_ctx_t *ctx) {
    if (ctx && ctx->product && ctx->product->refresh_tags) {
        ctx->product->refresh_tags(ctx->product->ctx);
    }
}

/* ---- shm hot path (#627): projection refresh, fail-closed to JSON ---- */

static uint64_t shm_sync_generation(app_host_product_ctx_t *ctx) {
    uint64_t generation = app_grant_cache_generation(ctx->grants);
    if (ctx->point_shm && app_point_shm_generation(ctx->point_shm) != generation) {
        /* Grant change: every slot stamped with the old generation stops
         * serving locally; the next JSON call re-authorizes. */
        app_point_shm_set_generation(ctx->point_shm, generation);
    }
    return generation;
}

static int shm_dense(app_host_product_ctx_t *ctx, uint32_t handle, uint32_t *dense) {
    const app_host_product_ports_t *product = ctx->product;
    if (handle >= product->app_base &&
        (uint64_t)(handle - product->app_base) < APP_HOST_APP_SLOT_TOTAL) {
        *dense = handle;
        return 0;
    }
    if (product->tag_map && product->tag_map(product->ctx, handle, dense) == 0) return 0;
    /* Unmapped product handle: keep the slot keyed by handle with dense ==
     * handle; the dirty mirror simply never matches it. */
    *dense = handle;
    return 0;
}

static void shm_note_resolved(app_host_product_ctx_t *ctx, uint32_t handle, uint8_t access) {
    if (!ctx->point_shm) return;
    uint64_t generation = shm_sync_generation(ctx);
    uint32_t dense = handle;
    (void)shm_dense(ctx, handle, &dense);
    app_point_shm_note_resolved(ctx->point_shm, handle, dense, access, generation);
}

static void shm_refresh(app_host_product_ctx_t *ctx, uint32_t handle,
                        const app_host_sample_t *sample, int publish_ready) {
    if (!ctx->point_shm) return;
    uint64_t generation = shm_sync_generation(ctx);
    uint32_t dense = handle;
    (void)shm_dense(ctx, handle, &dense);
    app_point_shm_refresh(ctx->point_shm, handle, dense, sample, generation,
                          app_host_product_now_ms(), publish_ready);
}

static int authz_check_capability(app_host_product_ctx_t *ctx, const char *capability, char *reason,
                                  size_t cap) {
    if (app_grant_cache_has_capability(ctx->grants, ctx->app_id, capability)) return 0;
    return fail(reason, cap, "denied_not_granted");
}

static int host_resolve(void *ctx_v, const char *name, uint32_t *handle, uint8_t *access,
                        char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !name || !handle || !access) {
        return fail(reason, reason_size, "invalid");
    }
    const app_host_product_ports_t *product = ctx->product;
    refresh_tags(ctx);

    int kind = acl_resolver_classify_name(name);
    if (kind > 0) {
        acl_resolve_request_t request = {0};
        acl_resolved_point_t resolved;
        int rc = acl_resolver_resolve(&ctx->resolver, name, &request, &resolved);
        if (rc != 0) return fail(reason, reason_size, "not_found");
        if (resolved.kind == ACL_RESOLVE_APP) {
            char owner[APP_GRANT_CACHE_APP_ID_SIZE] = "";
            char point_name[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
            uint32_t slot = resolved.handle - product->app_base;
            if (!app_grant_cache_point_slot(ctx->grants, slot, owner, sizeof(owner), point_name,
                                            sizeof(point_name))) {
                return fail(reason, reason_size, "not_found");
            }
            *access = strcmp(owner, ctx->app_id) == 0 ? APP_HOST_ACCESS_PUBLISH
                                                      : APP_HOST_ACCESS_READ;
        } else {
            /* Product points enter the product read path under their native
             * identifier (the handle the product's tag_map understands), not
             * the profile's dense index. */
            if (resolved.native_id != 0) {
                resolved.handle = resolved.native_id;
            }
            *access = APP_HOST_ACCESS_READ;
        }
        *handle = resolved.handle;
        record_resolved(ctx, *handle);
        shm_note_resolved(ctx, *handle, *access);
        return 0;
    }

    const app_host_tag_t *tag = product_tag_by_name(product, name);
    if (tag) {
        *handle = tag->id;
        *access = APP_HOST_ACCESS_READ;
        record_resolved(ctx, *handle);
        shm_note_resolved(ctx, *handle, *access);
        return 0;
    }
    uint32_t id = 0;
    if (product->tag_id_by_name && product->tag_id_by_name(product->ctx, name, &id) == 0 &&
        product_tag_by_id(product, id)) {
        *handle = id;
        *access = APP_HOST_ACCESS_READ;
        record_resolved(ctx, *handle);
        shm_note_resolved(ctx, *handle, *access);
        return 0;
    }
    return fail(reason, reason_size, "not_found");
}

/* Product handles are whatever the profile's tag_map understands; DCU native
 * OAD handles sit above app_base, so only the reserved app window is an app. */
static int is_app_handle(const app_host_product_ports_t *product, uint32_t handle) {
    return handle >= product->app_base &&
           (uint64_t)(handle - product->app_base) < APP_HOST_APP_SLOT_TOTAL;
}

/* Scope for a readable handle; app points owned by the caller are write-only. */
static int read_scope(app_host_product_ctx_t *ctx, uint32_t handle, char *scope, size_t cap,
                      char *reason, size_t reason_size) {
    const app_host_product_ports_t *product = ctx->product;
    if (is_app_handle(product, handle)) {
        char owner[APP_GRANT_CACHE_APP_ID_SIZE] = "";
        char name[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
        uint32_t slot = handle - product->app_base;
        if (!app_grant_cache_point_slot(ctx->grants, slot, owner, sizeof(owner), name,
                                        sizeof(name))) {
            return fail(reason, reason_size, "not_found");
        }
        if (strcmp(owner, ctx->app_id) == 0) return fail(reason, reason_size, "denied_scope");
        int n = snprintf(scope, cap, "app.%s.%s", owner, name);
        if (n < 0 || (size_t)n >= cap) return fail(reason, reason_size, "scope_too_long");
        return 0;
    }
    const app_host_tag_t *tag = product_tag_by_id(product, handle);
    if (!tag || !tag->name) {
        if (product->tag_scope && product->tag_scope(product->ctx, handle, scope, cap) == 0) {
            return 0;
        }
        return fail(reason, reason_size, "not_found");
    }
    snprintf(scope, cap, "%s", tag->name);
    return 0;
}

static int host_read(void *ctx_v, uint32_t handle, app_host_sample_t *out, char *reason,
                     size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->store || !out) {
        return fail(reason, reason_size, "internal");
    }
    const app_host_product_ports_t *product = ctx->product;
    refresh_tags(ctx);

    char scope[APP_SPEC_POINT_FULL_SIZE];
    if (read_scope(ctx, handle, scope, sizeof(scope), reason, reason_size) != 0) return -1;
    if (authz_check(ctx, "tags.read", scope, resolved_generation(ctx, handle), reason,
                    reason_size) != 0) {
        return -1;
    }

    uint32_t dense = handle;
    if (!is_app_handle(product, handle)) {
        if (!product->tag_map || product->tag_map(product->ctx, handle, &dense) != 0) {
            return fail(reason, reason_size, "stale");
        }
    }
    point_slot_t slot;
    bool stale = false;
    if (point_store_read(product->store, dense, &slot, &stale) != 0 || stale) {
        return fail(reason, reason_size, "stale");
    }
    if (slot.value_type != (uint8_t)EDGE_VAL_F64) {
        return fail(reason, reason_size, "stale");
    }
    memset(out, 0, sizeof(*out));
    out->kind = APP_HOST_VALUE_FLOAT;
    out->number = slot.val.f64;
    out->quality = slot.quality == (uint8_t)EDGE_QUAL_BAD
                       ? APP_HOST_QUALITY_BAD
                       : (slot.quality == (uint8_t)EDGE_QUAL_UNCERTAIN ? APP_HOST_QUALITY_UNCERTAIN
                                                                      : APP_HOST_QUALITY_GOOD);
    out->source_ts = slot.source_ts_ns / 1000000ULL;
    /* Authorized exact read: warm the shm projection for local reads. */
    shm_refresh(ctx, handle, out, 0);
    return 0;
}

static int host_allow(void *ctx_v, uint32_t handle, char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product) return fail(reason, reason_size, "internal");
    refresh_tags(ctx);
    char scope[APP_SPEC_POINT_FULL_SIZE];
    if (read_scope(ctx, handle, scope, sizeof(scope), reason, reason_size) != 0) return -1;
    return authz_check(ctx, "tags.read", scope, resolved_generation(ctx, handle), reason,
                       reason_size);
}

static int host_subscribe(void *ctx_v, uint32_t handle, app_host_event_cb_t on_event,
                          void *event_ctx, int32_t *out_sub_id, char *reason,
                          size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !on_event || !out_sub_id) {
        return fail(reason, reason_size, "internal");
    }
    const app_host_product_ports_t *product = ctx->product;
    if (handle == 0) return fail(reason, reason_size, "invalid");
    /* A7 / DEC-14: v1 rejects cross-app point subscription; only product
     * points are subscribable. App points use the write handle. */
    if (is_app_handle(product, handle)) return fail(reason, reason_size, "denied_scope");
    const app_host_tag_t *tag = product_tag_by_id(product, handle);
    if (!tag || !tag->name || !product->subscribe) return fail(reason, reason_size, "not_found");

    char scope[APP_SPEC_POINT_FULL_SIZE];
    snprintf(scope, sizeof(scope), "%s", tag->name);
    if (authz_check(ctx, "tags.read", scope, resolved_generation(ctx, handle), reason,
                    reason_size) != 0) {
        return -1;
    }

    app_host_point_sub_t *record = NULL;
    for (size_t i = 0; i < APP_HOST_MAX_SUBSCRIPTIONS; i++) {
        if (ctx->subscriptions[i].sub_id == 0) {
            record = &ctx->subscriptions[i];
            break;
        }
    }
    if (!record) return fail(reason, reason_size, "denied_quota");
    record->on_event = on_event;
    record->event_ctx = event_ctx;
    int32_t sub_id = 0;
    if (product->subscribe(product->ctx, handle, on_event, event_ctx, &sub_id, reason,
                           reason_size) != 0) {
        record->on_event = NULL;
        record->event_ctx = NULL;
        return -1;
    }
    record->sub_id = sub_id;
    *out_sub_id = sub_id;
    return 0;
}

static int host_unsubscribe(void *ctx_v, int32_t sub_id) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->unsubscribe || sub_id <= 0) return -1;
    for (size_t i = 0; i < APP_HOST_MAX_SUBSCRIPTIONS; i++) {
        app_host_point_sub_t *record = &ctx->subscriptions[i];
        if (record->sub_id != sub_id) continue;
        int rc = ctx->product->unsubscribe(ctx->product->ctx, sub_id);
        memset(record, 0, sizeof(*record));
        return rc == 0 ? 0 : -1;
    }
    return -1;
}

/* Validate one publish target with the in-memory grant cache only. */
static int publish_target(app_host_product_ctx_t *ctx, uint32_t handle,
                          const app_host_sample_t *sample, uint32_t *slot_out, char *name_out,
                          size_t name_cap, char *reason, size_t reason_size) {
    const app_host_product_ports_t *product = ctx->product;
    if (!ctx || !product || !product->publish || !sample) {
        return fail(reason, reason_size, "internal");
    }
    if (sample->kind == APP_HOST_VALUE_TEXT) return fail(reason, reason_size, "invalid");
    if (!is_app_handle(product, handle)) return fail(reason, reason_size, "denied_scope");

    char owner[APP_GRANT_CACHE_APP_ID_SIZE] = "";
    char name[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
    uint32_t slot = handle - product->app_base;
    if (!app_grant_cache_point_slot(ctx->grants, slot, owner, sizeof(owner), name,
                                    sizeof(name))) {
        return fail(reason, reason_size, "not_found");
    }
    if (strcmp(owner, ctx->app_id) != 0) return fail(reason, reason_size, "denied_scope");

    char scope[APP_SPEC_POINT_FULL_SIZE];
    int n = snprintf(scope, sizeof(scope), "app.%s.%s", owner, name);
    if (n < 0 || (size_t)n >= sizeof(scope)) return fail(reason, reason_size, "scope_too_long");
    if (authz_check(ctx, "points.publish", scope, resolved_generation(ctx, handle), reason,
                    reason_size) != 0) {
        return -1;
    }
    if (slot_out) *slot_out = slot;
    if (name_out && name_cap) snprintf(name_out, name_cap, "%s", name);
    return 0;
}

static int host_publish(void *ctx_v, uint32_t handle, const app_host_sample_t *sample,
                        char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    uint32_t slot = 0;
    char name[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
    if (publish_target(ctx, handle, sample, &slot, name, sizeof(name), reason, reason_size) != 0) {
        return -1;
    }
    int rc = ctx->product->publish(ctx->product->ctx, handle, sample, reason, reason_size);
    if (rc == 0) {
        write_history(ctx, slot, sample, name);
        /* One synchronous publish proved authorization; later publishes of
         * this handle may queue on the shm ring (host re-validates). */
        shm_refresh(ctx, handle, sample, 1);
    }
    return rc;
}

/* Validate every item first so an invalid/unauthorized batch mutates nothing. */
static int host_publish_batch(void *ctx_v, const app_host_batch_item_t *items, size_t count,
                              uint32_t *accepted, char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->publish || !items || count == 0 || count > 64) {
        return fail(reason, reason_size, "invalid");
    }
    for (size_t i = 0; i < count; i++) {
        if (publish_target(ctx, items[i].handle, &items[i].sample, NULL, NULL, 0, reason,
                           reason_size) != 0) {
            return -1;
        }
    }
    uint32_t done = 0;
    for (size_t i = 0; i < count; i++) {
        char name[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
        uint32_t slot = 0;
        if (publish_target(ctx, items[i].handle, &items[i].sample, &slot, name, sizeof(name),
                           reason, reason_size) != 0) {
            return -1;
        }
        if (ctx->product->publish(ctx->product->ctx, items[i].handle, &items[i].sample, reason,
                                  reason_size) != 0) {
            return -1;
        }
        write_history(ctx, slot, &items[i].sample, name);
        /* Same publish-ready proof as the single synchronous publish. */
        shm_refresh(ctx, items[i].handle, &items[i].sample, 1);
        done++;
    }
    if (accepted) *accepted = done;
    return 0;
}

static void mark_owned_points_bad(app_host_product_ctx_t *ctx) {
    if (!ctx || !ctx->product || !ctx->product->store) return;
    for (uint32_t slot = 0; slot < APP_HOST_APP_SLOT_TOTAL; slot++) {
        char owner[APP_GRANT_CACHE_APP_ID_SIZE] = "";
        char name[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
        if (!app_grant_cache_point_slot(ctx->grants, slot, owner, sizeof(owner), name,
                                        sizeof(name))) {
            continue;
        }
        if (strcmp(owner, ctx->app_id) != 0) continue;
        uint32_t handle = ctx->product->app_base + slot;
        point_slot_t value;
        bool stale = false;
        if (point_store_read(ctx->product->store, handle, &value, &stale) == 0) {
            value.quality = (uint8_t)EDGE_QUAL_BAD;
            (void)point_store_write(ctx->product->store, handle, &value);
        }
    }
}

static int host_health_report(void *ctx_v, uint8_t status, uint32_t error_count,
                              const char *detail, char *reason, size_t reason_size) {
    (void)detail;
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || status > APP_HOST_HEALTH_OFFLINE) return fail(reason, reason_size, "invalid");
    ctx->health_status = status;
    ctx->health_error_count = error_count;
    ctx->health_last_ms = host_now_ms(ctx);
    if (status == APP_HOST_HEALTH_OFFLINE) {
        mark_owned_points_bad(ctx);
        ctx->health_expired = 1;
    } else {
        ctx->health_expired = 0;
    }
    return 0;
}

static uint64_t host_health_deadline(void *ctx_v) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || ctx->health_expired || ctx->health_last_ms == 0 || ctx->health_timeout_ms == 0) {
        return 0;
    }
    uint32_t timeout = ctx->health_timeout_ms;
    if ((uint64_t)timeout > UINT64_MAX - ctx->health_last_ms) return UINT64_MAX;
    return ctx->health_last_ms + (uint64_t)timeout;
}

static void host_health_tick(void *ctx_v) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || ctx->health_expired || ctx->health_last_ms == 0 || ctx->health_timeout_ms == 0) {
        return;
    }
    uint64_t now = host_now_ms(ctx);
    if (now >= ctx->health_last_ms && now - ctx->health_last_ms >= ctx->health_timeout_ms) {
        mark_owned_points_bad(ctx);
        ctx->health_expired = 1;
    }
}

static int host_command_submit(void *ctx_v, uint32_t handle, const app_host_sample_t *value,
                               const char *req_id, char *out_req_id, size_t out_req_id_cap,
                               char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !value || !req_id || !req_id[0]) {
        return fail(reason, reason_size, "invalid");
    }
    if (!ctx->product->command_submit) return fail(reason, reason_size, "not_supported");
    refresh_tags(ctx);
    char scope[APP_SPEC_POINT_FULL_SIZE];
    if (read_scope(ctx, handle, scope, sizeof(scope), reason, reason_size) != 0) return -1;
    if (authz_check(ctx, "command.submit", scope, resolved_generation(ctx, handle), reason,
                    reason_size) != 0) {
        return -1;
    }
    if (out_req_id && out_req_id_cap) snprintf(out_req_id, out_req_id_cap, "%s", req_id);
    int rc = ctx->product->command_submit(ctx->product->ctx, ctx->app_id, handle, value, req_id,
                                          out_req_id, out_req_id_cap, reason, reason_size);
    return rc == 0 ? 0 : -1;
}

static int handle_allowed(const app_host_product_ctx_t *ctx, size_t allowed_count,
                          uint32_t handle) {
    for (size_t i = 0; i < allowed_count; i++) {
        if (ctx->allowed_handles[i] == handle) return 1;
    }
    return 0;
}

static int host_stream_pull(void *ctx_v, uint64_t after_cursor, uint32_t limit,
                            app_host_stream_record_t *records, size_t cap, size_t *count,
                            char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (count) *count = 0;
    if (!ctx || !ctx->product || !records || !count || limit == 0 || limit > 64) {
        return fail(reason, reason_size, "invalid");
    }
    if (limit > cap) return fail(reason, reason_size, "invalid");
    const app_host_product_ports_t *product = ctx->product;
    if (!product->stream_pull) return fail(reason, reason_size, "not_supported");
    /* Capability and scope ACL run before any product SQL so unauthorized rows
     * can never starve authorized ones behind a SQL LIMIT. */
    if (authz_check_capability(ctx, "stream.read", reason, reason_size) != 0) return -1;
    refresh_tags(ctx);
    size_t allowed_count = 0;
    for (size_t i = 0; i < product->tag_count && allowed_count < APP_HOST_MAX_TAGS; i++) {
        const app_host_tag_t *tag = &product->tags[i];
        if (!tag->name) continue;
        uint32_t handle = tag->id;
        if (handle_allowed(ctx, allowed_count, handle)) continue;
        char scope[APP_SPEC_POINT_FULL_SIZE];
        char why[APP_HOST_REASON_SIZE] = "";
        if (read_scope(ctx, handle, scope, sizeof(scope), why, sizeof(why)) != 0) continue;
        uint64_t generation = resolved_generation(ctx, handle);
        /* stream.read is a boolean manifest capability; export rows are
         * scoped strictly by the per-tag tags.read grants. */
        if (authz_check(ctx, "tags.read", scope, generation, why, sizeof(why)) != 0) continue;
        ctx->allowed_handles[allowed_count++] = handle;
    }
    if (allowed_count == 0) return 0;
    size_t total = 0;
    if (product->stream_pull(product->ctx, ctx->app_id, ctx->allowed_handles, allowed_count,
                             after_cursor, limit, records, cap, &total, reason, reason_size) != 0) {
        return -1;
    }
    size_t kept = 0;
    for (size_t i = 0; i < total; i++) {
        if (!handle_allowed(ctx, allowed_count, records[i].handle)) continue;
        if (kept != i) records[kept] = records[i];
        kept++;
    }
    *count = kept;
    return 0;
}

static int host_stream_ack(void *ctx_v, uint64_t cursor, char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->stream_ack) {
        return fail(reason, reason_size, "not_supported");
    }
    if (authz_check_capability(ctx, "stream.read", reason, reason_size) != 0) return -1;
    return ctx->product->stream_ack(ctx->product->ctx, ctx->app_id, cursor, reason, reason_size);
}

static int host_secret_get(void *ctx_v, const char *key, char *out, size_t cap, char *reason,
                           size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->secret_get || !key || !key[0]) {
        return fail(reason, reason_size, "not_supported");
    }
    if (authz_check(ctx, "secrets.read", key, app_grant_cache_generation(ctx->grants), reason,
                    reason_size) != 0) {
        return -1;
    }
    return ctx->product->secret_get(ctx->product->ctx, ctx->app_id, key, out, cap, reason,
                                    reason_size);
}

static int authz_check_scope_or_empty(app_host_product_ctx_t *ctx, const char *capability,
                                      const char *scope, char *reason, size_t cap) {
    uint64_t generation = app_grant_cache_generation(ctx->grants);
    app_grant_cache_result_t exact =
        app_grant_cache_check(ctx->grants, ctx->app_id, capability, scope, generation);
    if (exact == APP_GRANT_CACHE_OK) return 0;
    app_grant_cache_result_t any =
        app_grant_cache_check(ctx->grants, ctx->app_id, capability, "", generation);
    if (any == APP_GRANT_CACHE_OK) return 0;
    if (exact == APP_GRANT_CACHE_DENIED_SCOPE || any == APP_GRANT_CACHE_DENIED_SCOPE) {
        return fail(reason, cap, "denied_scope");
    }
    if (exact == APP_GRANT_CACHE_REVOKED || any == APP_GRANT_CACHE_REVOKED) {
        return fail(reason, cap, "denied_revoked");
    }
    return fail(reason, cap, "denied_not_granted");
}

static int alarm_source(const app_host_product_ctx_t *ctx, char *out, size_t cap,
                        char *reason, size_t reason_size) {
    if (!ctx || !ctx->app_id || !ctx->app_id[0] || strchr(ctx->app_id, '/') ||
        strstr(ctx->app_id, "..")) {
        return fail(reason, reason_size, "invalid");
    }
    int n = snprintf(out, cap, "app.%s", ctx->app_id);
    return n > 0 && (size_t)n < cap ? 0 : fail(reason, reason_size, "invalid");
}

static int alarm_code_allowed(const char *code) {
    return code && code[0] && strlen(code) < 64 && strncmp(code, "core.", 5) != 0;
}

static int host_alarm_raise(void *ctx_v, const char *code, const char *severity,
                            const char *detail, char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->alarm_raise) {
        return fail(reason, reason_size, "not_supported");
    }
    if (!code || !code[0] || strlen(code) >= 64) return fail(reason, reason_size, "invalid");
    if (strncmp(code, "core.", 5) == 0) return fail(reason, reason_size, "denied_scope");
    if (!severity || !severity[0] || !detail || strlen(detail) >= 128) {
        return fail(reason, reason_size, "invalid");
    }
    if (strcmp(severity, "info") != 0 && strcmp(severity, "warn") != 0 &&
        strcmp(severity, "error") != 0 && strcmp(severity, "critical") != 0) {
        return fail(reason, reason_size, "invalid");
    }
    if (authz_check_scope_or_empty(ctx, "alarms.emit", code, reason, reason_size) != 0) {
        return -1;
    }
    char source[96];
    if (alarm_source(ctx, source, sizeof(source), reason, reason_size) != 0) return -1;
    return ctx->product->alarm_raise(ctx->product->ctx, source, code, severity, detail, reason,
                                     reason_size);
}

static int host_alarm_clear(void *ctx_v, const char *code, char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->alarm_clear) {
        return fail(reason, reason_size, "not_supported");
    }
    if (!alarm_code_allowed(code)) {
        return fail(reason, reason_size,
                    code && strncmp(code, "core.", 5) == 0 ? "denied_scope" : "invalid");
    }
    if (authz_check_scope_or_empty(ctx, "alarms.emit", code, reason, reason_size) != 0) {
        return -1;
    }
    char source[96];
    if (alarm_source(ctx, source, sizeof(source), reason, reason_size) != 0) return -1;
    return ctx->product->alarm_clear(ctx->product->ctx, source, code, reason, reason_size);
}

static int host_point_history_query(void *ctx_v, uint32_t handle, uint64_t start_ms,
                                    uint64_t end_ms, uint32_t max_rows,
                                    app_host_history_row_t *rows, size_t cap, size_t *count,
                                    char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (count) *count = 0;
    if (!ctx || !ctx->product || !ctx->product->history_query) {
        return fail(reason, reason_size, "not_supported");
    }
    if (!rows || !count || max_rows == 0 || max_rows > 500 || cap < max_rows ||
        end_ms < start_ms) {
        return fail(reason, reason_size, "invalid");
    }
    refresh_tags(ctx);
    char scope[APP_SPEC_POINT_FULL_SIZE];
    if (read_scope(ctx, handle, scope, sizeof(scope), reason, reason_size) != 0) return -1;
    uint64_t generation = resolved_generation(ctx, handle);
    if (authz_check_scope_or_empty(ctx, "history.read", scope, reason, reason_size) != 0) {
        return -1;
    }
    if (authz_check(ctx, "tags.read", scope, generation, reason, reason_size) != 0) return -1;
    return ctx->product->history_query(ctx->product->ctx, ctx->app_id, handle, scope, start_ms,
                                       end_ms, max_rows, rows, cap, count, reason, reason_size);
}

static int host_action_ack(void *ctx_v, const char *req_id, int ok, const char *result_json,
                           const char *code, char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !req_id || !req_id[0]) {
        return fail(reason, reason_size, "invalid");
    }
    if (!ctx->product->action_ack) return 0;
    return ctx->product->action_ack(ctx->product->ctx, ctx->app_id, req_id, ok,
                                    result_json ? result_json : "", code ? code : "", reason,
                                    reason_size);
}

static int host_schedule_cron(void *ctx_v, const char *task_id, const char *cron_expr,
                              char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !task_id || !task_id[0] || !cron_expr) {
        return fail(reason, reason_size, "invalid");
    }
    return authz_check_scope_or_empty(ctx, "schedule.cron", task_id, reason, reason_size);
}

static uint64_t host_wall_ms(void *ctx_v) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (ctx && ctx->product && ctx->product->wall_ms) {
        return ctx->product->wall_ms(ctx->product->ctx);
    }
    return (uint64_t)wall_ms();
}

static int host_setting_get(void *ctx_v, const char *key, char *out, size_t cap, char *reason,
                            size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->setting_get) {
        return fail(reason, reason_size, "internal");
    }
    return ctx->product->setting_get(ctx->product->ctx, ctx->app_id, key, out, cap, reason,
                                     reason_size);
}

static int host_kv_get(void *ctx_v, const char *key, char *out, size_t cap, char *reason,
                       size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->kv_get) {
        return fail(reason, reason_size, "not_supported");
    }
    if (!key || !key[0]) return fail(reason, reason_size, "internal");
    if (authz_check_scope_or_empty(ctx, "kv", key, reason, reason_size) != 0) return -1;
    return ctx->product->kv_get(ctx->product->ctx, ctx->app_id, key, out, cap, reason,
                                reason_size);
}

static int host_kv_set(void *ctx_v, const char *key, const char *value, char *reason,
                       size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->kv_set) {
        return fail(reason, reason_size, "not_supported");
    }
    if (!key || !key[0]) return fail(reason, reason_size, "internal");
    if (authz_check_scope_or_empty(ctx, "kv", key, reason, reason_size) != 0) return -1;
    if (value && strlen(value) > APP_HOST_KV_VALUE_MAX) {
        return fail(reason, reason_size, "too_large");
    }
    return ctx->product->kv_set(ctx->product->ctx, ctx->app_id, key, value, reason, reason_size);
}

static int host_kv_delete(void *ctx_v, const char *key, char *reason, size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !ctx->product->kv_delete) {
        return fail(reason, reason_size, "not_supported");
    }
    if (!key || !key[0]) return fail(reason, reason_size, "internal");
    if (authz_check_scope_or_empty(ctx, "kv", key, reason, reason_size) != 0) return -1;
    return ctx->product->kv_delete(ctx->product->ctx, ctx->app_id, key, reason, reason_size);
}

static int host_point_list(void *ctx_v, uint32_t offset, uint32_t limit,
                           app_host_point_info_t *out, size_t cap, size_t *count, char *reason,
                           size_t reason_size) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->product || !out || !count) {
        return fail(reason, reason_size, "internal");
    }
    if (limit == 0 || limit > 64 || cap < limit) {
        return fail(reason, reason_size, "invalid");
    }
    *count = 0;
    const app_host_product_ports_t *product = ctx->product;
    refresh_tags(ctx);
    uint32_t skip = offset;
    size_t produced = 0;
    for (size_t i = 0; i < product->tag_count && product->tags && produced < limit; i++) {
        const app_host_tag_t *tag = &product->tags[i];
        if (!tag->name || !tag->name[0]) continue;
        char scope[APP_SPEC_POINT_FULL_SIZE];
        snprintf(scope, sizeof(scope), "%s", tag->name);
        if (authz_check(ctx, "tags.read", scope, resolved_generation(ctx, tag->id), NULL, 0) != 0)
            continue;
        if (skip > 0) {
            skip--;
            continue;
        }
        memset(&out[produced], 0, sizeof(out[produced]));
        out[produced].handle = tag->id;
        snprintf(out[produced].name, sizeof(out[produced].name), "%s", tag->name);
        out[produced].access = APP_HOST_ACCESS_READ;
        produced++;
    }
    for (uint32_t slot = 0; slot < APP_HOST_APP_SLOT_TOTAL && produced < limit; slot++) {
        char owner[APP_GRANT_CACHE_APP_ID_SIZE] = "";
        char pname[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
        if (!app_grant_cache_point_slot(ctx->grants, slot, owner, sizeof(owner), pname,
                                        sizeof(pname)) ||
            !pname[0]) {
            continue;
        }
        char scope[APP_SPEC_POINT_FULL_SIZE];
        int n = snprintf(scope, sizeof(scope), "app.%s.%s", owner, pname);
        if (n < 0 || (size_t)n >= sizeof(scope)) continue;
        uint8_t access = APP_HOST_ACCESS_PUBLISH;
        if (strcmp(owner, ctx->app_id) != 0) {
            if (authz_check(ctx, "tags.read", scope,
                            resolved_generation(ctx, product->app_base + slot), NULL, 0) != 0)
                continue;
            access = APP_HOST_ACCESS_READ;
        } else if (authz_check(ctx, "points.publish", scope,
                               resolved_generation(ctx, product->app_base + slot), NULL, 0) !=
                   0) {
            continue;
        }
        if (skip > 0) {
            skip--;
            continue;
        }
        memset(&out[produced], 0, sizeof(out[produced]));
        out[produced].handle = product->app_base + slot;
        snprintf(out[produced].name, sizeof(out[produced].name), "%s", scope);
        out[produced].access = access;
        produced++;
    }
    *count = produced;
    return 0;
}

static void host_log(void *ctx_v, int level, const char *message) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (ctx && ctx->product && ctx->product->log) {
        ctx->product->log(ctx->product->ctx, ctx->app_id, level, message);
    }
}

static uint64_t host_now_ms(void *ctx_v) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (ctx && ctx->product && ctx->product->now_ms) return ctx->product->now_ms(ctx->product->ctx);
    return app_host_product_now_ms();
}

uint64_t app_host_product_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int app_point_snapshot(void *vctx, const char *app_id, const char *point_name,
                              uint32_t *slot, uint8_t *value_type, const char **unit,
                              uint64_t *grant_generation) {
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)vctx;
    if (!ctx || !app_id || !point_name || !slot) return -ENOENT;
    uint32_t found = 0;
    if (!app_grant_cache_find_point(ctx->grants, app_id, point_name, &found)) return -ENOENT;
    *slot = found;
    if (value_type) *value_type = 0;
    if (unit) *unit = NULL;
    if (grant_generation) *grant_generation = app_grant_cache_generation(ctx->grants);
    return 0;
}

/* Derive the projection access for a handle from host state only. Never
 * trust dense/access written in the shared slot (app-forgeable before the
 * read segment became physically read-only, and still untrusted input). */
static int shm_expected_access(app_host_product_ctx_t *ctx, uint32_t handle, uint8_t *access) {
    const app_host_product_ports_t *product = ctx->product;
    if (is_app_handle(product, handle)) {
        char owner[APP_GRANT_CACHE_APP_ID_SIZE] = "";
        char name[APP_GRANT_CACHE_POINT_NAME_SIZE] = "";
        uint32_t slot = handle - product->app_base;
        if (!app_grant_cache_point_slot(ctx->grants, slot, owner, sizeof(owner), name,
                                        sizeof(name))) {
            return -1;
        }
        *access = strcmp(owner, ctx->app_id) == 0 ? APP_HOST_ACCESS_PUBLISH
                                                  : APP_HOST_ACCESS_READ;
        return 0;
    }
    char scope[APP_SPEC_POINT_FULL_SIZE];
    if (read_scope(ctx, handle, scope, sizeof(scope), NULL, 0) != 0) return -1;
    *access = APP_HOST_ACCESS_READ;
    return 0;
}

/* Dirty-drain mirror: a product write landed in point_store; refresh any
 * projected read slot for that dense handle. Runs on the drain caller's
 * thread (the product persist tick), so it re-authorizes against the
 * current grant generation and never touches the loop-owned resolved[]. */
typedef struct {
    app_host_product_ctx_t *ctx;
    uint32_t dense;
} shm_mirror_ctx_t;

static void shm_mirror_slot(void *ctx_v, uint32_t handle) {
    shm_mirror_ctx_t *mirror = (shm_mirror_ctx_t *)ctx_v;
    app_host_product_ctx_t *ctx = mirror->ctx;
    if (handle == 0) return;
    /* Recompute dense from the host tag map and verify read authorization;
     * a forged slot dense/access can never steer the mirror to another point. */
    uint32_t dense = 0;
    if (shm_dense(ctx, handle, &dense) != 0 || dense != mirror->dense) return;
    uint8_t access = 0;
    if (shm_expected_access(ctx, handle, &access) != 0 || access != APP_HOST_ACCESS_READ) return;
    char scope[APP_SPEC_POINT_FULL_SIZE];
    char reason[APP_HOST_REASON_SIZE] = "";
    if (read_scope(ctx, handle, scope, sizeof(scope), reason, sizeof(reason)) != 0) return;
    uint64_t generation = shm_sync_generation(ctx);
    if (authz_check(ctx, "tags.read", scope, generation, reason, sizeof(reason)) != 0) return;
    point_slot_t slot;
    bool stale = false;
    if (point_store_read(ctx->product->store, dense, &slot, &stale) != 0 || stale ||
        slot.value_type != (uint8_t)EDGE_VAL_F64) {
        return;
    }
    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.kind = APP_HOST_VALUE_FLOAT;
    sample.number = slot.val.f64;
    sample.quality = slot.quality == (uint8_t)EDGE_QUAL_BAD
                         ? APP_HOST_QUALITY_BAD
                         : (slot.quality == (uint8_t)EDGE_QUAL_UNCERTAIN
                                ? APP_HOST_QUALITY_UNCERTAIN
                                : APP_HOST_QUALITY_GOOD);
    sample.source_ts = slot.source_ts_ns / 1000000ULL;
    app_point_shm_refresh(ctx->point_shm, handle, dense, &sample, generation,
                          app_host_product_now_ms(), 0);
}

static void shm_dirty_handler(void *ctx_v, uint32_t handle, const point_slot_t *slot) {
    (void)slot;
    app_host_product_ctx_t *ctx = (app_host_product_ctx_t *)ctx_v;
    if (!ctx || !ctx->point_shm || !ctx->product || !ctx->product->store) return;
    shm_mirror_ctx_t mirror = {.ctx = ctx, .dense = handle};
    app_point_shm_foreach_slot(ctx->point_shm, shm_mirror_slot, &mirror);
}

void app_host_product_ports_detach(app_host_product_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->point_shm_dirty_token > 0 && ctx->product && ctx->product->store) {
        (void)point_store_unsubscribe(ctx->product->store, ctx->point_shm_dirty_token);
    }
    ctx->point_shm_dirty_token = 0;
}

typedef struct {
    app_host_product_ctx_t *ctx;
    int (*debit)(void *debit_ctx, uint32_t calls, uint32_t publishes);
    void *debit_ctx;
} shm_service_ctx_t;

static int shm_apply_publish(void *ctx_v, uint32_t handle, const app_host_sample_t *sample) {
    shm_service_ctx_t *service = (shm_service_ctx_t *)ctx_v;
    if (service->debit && service->debit(service->debit_ctx, 1, 1) != 0) return -1;
    char reason[APP_HOST_REASON_SIZE] = "";
    /* Same authorization + history path as the JSON publish. */
    return host_publish(service->ctx, handle, sample, reason, sizeof(reason));
}

void app_host_product_ports_service_point_shm(
    app_host_product_ctx_t *ctx, int (*debit)(void *debit_ctx, uint32_t calls, uint32_t publishes),
    void *debit_ctx) {
    if (!ctx || !ctx->point_shm) return;
    (void)shm_sync_generation(ctx);
    shm_service_ctx_t service = {.ctx = ctx, .debit = debit, .debit_ctx = debit_ctx};
    /* One drain pass is bounded (64) so a flooding app cannot starve the
     * loop; loop a bounded number of passes so a legitimate burst larger
     * than one pass still lands, then re-wake ourselves if entries remain
     * (the poll read already consumed the eventfd counter, so without
     * this the remainder would wait for the next publish or JSON frame). */
    int progressed = 0;
    for (int pass = 0; pass < 16; pass++) {
        uint64_t applied_before = 0;
        uint64_t dropped_before = 0;
        app_point_shm_stats(ctx->point_shm, &applied_before, &dropped_before, NULL);
        (void)app_point_shm_drain_publish(ctx->point_shm, shm_apply_publish, &service);
        uint64_t applied_after = 0;
        uint64_t dropped_after = 0;
        app_point_shm_stats(ctx->point_shm, &applied_after, &dropped_after, NULL);
        progressed = applied_after != applied_before || dropped_after != dropped_before;
        if (!progressed) break;
        if (app_point_shm_publish_pending(ctx->point_shm) == 0) break;
    }
    /* Only re-wake after progress: a forged head with no commit pending
     * must not spin the loop; it waits for the next real wake/JSON frame. */
    if (progressed && app_point_shm_publish_pending(ctx->point_shm) > 0) {
        uint64_t one = 1;
        ssize_t written = write(app_point_shm_wake_fd(ctx->point_shm), &one, sizeof(one));
        (void)written; /* a full eventfd already means another service pass */
    }
}

void app_host_product_ports_init(app_host_ports_t *ports, app_host_product_ctx_t *ctx) {
    if (!ports || !ctx || !ctx->product) return;
    (void)acl_resolver_init(&ctx->resolver, ctx->product->profile, 1, ctx->product->app_base,
                            APP_HOST_APP_SLOT_TOTAL, app_point_snapshot, ctx);
    memset(ports, 0, sizeof(*ports));
    ports->ctx = ctx;
    ports->resolve = host_resolve;
    ports->read = host_read;
    ports->publish = host_publish;
    ports->allow = host_allow;
    ports->subscribe = host_subscribe;
    ports->unsubscribe = host_unsubscribe;
    ports->setting_get = host_setting_get;
    ports->kv_get = host_kv_get;
    ports->kv_set = host_kv_set;
    ports->kv_delete = host_kv_delete;
    ports->log = host_log;
    ports->now_ms = host_now_ms;
    ports->publish_batch = host_publish_batch;
    ports->health_report = host_health_report;
    ports->health_tick = host_health_tick;
    ports->health_deadline_ms = host_health_deadline;
    ports->command_submit = host_command_submit;
    ports->stream_pull = host_stream_pull;
    ports->stream_ack = host_stream_ack;
    ports->secret_get = host_secret_get;
    ports->alarm_raise = host_alarm_raise;
    ports->alarm_clear = host_alarm_clear;
    ports->point_history_query = host_point_history_query;
    ports->action_ack = host_action_ack;
    ports->point_list = host_point_list;
    ports->schedule_cron = host_schedule_cron;
    ports->wall_ms = host_wall_ms;
    if (ctx->health_timeout_ms == 0) ctx->health_timeout_ms = 5000u;
    if (ctx->point_shm && ctx->product->store && ctx->point_shm_dirty_token == 0) {
        (void)shm_sync_generation(ctx);
        int token = point_store_subscribe(ctx->product->store, shm_dirty_handler, ctx);
        ctx->point_shm_dirty_token = token > 0 ? token : 0;
    }
}
