/**
 * @file edge_app_host_backend.h
 * @brief Shared Host ABI backend skeleton for DCU/IEMS app-host ports.
 *
 * Anti-drift rule for targets/common (Stage 2, #645): common holds only the
 * isomorphic product skeleton (startup / assembly / lifecycle / port
 * mechanics) that at least two products already carry. Business logic stays
 * in domain/, components/ or the product target; a helper is lifted here only
 * on its second encounter, never speculatively for a future product.
 *
 * These functions are the product-independent halves of the per-product
 * app_host_ports backends (datahub subscribe/publish, settings, KV, stream,
 * secret, history). The product keeps thin wrappers that bind its own ctx
 * (hub/db/node), tag mapping, command and alarm semantics, and validation
 * order; everything below takes explicit parameters so a wrapper never has
 * to mirror product state into a second struct.
 */
#ifndef EDGE_APP_HOST_BACKEND_H
#define EDGE_APP_HOST_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_host_product_ports.h"
#include "app_stream_sqlite.h"
#include "datahub.h"
#include "edge_latest_value_port.h"

#ifdef __cplusplus
extern "C" {
#endif

struct sqlite3;
struct sqlite_svc_s;
typedef struct sqlite_svc_s sqlite_svc_t;

/** Write a WIT error code into @p reason (when present) and return -1. */
int edge_app_host_backend_fail(char *reason, size_t cap, const char *code);

/* Port callbacks with product-independent bodies; ctx is ignored, so products
 * assign them directly into app_host_product_ports_t. */
void edge_app_host_backend_log(void *ctx, const char *app_id, int level, const char *message);
uint64_t edge_app_host_backend_now_ms(void *ctx);  /**< CLOCK_MONOTONIC ms */
uint64_t edge_app_host_backend_wall_ms(void *ctx); /**< CLOCK_REALTIME ms */

/**
 * Subscribe @p on_event to @p subscription_tag on @p hub, recording the bridge
 * in the caller's slot arrays. Events report @p handle when @p report_handle
 * (the app resolved a product handle that maps to a different native tag),
 * otherwise the message tag itself.
 */
int edge_app_host_backend_subscribe(datahub_t *hub, int32_t *bridge_ids, void **bridge_ptrs,
                                    size_t bridge_cap, uint32_t handle,
                                    uint32_t subscription_tag, bool report_handle,
                                    app_host_event_cb_t on_event, void *event_ctx,
                                    int32_t *out_sub_id, char *reason, size_t reason_size);
int edge_app_host_backend_unsubscribe(datahub_t *hub, int32_t *bridge_ids, void **bridge_ptrs,
                                      size_t bridge_cap, int32_t sub_id);

int edge_app_host_backend_publish(datahub_t *hub, edge_latest_value_port_t latest_value,
                                  uint32_t handle, const app_host_sample_t *sample,
                                  char *reason, size_t reason_size);

int edge_app_host_backend_setting_get(sqlite_svc_t *db, const char *app_id, const char *key,
                                      char *out, size_t cap, char *reason, size_t reason_size);
int edge_app_host_backend_kv_get(sqlite_svc_t *db, const char *app_id, const char *key,
                                 char *out, size_t cap, char *reason, size_t reason_size);
int edge_app_host_backend_kv_set(sqlite_svc_t *db, const char *app_id, const char *key,
                                 const char *value, char *reason, size_t reason_size);
int edge_app_host_backend_kv_delete(sqlite_svc_t *db, const char *app_id, const char *key,
                                    char *reason, size_t reason_size);

/** Map an app-visible handle to the native stream tag; NULL means identity. */
typedef uint32_t (*edge_app_host_native_handle_fn)(uint32_t handle);

/**
 * Stream pull over an already-resolved DB handle. The caller validates its
 * product arguments (and their reason codes) first; with @p native_handle
 * set, allowed handles are translated for the query and row handles are
 * translated back to the app-visible handle.
 */
int edge_app_host_backend_stream_pull(struct sqlite3 *db, app_stream_schema_t schema,
                                      edge_app_host_native_handle_fn native_handle,
                                      const char *app_id, const uint32_t *allowed_handles,
                                      size_t allowed_count, uint64_t after_cursor, uint32_t limit,
                                      app_host_stream_record_t *records, size_t cap,
                                      size_t *count, char *reason, size_t reason_size);
int edge_app_host_backend_stream_ack(struct sqlite3 *db, const char *app_id, uint64_t cursor,
                                     char *reason, size_t reason_size);

/** Secret read; @p out is wiped before validation and on every failure. */
int edge_app_host_backend_secret_get(sqlite_svc_t *db,
                                     const char *(*device_key_path)(void *ctx),
                                     const char *app_id, const char *key, char *out, size_t cap,
                                     char *reason, size_t reason_size);

/**
 * History query over an already-resolved DB handle and native tag. The caller
 * validates its product arguments (and zeroes *count) first.
 */
int edge_app_host_backend_history_query(struct sqlite3 *db, app_stream_schema_t schema,
                                        uint32_t native_handle, const char *app_id,
                                        const char *scope, uint64_t start_ms, uint64_t end_ms,
                                        uint32_t max_rows, app_host_history_row_t *rows,
                                        size_t *count, char *reason,
                                        size_t reason_size);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_APP_HOST_BACKEND_H */
