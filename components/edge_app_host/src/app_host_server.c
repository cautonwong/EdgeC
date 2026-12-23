/**
 * @file app_host_server.c
 * @brief Host side of the app ABI v1 over an inherited socketpair.
 */

#include "edge_app_host.h"
#include "app_host_server_internal.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cjson/cJSON.h>
#include <uv.h>

typedef struct {
    uv_write_t req;
    char *data;
    size_t len;
    uint8_t sensitive;
} write_req_t;

_Static_assert(APP_HOST_EVENT_QUEUE_CAP >= APP_HOST_MAX_SUBSCRIPTIONS,
               "merge-by-handle bounds the queue to the active subscription count");

static void server_drain(app_host_server_t *srv);
static void keepalive_rearm(app_host_server_t *srv);
bool app_host_rate_debit(app_host_server_t *srv, uint32_t calls, uint32_t publishes);

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_be32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)((value >> 24) & 0xffu);
    p[1] = (uint8_t)((value >> 16) & 0xffu);
    p[2] = (uint8_t)((value >> 8) & 0xffu);
    p[3] = (uint8_t)(value & 0xffu);
}

static const char *access_name(uint8_t access) {
    return access == APP_HOST_ACCESS_PUBLISH ? "publish" : "read";
}

const char *ah_quality_name(uint8_t quality) {
    switch (quality) {
    case APP_HOST_QUALITY_BAD: return "bad";
    case APP_HOST_QUALITY_UNCERTAIN: return "uncertain";
    default: return "good";
    }
}

static int parse_quality(const char *text, uint8_t *out) {
    if (strcmp(text, "good") == 0) {
        *out = APP_HOST_QUALITY_GOOD;
        return 0;
    }
    if (strcmp(text, "bad") == 0) {
        *out = APP_HOST_QUALITY_BAD;
        return 0;
    }
    if (strcmp(text, "uncertain") == 0) {
        *out = APP_HOST_QUALITY_UNCERTAIN;
        return 0;
    }
    return -1;
}

static int valid_error_code(const char *code) {
    static const char *known[] = {
        "denied_not_granted", "denied_scope",     "denied_expired", "denied_revoked",
        "denied_policy",      "denied_quota",     "denied_package_mismatch",
        "denied_abi",         "invalid_manifest", "not_found",      "stale",
        "busy",               "invalid",          "internal",       "protocol",
        "transport",          "rate_limited",     "not_supported",  "not_set",
        "too_large",          NULL};
    for (int i = 0; known[i]; i++) {
        if (strcmp(code, known[i]) == 0) return 1;
    }
    return 0;
}

int ah_json_escape(const char *text, char *out, size_t cap) {
    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        const char *rep = NULL;
        char uni[8];
        switch (*p) {
            case '"': rep = "\\\""; break;
            case '\\': rep = "\\\\"; break;
            case '\n': rep = "\\n"; break;
            case '\r': rep = "\\r"; break;
            case '\t': rep = "\\t"; break;
            default:
                if (*p < 0x20) {
                    snprintf(uni, sizeof(uni), "\\u%04x", *p);
                    rep = uni;
                }
                break;
        }
        if (rep) {
            size_t n = strlen(rep);
            if (used + n + 1 > cap) return -1;
            memcpy(out + used, rep, n);
            used += n;
        } else {
            if (used + 2 > cap) return -1;
            out[used++] = (char)*p;
        }
    }
    out[used] = '\0';
    return 0;
}

void ah_secure_zero(void *ptr, size_t len) {
    volatile unsigned char *bytes = (volatile unsigned char *)ptr;
    while (len--) *bytes++ = 0;
}

static void free_write_req(write_req_t *write) {
    if (!write) return;
    if (write->sensitive && write->data) ah_secure_zero(write->data, write->len);
    free(write->data);
    free(write);
}

static void on_write(uv_write_t *req, int status) {
    (void)status;
    write_req_t *write = (write_req_t *)req;
    free_write_req(write);
}

static int send_json_impl(app_host_server_t *srv, const char *json, int sensitive) {
    if (!srv || !json) return -1;
    size_t len = strlen(json);
    write_req_t *write = calloc(1, sizeof(*write));
    if (!write) return -1;
    write->data = malloc(len + 4);
    if (!write->data) {
        free(write);
        return -1;
    }
    write->len = len + 4;
    write->sensitive = (uint8_t)(sensitive ? 1 : 0);
    write_be32((uint8_t *)write->data, (uint32_t)len);
    memcpy(write->data + 4, json, len);
    uv_buf_t buf = uv_buf_init(write->data, (unsigned)(len + 4));
    if (uv_write(&write->req, (uv_stream_t *)&srv->pipe, &buf, 1, on_write) != 0) {
        free_write_req(write);
        return -1;
    }
    return 0;
}

int ah_send_json(app_host_server_t *srv, const char *json) {
    return send_json_impl(srv, json, 0);
}

int ah_send_json_sensitive(app_host_server_t *srv, const char *json) {
    return send_json_impl(srv, json, 1);
}

void ah_send_error(app_host_server_t *srv, uint64_t id, const char *code) {
    if (!code || !valid_error_code(code)) code = "internal";
    char buffer[256];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":false,\"code\":\"%s\"}",
             (unsigned long long)id, code);
    (void)ah_send_json(srv, buffer);
}

int ah_sample_value_json(const app_host_sample_t *sample, char *out, size_t cap) {
    switch (sample->kind) {
        case APP_HOST_VALUE_FLOAT:
            return snprintf(out, cap, "{\"float\":%.17g}", sample->number);
        case APP_HOST_VALUE_INTEGER:
            return snprintf(out, cap, "{\"integer\":%lld}", (long long)sample->integer);
        case APP_HOST_VALUE_BOOLEAN:
            return snprintf(out, cap, "{\"boolean\":%s}", sample->boolean ? "true" : "false");
        case APP_HOST_VALUE_TEXT: {
            char escaped[APP_HOST_TEXT_SIZE * 2];
            if (ah_json_escape(sample->text, escaped, sizeof(escaped)) != 0) return -1;
            return snprintf(out, cap, "{\"text\":\"%s\"}", escaped);
        }
        default:
            return -1;
    }
}

int ah_parse_sample(cJSON *sample_json, app_host_sample_t *out) {
    if (!cJSON_IsObject(sample_json)) return -1;
    memset(out, 0, sizeof(*out));
    out->quality = APP_HOST_QUALITY_GOOD;

    cJSON *value = cJSON_GetObjectItemCaseSensitive(sample_json, "value");
    if (!cJSON_IsObject(value)) return -1;
    cJSON *item = cJSON_GetObjectItemCaseSensitive(value, "float");
    if (cJSON_IsNumber(item)) {
        if (!isfinite(item->valuedouble)) return -1;
        out->kind = APP_HOST_VALUE_FLOAT;
        out->number = item->valuedouble;
    } else if ((item = cJSON_GetObjectItemCaseSensitive(value, "integer")) && cJSON_IsNumber(item)) {
        int64_t parsed = 0;
        if (ah_json_i64(item, &parsed) != 0) return -1;
        out->kind = APP_HOST_VALUE_INTEGER;
        out->integer = parsed;
        out->number = (double)out->integer;
    } else if ((item = cJSON_GetObjectItemCaseSensitive(value, "boolean")) && cJSON_IsBool(item)) {
        out->kind = APP_HOST_VALUE_BOOLEAN;
        out->boolean = cJSON_IsTrue(item);
    } else if ((item = cJSON_GetObjectItemCaseSensitive(value, "text")) && cJSON_IsString(item)) {
        out->kind = APP_HOST_VALUE_TEXT;
        snprintf(out->text, sizeof(out->text), "%s", item->valuestring);
    } else {
        return -1;
    }

    cJSON *quality = cJSON_GetObjectItemCaseSensitive(sample_json, "quality");
    if (cJSON_IsString(quality) && parse_quality(quality->valuestring, &out->quality) != 0) {
        return -1;
    }
    cJSON *source_ts = cJSON_GetObjectItemCaseSensitive(sample_json, "source_ts");
    if (source_ts && !cJSON_IsNull(source_ts)) {
        uint64_t ts = 0;
        if (ah_json_u64(source_ts, &ts) != 0) return -1;
        out->source_ts = ts;
    }
    return 0;
}

int ah_json_u32(cJSON *item, uint32_t *out) {
    if (item == NULL || !cJSON_IsNumber(item)) return -1;
    double value = item->valuedouble;
    if (!(value >= 0.0) || value > 4294967295.0) return -1;
    uint32_t parsed = (uint32_t)value;
    if ((double)parsed != value) return -1;
    *out = parsed;
    return 0;
}

int ah_json_u64(cJSON *item, uint64_t *out) {
    if (item == NULL || !cJSON_IsNumber(item)) return -1;
    double value = item->valuedouble;
    if (!(value >= 0.0) || value > 9007199254740992.0) return -1;
    uint64_t parsed = (uint64_t)value;
    if ((double)parsed != value) return -1;
    *out = parsed;
    return 0;
}

int ah_json_i64(cJSON *item, int64_t *out) {
    if (item == NULL || !cJSON_IsNumber(item)) return -1;
    double value = item->valuedouble;
    const double limit = 9223372036854775808.0; /* 2^63; max int64 rounds up to this */
    if (!isfinite(value) || value < -limit || value >= limit) return -1;
    int64_t parsed = (int64_t)value;
    if ((double)parsed != value) return -1;
    *out = parsed;
    return 0;
}

int ah_parse_sample_value(cJSON *value, app_host_sample_t *out) {
    if (!cJSON_IsObject(value)) return -1;
    memset(out, 0, sizeof(*out));
    out->quality = APP_HOST_QUALITY_GOOD;
    cJSON *item = cJSON_GetObjectItemCaseSensitive(value, "float");
    if (cJSON_IsNumber(item)) {
        if (!isfinite(item->valuedouble)) return -1;
        out->kind = APP_HOST_VALUE_FLOAT;
        out->number = item->valuedouble;
        return 0;
    }
    item = cJSON_GetObjectItemCaseSensitive(value, "integer");
    if (cJSON_IsNumber(item)) {
        int64_t parsed = 0;
        if (ah_json_i64(item, &parsed) != 0) return -1;
        out->kind = APP_HOST_VALUE_INTEGER;
        out->integer = parsed;
        out->number = (double)out->integer;
        return 0;
    }
    item = cJSON_GetObjectItemCaseSensitive(value, "boolean");
    if (cJSON_IsBool(item)) {
        out->kind = APP_HOST_VALUE_BOOLEAN;
        out->boolean = cJSON_IsTrue(item);
        return 0;
    }
    item = cJSON_GetObjectItemCaseSensitive(value, "text");
    if (cJSON_IsString(item)) {
        out->kind = APP_HOST_VALUE_TEXT;
        snprintf(out->text, sizeof(out->text), "%s", item->valuestring);
        return 0;
    }
    return -1;
}

app_host_pending_command_t *ah_find_command(app_host_server_t *srv, const char *req_id,
                                            uint8_t kind) {
    if (!srv || !req_id || kind == 0) return NULL;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (srv->commands[i].active && srv->commands[i].kind == kind &&
            strcmp(srv->commands[i].req_id, req_id) == 0) {
            return &srv->commands[i];
        }
    }
    return NULL;
}

static app_host_pending_command_t *find_any_pending(app_host_server_t *srv, const char *req_id) {
    if (!srv || !req_id) return NULL;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (srv->commands[i].active && strcmp(srv->commands[i].req_id, req_id) == 0) {
            return &srv->commands[i];
        }
    }
    return NULL;
}

void ah_settle_command(app_host_server_t *srv, app_host_pending_command_t *slot, int ok,
                           const char *code, const char *detail) {
    if (!slot || !slot->active) return;
    app_host_command_done_cb_t cb = slot->cb;
    void *ctx = slot->ctx;
    char req_id[APP_HOST_REQ_ID_SIZE];
    snprintf(req_id, sizeof(req_id), "%s", slot->req_id);
    memset(slot, 0, sizeof(*slot));
    (void)srv;
    if (cb) cb(ctx, req_id, ok, code ? code : "", detail ? detail : "");
}

static void expire_commands(app_host_server_t *srv) {
    if (!srv) return;
    int any = 0;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (srv->commands[i].active) {
            any = 1;
            break;
        }
    }
    if (!any) return;
    uint64_t now = srv->ports->now_ms ? srv->ports->now_ms(srv->ports->ctx) : 0;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        app_host_pending_command_t *slot = &srv->commands[i];
        if (!slot->active) continue;
        if (slot->deadline_ms != 0 && now >= slot->deadline_ms) {
            ah_settle_command(srv, slot, 0, "stale", "deadline exceeded");
            if (srv->closing) return;
        }
    }
}

static void fail_all_commands(app_host_server_t *srv, const char *code, const char *detail) {
    if (!srv) return;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (srv->commands[i].active) ah_settle_command(srv, &srv->commands[i], 0, code, detail);
    }
}

static app_host_subscription_t *find_subscription(app_host_server_t *srv, uint32_t handle) {
    for (size_t i = 0; i < APP_HOST_MAX_SUBSCRIPTIONS; i++) {
        if (srv->subs[i].hub_sub_id != 0 && srv->subs[i].handle == handle) return &srv->subs[i];
    }
    return NULL;
}

/* Copies the borrowed sample into the bounded queue, merging by handle. */
static void queue_event(app_host_server_t *srv, uint32_t handle,
                        const app_host_sample_t *sample, int keepalive) {
    uv_mutex_lock(&srv->queue_lock);
    if (srv->closing) {
        uv_mutex_unlock(&srv->queue_lock);
        return;
    }
    app_host_queued_event_t *entry = NULL;
    for (size_t i = 0; i < srv->queue_count; i++) {
        app_host_queued_event_t *candidate =
            &srv->queue[(srv->queue_head + i) % APP_HOST_EVENT_QUEUE_CAP];
        if (!candidate->platform && candidate->handle == handle) {
            entry = candidate;
            break;
        }
    }
    if (!entry) {
        if (srv->queue_count == APP_HOST_EVENT_QUEUE_CAP) {
            srv->queue_head = (srv->queue_head + 1) % APP_HOST_EVENT_QUEUE_CAP;
            srv->queue_count--;
            srv->dropped_events++;
        }
        entry = &srv->queue[(srv->queue_head + srv->queue_count) % APP_HOST_EVENT_QUEUE_CAP];
        srv->queue_count++;
    }
    entry->platform = 0;
    entry->handle = handle;
    entry->keepalive = keepalive ? 1 : 0;
    entry->data.sample = *sample;
    uv_async_send(&srv->wake);
    uv_mutex_unlock(&srv->queue_lock);
}

static int valid_platform_kind(const char *kind) {
    size_t len = strlen(kind);
    if (len == 0 || len >= APP_HOST_EVENT_KIND_SIZE) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = kind[i];
        if (!(c == '_' || c == '.' || c == '-' || (c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
            return 0;
        }
    }
    return 1;
}

/* drop_oldest=0 is the tick path: a full queue skips the event instead of
 * displacing a point event. */
int ah_queue_platform_event(app_host_server_t *srv, const char *kind,
                                const char *payload_json, int drop_oldest) {
    if (!srv || !kind || !payload_json || !valid_platform_kind(kind)) return -1;
    size_t payload_len = strlen(payload_json);
    if (payload_len >= APP_HOST_EVENT_PAYLOAD_SIZE) return -1;

    uv_mutex_lock(&srv->queue_lock);
    if (srv->closing) {
        uv_mutex_unlock(&srv->queue_lock);
        return -1;
    }
    if (srv->queue_count == APP_HOST_EVENT_QUEUE_CAP) {
        if (!drop_oldest) {
            uv_mutex_unlock(&srv->queue_lock);
            return -1;
        }
        srv->queue_head = (srv->queue_head + 1) % APP_HOST_EVENT_QUEUE_CAP;
        srv->queue_count--;
        srv->dropped_events++;
    }
    app_host_queued_event_t *entry =
        &srv->queue[(srv->queue_head + srv->queue_count) % APP_HOST_EVENT_QUEUE_CAP];
    srv->queue_count++;
    entry->platform = 1;
    entry->keepalive = 0;
    entry->handle = 0;
    memcpy(entry->data.platform_event.kind, kind, strlen(kind) + 1);
    memcpy(entry->data.platform_event.payload, payload_json, payload_len + 1);
    uv_async_send(&srv->wake);
    uv_mutex_unlock(&srv->queue_lock);
    return 0;
}

int app_host_server_post_platform_event(app_host_server_t *srv, const char *kind,
                                        const char *payload_json) {
    return ah_queue_platform_event(srv, kind, payload_json, 1);
}

int app_host_server_post_settings_changed(app_host_server_t *srv, const char *key) {
    if (!srv || !key || !key[0]) return -1;
    uv_mutex_lock(&srv->queue_lock);
    int watched = srv->settings_watched;
    uv_mutex_unlock(&srv->queue_lock);
    if (!watched) return -1;

    char escaped[496];
    char payload[512];
    if (ah_json_escape(key, escaped, sizeof(escaped)) != 0) return -1;
    int n = snprintf(payload, sizeof(payload), "{\"key\":\"%s\"}", escaped);
    if (n < 0 || (size_t)n >= sizeof(payload)) return -1;
    return ah_queue_platform_event(srv, "settings_changed", payload, 1);
}

void app_host_server_set_event_ack_cb(app_host_server_t *srv, app_host_event_ack_cb_t cb,
                                      void *ctx) {
    if (!srv) return;
    srv->event_ack_cb = cb;
    srv->event_ack_ctx = ctx;
}

void app_host_server_expect_hello_ack(app_host_server_t *srv, app_host_hello_ack_cb_t cb,
                                      void *ctx) {
    if (!srv) return;
    srv->hello_ack_cb = cb;
    srv->hello_ack_ctx = ctx;
    srv->hello_expected = 1;
    srv->hello_acked = 0;
}

static int tick_queued(app_host_server_t *srv) {
    int found = 0;
    uv_mutex_lock(&srv->queue_lock);
    for (size_t i = 0; i < srv->queue_count; i++) {
        const app_host_queued_event_t *entry =
            &srv->queue[(srv->queue_head + i) % APP_HOST_EVENT_QUEUE_CAP];
        if (entry->platform && strcmp(entry->data.platform_event.kind, "tick") == 0) {
            found = 1;
            break;
        }
    }
    uv_mutex_unlock(&srv->queue_lock);
    return found;
}

/* Periodic manifest tick. It is not reentrant: a queued or in-flight tick
 * skips the period, as does a full queue, and the skip is counted. */
static void on_tick(uv_timer_t *handle) {
    app_host_server_t *srv = (app_host_server_t *)handle->data;
    if (!srv || srv->closing) return;
    if (srv->pending_tick || tick_queued(srv)) {
        srv->ticks_skipped++;
        return;
    }
    char payload[32];
    int n = snprintf(payload, sizeof(payload), "{\"tick_ms\":%u}", srv->tick_ms);
    if (n < 0 || (size_t)n >= sizeof(payload) ||
        ah_queue_platform_event(srv, "tick", payload, 0) != 0) {
        srv->ticks_skipped++;
        return;
    }
    srv->ticks_enqueued++;
    server_drain(srv);
}

void app_host_server_tick_counters(const app_host_server_t *srv, uint64_t *enqueued,
                                   uint64_t *skipped) {
    if (enqueued) *enqueued = srv ? srv->ticks_enqueued : 0;
    if (skipped) *skipped = srv ? srv->ticks_skipped : 0;
}

/* Sink handed to the product port; runs on the publisher's thread. */
static void server_post_event(void *event_ctx, uint32_t handle,
                              const app_host_sample_t *sample) {
    app_host_server_t *srv = (app_host_server_t *)event_ctx;
    if (!srv || !sample) return;
    queue_event(srv, handle, sample, 0);
}

static int sample_matches(const app_host_sample_t *a, const app_host_sample_t *b,
                          double deadband) {
    if (a->kind != b->kind) return 0;
    if (a->kind == APP_HOST_VALUE_FLOAT || a->kind == APP_HOST_VALUE_INTEGER) {
        double delta = a->number - b->number;
        if (delta < 0.0) delta = -delta;
        return delta <= deadband;
    }
    if (a->kind == APP_HOST_VALUE_BOOLEAN) return a->boolean == b->boolean;
    return strcmp(a->text, b->text) == 0;
}

static int send_event_frame(app_host_server_t *srv, const app_host_subscription_t *sub,
                            const app_host_queued_event_t *event, uint64_t event_id) {
    char value[256];
    int n = ah_sample_value_json(&event->data.sample, value, sizeof(value));
    if (n < 0 || (size_t)n >= sizeof(value)) return -1;
    char payload[512];
    n = snprintf(payload, sizeof(payload),
                 "{\"value\":%s,\"quality\":\"%s\",\"source_ts\":%llu,\"reason\":\"%s\"}", value,
                 ah_quality_name(event->data.sample.quality),
                 (unsigned long long)event->data.sample.source_ts,
                 event->keepalive ? "keepalive" : "change");
    if (n < 0 || (size_t)n >= sizeof(payload)) return -1;

    char prefix[128];
    n = snprintf(prefix, sizeof(prefix),
                 "{\"id\":%llu,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"point_change\","
                 "\"point\":%u,\"payload\":\"",
                 (unsigned long long)event_id, sub->handle);
    if (n < 0 || (size_t)n >= sizeof(prefix)) return -1;
    size_t prefix_len = (size_t)n;

    /* Escaping can expand each byte sixfold; size the frame dynamically. The
     * end-to-end cap bounds that buffer before it is allocated. */
    size_t escaped_cap = strlen(payload) * 6 + 1;
    size_t frame_len_max = prefix_len + escaped_cap + 3; /* closing quote and two braces */
    if (frame_len_max > APP_HOST_EVENT_FRAME_CAP) {
        srv->oversize_frames++;
        return -1;
    }
    char *frame = malloc(frame_len_max + 1);
    if (!frame) return -1;
    memcpy(frame, prefix, prefix_len);
    if (ah_json_escape(payload, frame + prefix_len, escaped_cap) != 0) {
        free(frame);
        return -1;
    }
    size_t used = prefix_len + strlen(frame + prefix_len);
    memcpy(frame + used, "\"}}", 4);
    int ok = ah_send_json(srv, frame) == 0;
    free(frame);
    return ok ? 0 : -1;
}

static int send_platform_event_frame(app_host_server_t *srv,
                                     const app_host_queued_event_t *event, uint64_t event_id) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    cJSON_AddNumberToObject(root, "id", (double)event_id);
    cJSON_AddStringToObject(root, "fn", "app_on_event");
    cJSON *args = cJSON_AddObjectToObject(root, "args");
    if (!args) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON_AddStringToObject(args, "kind", event->data.platform_event.kind);
    cJSON_AddNullToObject(args, "point");
    cJSON_AddStringToObject(args, "payload", event->data.platform_event.payload);
    char *frame = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!frame) return -1;
    if (strlen(frame) > APP_HOST_EVENT_FRAME_CAP) {
        free(frame);
        srv->oversize_frames++;
        return -1;
    }
    int rc = ah_send_json(srv, frame) == 0 ? 0 : -1;
    free(frame);
    return rc;
}

/* Sends at most one event and stops until its ack clears pending_event_id or
 * its deadline expires. */
static void server_drain(app_host_server_t *srv) {
    if (srv->closing || srv->pending_event_id != 0) return;
    app_host_queued_event_t *event = &srv->drain_event;
    for (;;) {
        uv_mutex_lock(&srv->queue_lock);
        if (srv->queue_count == 0) {
            uv_mutex_unlock(&srv->queue_lock);
            return;
        }
        *event = srv->queue[srv->queue_head];
        srv->queue_head = (srv->queue_head + 1) % APP_HOST_EVENT_QUEUE_CAP;
        srv->queue_count--;
        uv_mutex_unlock(&srv->queue_lock);

        if (event->platform) {
            uint64_t event_id = srv->next_event_id;
            if (++srv->next_event_id == 0) srv->next_event_id = 1;
            if (send_platform_event_frame(srv, event, event_id) != 0) continue;
            srv->pending_event_id = event_id;
            srv->pending_tick =
                strcmp(event->data.platform_event.kind, "tick") == 0 ? 1 : 0;
            snprintf(srv->pending_kind, sizeof(srv->pending_kind), "%s",
                     event->data.platform_event.kind);
            srv->pending_since_ms = uv_now(srv->loop);
            keepalive_rearm(srv);
            return;
        }

        app_host_subscription_t *sub = find_subscription(srv, event->handle);
        if (!sub) continue;
        if (srv->ports->allow) {
            char reason[APP_HOST_REASON_SIZE] = "";
            if (srv->ports->allow(srv->ports->ctx, event->handle, reason, sizeof(reason)) != 0) {
                /* The grant was revoked after subscribe. Tell the app why its
                 * stream stopped before releasing the data-source fan-out. */
                char payload[512];
                char escaped[APP_HOST_REASON_SIZE * 6];
                if (ah_json_escape(reason, escaped, sizeof(escaped)) == 0) {
                    int n = snprintf(payload, sizeof(payload),
                                     "{\"handle\":%u,\"reason\":\"%s\"}", event->handle, escaped);
                    if (n > 0 && (size_t)n < sizeof(payload)) {
                        (void)app_host_server_post_platform_event(srv, "grant_changed", payload);
                    }
                }
                int32_t token = sub->hub_sub_id;
                sub->hub_sub_id = 0;
                memset(sub, 0, sizeof(*sub));
                if (srv->ports->unsubscribe) {
                    (void)srv->ports->unsubscribe(srv->ports->ctx, token);
                }
                keepalive_rearm(srv);
                continue;
            }
        }
        uint64_t now = uv_now(srv->loop);
        if (!event->keepalive) {
            if (sub->min_interval_ms > 0 && now - sub->last_send_ms < sub->min_interval_ms) {
                continue;
            }
            if (sub->has_last && sub->last.quality == event->data.sample.quality &&
                sample_matches(&sub->last, &event->data.sample, sub->deadband)) {
                continue;
            }
        }
        uint64_t event_id = srv->next_event_id;
        if (++srv->next_event_id == 0) srv->next_event_id = 1;
        if (send_event_frame(srv, sub, event, event_id) != 0) continue;
        srv->pending_event_id = event_id;
        srv->pending_kind[0] = '\0';
        srv->pending_since_ms = now;
        sub->last = event->data.sample;
        sub->has_last = 1;
        sub->last_send_ms = now;
        keepalive_rearm(srv);
        return;
    }
}

static void on_wake(uv_async_t *handle) {
    app_host_server_t *srv = (app_host_server_t *)handle->data;
    if (!srv || srv->closing) return;
    server_drain(srv);
}

static uint64_t saturating_add_u64(uint64_t a, uint64_t b) {
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

static void keep_earliest(uint64_t *earliest, bool *has, uint64_t due) {
    if (!*has || due < *earliest) {
        *earliest = due;
        *has = true;
    }
}

static void on_keepalive(uv_timer_t *handle) {
    app_host_server_t *srv = (app_host_server_t *)handle->data;
    if (!srv || srv->closing) return;
    if (srv->ports->health_tick) srv->ports->health_tick(srv->ports->ctx);
    if (srv->closing) return;
    expire_commands(srv);
    if (srv->closing) return;
    uint64_t now = uv_now(srv->loop);
    /* A withheld ack must not stall the stream: drop the in-flight event once
     * its deadline passes and let the drain below send the next one. */
    if (srv->pending_event_id != 0 && now - srv->pending_since_ms >= APP_HOST_ACK_TIMEOUT_MS) {
        srv->pending_event_id = 0;
        srv->pending_tick = 0;
        srv->pending_kind[0] = '\0';
        srv->ack_timeouts++;
    }
    for (size_t i = 0; i < APP_HOST_MAX_SUBSCRIPTIONS; i++) {
        app_host_subscription_t *sub = &srv->subs[i];
        if (sub->hub_sub_id == 0 || sub->max_interval_ms == 0) continue;
        if (now - sub->last_send_ms < sub->max_interval_ms) continue;
        app_host_sample_t sample;
        char reason[APP_HOST_REASON_SIZE] = "";
        int ok = srv->ports->read &&
                 srv->ports->read(srv->ports->ctx, sub->handle, &sample, reason,
                                  sizeof(reason)) == 0;
        if (ok) queue_event(srv, sub->handle, &sample, 1);
        /* Count a failed read and a queued event waiting behind an unacked
         * frame too; otherwise the timer re-fires until the ack. */
        sub->last_send_ms = now;
    }
    server_drain(srv);
    keepalive_rearm(srv);
}

static void keepalive_rearm(app_host_server_t *srv) {
    if (!srv || srv->closing) return;
    uint64_t now = uv_now(srv->loop);
    uint64_t earliest = 0;
    bool has_earliest = false;
    if (srv->pending_event_id != 0) {
        keep_earliest(&earliest, &has_earliest,
                      saturating_add_u64(srv->pending_since_ms, APP_HOST_ACK_TIMEOUT_MS));
    }
    for (size_t i = 0; i < APP_HOST_MAX_SUBSCRIPTIONS; i++) {
        app_host_subscription_t *sub = &srv->subs[i];
        if (sub->hub_sub_id == 0 || sub->max_interval_ms == 0) continue;
        keep_earliest(&earliest, &has_earliest,
                      saturating_add_u64(sub->last_send_ms, sub->max_interval_ms));
    }
    uint64_t deadlines[2 + APP_HOST_MAX_PENDING_COMMANDS];
    size_t deadline_count = 0;
    if (srv->ports->health_deadline_ms) {
        uint64_t due = srv->ports->health_deadline_ms(srv->ports->ctx);
        if (due != 0) deadlines[deadline_count++] = due;
    }
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (srv->commands[i].active && srv->commands[i].deadline_ms != 0) {
            deadlines[deadline_count++] = srv->commands[i].deadline_ms;
        }
    }
    uint64_t product_now = 0;
    if (deadline_count > 0) {
        product_now = srv->ports->now_ms ? srv->ports->now_ms(srv->ports->ctx) : 0;
    }
    for (size_t i = 0; i < deadline_count; i++) {
        uint64_t delay = deadlines[i] > product_now ? deadlines[i] - product_now : 0;
        keep_earliest(&earliest, &has_earliest, saturating_add_u64(now, delay));
    }
    if (!has_earliest) {
        uv_timer_stop(&srv->keepalive);
        return;
    }
    uv_timer_start(&srv->keepalive, on_keepalive, earliest > now ? earliest - now : 0, 0);
}

void ah_keepalive_rearm(app_host_server_t *srv) {
    keepalive_rearm(srv);
}

static void handle_resolve(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *name = args ? cJSON_GetObjectItemCaseSensitive(args, "name") : NULL;
    if (name == NULL || !cJSON_IsString(name) || !name->valuestring[0] ||
        !srv->ports->resolve) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    uint32_t handle = 0;
    uint8_t access = APP_HOST_ACCESS_READ;
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->resolve(srv->ports->ctx, name->valuestring, &handle, &access, reason,
                            sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    char buffer[256];
    snprintf(buffer, sizeof(buffer),
             "{\"id\":%llu,\"ok\":true,\"result\":{\"handle\":%u,\"access\":\"%s\"}}",
             (unsigned long long)id, handle, access_name(access));
    (void)ah_send_json(srv, buffer);
}

static void handle_read(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *handle = args ? cJSON_GetObjectItemCaseSensitive(args, "handle") : NULL;
    uint32_t parsed = 0;
    if (ah_json_u32(handle, &parsed) != 0 || !srv->ports->read) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_sample_t sample;
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->read(srv->ports->ctx, parsed, &sample, reason,
                         sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    char value[256];
    if (ah_sample_value_json(&sample, value, sizeof(value)) < 0) {
        ah_send_error(srv, id, "internal");
        return;
    }
    char buffer[512];
    snprintf(buffer, sizeof(buffer),
             "{\"id\":%llu,\"ok\":true,\"result\":{\"value\":%s,\"quality\":\"%s\","
             "\"source_ts\":%llu}}",
             (unsigned long long)id, value, ah_quality_name(sample.quality),
             (unsigned long long)sample.source_ts);
    (void)ah_send_json(srv, buffer);
}

static void handle_publish(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *handle = args ? cJSON_GetObjectItemCaseSensitive(args, "handle") : NULL;
    cJSON *sample_json = args ? cJSON_GetObjectItemCaseSensitive(args, "sample") : NULL;
    uint32_t parsed = 0;
    if (ah_json_u32(handle, &parsed) != 0 || !srv->ports->publish) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    app_host_sample_t sample;
    if (ah_parse_sample(sample_json, &sample) != 0) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->publish(srv->ports->ctx, parsed, &sample, reason,
                            sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_log(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *level = args ? cJSON_GetObjectItemCaseSensitive(args, "level") : NULL;
    cJSON *message = args ? cJSON_GetObjectItemCaseSensitive(args, "message") : NULL;
    if (level == NULL || message == NULL || !cJSON_IsString(level) ||
        !cJSON_IsString(message) || !srv->ports->log) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    static const char *levels[] = {"debug", "info", "warn", "error"};
    int value = -1;
    for (int i = 0; i < 4; i++) {
        if (strcmp(level->valuestring, levels[i]) == 0) value = i;
    }
    if (value < 0) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    srv->ports->log(srv->ports->ctx, value, message->valuestring);
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_setting_get(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *key = args ? cJSON_GetObjectItemCaseSensitive(args, "key") : NULL;
    if (!key || !cJSON_IsString(key) || !key->valuestring || !key->valuestring[0] ||
        !srv->ports->setting_get) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->setting_get(srv->ports->ctx, key->valuestring, srv->setting_value,
                                sizeof(srv->setting_value), reason, sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    snprintf(srv->setting_frame, sizeof(srv->setting_frame),
             "{\"id\":%llu,\"ok\":true,\"result\":{\"value\":%s}}", (unsigned long long)id,
             srv->setting_value);
    (void)ah_send_json(srv, srv->setting_frame);
}

static void handle_kv_get(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *key = args ? cJSON_GetObjectItemCaseSensitive(args, "key") : NULL;
    if (!key || !cJSON_IsString(key) || !key->valuestring || !key->valuestring[0] ||
        !srv->ports->kv_get) {
        ah_send_error(srv, id, srv->ports->kv_get ? "invalid" : "not_supported");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->kv_get(srv->ports->ctx, key->valuestring, srv->setting_value,
                           sizeof(srv->setting_value), reason, sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    char escaped[APP_HOST_SETTING_SIZE * 2];
    if (ah_json_escape(srv->setting_value, escaped, sizeof(escaped)) != 0) {
        ah_send_error(srv, id, "too_large");
        return;
    }
    char prefix[64];
    int prefix_len = snprintf(prefix, sizeof(prefix),
                              "{\"id\":%llu,\"ok\":true,\"result\":{\"value\":\"",
                              (unsigned long long)id);
    const char suffix[] = "\"}}";
    size_t escaped_len = strlen(escaped);
    size_t total = (prefix_len < 0 ? 0 : (size_t)prefix_len) + escaped_len + sizeof(suffix);
    if (prefix_len < 0 || total > sizeof(srv->setting_frame)) {
        ah_send_error(srv, id, "too_large");
        return;
    }
    memcpy(srv->setting_frame, prefix, (size_t)prefix_len);
    memcpy(srv->setting_frame + prefix_len, escaped, escaped_len);
    memcpy(srv->setting_frame + prefix_len + escaped_len, suffix, sizeof(suffix));
    (void)ah_send_json(srv, srv->setting_frame);
}

static void handle_kv_set(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *key = args ? cJSON_GetObjectItemCaseSensitive(args, "key") : NULL;
    cJSON *value = args ? cJSON_GetObjectItemCaseSensitive(args, "value") : NULL;
    if (!cJSON_IsString(key) || !key->valuestring[0] || !cJSON_IsString(value) ||
        !srv->ports->kv_set) {
        ah_send_error(srv, id, srv->ports->kv_set ? "invalid" : "not_supported");
        return;
    }
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->kv_set(srv->ports->ctx, key->valuestring, value->valuestring, reason,
                           sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_setting_watch(app_host_server_t *srv, uint64_t id) {
    /* No settings port means this product has no per-app settings store. */
    if (!srv->ports->setting_get) {
        ah_send_error(srv, id, "not_supported");
        return;
    }
    uv_mutex_lock(&srv->queue_lock);
    srv->settings_watched = 1;
    uv_mutex_unlock(&srv->queue_lock);
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{}}",
             (unsigned long long)id);
    (void)ah_send_json(srv, buffer);
}

static void handle_now(app_host_server_t *srv, uint64_t id) {
    uint64_t now = srv->ports->now_ms ? srv->ports->now_ms(srv->ports->ctx) : 0;
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "{\"id\":%llu,\"ok\":true,\"result\":{\"now_ms\":%llu}}",
             (unsigned long long)id, (unsigned long long)now);
    (void)ah_send_json(srv, buffer);
}

int app_host_server_send_command_write(app_host_server_t *srv, const char *req_id, uint32_t handle,
                                       const app_host_sample_t *value, uint64_t deadline_ms,
                                       app_host_command_done_cb_t cb, void *ctx) {
    if (!srv || !req_id || !req_id[0] || strlen(req_id) >= APP_HOST_REQ_ID_SIZE || !value ||
        srv->closing) {
        return -1;
    }
    app_host_pending_command_t *slot = NULL;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (!srv->commands[i].active) {
            slot = &srv->commands[i];
            break;
        }
    }
    if (!slot) return -2;
    if (find_any_pending(srv, req_id)) return -1;
    char value_json[256];
    if (ah_sample_value_json(value, value_json, sizeof(value_json)) < 0) return -1;
    cJSON *payload = cJSON_CreateObject();
    if (!payload) return -1;
    cJSON_AddStringToObject(payload, "req_id", req_id);
    cJSON_AddNumberToObject(payload, "handle", (double)handle);
    cJSON *parsed = cJSON_Parse(value_json);
    if (!parsed) {
        cJSON_Delete(payload);
        return -1;
    }
    cJSON_AddItemToObject(payload, "value", parsed);
    cJSON_AddNumberToObject(payload, "deadline_ms", (double)deadline_ms);
    char *payload_json = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if (!payload_json) return -1;
    if (strlen(payload_json) >= APP_HOST_EVENT_PAYLOAD_SIZE ||
        ah_queue_platform_event(srv, "command_write", payload_json, 1) != 0) {
        free(payload_json);
        return -1;
    }
    free(payload_json);
    slot->active = 1;
    slot->kind = APP_INFLIGHT_COMMAND;
    snprintf(slot->req_id, sizeof(slot->req_id), "%s", req_id);
    slot->deadline_ms = deadline_ms;
    slot->cb = cb;
    slot->ctx = ctx;
    server_drain(srv);
    keepalive_rearm(srv);
    return 0;
}

int app_host_server_send_action_invoke(app_host_server_t *srv, const char *action_id,
                                       const char *req_id, const char *args_json,
                                       uint64_t deadline_ms, app_host_command_done_cb_t cb,
                                       void *ctx) {
    if (!srv || !action_id || !action_id[0] || strlen(action_id) >= APP_HOST_REQ_ID_SIZE ||
        !req_id || !req_id[0] || strlen(req_id) >= APP_HOST_REQ_ID_SIZE || !args_json ||
        srv->closing) {
        return -1;
    }
    app_host_pending_command_t *slot = NULL;
    for (size_t i = 0; i < APP_HOST_MAX_PENDING_COMMANDS; i++) {
        if (!srv->commands[i].active) {
            slot = &srv->commands[i];
            break;
        }
    }
    if (!slot) return -2;
    if (find_any_pending(srv, req_id)) return -1;
    cJSON *parsed = cJSON_Parse(args_json);
    if (!parsed || !cJSON_IsObject(parsed)) {
        cJSON_Delete(parsed);
        return -1;
    }
    cJSON *payload = cJSON_CreateObject();
    if (!payload) {
        cJSON_Delete(parsed);
        return -1;
    }
    cJSON_AddStringToObject(payload, "action_id", action_id);
    cJSON_AddStringToObject(payload, "req_id", req_id);
    cJSON_AddItemToObject(payload, "args", parsed);
    cJSON_AddNumberToObject(payload, "deadline_ms", (double)deadline_ms);
    char *payload_json = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if (!payload_json) return -1;
    if (strlen(payload_json) >= APP_HOST_EVENT_PAYLOAD_SIZE ||
        ah_queue_platform_event(srv, "action_invoke", payload_json, 1) != 0) {
        free(payload_json);
        return -1;
    }
    free(payload_json);
    slot->active = 1;
    slot->kind = APP_INFLIGHT_ACTION;
    snprintf(slot->req_id, sizeof(slot->req_id), "%s", req_id);
    slot->deadline_ms = deadline_ms;
    slot->cb = cb;
    slot->ctx = ctx;
    server_drain(srv);
    keepalive_rearm(srv);
    return 0;
}

static void handle_subscribe(app_host_server_t *srv, uint64_t id, cJSON *args) {
    cJSON *handle_item = args ? cJSON_GetObjectItemCaseSensitive(args, "handle") : NULL;
    cJSON *deadband_item = args ? cJSON_GetObjectItemCaseSensitive(args, "deadband") : NULL;
    cJSON *min_item = args ? cJSON_GetObjectItemCaseSensitive(args, "min_interval_ms") : NULL;
    cJSON *max_item = args ? cJSON_GetObjectItemCaseSensitive(args, "max_interval_ms") : NULL;
    uint32_t handle = 0;
    uint32_t min_interval = 0;
    uint32_t max_interval = 0;
    if (!srv->ports->subscribe) {
        ah_send_error(srv, id, "internal");
        return;
    }
    if (ah_json_u32(handle_item, &handle) != 0 || handle == 0 || !cJSON_IsNumber(deadband_item) ||
        !isfinite(deadband_item->valuedouble) || deadband_item->valuedouble < 0.0 ||
        ah_json_u32(min_item, &min_interval) != 0 || ah_json_u32(max_item, &max_interval) != 0 ||
        (max_interval != 0 && max_interval < min_interval)) {
        ah_send_error(srv, id, "invalid");
        return;
    }
    if (find_subscription(srv, handle)) {
        ah_send_error(srv, id, "busy");
        return;
    }
    size_t slot = APP_HOST_MAX_SUBSCRIPTIONS;
    for (size_t i = 0; i < APP_HOST_MAX_SUBSCRIPTIONS; i++) {
        if (srv->subs[i].hub_sub_id == 0) {
            slot = i;
            break;
        }
    }
    if (slot == APP_HOST_MAX_SUBSCRIPTIONS) {
        ah_send_error(srv, id, "denied_quota");
        return;
    }
    int32_t token = 0;
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->subscribe(srv->ports->ctx, handle, server_post_event, srv, &token, reason,
                              sizeof(reason)) != 0) {
        ah_send_error(srv, id, reason);
        return;
    }
    if (token <= 0) {
        ah_send_error(srv, id, "internal");
        return;
    }
    app_host_subscription_t *sub = &srv->subs[slot];
    memset(sub, 0, sizeof(*sub));
    sub->hub_sub_id = token;
    sub->handle = handle;
    sub->deadband = deadband_item->valuedouble;
    sub->min_interval_ms = min_interval;
    sub->max_interval_ms = max_interval;
    sub->last_send_ms = uv_now(srv->loop);
    char buffer[128];
    snprintf(buffer, sizeof(buffer),
             "{\"id\":%llu,\"ok\":true,\"result\":{\"subscription\":%zu}}",
             (unsigned long long)id, slot + 1);
    (void)ah_send_json(srv, buffer);
    keepalive_rearm(srv);
}

bool app_host_rate_debit(app_host_server_t *srv, uint32_t calls, uint32_t publishes) {
    uint32_t call_limit = srv->ports->calls_per_sec;
    uint32_t publish_limit = srv->ports->publish_per_sec;
    if (call_limit == 0 && publish_limit == 0) return true;
    uint64_t now = srv->ports->now_ms ? srv->ports->now_ms(srv->ports->ctx) : 0;
    if (srv->rate_window_ms == 0 || now < srv->rate_window_ms ||
        now - srv->rate_window_ms >= 1000) {
        srv->rate_window_ms = now;
        srv->calls_in_window = 0;
        srv->publishes_in_window = 0;
    }
    if (call_limit > 0 && srv->calls_in_window + calls > call_limit) return false;
    if (publish_limit > 0 && publishes > 0 &&
        srv->publishes_in_window + publishes > publish_limit) {
        return false;
    }
    srv->calls_in_window += calls;
    srv->publishes_in_window += publishes;
    return true;
}

static bool rate_allow(app_host_server_t *srv, const char *fn) {
    bool publish = strcmp(fn, "point_publish") == 0;
    return app_host_rate_debit(srv, 1, publish ? 1 : 0);
}

static void handle_frame(app_host_server_t *srv, const char *json, size_t len) {
    if (srv->closing) return;
    if (srv->ports->health_tick) srv->ports->health_tick(srv->ports->ctx);
    if (srv->closing) return;
    expire_commands(srv);
    if (srv->closing) return;
    char *copy = malloc(len + 1);
    if (!copy) return;
    memcpy(copy, json, len);
    copy[len] = '\0';
    cJSON *root = cJSON_Parse(copy);
    free(copy);
    if (!root) {
        ah_send_error(srv, 0, "invalid");
        return;
    }

    cJSON *id_item = cJSON_GetObjectItemCaseSensitive(root, "id");
    uint64_t id = cJSON_IsNumber(id_item) ? (uint64_t)id_item->valuedouble : 0;
    cJSON *fn = cJSON_GetObjectItemCaseSensitive(root, "fn");
    cJSON *args = cJSON_GetObjectItemCaseSensitive(root, "args");
    if (!cJSON_IsString(fn)) {
        /* The id-0 no-fn frame is the sidecar hello ack; it must carry the ABI
         * version before the runtime treats the app as running. */
        if (srv->hello_expected && !srv->hello_acked && id == 0) {
            cJSON *ok = cJSON_GetObjectItemCaseSensitive(root, "ok");
            cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result");
            cJSON *abi = cJSON_GetObjectItemCaseSensitive(result, "abi");
            if (cJSON_IsTrue(ok) && cJSON_IsString(abi) &&
                strcmp(abi->valuestring, "1.0.0") == 0) {
                srv->hello_acked = 1;
                if (srv->hello_ack_cb) srv->hello_ack_cb(srv->hello_ack_ctx);
            }
            cJSON_Delete(root);
            return;
        }
        /* A no-fn frame is the event ack when the id matches. Anything else is
         * ignored: answering a stray id would desynchronize the app's calls. */
        if (srv->pending_event_id != 0 && id == srv->pending_event_id) {
            char acked_kind[APP_HOST_EVENT_KIND_SIZE];
            snprintf(acked_kind, sizeof(acked_kind), "%s", srv->pending_kind);
            srv->pending_event_id = 0;
            srv->pending_tick = 0;
            srv->pending_kind[0] = '\0';
            if (acked_kind[0] && srv->event_ack_cb) {
                srv->event_ack_cb(srv->event_ack_ctx, acked_kind);
            }
            if (!srv->closing) server_drain(srv);
        }
        if (!srv->closing) keepalive_rearm(srv);
        cJSON_Delete(root);
        return;
    }
    if (!fn->valuestring[0]) {
        ah_send_error(srv, id, "invalid");
    } else if (app_host_v2_dispatch(srv, id, fn->valuestring, args)) {
        /* handled by the host-v2 translation unit */
    } else if (!rate_allow(srv, fn->valuestring)) {
        ah_send_error(srv, id, "rate_limited");
    } else if (strcmp(fn->valuestring, "point_resolve") == 0) {
        handle_resolve(srv, id, args);
    } else if (strcmp(fn->valuestring, "point_read") == 0) {
        handle_read(srv, id, args);
    } else if (strcmp(fn->valuestring, "point_publish") == 0) {
        handle_publish(srv, id, args);
    } else if (strcmp(fn->valuestring, "log") == 0) {
        handle_log(srv, id, args);
    } else if (strcmp(fn->valuestring, "now") == 0) {
        handle_now(srv, id);
    } else if (strcmp(fn->valuestring, "point_subscribe") == 0) {
        handle_subscribe(srv, id, args);
    } else if (strcmp(fn->valuestring, "setting_get") == 0) {
        handle_setting_get(srv, id, args);
    } else if (strcmp(fn->valuestring, "setting_watch") == 0) {
        handle_setting_watch(srv, id);
    } else if (strcmp(fn->valuestring, "kv_get") == 0) {
        handle_kv_get(srv, id, args);
    } else if (strcmp(fn->valuestring, "kv_set") == 0) {
        handle_kv_set(srv, id, args);
    } else {
        ah_send_error(srv, id, "invalid");
    }
    cJSON_Delete(root);
    if (!srv->closing) keepalive_rearm(srv);
}

static void on_alloc(uv_handle_t *handle, size_t suggested, uv_buf_t *buf) {
    (void)handle;
    (void)suggested;
    buf->base = malloc(65536);
    buf->len = buf->base ? 65536 : 0;
}

static void on_close(uv_handle_t *handle) {
    app_host_server_t *srv = (app_host_server_t *)handle->data;
    if (!srv) return;
    if (--srv->closes_outstanding > 0) return;
    srv->closed = 1;
    uv_mutex_destroy(&srv->queue_lock);
    app_host_closed_cb_t on_closed = srv->on_closed;
    void *closed_ctx = srv->closed_ctx;
    if (on_closed) {
        /* The owner's close callback calls app_host_server_destroy(), which is
         * the only place that frees a returned server. */
        on_closed(closed_ctx);
        return;
    }
    if (!srv->returned || srv->destroy_requested) {
        free(srv->buffer);
        free(srv);
    }
    /* A returned server without a callback stays allocated until its owner
     * calls app_host_server_destroy(); two owners never free it twice. */
}

static void close_initialized_handles(app_host_server_t *srv) {
    if (srv->handles_open & APP_HOST_HANDLE_PIPE) {
        srv->handles_open &= (uint8_t)~APP_HOST_HANDLE_PIPE;
        uv_close((uv_handle_t *)&srv->pipe, on_close);
    }
    if (srv->handles_open & APP_HOST_HANDLE_WAKE) {
        srv->handles_open &= (uint8_t)~APP_HOST_HANDLE_WAKE;
        uv_close((uv_handle_t *)&srv->wake, on_close);
    }
    if (srv->handles_open & APP_HOST_HANDLE_TIMER) {
        srv->handles_open &= (uint8_t)~APP_HOST_HANDLE_TIMER;
        uv_close((uv_handle_t *)&srv->keepalive, on_close);
    }
    if (srv->handles_open & APP_HOST_HANDLE_TICK) {
        srv->handles_open &= (uint8_t)~APP_HOST_HANDLE_TICK;
        uv_close((uv_handle_t *)&srv->tick, on_close);
    }
    if (srv->handles_open & APP_HOST_HANDLE_SCHEDULE) {
        srv->handles_open &= (uint8_t)~APP_HOST_HANDLE_SCHEDULE;
        uv_close((uv_handle_t *)&srv->schedule, on_close);
    }
}

static void server_shutdown(app_host_server_t *srv) {
    if (!srv || srv->closing) return;
    uv_mutex_lock(&srv->queue_lock);
    srv->closing = 1;
    uv_mutex_unlock(&srv->queue_lock);
    if (srv->ports->health_report) {
        char why[APP_HOST_REASON_SIZE] = "";
        (void)srv->ports->health_report(srv->ports->ctx, APP_HOST_HEALTH_OFFLINE, 0,
                                        "disconnected", why, sizeof(why));
    }
    fail_all_commands(srv, "stale", "disconnected");

    /* Unsubscribe outside queue_lock: datahub_unsubscribe blocks on sub_lock,
     * which publisher callbacks hold while they queue. */
    for (size_t i = 0; i < APP_HOST_MAX_SUBSCRIPTIONS; i++) {
        app_host_subscription_t *sub = &srv->subs[i];
        if (sub->hub_sub_id == 0) continue;
        int32_t token = sub->hub_sub_id;
        sub->hub_sub_id = 0;
        if (srv->ports->unsubscribe) (void)srv->ports->unsubscribe(srv->ports->ctx, token);
        memset(sub, 0, sizeof(*sub));
    }
    uv_timer_stop(&srv->keepalive);
    uv_timer_stop(&srv->schedule);
    if (srv->handles_open & APP_HOST_HANDLE_TICK) uv_timer_stop(&srv->tick);
    uv_read_stop((uv_stream_t *)&srv->pipe);
    close_initialized_handles(srv);
}

static void on_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
    app_host_server_t *srv = (app_host_server_t *)stream->data;
    if (nread < 0) {
        free(buf->base);
        server_shutdown(srv);
        return;
    }
    if (nread == 0) {
        free(buf->base);
        return;
    }
    if (srv->len + (size_t)nread > APP_HOST_MAX_FRAME + 4) {
        free(buf->base);
        server_shutdown(srv);
        return;
    }
    if (srv->len + (size_t)nread > srv->cap) {
        size_t cap = srv->cap ? srv->cap : 4096;
        while (cap < srv->len + (size_t)nread) cap *= 2;
        uint8_t *grown = realloc(srv->buffer, cap);
        if (!grown) {
            free(buf->base);
            server_shutdown(srv);
            return;
        }
        srv->buffer = grown;
        srv->cap = cap;
    }
    memcpy(srv->buffer + srv->len, buf->base, (size_t)nread);
    srv->len += (size_t)nread;
    free(buf->base);

    size_t offset = 0;
    while (srv->len - offset >= 4) {
        uint32_t frame_len = read_be32(srv->buffer + offset);
        if (frame_len > APP_HOST_MAX_FRAME) {
            server_shutdown(srv);
            return;
        }
        if (srv->len - offset < 4 + (size_t)frame_len) break;
        handle_frame(srv, (const char *)srv->buffer + offset + 4, frame_len);
        if (srv->closing) return;
        offset += 4 + (size_t)frame_len;
    }
    if (offset > 0) {
        memmove(srv->buffer, srv->buffer + offset, srv->len - offset);
        srv->len -= offset;
    }
}

app_host_server_t *app_host_server_create_ex(uv_loop_t *loop, int fd,
                                             const app_host_ports_t *ports,
                                             app_host_closed_cb_t on_closed, void *closed_ctx) {
    if (!loop || fd < 0 || !ports) return NULL;
    // 限流需要单调时钟；缺少时钟端口时拒绝启动，避免静默变成不限流
    if ((ports->calls_per_sec > 0 || ports->publish_per_sec > 0) && !ports->now_ms) return NULL;
    app_host_server_t *srv = calloc(1, sizeof(*srv));
    if (!srv) {
        close(fd);
        return NULL;
    }
    srv->ports = ports;
    srv->on_closed = on_closed;
    srv->closed_ctx = closed_ctx;
    srv->loop = loop;
    srv->loop_thread = uv_thread_self();
    srv->next_event_id = 1;
    if (uv_mutex_init(&srv->queue_lock) != 0) {
        close(fd);
        free(srv);
        return NULL;
    }
    if (uv_async_init(loop, &srv->wake, on_wake) != 0) {
        uv_mutex_destroy(&srv->queue_lock);
        close(fd);
        free(srv);
        return NULL;
    }
    srv->wake.data = srv;
    srv->handles_open |= APP_HOST_HANDLE_WAKE;
    srv->closes_outstanding++;
    if (uv_timer_init(loop, &srv->keepalive) != 0) {
        srv->on_closed = NULL;
        srv->closed_ctx = NULL;
        close_initialized_handles(srv);
        close(fd);
        return NULL;
    }
    srv->keepalive.data = srv;
    srv->handles_open |= APP_HOST_HANDLE_TIMER;
    srv->closes_outstanding++;
    if (uv_timer_init(loop, &srv->schedule) != 0) {
        srv->on_closed = NULL;
        srv->closed_ctx = NULL;
        close_initialized_handles(srv);
        close(fd);
        return NULL;
    }
    srv->schedule.data = srv;
    srv->handles_open |= APP_HOST_HANDLE_SCHEDULE;
    srv->closes_outstanding++;
    srv->tick_ms = ports->tick_ms;
    if (srv->tick_ms > 0) {
        if (uv_timer_init(loop, &srv->tick) != 0) {
            srv->on_closed = NULL;
            srv->closed_ctx = NULL;
            close_initialized_handles(srv);
            close(fd);
            return NULL;
        }
        srv->tick.data = srv;
        srv->handles_open |= APP_HOST_HANDLE_TICK;
        srv->closes_outstanding++;
        uv_timer_start(&srv->tick, on_tick, srv->tick_ms, srv->tick_ms);
    }
    if (uv_pipe_init(loop, &srv->pipe, 0) != 0) {
        srv->on_closed = NULL;
        srv->closed_ctx = NULL;
        close_initialized_handles(srv);
        close(fd);
        return NULL;
    }
    srv->pipe.data = srv;
    srv->handles_open |= APP_HOST_HANDLE_PIPE;
    srv->closes_outstanding++;
    if (uv_pipe_open(&srv->pipe, fd) != 0) {
        close(fd);
        srv->on_closed = NULL;
        srv->closed_ctx = NULL;
        close_initialized_handles(srv);
        return NULL;
    }
    if (uv_read_start((uv_stream_t *)&srv->pipe, on_alloc, on_read) != 0) {
        srv->on_closed = NULL;
        srv->closed_ctx = NULL;
        server_shutdown(srv);
        return NULL;
    }
    srv->returned = 1;
    return srv;
}

app_host_server_t *app_host_server_create(uv_loop_t *loop, int fd, const app_host_ports_t *ports) {
    return app_host_server_create_ex(loop, fd, ports, NULL, NULL);
}

void app_host_server_destroy(app_host_server_t *srv) {
    if (!srv) return;
    if (srv->closed) {
        free(srv->buffer);
        free(srv);
        return;
    }
    srv->destroy_requested = 1;
    server_shutdown(srv);
}
