/* carbon-metering-pack .eapp (native, ABI v2): energy metering / carbon
 * accounting as an app-platform application.  See carbon_metering.h/.c for
 * the pure core (placeholder emission factors!).
 *
 * Per host tick:
 *   1. resolve the six input points (ELEC1_KWH, ELEC2_KWH, WATER_M3, GAS_M3,
 *      HEAT_GJ, EPOCH_S) and six output points once on the first tick,
 *   2. read all six inputs (no short-circuit) and feed the five meter
 *      channels to cm_sample() with ts_ms = EPOCH_S * 1000; a bad-quality or
 *      failed channel read is fed as quality_good=false (counted rejected_bad),
 *      while a bad/failed EPOCH_S skips sampling and report generation for the
 *      whole tick (fail-closed, no fake totals),
 *   3. generate one report with cm_make_report() and try to flush the report
 *      queue over a hand-rolled MQTT 3.1.1 QoS0 connection:
 *      CONNECT(client_id="edgec-carbon-metering-pack") -> PUBLISH each queued
 *      report to topic "edgec/carbon/report" (pop only after send succeeds) ->
 *      PINGREQ/PINGRESP -> DISCONNECT.  Connect/send failures keep the queue
 *      for the next tick (host-level retry; QoS0 has no broker ack),
 *   4. publish the six accumulated output points and log the summary line,
 *      including queued depth and the MQTT outcome/reason.
 *
 * Environment: EDGEC_CARBON_MQTT_HOST (default 127.0.0.1),
 * EDGEC_CARBON_MQTT_PORT (default 1883), EDGEC_CARBON_MQTT_DISABLE=1 skips
 * network sends (queue only).  Socket operations are bounded by a 2 s
 * connect/recv/send timeout.  The loopback fake broker in CI is NOT a real
 * broker; real deployment must allowlist the broker host in manifest.json
 * capabilities.egress.
 *
 * Host-side compile (same as catalog/eapp_harness.py):
 *   gcc -Wall -Wextra -std=c11 -I sdk/c -I
 *   catalog/seeds/carbon-metering-pack -I .local/linux-x86_64/include
 *   carbon_metering_app.c carbon_metering.c sdk/c/edge_app_sdk.c
 *   .local/linux-x86_64/lib/libcjson.a -lm
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "carbon_metering.h"
#include "edge_app_sdk.h"

#define CM_APP_INPUT_COUNT 6
#define CM_APP_OUTPUT_COUNT 6
#define CM_MQTT_CLIENT_ID "edgec-carbon-metering-pack"
#define CM_MQTT_TOPIC "edgec/carbon/report"
#define CM_MQTT_TIMEOUT_MS 2000

enum {
    CM_MQTT_OK = 0,
    CM_MQTT_DISABLED = 1,
    CM_MQTT_CONNECT_FAILED = 2,
    CM_MQTT_PUBLISH_FAILED = 3,
    CM_MQTT_PING_FAILED = 4,
    CM_MQTT_EPOCH_BAD = 5,
    CM_MQTT_REPORT_FAILED = 6
};

static const char *const kInputNames[CM_APP_INPUT_COUNT] = {
    "ELEC1_KWH", "ELEC2_KWH", "WATER_M3", "GAS_M3", "HEAT_GJ", "EPOCH_S"
};

static const char *const kOutputNames[CM_APP_OUTPUT_COUNT] = {
    "app.carbon-metering-pack.carbon_kg_total",
    "app.carbon-metering-pack.elec_peak_kwh",
    "app.carbon-metering-pack.elec_flat_kwh",
    "app.carbon-metering-pack.elec_valley_kwh",
    "app.carbon-metering-pack.queued_reports",
    "app.carbon-metering-pack.dropped_reports"
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[CM_APP_INPUT_COUNT];
    uint32_t h_out[CM_APP_OUTPUT_COUNT];
    int resolved;
    cm_state_t state;
    char mqtt_host[128];
    int mqtt_port;
    int mqtt_disable;
} app_ctx_t;

static const char *mqtt_reason_name(int code) {
    switch (code) {
    case CM_MQTT_OK:
        return "ok";
    case CM_MQTT_DISABLED:
        return "disabled";
    case CM_MQTT_CONNECT_FAILED:
        return "connect_failed";
    case CM_MQTT_PUBLISH_FAILED:
        return "publish_failed";
    case CM_MQTT_PING_FAILED:
        return "ping_failed";
    case CM_MQTT_EPOCH_BAD:
        return "epoch_bad";
    case CM_MQTT_REPORT_FAILED:
        return "report_failed";
    }
    return "unknown";
}

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    for (int i = 0; i < CM_APP_INPUT_COUNT; i++) {
        if (edge_app_point_resolve(ctx->sdk, kInputNames[i], &ctx->h_in[i],
                                   &access)) {
            return -1;
        }
    }
    for (int i = 0; i < CM_APP_OUTPUT_COUNT; i++) {
        if (edge_app_point_resolve(ctx->sdk, kOutputNames[i], &ctx->h_out[i],
                                   &access)) {
            return -1;
        }
    }
    ctx->resolved = 1;
    return 0;
}

static int read_number(app_ctx_t *ctx, uint32_t handle, double *out) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    if (edge_app_point_read(ctx->sdk, handle, &sample)) return -1;
    if (!sample.quality || strcmp(sample.quality, "good") != 0) return -1;
    if (sample.value.kind == EDGE_APP_VALUE_FLOAT) {
        *out = sample.value.number;
    } else if (sample.value.kind == EDGE_APP_VALUE_INTEGER) {
        *out = (double)sample.value.integer;
    } else {
        return -1;
    }
    return isfinite(*out) ? 0 : -1;
}

static int publish_float(app_ctx_t *ctx, int output_index, double value) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = value;
    sample.quality = "good";
    sample.source_ts = 0;
    return edge_app_point_publish(ctx->sdk, ctx->h_out[output_index], &sample)
               ? -1
               : 0;
}

/* ---------------------------------------------------------------------- */
/* Hand-rolled MQTT 3.1.1 QoS0 client (bounded socket timeouts)            */
/* ---------------------------------------------------------------------- */

static int tcp_connect(const char *host, int port) {
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
        int flags = fcntl(s, F_GETFL, 0);
        if (flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) != 0) {
            close(s);
            continue;
        }
        int rc = connect(s, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno != EINPROGRESS) {
            close(s);
            continue;
        }
        if (rc != 0) {
            struct pollfd pfd;
            pfd.fd = s;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, CM_MQTT_TIMEOUT_MS);
            if (pr <= 0) {
                close(s);
                continue;
            }
            int err = 0;
            socklen_t err_len = sizeof(err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &err_len) != 0 ||
                err != 0) {
                close(s);
                continue;
            }
        }
        if (fcntl(s, F_SETFL, flags) != 0) {
            close(s);
            continue;
        }
        struct timeval tv;
        tv.tv_sec = CM_MQTT_TIMEOUT_MS / 1000;
        tv.tv_usec = (CM_MQTT_TIMEOUT_MS % 1000) * 1000;
        (void)setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        fd = s;
        break;
    }
    freeaddrinfo(res);
    return fd;
}

static int send_all(int fd, const unsigned char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int recv_exact(int fd, unsigned char *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int mqtt_send_packet(int fd, unsigned char first,
                            const unsigned char *body, size_t body_len) {
    unsigned char header[5];
    size_t header_len = 0;
    header[header_len++] = first;
    size_t remaining = body_len;
    do {
        unsigned char digit = (unsigned char)(remaining % 128u);
        remaining /= 128u;
        if (remaining > 0) digit |= 0x80u;
        header[header_len++] = digit;
    } while (remaining > 0);
    if (send_all(fd, header, header_len) != 0) return -1;
    if (body_len > 0 && send_all(fd, body, body_len) != 0) return -1;
    return 0;
}

static int mqtt_read_packet(int fd, unsigned char *first,
                            unsigned char *body, size_t body_cap,
                            size_t *body_len) {
    if (recv_exact(fd, first, 1) != 0) return -1;
    size_t remaining = 0;
    size_t multiplier = 1;
    for (int i = 0; i < 4; i++) {
        unsigned char digit = 0;
        if (recv_exact(fd, &digit, 1) != 0) return -1;
        remaining += (size_t)(digit & 0x7Fu) * multiplier;
        multiplier *= 128u;
        if (!(digit & 0x80u)) break;
        if (i == 3) return -1;
    }
    if (remaining > body_cap) return -1;
    if (remaining > 0 && recv_exact(fd, body, remaining) != 0) return -1;
    *body_len = remaining;
    return 0;
}

static int mqtt_put_string(unsigned char *buf, size_t cap, size_t *off,
                           const char *text) {
    size_t len = strlen(text);
    if (len > 65535u || *off + 2u + len > cap) return -1;
    buf[(*off)++] = (unsigned char)((len >> 8) & 0xFFu);
    buf[(*off)++] = (unsigned char)(len & 0xFFu);
    memcpy(buf + *off, text, len);
    *off += len;
    return 0;
}

static int mqtt_connect_handshake(int fd) {
    unsigned char body[96];
    size_t off = 0;
    if (mqtt_put_string(body, sizeof(body), &off, "MQTT") != 0) return -1;
    if (off + 4u > sizeof(body)) return -1;
    body[off++] = 4;    /* protocol level 3.1.1 */
    body[off++] = 0x02; /* clean session */
    body[off++] = 0;    /* keepalive 60 s */
    body[off++] = 60;
    if (mqtt_put_string(body, sizeof(body), &off, CM_MQTT_CLIENT_ID) != 0) {
        return -1;
    }
    if (mqtt_send_packet(fd, 0x10, body, off) != 0) return -1;
    unsigned char first = 0;
    unsigned char reply[16];
    size_t reply_len = 0;
    if (mqtt_read_packet(fd, &first, reply, sizeof(reply), &reply_len) != 0) {
        return -1;
    }
    if (first >> 4 != 2 || reply_len != 2 || reply[0] != 0 ||
        reply[1] != 0) {
        return -1;
    }
    return 0;
}

static int mqtt_publish(int fd, const char *topic, const char *payload,
                        size_t payload_len) {
    /* Static scratch: fully written and consumed within this call.  This app
     * is a single-threaded frame loop (one on_event at a time, no threads),
     * so mqtt_publish is never reentered; it is NOT safe for concurrent
     * callers.  Static keeps 1 KiB off the stack (stack_usage guard). */
    static unsigned char body[1024];
    size_t off = 0;
    if (mqtt_put_string(body, sizeof(body), &off, topic) != 0) return -1;
    if (off + payload_len > sizeof(body)) return -1;
    memcpy(body + off, payload, payload_len);
    off += payload_len;
    /* QoS0 PUBLISH: fixed header 0x30, no packet identifier. */
    return mqtt_send_packet(fd, 0x30, body, off);
}

static int mqtt_ping(int fd) {
    if (mqtt_send_packet(fd, 0xC0, NULL, 0) != 0) return -1;
    unsigned char first = 0;
    unsigned char reply[16];
    size_t reply_len = 0;
    if (mqtt_read_packet(fd, &first, reply, sizeof(reply), &reply_len) != 0) {
        return -1;
    }
    if (first >> 4 != 13 || reply_len != 0) return -1;
    return 0;
}

/* Flush queued reports in one connection.  Each report is popped only after
 * its PUBLISH has been written to the socket, so a failed send keeps it for
 * the next tick (at-least-once at the transport glue; QoS0 has no broker ACK). */
static int mqtt_flush_queue(app_ctx_t *ctx, int *sent_out, int *reason_out) {
    int sent = 0;
    *sent_out = 0;
    *reason_out = CM_MQTT_OK;
    if (ctx->mqtt_disable) {
        *reason_out = CM_MQTT_DISABLED;
        return 0;
    }
    if (cm_queue_depth(&ctx->state) <= 0) {
        *reason_out = CM_MQTT_OK;
        return 0;
    }
    int fd = tcp_connect(ctx->mqtt_host, ctx->mqtt_port);
    if (fd < 0) {
        *reason_out = CM_MQTT_CONNECT_FAILED;
        return -1;
    }
    if (mqtt_connect_handshake(fd) != 0) {
        close(fd);
        *reason_out = CM_MQTT_CONNECT_FAILED;
        *sent_out = sent;
        return -1;
    }
    /* Static scratch: cm_report_json rewrites it at the top of every loop
     * iteration before mqtt_publish copies it out, so no state survives a
     * call.  Single-threaded frame loop, never reentered; NOT safe for
     * concurrent callers.  Static keeps 640 B off the stack (stack_usage
     * guard). */
    static char payload[640];
    for (;;) {
        cm_report_t report;
        if (cm_queue_peek(&ctx->state, &report) != 0) break;
        int len = cm_report_json(&report, payload, sizeof(payload));
        if (len < 0) {
            close(fd);
            *reason_out = CM_MQTT_PUBLISH_FAILED;
            *sent_out = sent;
            return -1;
        }
        if (mqtt_publish(fd, CM_MQTT_TOPIC, payload, (size_t)len) != 0) {
            close(fd);
            *reason_out = CM_MQTT_PUBLISH_FAILED;
            *sent_out = sent;
            return -1;
        }
        (void)cm_queue_pop(&ctx->state);
        sent++;
    }
    if (mqtt_ping(fd) != 0) {
        close(fd);
        *reason_out = CM_MQTT_PING_FAILED;
        *sent_out = sent;
        return -1;
    }
    (void)mqtt_send_packet(fd, 0xE0, NULL, 0); /* DISCONNECT */
    close(fd);
    *sent_out = sent;
    *reason_out = CM_MQTT_OK;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Host tick                                                               */
/* ---------------------------------------------------------------------- */

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    double values[CM_APP_INPUT_COUNT];
    int ok[CM_APP_INPUT_COUNT];
    for (int i = 0; i < CM_APP_INPUT_COUNT; i++) {
        values[i] = 0.0;
        /* Read every input every tick (no short-circuit): the host call
         * pattern stays constant and a recovering point is seen at once. */
        ok[i] = read_number(ctx, ctx->h_in[i], &values[i]) == 0;
    }

    int sent = 0;
    int mqtt_reason = CM_MQTT_EPOCH_BAD;
    int epoch_ok = ok[5] && isfinite(values[5]) && values[5] >= 0.0 &&
                   values[5] <= 1.0e12;
    if (epoch_ok) {
        uint64_t ts_ms = (uint64_t)(values[5] * 1000.0);
        for (int ch = 0; ch < 5; ch++) {
            double reading = ok[ch] ? values[ch] : 0.0;
            (void)cm_sample(&ctx->state, ch, reading, ts_ms, ok[ch] != 0);
        }
        if (cm_make_report(&ctx->state, ts_ms, NULL) != 0) {
            mqtt_reason = CM_MQTT_REPORT_FAILED;
        } else if (mqtt_flush_queue(ctx, &sent, &mqtt_reason) != 0) {
            /* Queue retained; mqtt_reason carries the failure cause. */
        }
    }

    int errors = 0;
    double outputs[CM_APP_OUTPUT_COUNT];
    outputs[0] = cm_carbon_total(&ctx->state);
    outputs[1] = cm_kind_tou_total(&ctx->state, CM_KIND_ELEC, CM_TOU_PEAK);
    outputs[2] = cm_kind_tou_total(&ctx->state, CM_KIND_ELEC, CM_TOU_FLAT);
    outputs[3] = cm_kind_tou_total(&ctx->state, CM_KIND_ELEC, CM_TOU_VALLEY);
    outputs[4] = (double)cm_queue_depth(&ctx->state);
    outputs[5] = (double)cm_dropped_reports(&ctx->state);
    for (int i = 0; i < CM_APP_OUTPUT_COUNT; i++) {
        if (publish_float(ctx, i, outputs[i]) != 0) errors++;
    }

    char message[320];
    const char *reason_name = mqtt_reason_name(mqtt_reason);
    snprintf(message, sizeof(message),
             "carbon-metering-pack seq=%llu carbon_kg=%.4f queued=%d "
             "dropped=%llu rejected_jump=%llu rejected_clock=%llu "
             "rejected_bad=%llu sent=%d mqtt=%s reason=%s",
             (unsigned long long)cm_latest_seq(&ctx->state),
             cm_carbon_total(&ctx->state), cm_queue_depth(&ctx->state),
             (unsigned long long)cm_dropped_reports(&ctx->state),
             (unsigned long long)cm_rejected_jump_total(&ctx->state),
             (unsigned long long)cm_rejected_clock_total(&ctx->state),
             (unsigned long long)cm_rejected_bad_total(&ctx->state), sent,
             reason_name, reason_name);
    const char *level =
        (mqtt_reason == CM_MQTT_OK || mqtt_reason == CM_MQTT_DISABLED)
            ? "info"
            : "warn";
    if (edge_app_log(ctx->sdk, level, message)) errors++;
    return errors ? 1 : 0;
}

int main(int argc, char **argv) {
    int fd = 3;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0) fd = atoi(argv[i + 1]);
    }
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) return 1;
    static app_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sdk = sdk;
    const char *host = getenv("EDGEC_CARBON_MQTT_HOST");
    snprintf(ctx.mqtt_host, sizeof(ctx.mqtt_host), "%s",
             (host && *host) ? host : "127.0.0.1");
    const char *port = getenv("EDGEC_CARBON_MQTT_PORT");
    long parsed_port = port ? strtol(port, NULL, 10) : 1883L;
    if (parsed_port <= 0 || parsed_port > 65535) parsed_port = 1883L;
    ctx.mqtt_port = (int)parsed_port;
    const char *disable = getenv("EDGEC_CARBON_MQTT_DISABLE");
    ctx.mqtt_disable = (disable && strcmp(disable, "1") == 0) ? 1 : 0;
    (void)signal(SIGPIPE, SIG_IGN);
    if (cm_init(&ctx.state, NULL) != CM_INIT_OK) {
        edge_app_sdk_destroy(sdk);
        return 1;
    }
    edge_app_sdk_set_exports(sdk, NULL, on_event, NULL, &ctx);

    static char frame[2048];
    static char reply[2048];
    int rc = 0;
    while (edge_app_sdk_next_frame(sdk, frame, sizeof(frame)) == 0) {
        int stop = strstr(frame, "app_stop") != NULL;
        if (edge_app_sdk_dispatch(sdk, frame, reply, sizeof(reply)) != 0 ||
            edge_app_sdk_send_frame(sdk, reply) != 0) {
            rc = 1;
            break;
        }
        if (stop) break;
    }
    edge_app_sdk_destroy(sdk);
    return rc;
}
