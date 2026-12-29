#ifndef APP_HOST_SERVER_INTERNAL_H
#define APP_HOST_SERVER_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <cjson/cJSON.h>
#include <uv.h>

#include "app_host_schedule.h"
#include "edge_app_host.h"

#define APP_HOST_MAX_SUBSCRIPTIONS 256
#define APP_HOST_EVENT_QUEUE_CAP 256
#define APP_HOST_EVENT_KIND_SIZE 32
#define APP_HOST_EVENT_PAYLOAD_SIZE 4096
#define APP_HOST_ACK_TIMEOUT_MS 5000
/* End-to-end cap on one serialized event frame: a worst-case JSON-escaped
 * payload plus the fixed envelope. */
#define APP_HOST_EVENT_FRAME_CAP (APP_HOST_EVENT_PAYLOAD_SIZE * 6u + 1024u)
/* shortcut: 2KB setting values; raise with the per-field size cap if apps need more. */
#define APP_HOST_SETTING_SIZE 2048
#define APP_HOST_MAX_PENDING_COMMANDS 16
#define APP_HOST_REQ_ID_SIZE 64
#define APP_HOST_MAX_PENDING_ACTION_SUBMITS 8u

/* One active wire subscription. Owner: app_host_server_t, loop thread only. */
typedef struct {
    int32_t hub_sub_id; /**< 0 = free slot; > 0 = opaque product token */
    uint32_t handle;    /**< app-facing point handle; never 0 while active */
    uint8_t has_last;
    app_host_sample_t last;
    double deadband;
    uint32_t min_interval_ms;
    uint32_t max_interval_ms;
    uint64_t last_send_ms;
} app_host_subscription_t;

/* One queued event. Mutex-protected. Point events merge by handle; platform
 * events never merge and belong to no subscription. */
typedef struct {
    uint8_t platform;
    uint8_t keepalive;
    uint32_t handle;
    union {
        app_host_sample_t sample;
        struct {
            char kind[APP_HOST_EVENT_KIND_SIZE];
            char payload[APP_HOST_EVENT_PAYLOAD_SIZE];
        } platform_event;
    } data;
} app_host_queued_event_t;

enum {
    APP_HOST_HANDLE_PIPE = 1u << 0,
    APP_HOST_HANDLE_WAKE = 1u << 1,
    APP_HOST_HANDLE_TIMER = 1u << 2,
    APP_HOST_HANDLE_TICK = 1u << 3,
    APP_HOST_HANDLE_SCHEDULE = 1u << 4,
    APP_HOST_HANDLE_SHM_WAKE = 1u << 5,
};

enum {
    APP_INFLIGHT_COMMAND = 1u,
    APP_INFLIGHT_ACTION = 2u,
};

#define APP_HOST_MAX_SCHEDULE_JOBS 8u
#define APP_HOST_SCHEDULE_POLL_MS 100u

typedef struct {
    uint8_t used;
    char task_id[APP_HOST_CRON_TASK_ID_SIZE];
    char expr[128];
    int64_t last_wall_ms;
} app_host_schedule_job_t;

typedef struct {
    int active;
    uint8_t kind; /* APP_INFLIGHT_COMMAND or APP_INFLIGHT_ACTION */
    char req_id[APP_HOST_REQ_ID_SIZE];
    uint64_t deadline_ms;
    app_host_command_done_cb_t cb;
    void *ctx;
} app_host_pending_command_t;

/* Off-loop action_invoke handoff to the loop thread. Protected by queue_lock. */
typedef struct {
    uint8_t used;
    char action_id[APP_HOST_REQ_ID_SIZE];
    char req_id[APP_HOST_REQ_ID_SIZE];
    uint64_t deadline_ms;
    app_host_command_done_cb_t cb;
    void *ctx;
    char args_json[APP_HOST_EVENT_PAYLOAD_SIZE];
} app_host_pending_action_submit_t;

struct app_host_server_s {
    uv_pipe_t pipe;
    uv_async_t wake;
    uv_timer_t keepalive;
    uv_timer_t tick;
    uv_timer_t schedule;
    uv_poll_t shm_wake;
    int shm_wake_fd;
    app_host_point_shm_service_fn shm_service;
    void *shm_service_ctx;
    uv_thread_t loop_thread;
    const app_host_ports_t *ports;
    uint8_t *buffer;
    size_t len;
    size_t cap;
    int closing; /* written under queue_lock by the loop thread */
    uint8_t closed;            /* every uv close callback has run */
    uint8_t returned;          /* create returned this server to its owner */
    uint8_t destroy_requested; /* owner called destroy before close finished */
    uint8_t settings_watched; /* written under queue_lock by the loop thread */
    app_host_closed_cb_t on_closed;
    void *closed_ctx;
    uint64_t rate_window_ms;
    uint32_t calls_in_window;
    uint32_t publishes_in_window;

    /* Loop-owned event state. */
    uv_loop_t *loop;
    app_host_subscription_t subs[APP_HOST_MAX_SUBSCRIPTIONS];
    uint64_t next_event_id;
    uint64_t pending_event_id; /* 0 = nothing in flight */
    uint64_t pending_since_ms; /* uv_now when pending_event_id was sent */
    uint64_t ack_timeouts;     /* events dropped for a missing ack */
    uint64_t oversize_frames;  /* event frames dropped for exceeding the cap */
    uint8_t pending_tick;      /* the in-flight event is a tick */
    char pending_kind[APP_HOST_EVENT_KIND_SIZE]; /* platform kind in flight, "" for point */
    app_host_event_ack_cb_t event_ack_cb;
    void *event_ack_ctx;
    app_host_hello_ack_cb_t hello_ack_cb;
    void *hello_ack_ctx;
    uint8_t hello_expected; /* sidecar must ack the token-bearing hello before RUNNING */
    uint8_t hello_acked;
    uint32_t tick_ms;
    uint64_t ticks_enqueued;
    uint64_t ticks_skipped;
    /* ADR-0024 CPU/I/O 分离计量累计（v2 处理器，loop 线程） */
    uint64_t cpu_total_ns;
    uint64_t io_wait_total_ns;
    uint64_t cpu_over_budget_count;
    app_host_pending_command_t commands[APP_HOST_MAX_PENDING_COMMANDS];
    /* Reused loop-thread scratch for v2 batch/stream handlers (no hot-path heap). */
    app_host_batch_item_t v2_batch[64];
    app_host_stream_record_t v2_records[64];
    app_host_history_row_t v2_history[500];
    app_host_point_info_t v2_points[64];
    app_host_schedule_job_t schedule_jobs[APP_HOST_MAX_SCHEDULE_JOBS];
    app_host_queued_event_t drain_event; /* loop-thread scratch for server_drain */
    uint8_t handles_open;
    int closes_outstanding;
    /* Reused buffers for setting_get: no per-call allocation on the loop. */
    char setting_value[APP_HOST_SETTING_SIZE];
    char setting_frame[APP_HOST_SETTING_SIZE + 128];

    /* Written by the publisher's thread under queue_lock. */
    uv_mutex_t queue_lock;
    app_host_queued_event_t queue[APP_HOST_EVENT_QUEUE_CAP];
    size_t queue_head;
    size_t queue_count;
    uint64_t dropped_events;
    app_host_pending_action_submit_t action_submits[APP_HOST_MAX_PENDING_ACTION_SUBMITS];
};


/* Shared server helpers used by the host-v2 handler translation unit. */
void ah_secure_zero(void *ptr, size_t len);
int ah_send_json(app_host_server_t *srv, const char *json);
int ah_send_json_sensitive(app_host_server_t *srv, const char *json);
void ah_send_error(app_host_server_t *srv, uint64_t id, const char *code);
const char *ah_quality_name(uint8_t quality);
int ah_json_escape(const char *text, char *out, size_t cap);
int ah_sample_value_json(const app_host_sample_t *sample, char *out, size_t cap);
int ah_parse_sample(cJSON *sample_json, app_host_sample_t *out);
int ah_parse_sample_value(cJSON *value, app_host_sample_t *out);
int ah_json_u32(cJSON *item, uint32_t *out);
int ah_json_u64(cJSON *item, uint64_t *out);
int ah_json_i64(cJSON *item, int64_t *out);
app_host_pending_command_t *ah_find_command(app_host_server_t *srv, const char *req_id,
                                            uint8_t kind);
int ah_server_is_loop_thread(const app_host_server_t *srv);
void ah_settle_command(app_host_server_t *srv, app_host_pending_command_t *slot, int ok,
                       const char *code, const char *detail);
bool app_host_rate_debit(app_host_server_t *srv, uint32_t calls, uint32_t publishes);
int app_host_v2_dispatch(app_host_server_t *srv, uint64_t id, const char *fn, cJSON *args);
int ah_queue_platform_event(app_host_server_t *srv, const char *kind, const char *payload_json,
                            int drop_oldest);
void ah_keepalive_rearm(app_host_server_t *srv);
void ah_server_drain(app_host_server_t *srv);
void ah_drain_action_submits(app_host_server_t *srv);
void ah_fail_action_submits(app_host_server_t *srv);

#endif
