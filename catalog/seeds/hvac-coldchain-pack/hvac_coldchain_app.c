/* hvac-coldchain-pack .eapp (native, ABI v2): cold-chain multi-zone
 * temperature adjudication + AHU energy-saving advisory state machine as an
 * app-platform application. See hvac_coldchain.h/.c for the pure C11
 * decision core.
 *
 * Per host tick:
 *   1. resolve eight input tags and twelve output points once on the first
 *      tick (ZONE1_TEMP_C..ZONE4_TEMP_C, CO2_PPM, RETURN_AIR_TEMP_C, DT_S,
 *      DATA_AGE_S; then the app.hvac-coldchain-pack outputs),
 *   2. read every input (no short-circuit); any read failure, non-good
 *      quality or non-finite value sets quality_good=false so the core
 *      fails closed to SAFE (valid=0, safe SAT midpoint, minimum damper)
 *      while preserving zone states/excursions/economy latch,
 *   3. evaluate the pure core with the caller-owned state, carry
 *      next_state,
 *   4. publish the twelve outputs and log one line with the symbolic
 *      mode/alarm/reason names.
 *
 * Protocol boundary: BACnet point decoding is NOT in this seed. Wave B's
 * BACnet codec is not merged; inputs are synthetic sim point injections
 * from the fake host. See manifest.json dependencies.
 *
 * Advisory only: published SAT setpoint and damper opening are
 * recommendations; this package never writes BACnet objects, never drives
 * dampers/valves/fans and claims no safety or control-loop closure.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror hvac_coldchain.c \
 *       hvac_coldchain_test.c -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hvac_coldchain.h"

#ifndef HVAC_HOST_TEST
#include "edge_app_sdk.h"

enum {
    APP_IN_ZONE1 = 0,
    APP_IN_ZONE2,
    APP_IN_ZONE3,
    APP_IN_ZONE4,
    APP_IN_CO2,
    APP_IN_RETURN_AIR,
    APP_IN_DT,
    APP_IN_AGE,
    APP_INPUT_COUNT
};

enum {
    APP_OUT_ZONE1_STATE = 0,
    APP_OUT_ZONE2_STATE,
    APP_OUT_ZONE3_STATE,
    APP_OUT_ZONE4_STATE,
    APP_OUT_WORST_IDX,
    APP_OUT_WORST_STATE,
    APP_OUT_EXCURSION_S,
    APP_OUT_SAT_SETPOINT_C,
    APP_OUT_DAMPER_PCT,
    APP_OUT_AHU_MODE,
    APP_OUT_ALARM,
    APP_OUT_VALID,
    APP_OUTPUT_COUNT
};

static const char *const kInputNames[APP_INPUT_COUNT] = {
    "ZONE1_TEMP_C",   "ZONE2_TEMP_C",      "ZONE3_TEMP_C",
    "ZONE4_TEMP_C",   "CO2_PPM",           "RETURN_AIR_TEMP_C",
    "DT_S",           "DATA_AGE_S"
};

static const char *const kOutputNames[APP_OUTPUT_COUNT] = {
    "app.hvac-coldchain-pack.zone1_state",
    "app.hvac-coldchain-pack.zone2_state",
    "app.hvac-coldchain-pack.zone3_state",
    "app.hvac-coldchain-pack.zone4_state",
    "app.hvac-coldchain-pack.zone_worst_idx",
    "app.hvac-coldchain-pack.zone_worst_state",
    "app.hvac-coldchain-pack.excursion_s",
    "app.hvac-coldchain-pack.sat_setpoint_c",
    "app.hvac-coldchain-pack.damper_pct",
    "app.hvac-coldchain-pack.ahu_mode",
    "app.hvac-coldchain-pack.alarm",
    "app.hvac-coldchain-pack.valid"
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[APP_INPUT_COUNT];
    uint32_t h_out[APP_OUTPUT_COUNT];
    int resolved;
    hvac_state_t state;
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
     * finite read sets quality_good=false; the core then fails closed to
     * SAFE without advancing zone/excursion state. */
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        values[i] = 0.0;
        if (read_number(ctx, ctx->h_in[i], &values[i]) != 0) all_ok = 0;
    }

    hvac_input_t input;
    memset(&input, 0, sizeof(input));
    for (int i = 0; i < (int)HVAC_MAX_ZONES; i++) {
        input.zone_temp_c[i] = values[APP_IN_ZONE1 + i];
    }
    input.co2_ppm = values[APP_IN_CO2];
    input.return_air_temp_c = values[APP_IN_RETURN_AIR];
    input.dt_s = values[APP_IN_DT];
    input.data_age_s = values[APP_IN_AGE];
    input.quality_good = all_ok != 0;

    hvac_decision_t decision =
        hvac_evaluate(&hvac_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;

    double outputs[APP_OUTPUT_COUNT];
    outputs[APP_OUT_ZONE1_STATE] = (double)decision.zone_states[0];
    outputs[APP_OUT_ZONE2_STATE] = (double)decision.zone_states[1];
    outputs[APP_OUT_ZONE3_STATE] = (double)decision.zone_states[2];
    outputs[APP_OUT_ZONE4_STATE] = (double)decision.zone_states[3];
    outputs[APP_OUT_WORST_IDX] = (double)decision.zone_worst_index;
    outputs[APP_OUT_WORST_STATE] = (double)decision.zone_worst_state;
    outputs[APP_OUT_EXCURSION_S] = decision.excursion_s;
    outputs[APP_OUT_SAT_SETPOINT_C] = decision.sat_setpoint_c;
    outputs[APP_OUT_DAMPER_PCT] = decision.damper_pct;
    outputs[APP_OUT_AHU_MODE] = (double)decision.ahu_mode;
    outputs[APP_OUT_ALARM] = (double)decision.alarm;
    outputs[APP_OUT_VALID] = decision.valid ? 1.0 : 0.0;

    int errors = 0;
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (publish_float(ctx, i, outputs[i]) != 0) errors++;
    }

    char message[512];
    snprintf(message, sizeof(message),
             "hvac-coldchain-pack ahu_mode=%s alarm=%s reason=%s valid=%d "
             "zone_worst_idx=%d zone_worst_state=%s excursion_s=%.3f "
             "sat_setpoint_c=%.3f damper_pct=%.3f",
             hvac_mode_name(decision.ahu_mode),
             hvac_alarm_name(decision.alarm),
             hvac_reason_name(decision.reason), decision.valid ? 1 : 0,
             decision.zone_worst_index,
             hvac_zone_state_name(decision.zone_worst_state),
             decision.excursion_s, decision.sat_setpoint_c,
             decision.damper_pct);
    const char *level = decision.alarm == HVAC_ALARM_OK
                            ? "info"
                            : decision.alarm == HVAC_ALARM_EXCURSION ? "warn"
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
    hvac_state_init(&ctx.state);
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
#endif /* !HVAC_HOST_TEST */
