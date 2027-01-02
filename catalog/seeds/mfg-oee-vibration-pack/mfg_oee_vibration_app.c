/* mfg-oee-vibration-pack .eapp (native, ABI v2): manufacturing OEE +
 * vibration predictive maintenance as an app-platform application. See
 * mfg_oee_vibration.h/.c for the pure C11 decision core.
 *
 * Per host tick:
 *   1. resolve seven input tags and nine output points once on the first
 *      tick (PLANNED_TIME_S, RUN_TIME_S, IDEAL_CYCLE_S, TOTAL_COUNT,
 *      GOOD_COUNT, VIB_SAMPLE, DATA_AGE_S; then the
 *      app.mfg-oee-vibration-pack outputs),
 *   2. read every input (no short-circuit); any read failure, non-good
 *      quality or non-finite value sets quality_good=false so the core
 *      fails closed (valid=false, maint_alarm=data_invalid, all numeric
 *      outputs -1) while preserving ring/alarm/counter state,
 *   3. evaluate the pure core with the caller-owned state, carry
 *      next_state,
 *   4. publish the nine outputs and log one line with the symbolic
 *      maint_alarm/reason names.
 *
 * Protocol boundary: OPC-UA point decoding is NOT in this seed. Wave B's
 * OPC-UA codec is not merged; inputs are synthetic sim point injections
 * from the fake host. See manifest.json dependencies.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror mfg_oee_vibration.c \
 *       mfg_oee_vibration_test.c -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mfg_oee_vibration.h"

#ifndef MFG_HOST_TEST
#include "edge_app_sdk.h"

enum {
    APP_IN_PLANNED_TIME_S = 0,
    APP_IN_RUN_TIME_S,
    APP_IN_IDEAL_CYCLE_S,
    APP_IN_TOTAL_COUNT,
    APP_IN_GOOD_COUNT,
    APP_IN_VIB_SAMPLE,
    APP_IN_DATA_AGE_S,
    APP_INPUT_COUNT
};

enum {
    APP_OUT_AVAILABILITY = 0,
    APP_OUT_PERFORMANCE,
    APP_OUT_QUALITY,
    APP_OUT_OEE,
    APP_OUT_VIB_RMS,
    APP_OUT_VIB_KURTOSIS,
    APP_OUT_VIB_CREST_FACTOR,
    APP_OUT_MAINT_ALARM,
    APP_OUT_VALID,
    APP_OUTPUT_COUNT
};

static const char *const kInputNames[APP_INPUT_COUNT] = {
    "PLANNED_TIME_S", "RUN_TIME_S", "IDEAL_CYCLE_S", "TOTAL_COUNT",
    "GOOD_COUNT",     "VIB_SAMPLE", "DATA_AGE_S"
};

static const char *const kOutputNames[APP_OUTPUT_COUNT] = {
    "app.mfg-oee-vibration-pack.availability",
    "app.mfg-oee-vibration-pack.performance",
    "app.mfg-oee-vibration-pack.quality",
    "app.mfg-oee-vibration-pack.oee",
    "app.mfg-oee-vibration-pack.vib_rms",
    "app.mfg-oee-vibration-pack.vib_kurtosis",
    "app.mfg-oee-vibration-pack.vib_crest_factor",
    "app.mfg-oee-vibration-pack.maint_alarm",
    "app.mfg-oee-vibration-pack.valid"
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[APP_INPUT_COUNT];
    uint32_t h_out[APP_OUTPUT_COUNT];
    int resolved;
    mfg_state_t state;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        if (edge_app_point_resolve(ctx->sdk, kInputNames[i], &ctx->h_in[i],
                                   &access)) {
            return -1;
        }
    }
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (edge_app_point_resolve(ctx->sdk, kOutputNames[i],
                                   &ctx->h_out[i], &access)) {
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
    return edge_app_point_publish(ctx->sdk, ctx->h_out[output_index],
                                  &sample)
               ? -1
               : 0;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    double values[APP_INPUT_COUNT];
    int all_ok = 1;
    /* Read every input every tick (no short-circuit). A bad point never
     * hides the others; the core receives quality_good=false and fails
     * closed without mutating state. */
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        values[i] = 0.0;
        if (read_number(ctx, ctx->h_in[i], &values[i]) != 0) all_ok = 0;
    }

    mfg_input_t input;
    memset(&input, 0, sizeof(input));
    input.planned_time_s = values[APP_IN_PLANNED_TIME_S];
    input.run_time_s = values[APP_IN_RUN_TIME_S];
    input.ideal_cycle_s = values[APP_IN_IDEAL_CYCLE_S];
    input.total_count = values[APP_IN_TOTAL_COUNT];
    input.good_count = values[APP_IN_GOOD_COUNT];
    input.vib_sample = values[APP_IN_VIB_SAMPLE];
    input.data_age_s = values[APP_IN_DATA_AGE_S];
    input.quality_good = all_ok != 0;

    mfg_decision_t decision =
        mfg_evaluate(&mfg_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;

    double outputs[APP_OUTPUT_COUNT];
    outputs[APP_OUT_AVAILABILITY] = decision.availability;
    outputs[APP_OUT_PERFORMANCE] = decision.performance;
    outputs[APP_OUT_QUALITY] = decision.quality;
    outputs[APP_OUT_OEE] = decision.oee;
    outputs[APP_OUT_VIB_RMS] = decision.vib_rms;
    outputs[APP_OUT_VIB_KURTOSIS] = decision.vib_kurtosis;
    outputs[APP_OUT_VIB_CREST_FACTOR] = decision.vib_crest_factor;
    outputs[APP_OUT_MAINT_ALARM] = (double)decision.maint_alarm;
    outputs[APP_OUT_VALID] = decision.valid ? 1.0 : 0.0;

    int errors = 0;
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (publish_float(ctx, i, outputs[i]) != 0) errors++;
    }

    char message[512];
    snprintf(message, sizeof(message),
             "mfg-oee-vibration-pack maint_alarm=%s reason=%s valid=%d "
             "oee_valid=%d perf_clamped=%d availability=%.6f "
             "performance=%.6f quality=%.6f oee=%.6f vib_rms=%.6f "
             "vib_kurtosis=%.6f vib_crest_factor=%.6f",
             mfg_maint_alarm_name(decision.maint_alarm),
             mfg_reason_name(decision.reason), decision.valid ? 1 : 0,
             decision.oee_valid ? 1 : 0, decision.performance_clamped ? 1 : 0,
             decision.availability, decision.performance, decision.quality,
             decision.oee, decision.vib_rms, decision.vib_kurtosis,
             decision.vib_crest_factor);
    const char *level = decision.maint_alarm == MFG_MAINT_NORMAL
                            ? "info"
                            : decision.maint_alarm == MFG_MAINT_ALARM
                                  ? "warn"
                                  : "error";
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
    mfg_state_init(&ctx.state);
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
#endif /* !MFG_HOST_TEST */
