/* marine-powertrain-pack .eapp (native, ABI v2): vessel propulsion
 * powertrain condition monitoring (engine J1939 telemetry) as an
 * app-platform application. See marine_powertrain.h/.c for the pure C11
 * decision core.
 *
 * Per host tick:
 *   1. resolve seven input tags and ten output points once on the first
 *      tick (ENGINE_RPM, TORQUE_PCT, COOLANT_TEMP_C, OIL_PRESS_KPA,
 *      LINK_UP, DT_S, DATA_AGE_S; then the app.marine-powertrain-pack
 *      outputs),
 *   2. read every input (no short-circuit); any read failure, non-good
 *      quality or non-finite value sets quality_good=false so the core
 *      fails closed (valid=false, alarm_level=data_invalid) while
 *      preserving latched per-parameter alarm states,
 *   3. evaluate the pure core with the caller-owned state, carry
 *      next_state,
 *   4. publish the ten outputs (alarm level, per-parameter states, worst
 *      parameter, weak-link backlog/dropped, black-box event count,
 *      validity) and log one line with symbolic alarm/state/reason names.
 *
 * Protocol boundary: J1939 decoding is NOT in this seed. Wave B's J1939
 * codec is not merged; inputs are synthetic sim point injections from the
 * fake host. See manifest.json dependencies and profiles/*.yaml (UNCHECKED
 * PGN/SPN placeholders). LINK_UP is a northbound transport flag, not a
 * J1939 sensor quality flag.
 *
 * Monitoring only: this package never commands propulsion, steering,
 * dynamic positioning or any actuator and makes no class-society
 * certification claim. Real durable black-box storage is the host's job;
 * the core provides the record format and commit/CRC semantics.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror marine_powertrain.c \
 *       marine_powertrain_test.c -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "marine_powertrain.h"

#ifndef MARINE_PT_HOST_TEST
#include "edge_app_sdk.h"

enum {
    APP_IN_RPM = 0,
    APP_IN_TORQUE,
    APP_IN_COOLANT,
    APP_IN_OIL,
    APP_IN_LINK,
    APP_IN_DT,
    APP_IN_AGE,
    APP_INPUT_COUNT
};

enum {
    APP_OUT_ALARM_LEVEL = 0,
    APP_OUT_RPM_STATE,
    APP_OUT_TORQUE_STATE,
    APP_OUT_COOLANT_STATE,
    APP_OUT_OIL_STATE,
    APP_OUT_WORST_PARAM,
    APP_OUT_BACKLOG,
    APP_OUT_DROPPED,
    APP_OUT_EVENT_COUNT,
    APP_OUT_VALID,
    APP_OUTPUT_COUNT
};

static const char *const kInputNames[APP_INPUT_COUNT] = {
    "ENGINE_RPM", "TORQUE_PCT", "COOLANT_TEMP_C", "OIL_PRESS_KPA",
    "LINK_UP", "DT_S", "DATA_AGE_S"
};

static const char *const kOutputNames[APP_OUTPUT_COUNT] = {
    "app.marine-powertrain-pack.alarm_level",
    "app.marine-powertrain-pack.rpm_state",
    "app.marine-powertrain-pack.torque_state",
    "app.marine-powertrain-pack.coolant_state",
    "app.marine-powertrain-pack.oil_state",
    "app.marine-powertrain-pack.worst_param",
    "app.marine-powertrain-pack.backlog",
    "app.marine-powertrain-pack.dropped",
    "app.marine-powertrain-pack.event_count",
    "app.marine-powertrain-pack.valid"
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[APP_INPUT_COUNT];
    uint32_t h_out[APP_OUTPUT_COUNT];
    int resolved;
    marine_pt_state_t state;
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
    /* Read every input every tick (no short-circuit). Any failed/bad/non-
     * finite read sets quality_good=false; the core then fails closed
     * without advancing hysteresis states or the summary ring. */
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        values[i] = 0.0;
        if (read_number(ctx, ctx->h_in[i], &values[i]) != 0) all_ok = 0;
    }

    marine_pt_input_t input;
    memset(&input, 0, sizeof(input));
    input.engine_rpm = values[APP_IN_RPM];
    input.torque_pct = values[APP_IN_TORQUE];
    input.coolant_temp_c = values[APP_IN_COOLANT];
    input.oil_press_kpa = values[APP_IN_OIL];
    input.link_up = values[APP_IN_LINK];
    input.dt_s = values[APP_IN_DT];
    input.data_age_s = values[APP_IN_AGE];
    input.quality_good = all_ok != 0;

    marine_pt_decision_t decision =
        marine_pt_evaluate(&marine_pt_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;

    double outputs[APP_OUTPUT_COUNT];
    outputs[APP_OUT_ALARM_LEVEL] = (double)decision.alarm_level;
    outputs[APP_OUT_RPM_STATE] = (double)decision.rpm_state;
    outputs[APP_OUT_TORQUE_STATE] = (double)decision.torque_state;
    outputs[APP_OUT_COOLANT_STATE] = (double)decision.coolant_state;
    outputs[APP_OUT_OIL_STATE] = (double)decision.oil_state;
    outputs[APP_OUT_WORST_PARAM] = (double)decision.worst_param;
    outputs[APP_OUT_BACKLOG] = (double)decision.backlog;
    outputs[APP_OUT_DROPPED] = (double)decision.dropped;
    outputs[APP_OUT_EVENT_COUNT] = (double)decision.event_count;
    outputs[APP_OUT_VALID] = decision.valid ? 1.0 : 0.0;

    int errors = 0;
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (publish_float(ctx, i, outputs[i]) != 0) errors++;
    }

    char message[512];
    snprintf(message, sizeof(message),
             "marine-powertrain-pack alarm=%s reason=%s valid=%d "
             "rpm_state=%s torque_state=%s coolant_state=%s oil_state=%s "
             "worst_param=%s backlog=%u dropped=%u event_count=%u",
             marine_pt_alarm_name(decision.alarm_level),
             marine_pt_reason_name(decision.reason), decision.valid ? 1 : 0,
             marine_pt_param_state_name(decision.rpm_state),
             marine_pt_param_state_name(decision.torque_state),
             marine_pt_param_state_name(decision.coolant_state),
             marine_pt_param_state_name(decision.oil_state),
             marine_pt_param_name(decision.worst_param), decision.backlog,
             decision.dropped, decision.event_count);
    const char *level = decision.alarm_level == MARINE_PT_ALARM_OK
                            ? "info"
                            : decision.alarm_level == MARINE_PT_ALARM_WARN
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
    marine_pt_state_init(&ctx.state);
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
#endif /* !MARINE_PT_HOST_TEST */
