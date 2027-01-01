/* water-utility-pack .eapp (native, ABI v2): 水务南向接入范例
 * （恒压供水 / 泵组轮换 / 漏损率估算 / 水质越限报警）。
 *
 * Per host tick:
 *   1. read all 17 synthetic inputs (no short-circuit): flow, pressure, level,
 *      turbidity, residual chlorine, pH, 4 pump running states, 4 pump runtime
 *      hours, cumulative supply/billed volume and data age; any failed read,
 *      non-good host quality or non-finite value sets quality_good=false,
 *   2. evaluate the pure core (water_utility.c) with wu_default_config,
 *   3. publish 10 output points (4 pump commands, target running count,
 *      dry_run, leak_rate_pct, leak_valid, alarm_mask, flags) and log one
 *      summary line with reason=...,
 *   4. fail-closed degradation: bad quality / stale age / bad data / bad
 *      config commands all four pumps STOP, target_pumps=0, leak_rate_pct=-1
 *      sentinel with leak_valid=0 (no fake percentages).
 *
 * Commands are published points only: this seed does NOT drive real pumps or
 * VFDs.  The Modbus profiles in profiles/ are UNCHECKED placeholders with no
 * real-hardware evidence.
 *
 * Host-side compile (same as catalog/eapp_harness.py):
 *   gcc -std=c11 -Wall -Wextra -Werror -I sdk/c \
 *       -I catalog/seeds/water-utility-pack -I .local/linux-x86_64/include \
 *       water_utility_app.c water_utility.c sdk/c/edge_app_sdk.c \
 *       .local/linux-x86_64/lib/libcjson.a -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "water_utility.h"

#include "edge_app_sdk.h"

#define APP_INPUT_COUNT 17
#define APP_OUTPUT_COUNT 10

static const char *const kInputNames[APP_INPUT_COUNT] = {
    "FLOW_M3H",         "PRESSURE_KPA",    "LEVEL_M",
    "TURBIDITY_NTU",    "RESIDUAL_CL_MG_L", "PH",
    "PUMP1_RUNNING",    "PUMP2_RUNNING",   "PUMP3_RUNNING",
    "PUMP4_RUNNING",    "PUMP1_RUNTIME_H", "PUMP2_RUNTIME_H",
    "PUMP3_RUNTIME_H",  "PUMP4_RUNTIME_H", "SUPPLY_M3",
    "BILLED_M3",        "DATA_AGE_S",
};

static const char *const kOutputNames[APP_OUTPUT_COUNT] = {
    "app.water-utility-pack.pump_1_cmd",
    "app.water-utility-pack.pump_2_cmd",
    "app.water-utility-pack.pump_3_cmd",
    "app.water-utility-pack.pump_4_cmd",
    "app.water-utility-pack.target_pumps",
    "app.water-utility-pack.dry_run",
    "app.water-utility-pack.leak_rate_pct",
    "app.water-utility-pack.leak_valid",
    "app.water-utility-pack.alarm_mask",
    "app.water-utility-pack.flags",
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[APP_INPUT_COUNT];
    uint32_t h_out[APP_OUTPUT_COUNT];
    int resolved;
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

static int publish_value(app_ctx_t *ctx, uint32_t handle, double value) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = value;
    sample.quality = "good";
    sample.source_ts = 0;
    return edge_app_point_publish(ctx->sdk, handle, &sample) ? -1 : 0;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    double v[APP_INPUT_COUNT];
    int ok = 1;
    /* Read every input every tick (no short-circuit): constant host call
     * pattern and a recovering point is seen at once. */
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        v[i] = 0.0;
        if (read_number(ctx, ctx->h_in[i], &v[i]) != 0) ok = 0;
    }

    wu_input_t input;
    memset(&input, 0, sizeof(input));
    input.flow_m3h = v[0];
    input.pressure_kpa = v[1];
    input.level_m = v[2];
    input.turbidity_ntu = v[3];
    input.residual_cl_mg_l = v[4];
    input.ph = v[5];
    for (int i = 0; i < WU_PUMPS; i++) {
        input.pump_running[i] = v[6 + i] != 0.0;
        input.pump_runtime_h[i] = v[10 + i];
    }
    input.supply_m3 = v[14];
    input.billed_m3 = v[15];
    int age_ok = ok && v[16] >= 0.0 && v[16] <= (double)WU_MAX_AGE_S;
    if (age_ok) {
        input.age_s = (uint32_t)v[16];
    } else {
        input.age_s = WU_MAX_AGE_S;
    }
    input.quality_good = ok && age_ok;

    wu_decision_t decision = wu_evaluate(&wu_default_config, &input);

    double outputs[APP_OUTPUT_COUNT];
    for (int i = 0; i < WU_PUMPS; i++) {
        outputs[i] = (double)decision.pump_cmd[i];
    }
    outputs[4] = (double)decision.target_running;
    outputs[5] = decision.dry_run ? 1.0 : 0.0;
    outputs[6] = decision.leak_rate_pct;
    outputs[7] = decision.leak_valid ? 1.0 : 0.0;
    outputs[8] = (double)decision.alarm_mask;
    outputs[9] = (double)decision.flags;
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (publish_value(ctx, ctx->h_out[i], outputs[i]) != 0) return 1;
    }

    char message[256];
    snprintf(message, sizeof(message),
             "water-utility-pack reason=%s target=%d dry_run=%d "
             "leak_rate_pct=%.4f leak_valid=%d alarm_mask=%u flags=%u",
             wu_reason_name(decision.reason), decision.target_running,
             decision.dry_run ? 1 : 0, decision.leak_rate_pct,
             decision.leak_valid ? 1 : 0, (unsigned)decision.alarm_mask,
             (unsigned)decision.flags);
    const char *level =
        (decision.reason == WU_REASON_DEADBAND ||
         decision.reason == WU_REASON_START_PUMP ||
         decision.reason == WU_REASON_STOP_PUMP)
            ? "info"
            : "warn";
    (void)edge_app_log(ctx->sdk, level, message);
    return 0;
}

int main(int argc, char **argv) {
    int fd = 3;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0) fd = atoi(argv[i + 1]);
    }
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) return 1;
    app_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sdk = sdk;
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
