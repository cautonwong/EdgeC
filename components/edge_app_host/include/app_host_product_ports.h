/**
 * @file app_host_product_ports.h
 * @brief Product-independent Host ABI v1 ports for one app instance.
 *
 * App point resolution, slot lookup and grant checks run entirely on the
 * in-memory grant snapshot loaded by the composition root after each commit;
 * point_read/point_publish never touch SQLite. Product-specific pieces (the
 * static product profile, point_store mapping, event bus and settings/KV) are
 * injected through callbacks, so IEMS and DCU share this one implementation.
 */
#ifndef APP_HOST_PRODUCT_PORTS_H
#define APP_HOST_PRODUCT_PORTS_H

#include <stddef.h>
#include <stdint.h>

#include "acl_resolver.h"
#include "app_grant_cache.h"
#include "app_point_shm.h"
#include "edge_app_host.h"
#include "edgeos/app_manifest.h"
#include "point_store.h"

#define APP_HOST_MAX_TAGS 512
#define APP_HOST_MAX_RESOLVED 256
#define APP_HOST_MAX_SUBSCRIPTIONS 256
#define APP_HOST_APP_SLOT_TOTAL 4096u

typedef struct {
    uint32_t id;
    const char *name;
} app_host_tag_t;

/**
 * Optional app point history sink (design 06). The host queues one row after a
 * successful publish of a latest+history point; the adapter decides how and
 * when to persist it, so publish never runs SQL itself (D-11).
 */
typedef struct {
    void *ctx;
    int (*append)(void *ctx, const char *app_id, const char *point_name,
                  const char *contract_version, int64_t source_ts, uint64_t seq, double value,
                  uint8_t quality);
} app_host_point_history_port_t;

typedef struct app_host_product_ports {
    void *ctx; /**< product instance (datahub, settings DB, ...) */
    const product_profile_t *profile;
    uint32_t app_base;
    const app_host_tag_t *tags;
    size_t tag_count;
    point_store_t *store; /**< product point store; app points live at app_base+slot */

    /** Product tag id -> point_store dense handle. Returns 0 or -1. */
    int (*tag_map)(void *ctx, uint32_t tag_id, uint32_t *dense);
    /** Resolve a legacy exact tag name to its id. Returns 0 or -1. */
    int (*tag_id_by_name)(void *ctx, const char *name, uint32_t *id);
    /** Optional dynamic tag table refresh (e.g. relay OADs) before resolution. */
    void (*refresh_tags)(void *ctx);
    /** Optional scope for a product handle not present in the static tag table. */
    int (*tag_scope)(void *ctx, uint32_t handle, char *scope, size_t cap);
    /** Subscribe to a product point; returns an opaque token > 0. */
    int (*subscribe)(void *ctx, uint32_t handle, app_host_event_cb_t on_event, void *event_ctx,
                     int32_t *out_sub_id, char *reason, size_t reason_size);
    int (*unsubscribe)(void *ctx, int32_t sub_id);
    /** Publish one sample on a product point. */
    int (*publish)(void *ctx, uint32_t handle, const app_host_sample_t *sample, char *reason,
                   size_t reason_size);
    /** Optional app point history sink; zero callbacks when history is off. */
    app_host_point_history_port_t history;
    /** Read one setting of the calling app as JSON text. */
    int (*setting_get)(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                       char *reason, size_t reason_size);
    /** App-private KV with storage_kb quota; values are opaque bytes as text. */
    int (*kv_get)(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                  char *reason, size_t reason_size);
    int (*kv_set)(void *ctx, const char *app_id, const char *key, const char *value, char *reason,
                  size_t reason_size);
    int (*kv_delete)(void *ctx, const char *app_id, const char *key, char *reason,
                     size_t reason_size);
    void (*log)(void *ctx, const char *app_id, int level, const char *message);
    uint64_t (*now_ms)(void *ctx);
    /** Wall-clock epoch ms for UTC cron evaluation; NULL uses CLOCK_REALTIME. */
    uint64_t (*wall_ms)(void *ctx);
    /* edgeos:app@2.0.0 product backends; NULL returns not_supported. */
    int (*command_submit)(void *ctx, const char *app_id, uint32_t handle,
                          const app_host_sample_t *value, const char *req_id, char *out_req_id,
                          size_t out_req_id_cap, char *reason, size_t reason_size);
    int (*stream_pull)(void *ctx, const char *app_id, const uint32_t *allowed_handles,
                       size_t allowed_count, uint64_t after_cursor, uint32_t limit,
                       app_host_stream_record_t *records, size_t cap, size_t *count, char *reason,
                       size_t reason_size);
    int (*stream_ack)(void *ctx, const char *app_id, uint64_t cursor, char *reason,
                      size_t reason_size);
    int (*secret_get)(void *ctx, const char *app_id, const char *key, char *out, size_t cap,
                      char *reason, size_t reason_size);
    int (*alarm_raise)(void *ctx, const char *source, const char *code, const char *severity,
                       const char *detail, char *reason, size_t reason_size);
    int (*alarm_clear)(void *ctx, const char *source, const char *code, char *reason,
                       size_t reason_size);
    int (*history_query)(void *ctx, const char *app_id, uint32_t handle, const char *scope,
                         uint64_t start_ms, uint64_t end_ms, uint32_t max_rows,
                         app_host_history_row_t *rows, size_t cap, size_t *count, char *reason,
                         size_t reason_size);
    int (*action_ack)(void *ctx, const char *app_id, const char *req_id, int ok,
                      const char *result_json, const char *code, char *reason,
                      size_t reason_size);
} app_host_product_ports_t;

typedef struct {
    int32_t sub_id;
    app_host_event_cb_t on_event;
    void *event_ctx;
} app_host_point_sub_t;

typedef struct {
    uint32_t handle;
    uint64_t generation;
    uint8_t used;
} app_host_resolved_t;

typedef struct {
    const char *app_id;
    const app_host_product_ports_t *product;
    app_grant_cache_t *grants;
    acl_resolver_t resolver;
    app_host_point_sub_t subscriptions[APP_HOST_MAX_SUBSCRIPTIONS];
    app_host_resolved_t resolved[APP_HOST_MAX_RESOLVED];
    /** Product handles the caller may read through stream_pull (set per call). */
    uint32_t allowed_handles[APP_HOST_MAX_TAGS];
    /** Orders app point publishes sharing one source_ts (history dedup key). */
    uint64_t publish_seq;
    /* health_report state (in-memory, CLOCK_MONOTONIC via product now_ms). */
    uint8_t health_status;
    uint32_t health_error_count;
    uint64_t health_last_ms;
    uint32_t health_timeout_ms;
    int health_expired;
    /** Borrowed per-app shm hot-path channel (#627); NULL = JSON only.
     * The runtime owns it and must detach() before freeing either. */
    app_point_shm_t *point_shm;
    int point_shm_dirty_token; /**< point_store subscription, 0 = none */
} app_host_product_ctx_t;

/** Wire the Host ABI callbacks. ctx must outlive the server. */
void app_host_product_ports_init(app_host_ports_t *ports, app_host_product_ctx_t *ctx);

/** Release the point_store dirty subscription taken by init. Idempotent. */
void app_host_product_ports_detach(app_host_product_ctx_t *ctx);

/**
 * Drain queued shm publishes through the same authorization as the JSON
 * publish path. debit(calls, publishes) charges the server rate budget;
 * a refused debit drops the entry. No-op without a channel.
 */
void app_host_product_ports_service_point_shm(
    app_host_product_ctx_t *ctx, int (*debit)(void *debit_ctx, uint32_t calls, uint32_t publishes),
    void *debit_ctx);

/** CLOCK_MONOTONIC milliseconds; apps must not see wall-clock jumps. */
uint64_t app_host_product_now_ms(void);

#endif /* APP_HOST_PRODUCT_PORTS_H */
