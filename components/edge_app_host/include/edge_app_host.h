/**
 * @file edge_app_host.h
 * @brief Host side of the app ABI v1: framed JSON over an inherited socketpair.
 *
 * The app (SDK client) sends {"id":N,"fn":"point_resolve","args":{...}} as a
 * 4-byte big-endian length plus UTF-8 JSON. The host answers
 * {"id":N,"ok":true,"result":{...}} or {"id":N,"ok":false,"code":"..."}.
 * Values, quality and error codes follow sdk/wit/app.v1.wit.
 */
#ifndef EDGE_APP_HOST_H
#define EDGE_APP_HOST_H

#include <stddef.h>
#include <stdint.h>

typedef struct uv_loop_s uv_loop_t;

#define APP_HOST_REASON_SIZE 64
#define APP_HOST_TEXT_SIZE 64
#define APP_HOST_POINT_NAME_SIZE 128
#define APP_HOST_KV_VALUE_MAX 2047u /* fits APP_HOST_SETTING_SIZE with NUL */
#define APP_HOST_MAX_FRAME (1024u * 1024u)

typedef enum {
    APP_HOST_VALUE_FLOAT = 0,
    APP_HOST_VALUE_INTEGER,
    APP_HOST_VALUE_BOOLEAN,
    APP_HOST_VALUE_TEXT,
} app_host_value_kind_t;

typedef enum {
    APP_HOST_ACCESS_READ = 0,
    APP_HOST_ACCESS_PUBLISH,
} app_host_access_t;

typedef enum {
    APP_HOST_QUALITY_GOOD = 0,
    APP_HOST_QUALITY_BAD,
    APP_HOST_QUALITY_UNCERTAIN,
} app_host_quality_t;

typedef struct {
    uint8_t kind; /**< app_host_value_kind_t */
    uint8_t quality;
    double number;
    int64_t integer;
    int boolean;
    char text[APP_HOST_TEXT_SIZE];
    uint64_t source_ts;
} app_host_sample_t;

/** edgeos:app@2.0.0 host-v2 value records. */
typedef enum {
    APP_HOST_HEALTH_ONLINE = 0,
    APP_HOST_HEALTH_DEGRADED = 1,
    APP_HOST_HEALTH_OFFLINE = 2,
} app_host_health_t;

typedef struct {
    uint32_t handle;
    app_host_sample_t sample;
} app_host_batch_item_t;

typedef struct {
    uint64_t cursor;
    uint32_t handle;
    uint64_t ts_ms;
    app_host_sample_t sample;
} app_host_stream_record_t;

typedef struct {
    char req_id[64];
    int ok;
    char code[APP_HOST_REASON_SIZE];
    char detail[128];
} app_host_command_ack_t;

/** One bounded point history row returned by point_history_query. */
typedef struct {
    uint64_t ts_ms;
    app_host_sample_t sample;
} app_host_history_row_t;

/** One authorized point returned by point_list. */
typedef struct {
    uint32_t handle;
    char name[APP_HOST_POINT_NAME_SIZE];
    uint8_t access; /**< app_host_access_t */
} app_host_point_info_t;

/**
 * Change-stream sink. Invoked from the publisher's thread while the data source
 * holds its subscription lock. It copies *sample and returns; it must not call
 * back into the port, the data source, or the socket. `event_ctx` is borrowed
 * and stays valid until unsubscribe returns.
 */
typedef void (*app_host_event_cb_t)(void *event_ctx, uint32_t handle,
                                    const app_host_sample_t *sample);

/**
 * Host callbacks. Return 0 on success. On failure return -1 and put a WIT
 * error code in reason: denied_not_granted, denied_scope, denied_expired,
 * denied_revoked, denied_policy, denied_quota, denied_package_mismatch,
 * denied_abi, invalid_manifest, not_found, stale, busy, invalid, internal.
 */
typedef struct {
    void *ctx;
    int (*resolve)(void *ctx, const char *name, uint32_t *handle, uint8_t *access, char *reason,
                   size_t reason_size);
    int (*read)(void *ctx, uint32_t handle, app_host_sample_t *out, char *reason,
                size_t reason_size);
    int (*publish)(void *ctx, uint32_t handle, const app_host_sample_t *sample, char *reason,
                   size_t reason_size);

    /**
     * Re-check read access for a handle before a queued event is written.
     * Called on the server's loop thread. Return 0 when delivery may continue;
     * a failure drops the event and releases the subscription. NULL means the
     * product has no revocation check.
     */
    int (*allow)(void *ctx, uint32_t handle, char *reason, size_t reason_size);

    /**
     * Register a change subscription for handle. Called on the server's loop
     * thread. The implementation validates the handle, authorizes read access,
     * registers with its data source, and arranges for
     * on_event(event_ctx, handle, &sample) on every change. *out_sub_id receives
     * an opaque token (> 0) for unsubscribe. The implementation must not invoke
     * on_event after unsubscribe returns.
     */
    int (*subscribe)(void *ctx, uint32_t handle, app_host_event_cb_t on_event, void *event_ctx,
                     int32_t *out_sub_id, char *reason, size_t reason_size);

    /** Release tokens from subscribe. Called on the loop thread. */
    int (*unsubscribe)(void *ctx, int32_t sub_id);

    /**
     * Read one setting of the calling app. Writes the value as NUL-terminated
     * JSON text into out. Return 0 on success, otherwise -1 with a code in
     * reason: not_found, not_set, too_large, internal. Called on the loop thread.
     */
    int (*setting_get)(void *ctx, const char *key, char *out, size_t cap, char *reason,
                       size_t reason_size);

    /**
     * App-private KV with the manifest storage_kb quota. Both are optional;
     * NULL returns "not_supported". Values are JSON text. kv_set returns -1
     * with "denied_quota" when the write would exceed the app's limit.
     */
    int (*kv_get)(void *ctx, const char *key, char *out, size_t cap, char *reason,
                  size_t reason_size);
    int (*kv_set)(void *ctx, const char *key, const char *value_json, char *reason,
                  size_t reason_size);
    int (*kv_delete)(void *ctx, const char *key, char *reason, size_t reason_size);

    void (*log)(void *ctx, int level, const char *message);
    uint64_t (*now_ms)(void *ctx);
    /** Per-second host-call and publish budgets; 0 = unlimited. */
    uint32_t calls_per_sec;
    uint32_t publish_per_sec;
    /** Manifest tick period; 0 disables the periodic tick event. */
    uint32_t tick_ms;
    /* edgeos:app@2.0.0 host-v2 ports; NULL returns not_supported/invalid. */
    int (*publish_batch)(void *ctx, const app_host_batch_item_t *items, size_t count,
                         uint32_t *accepted, char *reason, size_t reason_size);
    int (*health_report)(void *ctx, uint8_t status, uint32_t error_count, const char *detail,
                         char *reason, size_t reason_size);
    void (*health_tick)(void *ctx);
    /** Absolute product-clock ms of the next health expiry, or 0 when none. */
    uint64_t (*health_deadline_ms)(void *ctx);
    int (*command_submit)(void *ctx, uint32_t handle, const app_host_sample_t *value,
                          const char *req_id, char *out_req_id, size_t out_req_id_cap,
                          char *reason, size_t reason_size);
    int (*stream_pull)(void *ctx, uint64_t after_cursor, uint32_t limit,
                       app_host_stream_record_t *records, size_t cap, size_t *count, char *reason,
                       size_t reason_size);
    int (*stream_ack)(void *ctx, uint64_t cursor, char *reason, size_t reason_size);
    int (*secret_get)(void *ctx, const char *key, char *out, size_t cap, char *reason,
                      size_t reason_size);
    int (*alarm_raise)(void *ctx, const char *code, const char *severity, const char *detail,
                       char *reason, size_t reason_size);
    int (*alarm_clear)(void *ctx, const char *code, char *reason, size_t reason_size);
    int (*point_history_query)(void *ctx, uint32_t handle, uint64_t start_ms, uint64_t end_ms,
                               uint32_t max_rows, app_host_history_row_t *rows, size_t cap,
                               size_t *count, char *reason, size_t reason_size);
    int (*action_ack)(void *ctx, const char *req_id, int ok, const char *result_json,
                      const char *code, char *reason, size_t reason_size);
    /** Paginated authorized point inventory; writes up to limit entries. */
    int (*point_list)(void *ctx, uint32_t offset, uint32_t limit, app_host_point_info_t *out,
                      size_t cap, size_t *count, char *reason, size_t reason_size);
    /** Gate schedule.cron job registration; NULL rejects every job. */
    int (*schedule_cron)(void *ctx, const char *task_id, const char *cron_expr, char *reason,
                         size_t reason_size);
    /** Wall-clock epoch milliseconds for UTC cron evaluation; NULL uses CLOCK_REALTIME. */
    uint64_t (*wall_ms)(void *ctx);
} app_host_ports_t;

typedef void (*app_host_command_done_cb_t)(void *ctx, const char *req_id, int ok, const char *code,
                                           const char *detail);

typedef struct app_host_server_s app_host_server_t;

/** Runs once the server has closed; the callback must call
 * app_host_server_destroy() before dropping its pointer. ctx must outlive it. */
typedef void (*app_host_closed_cb_t)(void *ctx);

/**
 * Take ownership of fd and serve host calls on the loop. Returns NULL when
 * allocation or uv_pipe_open fails. on_closed runs after the server's pipe is
 * closed; destroying the server there releases it. Without a callback the
 * owner calls app_host_server_destroy() after the loop drains the close.
 */
app_host_server_t *app_host_server_create_ex(uv_loop_t *loop, int fd,
                                             const app_host_ports_t *ports,
                                             app_host_closed_cb_t on_closed, void *closed_ctx);

/** create_ex without a close notification. */
app_host_server_t *app_host_server_create(uv_loop_t *loop, int fd, const app_host_ports_t *ports);

/**
 * Attach the shm publish-ring wake eventfd (#627). The server polls it on
 * the loop and calls service(ctx, debit, debit_ctx) to drain queued
 * publishes; debit charges the same per-second call/publish budget as
 * JSON frames. Call once, on the loop thread, before the app starts.
 * The fd stays borrowed (the channel owner closes it after server close).
 * Returns 0 on success.
 */
typedef int (*app_host_rate_debit_fn)(void *debit_ctx, uint32_t calls, uint32_t publishes);
typedef void (*app_host_point_shm_service_fn)(void *ctx, app_host_rate_debit_fn debit,
                                              void *debit_ctx);
int app_host_server_set_point_shm_wake(app_host_server_t *srv, int wake_fd,
                                       app_host_point_shm_service_fn service, void *ctx);

/** Stop reading, close fd and release the server. Safe after a natural close;
 * call it exactly once. */
void app_host_server_destroy(app_host_server_t *srv);

/**
 * Observe platform-event acks. cb runs on the loop thread with the kind of the
 * event the app just acknowledged. NULL clears. Only platform events are
 * reported; point events keep their own keepalive/ack accounting.
 */
typedef void (*app_host_event_ack_cb_t)(void *ctx, const char *kind);
void app_host_server_set_event_ack_cb(app_host_server_t *srv, app_host_event_ack_cb_t cb,
                                      void *ctx);

/**
 * Require the sidecar hello ack ({id:0,ok:true,result:{abi:"1.0.0"}}) before the
 * app is considered running. cb runs once, on the loop thread, when a valid ack
 * arrives; a missing or malformed ack never invokes it.
 */
typedef void (*app_host_hello_ack_cb_t)(void *ctx);
void app_host_server_expect_hello_ack(app_host_server_t *srv, app_host_hello_ack_cb_t cb,
                                      void *ctx);

/**
 * Queue one platform event (kind plus a JSON text payload) for the app. The
 * queue is mutex-protected, so any thread may call this; delivery itself stays
 * on the loop thread and waits for the previous event's ack, like point
 * events. Returns 0 when queued (the oldest event is dropped if the queue is
 * full), -1 when the server is closing or kind/payload_json does not fit the
 * bounded sizes. kind is [A-Za-z0-9_.-] and is sent as-is; payload_json must
 * be valid JSON text and is escaped into a JSON string.
 */
int app_host_server_post_platform_event(app_host_server_t *srv, const char *kind,
                                        const char *payload_json);

/**
 * Queue a settings_changed platform event when the app called setting_watch on
 * this connection. The payload is {"key":"<key>"}; the value is never sent.
 * Returns 0 when queued, -1 when the app never watched, the server is closing,
 * or key/payload does not fit the bounded sizes. Safe from any thread.
 */
int app_host_server_post_settings_changed(app_host_server_t *srv, const char *key);

/**
 * Core-to-driver command write (v2). The product safety pipeline must approve
 * the write before calling this. Queues app_on_event kind="command_write" with
 * payload {req_id, handle, value, deadline_ms}; deadline_ms is an absolute
 * CLOCK_MONOTONIC millisecond timestamp. The app settles with command_ack;
 * missing ack or disconnect settles fail-closed via cb. Returns 0 queued,
 * -1 invalid, -2 busy (16 in flight).
 */
int app_host_server_send_command_write(app_host_server_t *srv, const char *req_id, uint32_t handle,
                                       const app_host_sample_t *value, uint64_t deadline_ms,
                                       app_host_command_done_cb_t cb, void *ctx);

/**
 * MCP/UI action invoke (v2). edge_mcp_bus must enforce L0..L3 and five-anti
 * before calling this. Queues app_on_event kind="action_invoke" with payload
 * {action_id, req_id, args, deadline_ms}; deadline_ms is absolute CLOCK_MONOTONIC.
 * The app settles with action_ack; timeout or disconnect settles fail-closed
 * via cb. Returns 0 queued, -1 invalid, -2 busy (16 in flight).
 */
int app_host_server_send_action_invoke(app_host_server_t *srv, const char *action_id,
                                       const char *req_id, const char *args_json,
                                       uint64_t deadline_ms, app_host_command_done_cb_t cb,
                                       void *ctx);

/**
 * Cron schedule fire (v2). Queues app_on_event kind="schedule_fire" with
 * payload {task_id, wall_ms}. Returns 0 queued, -1 invalid/closing.
 */
int app_host_server_send_schedule_fire(app_host_server_t *srv, const char *task_id,
                                       uint64_t wall_ms);

/**
 * Add/remove a UTC 5-field cron job whose schedule_fire events are driven by
 * the server's libuv scheduler timer using ports->wall_ms. Registration is
 * checked through ports->schedule_cron (capability schedule.cron). Returns 0
 * ok, -1 invalid/denied/duplicate/full.
 */
int app_host_server_add_schedule(app_host_server_t *srv, const char *task_id,
                                 const char *cron_expr);
int app_host_server_remove_schedule(app_host_server_t *srv, const char *task_id);
/** Remove every registered cron job and stop the scheduler timer. */
void app_host_server_clear_schedules(app_host_server_t *srv);
/** Number of currently registered cron jobs (diagnostics/tests). */
size_t app_host_server_schedule_count(const app_host_server_t *srv);

/** Product-clock milliseconds from ports->now_ms (virtual clock in tests). */
uint64_t app_host_server_now_ms(const app_host_server_t *srv);

/**
 * Tick counters for telemetry and tests. enqueued counts tick events queued;
 * skipped counts periods where a tick was already queued or in flight, or the
 * queue was full. Point events are never displaced to make room for a tick.
 */
void app_host_server_tick_counters(const app_host_server_t *srv, uint64_t *enqueued,
                                   uint64_t *skipped);

/** ADR-0024 CPU/I/O 分离计量累计：CPU 总量、I/O 等待总量、CPU 超预算次数。 */
void app_host_server_cpu_counters(const app_host_server_t *srv, uint64_t *cpu_ns,
                                  uint64_t *io_wait_ns, uint64_t *over_budget);

#endif /* EDGE_APP_HOST_H */
