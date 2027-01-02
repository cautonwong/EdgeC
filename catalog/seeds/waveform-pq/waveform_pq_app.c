/* waveform-pq .eapp (native, ABI v2): waveform / power-quality analysis
 * as an app-platform application.  See waveform_pq.c/.h for the pure core.
 *
 * Per host tick:
 *   1. resolve WAVE_VA..WAVE_IC inputs and the four publish points once,
 *   2. drain stream_pull in batches of <= 64 records, group the six channel
 *      records that share one ts_ms into a frame and push whole frames into
 *      the core with seq = ts_ms; missing channels / bad quality frames are
 *      counted and skipped (the next ts_ms jump makes the core mark the gap),
 *   3. emit queued results: per valid analysis window publish
 *      thd_v_pct / freq_hz / unbalance_v_pct / event_code and log a summary
 *      line; per completed IEEE 1159 event raise alarm_raise "waveform_pq_event"
 *      (critical for interruption, warn for sag/swell) with a <128 char detail;
 *      invalid windows only log a warning (no fake features),
 *   4. stream_ack the highest processed cursor at tick end.
 *
 * Opt-in COMTRADE file export: when WAVEFORM_PQ_COMTRADE_DIR is unset (or
 * empty) no file IO happens at all.  When set, the first time capture_ready
 * holds for a given capture trigger_seq, the 3073-frame record is exported
 * once to <dir>/waveform-<trigger_seq>.dat/.cfg via waveform_comtrade.c; a
 * success or failure line is logged, failures never abort the app and the
 * same trigger is never retried.  trigger_epoch_us is approximated from
 * CLOCK_REALTIME at export time (2048 frames after the trigger); real
 * deployments should take the trigger timestamp from the sampling clock.
 *
 * Protocol note shared with catalog/eapp_harness.py: stream cursors are
 * unique per record and strictly monotonic (1..N).  The six channel records
 * of one frame share ts_ms, which is the demo frame sequence number here
 * (real devices report the sample timestamp); the app groups records by
 * ts_ms and passes seq = ts_ms to the core, so a missing frame leaves a ts_ms
 * gap and the core marks the window invalid.  after_cursor advances to the
 * highest cursor seen (including malformed / unknown-handle records, so the
 * drain loop always progresses); a frame split by a batch boundary stays in
 * pending and continues in the next batch without re-delivery.  That makes
 * the JSON surface a control-plane / small-flow demo; full-rate 12.8 kSPS x
 * 6ch production input belongs on the shared-memory hot path or
 * stream_pull_slice (sdk/c/edge_app_wasm_abi.h), not this JSON stream.  The
 * analysis core is transport-agnostic.
 *
 * Host-side compile:
 *   gcc -std=c11 -Wall -Wextra -Werror waveform_pq.c waveform_comtrade.c \
 *       waveform_pq_test.c -lm
 */
#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "waveform_comtrade.h"
#include "waveform_pq.h"

#ifndef WAVEFORM_PQ_HOST_TEST
#include <cjson/cJSON.h>

#include "edge_app_sdk.h"

#define APP_OUT_CAP 128

enum {
    APP_OUT_WINDOW = 1,
    APP_OUT_EVENT = 2,
    APP_OUT_INVALID = 3
};

typedef struct {
    int kind;
    float thd_v_pct;
    float freq_hz;
    float unbalance_v_pct;
    int event_code;
    uint32_t quality_flags;
    char summary[160];
    wpq_event_t event;
} app_out_t;

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[WPQ_CHANNELS];
    uint32_t h_thd;
    uint32_t h_freq;
    uint32_t h_unbal;
    uint32_t h_event;
    int resolved;
    wpq_state_t pq;
    uint64_t pull_after;
    uint64_t ack_cursor;
    uint64_t last_ack_cursor;
    int has_pending;
    uint64_t pending_ts;
    uint64_t pending_last_cursor;
    uint32_t pending_mask;
    int pending_bad;
    float pending_vals[WPQ_CHANNELS];
    int last_event_code;
    app_out_t outputs[APP_OUT_CAP];
    int output_count;
    uint64_t app_dropped_frames;
    uint64_t app_parse_errors;
    uint64_t app_dropped_outputs;
    int comtrade_env_checked;
    int comtrade_enabled;
    const char *comtrade_dir;
    int comtrade_attempted;
    uint64_t comtrade_attempted_seq;
} app_ctx_t;

static const char *const kInputNames[WPQ_CHANNELS] = {
    "WAVE_VA", "WAVE_VB", "WAVE_VC", "WAVE_IA", "WAVE_IB", "WAVE_IC"
};

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    for (int i = 0; i < WPQ_CHANNELS; i++) {
        if (edge_app_point_resolve(ctx->sdk, kInputNames[i], &ctx->h_in[i],
                                   &access)) {
            return -1;
        }
    }
    if (edge_app_point_resolve(ctx->sdk, "app.waveform-pq.thd_v_pct",
                               &ctx->h_thd, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.waveform-pq.freq_hz",
                               &ctx->h_freq, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.waveform-pq.unbalance_v_pct",
                               &ctx->h_unbal, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.waveform-pq.event_code",
                               &ctx->h_event, &access)) {
        return -1;
    }
    ctx->resolved = 1;
    return 0;
}

static int publish_float(app_ctx_t *ctx, uint32_t handle, double value) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = value;
    sample.quality = "good";
    sample.source_ts = 0;
    return edge_app_point_publish(ctx->sdk, handle, &sample) ? -1 : 0;
}

static float max_voltage_thd(const wpq_features_t *f) {
    float best = 0.0f;
    for (int p = 0; p < 3; p++) {
        if (f->ch[p].thd_valid && f->ch[p].thd_pct > best) {
            best = f->ch[p].thd_pct;
        }
    }
    return best;
}

static int enqueue_output(app_ctx_t *ctx, const app_out_t *item) {
    if (ctx->output_count >= APP_OUT_CAP) {
        ctx->app_dropped_outputs++;
        return -1;
    }
    ctx->outputs[ctx->output_count++] = *item;
    return 0;
}

static void maybe_export_comtrade(app_ctx_t *ctx) {
    if (!wpq_capture_ready(&ctx->pq)) return;
    if (!ctx->comtrade_env_checked) {
        const char *dir = getenv("WAVEFORM_PQ_COMTRADE_DIR");
        ctx->comtrade_env_checked = 1;
        if (dir && dir[0] != '\0') {
            ctx->comtrade_enabled = 1;
            ctx->comtrade_dir = dir;
        }
    }
    if (!ctx->comtrade_enabled) return;
    uint64_t trig = wpq_capture_trigger_seq(&ctx->pq);
    if (ctx->comtrade_attempted && ctx->comtrade_attempted_seq == trig) {
        return;
    }
    ctx->comtrade_attempted = 1;
    ctx->comtrade_attempted_seq = trig;

    struct timespec now;
    int have_time = clock_gettime(CLOCK_REALTIME, &now) == 0;
    int64_t trigger_epoch_us = 0;
    if (have_time) {
        /* Export runs when the post-trigger window completes, i.e. about
         * WPQ_CAPTURE_POST_FRAMES/fs after the trigger; back that off so the
         * CFG trigger time approximates the trigger, not the export. */
        int64_t now_us =
            (int64_t)now.tv_sec * 1000000LL + (int64_t)now.tv_nsec / 1000LL;
        int64_t post_us = ctx->pq.cfg.fs > 0.0
                              ? (int64_t)((double)WPQ_CAPTURE_POST_FRAMES *
                                              1000000.0 / ctx->pq.cfg.fs +
                                          0.5)
                              : 0;
        trigger_epoch_us = now_us - post_us;
    }
    char base[64];
    int bn = snprintf(base, sizeof(base), "waveform-%llu",
                      (unsigned long long)trig);
    wct_result_t res;
    memset(&res, 0, sizeof(res));
    int rc;
    if (!have_time || bn < 0 || (size_t)bn >= sizeof(base)) {
        rc = WCT_ERR_IO;
    } else {
        rc = wct_export_capture_file(&ctx->pq, ctx->comtrade_dir, base,
                                     "EDGEC", "waveform-pq", trigger_epoch_us,
                                     &res);
    }
    char message[256];
    if (rc == WCT_OK) {
        snprintf(message, sizeof(message),
                 "waveform-pq comtrade export ok base=%s frames=%u "
                 "dat_bytes=%llu cfg_bytes=%llu saturated=%llu",
                 base, res.frames, (unsigned long long)res.dat_bytes,
                 (unsigned long long)res.cfg_bytes,
                 (unsigned long long)res.saturated_samples);
        (void)edge_app_log(ctx->sdk, "info", message);
    } else {
        snprintf(message, sizeof(message),
                 "waveform-pq comtrade export failed base=%s rc=%d", base,
                 rc);
        (void)edge_app_log(ctx->sdk, "warn", message);
    }
}

static void finalize_pending(app_ctx_t *ctx) {
    if (!ctx->has_pending) return;
    uint64_t ts = ctx->pending_ts;
    uint64_t last_cursor = ctx->pending_last_cursor;
    int complete = (ctx->pending_mask == 0x3Fu);
    int bad = ctx->pending_bad;
    ctx->has_pending = 0;
    ctx->pending_mask = 0;
    ctx->pending_bad = 0;

    if (complete && !bad) {
        wpq_features_t features;
        wpq_event_t ev;
        memset(&ev, 0, sizeof(ev));
        int rc = wpq_push(&ctx->pq, ts, ctx->pending_vals, &features, &ev);
        if (rc == WPQ_PUSH_REJECTED) {
            ctx->app_dropped_frames++;
        } else if (rc >= 0) {
            if (rc & WPQ_PUSH_EVENT) {
                app_out_t item;
                memset(&item, 0, sizeof(item));
                item.kind = APP_OUT_EVENT;
                item.event = ev;
                ctx->last_event_code = (int)ev.type;
                (void)enqueue_output(ctx, &item);
            }
            if (rc & WPQ_PUSH_WINDOW) {
                if (features.valid) {
                    app_out_t item;
                    memset(&item, 0, sizeof(item));
                    item.kind = APP_OUT_WINDOW;
                    item.thd_v_pct = max_voltage_thd(&features);
                    item.freq_hz = (float)features.f1_hz;
                    item.unbalance_v_pct = features.unbalance_v_valid
                                               ? (float)features.unbalance_v_pct
                                               : 0.0f;
                    item.event_code = ctx->last_event_code;
                    (void)wpq_format_summary(&features, item.summary,
                                             sizeof(item.summary));
                    (void)enqueue_output(ctx, &item);
                } else {
                    app_out_t item;
                    memset(&item, 0, sizeof(item));
                    item.kind = APP_OUT_INVALID;
                    item.quality_flags = features.quality_flags;
                    (void)enqueue_output(ctx, &item);
                }
            }
            maybe_export_comtrade(ctx);
        }
    } else {
        ctx->app_dropped_frames++;
    }
    if (last_cursor > ctx->ack_cursor) ctx->ack_cursor = last_cursor;
}

static int handle_channel(const app_ctx_t *ctx, uint32_t handle) {
    for (int i = 0; i < WPQ_CHANNELS; i++) {
        if (ctx->h_in[i] == handle) return i;
    }
    return -1;
}

static void process_record(app_ctx_t *ctx, const cJSON *record) {
    const cJSON *cursor_item = cJSON_GetObjectItemCaseSensitive(record, "cursor");
    const cJSON *handle_item = cJSON_GetObjectItemCaseSensitive(record, "handle");
    const cJSON *ts_item = cJSON_GetObjectItemCaseSensitive(record, "ts_ms");
    const cJSON *sample = cJSON_GetObjectItemCaseSensitive(record, "sample");
    if (!cJSON_IsNumber(cursor_item)) {
        ctx->app_parse_errors++;
        return;
    }
    double cursor_d = cursor_item->valuedouble;
    if (!(cursor_d >= 0.0) || cursor_d > 9007199254740992.0) {
        ctx->app_parse_errors++;
        return;
    }
    uint64_t cursor = (uint64_t)cursor_d;
    /* Advance after_cursor (highest seen cursor) for every record that has a
     * usable cursor, even when it is rejected below: otherwise a stream of
     * malformed/unknown records would loop forever with no progress. */
    if (cursor > ctx->pull_after) ctx->pull_after = cursor;

    if (!cJSON_IsNumber(handle_item) || !cJSON_IsNumber(ts_item) ||
        !cJSON_IsObject(sample)) {
        ctx->app_parse_errors++;
        if (cursor > ctx->ack_cursor) ctx->ack_cursor = cursor;
        return;
    }
    double ts_d = ts_item->valuedouble;
    if (!(ts_d >= 0.0) || ts_d > 9007199254740992.0) {
        ctx->app_parse_errors++;
        if (cursor > ctx->ack_cursor) ctx->ack_cursor = cursor;
        return;
    }
    uint64_t ts = (uint64_t)ts_d;
    if (ctx->has_pending && ts != ctx->pending_ts) finalize_pending(ctx);
    uint32_t handle = (uint32_t)handle_item->valuedouble;
    int ch = handle_channel(ctx, handle);
    if (ch < 0) {
        ctx->app_parse_errors++;
        if (cursor > ctx->ack_cursor) ctx->ack_cursor = cursor;
        return;
    }
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(sample, "value");
    const cJSON *quality = cJSON_GetObjectItemCaseSensitive(sample, "quality");
    double value_d = 0.0;
    int value_ok = 0;
    if (cJSON_IsObject(value)) {
        const cJSON *f = cJSON_GetObjectItemCaseSensitive(value, "float");
        const cJSON *i = cJSON_GetObjectItemCaseSensitive(value, "integer");
        if (cJSON_IsNumber(f)) {
            value_d = f->valuedouble;
            value_ok = 1;
        } else if (cJSON_IsNumber(i)) {
            value_d = i->valuedouble;
            value_ok = 1;
        }
    }
    int good = value_ok && cJSON_IsString(quality) &&
               strcmp(quality->valuestring, "good") == 0 &&
               isfinite(value_d);

    if (!ctx->has_pending) {
        ctx->has_pending = 1;
        ctx->pending_ts = ts;
        ctx->pending_last_cursor = cursor;
        ctx->pending_mask = 0;
        ctx->pending_bad = 0;
    }
    ctx->pending_last_cursor = cursor;
    ctx->pending_mask |= (1u << ch);
    ctx->pending_vals[ch] = (float)value_d;
    if (!good) ctx->pending_bad = 1;
    if (ctx->pending_mask == 0x3Fu) finalize_pending(ctx);
}

static int emit_outputs(app_ctx_t *ctx);

static void drain_stream(app_ctx_t *ctx) {
    static char result[16384];
    for (int guard = 0; guard < 100000; guard++) {
        char args[64];
        snprintf(args, sizeof(args), "{\"after_cursor\":%llu,\"limit\":64}",
                 (unsigned long long)ctx->pull_after);
        const char *err = edge_app_sdk_call(ctx->sdk, "stream_pull", args,
                                            result, sizeof(result));
        if (err) {
            ctx->app_parse_errors++;
            break;
        }
        cJSON *root = cJSON_Parse(result);
        if (!root) {
            ctx->app_parse_errors++;
            break;
        }
        const cJSON *records = cJSON_GetObjectItemCaseSensitive(root, "records");
        int count = cJSON_IsArray(records) ? cJSON_GetArraySize(records) : 0;
        if (count == 0) {
            cJSON_Delete(root);
            break;
        }
        uint64_t pull_before = ctx->pull_after;
        const cJSON *record = NULL;
        cJSON_ArrayForEach(record, records) {
            process_record(ctx, record);
        }
        cJSON_Delete(root);
        if (ctx->output_count > 64) (void)emit_outputs(ctx);
        if (ctx->pull_after == pull_before) {
            /* Non-empty batch with no cursor progress: count and stop. */
            ctx->app_parse_errors++;
            break;
        }
    }
    /* Stream drained: a trailing partial frame is dropped and accounted. */
    finalize_pending(ctx);
}

static int emit_outputs(app_ctx_t *ctx) {
    int errors = 0;
    for (int i = 0; i < ctx->output_count; i++) {
        const app_out_t *item = &ctx->outputs[i];
        if (item->kind == APP_OUT_WINDOW) {
            if (publish_float(ctx, ctx->h_thd, (double)item->thd_v_pct) != 0 ||
                publish_float(ctx, ctx->h_freq, (double)item->freq_hz) != 0 ||
                publish_float(ctx, ctx->h_unbal,
                              (double)item->unbalance_v_pct) != 0 ||
                publish_float(ctx, ctx->h_event, (double)item->event_code) != 0) {
                errors++;
            }
            char message[256];
            snprintf(message, sizeof(message), "waveform-pq %s event_code=%d",
                     item->summary, item->event_code);
            if (edge_app_log(ctx->sdk, "info", message)) errors++;
        } else if (item->kind == APP_OUT_EVENT) {
            const wpq_event_t *ev = &item->event;
            char detail[WPQ_DETAIL_MAX];
            (void)wpq_format_event_detail(ev, ev->capture_armed ? 1 : 0, detail,
                                          sizeof(detail));
            const char *severity =
                (ev->type == WPQ_EVENT_INTERRUPTION) ? "critical" : "warn";
            char args[320];
            snprintf(args, sizeof(args),
                     "{\"code\":\"waveform_pq_event\",\"severity\":\"%s\","
                     "\"detail\":\"%s\"}",
                     severity, detail);
            char ack[128];
            if (edge_app_sdk_call(ctx->sdk, "alarm_raise", args, ack,
                                  sizeof(ack))) {
                errors++;
            }
        } else {
            char message[160];
            snprintf(message, sizeof(message),
                     "waveform-pq window invalid quality_flags=%u",
                     (unsigned)item->quality_flags);
            if (edge_app_log(ctx->sdk, "warn", message)) errors++;
        }
    }
    ctx->output_count = 0;
    return errors ? -1 : 0;
}

static int send_stream_ack(app_ctx_t *ctx) {
    if (ctx->ack_cursor <= ctx->last_ack_cursor) return 0;
    char args[64];
    snprintf(args, sizeof(args), "{\"cursor\":%llu}",
             (unsigned long long)ctx->ack_cursor);
    char result[256];
    if (edge_app_sdk_call(ctx->sdk, "stream_ack", args, result,
                          sizeof(result))) {
        ctx->app_parse_errors++;
        return -1;
    }
    ctx->last_ack_cursor = ctx->ack_cursor;
    return 0;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;
    drain_stream(ctx);
    int errors = emit_outputs(ctx);
    if (ctx->app_dropped_outputs > 0) {
        char message[128];
        snprintf(message, sizeof(message),
                 "waveform-pq dropped_outputs=%llu",
                 (unsigned long long)ctx->app_dropped_outputs);
        if (edge_app_log(ctx->sdk, "warn", message)) errors = -1;
        ctx->app_dropped_outputs = 0;
    }
    errors |= send_stream_ack(ctx);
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
    if (wpq_init(&ctx.pq, NULL) != 0) {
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
#endif /* !WAVEFORM_PQ_HOST_TEST */
