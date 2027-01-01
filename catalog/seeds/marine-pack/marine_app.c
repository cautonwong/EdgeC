/* marine-pack .eapp (native, ABI v2): vessel hybrid power (genset / shore /
 * battery) as an app-platform application. See marine.h/.c for the pure C11
 * decision core.
 *
 * Per host tick:
 *   1. resolve ten input tags and twelve output points once on the first
 *      tick (GENSET_KW, SHORE_CONNECTED, SHORE_KW, LOAD_KW,
 *      BATTERY_SOC_PCT, FUEL_FLOW_LPH, SPEED_KN, DT_S, VOYAGE_RESET,
 *      DATA_AGE_S; then the app.marine-pack outputs),
 *   2. read every input (no short-circuit); any read failure, non-good
 *      quality or non-finite value sets quality_good=false so the core
 *      fails closed (valid=false, mode=invalid, alarm=data_invalid) while
 *      preserving voyage accumulators,
 *   3. evaluate the pure core with the caller-owned state, carry
 *      next_state,
 *   4. publish the twelve outputs and log one line with the symbolic
 *      mode/alarm names.
 *
 * All input tags are synthetic in CI and in this seed: no real genset,
 * shore connection, battery BMS or fuel flow meter is connected. Battery
 * and load-shed values are advisory point publishes only; the package
 * never commands propulsion, steering, dynamic positioning or safety
 * systems and does not perform genset synchronisation or shore interlock
 * control.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror marine.c marine_test.c -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "marine.h"

#ifndef MARINE_HOST_TEST
#include "edge_app_sdk.h"

enum {
    APP_IN_GENSET = 0,
    APP_IN_SHORE_CONNECTED,
    APP_IN_SHORE_KW,
    APP_IN_LOAD,
    APP_IN_SOC,
    APP_IN_FLOW,
    APP_IN_SPEED,
    APP_IN_DT,
    APP_IN_RESET,
    APP_IN_AGE,
    APP_INPUT_COUNT
};

enum {
    APP_OUT_MODE = 0,
    APP_OUT_GENSET_LOAD_PCT,
    APP_OUT_BATTERY_POWER_KW,
    APP_OUT_SHORE_IMPORT_KW,
    APP_OUT_LOAD_SHED_TIER,
    APP_OUT_VOYAGE_FUEL_L,
    APP_OUT_VOYAGE_ENERGY_KWH,
    APP_OUT_VOYAGE_DISTANCE_NM,
    APP_OUT_FUEL_PER_NM,
    APP_OUT_SFC_G_PER_KWH,
    APP_OUT_ALARM,
    APP_OUT_VALID,
    APP_OUTPUT_COUNT
};

static const char *const kInputNames[APP_INPUT_COUNT] = {
    "GENSET_KW", "SHORE_CONNECTED", "SHORE_KW", "LOAD_KW",
    "BATTERY_SOC_PCT", "FUEL_FLOW_LPH", "SPEED_KN", "DT_S",
    "VOYAGE_RESET", "DATA_AGE_S"
};

static const char *const kOutputNames[APP_OUTPUT_COUNT] = {
    "app.marine-pack.mode",
    "app.marine-pack.genset_load_pct",
    "app.marine-pack.battery_power_kw",
    "app.marine-pack.shore_import_kw",
    "app.marine-pack.load_shed_tier",
    "app.marine-pack.voyage_fuel_l",
    "app.marine-pack.voyage_energy_kwh",
    "app.marine-pack.voyage_distance_nm",
    "app.marine-pack.fuel_per_nm",
    "app.marine-pack.sfc_g_per_kwh",
    "app.marine-pack.alarm",
    "app.marine-pack.valid"
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[APP_INPUT_COUNT];
    uint32_t h_out[APP_OUTPUT_COUNT];
    int resolved;
    marine_state_t state;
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
    int ok[APP_INPUT_COUNT];
    int all_ok = 1;
    /* Read every input every tick (no short-circuit): the host call
     * pattern stays constant and a recovering point is seen at once. */
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        values[i] = 0.0;
        ok[i] = read_number(ctx, ctx->h_in[i], &values[i]) == 0;
        if (!ok[i]) all_ok = 0;
    }

    marine_input_t input;
    memset(&input, 0, sizeof(input));
    input.genset_kw = values[APP_IN_GENSET];
    input.shore_connected = values[APP_IN_SHORE_CONNECTED];
    input.shore_kw = values[APP_IN_SHORE_KW];
    input.load_kw = values[APP_IN_LOAD];
    input.battery_soc_pct = values[APP_IN_SOC];
    input.fuel_flow_lph = values[APP_IN_FLOW];
    input.speed_kn = values[APP_IN_SPEED];
    input.dt_s = values[APP_IN_DT];
    input.voyage_reset = values[APP_IN_RESET];
    input.data_age_s = values[APP_IN_AGE];
    input.quality_good = all_ok != 0;

    marine_decision_t decision =
        marine_evaluate(&marine_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;

    double outputs[APP_OUTPUT_COUNT];
    outputs[APP_OUT_MODE] = (double)decision.mode;
    outputs[APP_OUT_GENSET_LOAD_PCT] = decision.genset_load_pct;
    outputs[APP_OUT_BATTERY_POWER_KW] = decision.battery_power_kw;
    outputs[APP_OUT_SHORE_IMPORT_KW] = decision.shore_import_kw;
    outputs[APP_OUT_LOAD_SHED_TIER] = (double)decision.load_shed_tier;
    outputs[APP_OUT_VOYAGE_FUEL_L] = decision.voyage_fuel_l;
    outputs[APP_OUT_VOYAGE_ENERGY_KWH] = decision.voyage_energy_kwh;
    outputs[APP_OUT_VOYAGE_DISTANCE_NM] = decision.voyage_distance_nm;
    outputs[APP_OUT_FUEL_PER_NM] = decision.fuel_per_nm;
    outputs[APP_OUT_SFC_G_PER_KWH] = decision.sfc_g_per_kwh;
    outputs[APP_OUT_ALARM] = (double)decision.alarm;
    outputs[APP_OUT_VALID] = decision.valid ? 1.0 : 0.0;

    int errors = 0;
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (publish_float(ctx, i, outputs[i]) != 0) errors++;
    }

    char message[400];
    snprintf(message, sizeof(message),
             "marine-pack mode=%s genset_load_pct=%.1f battery_power_kw=%.1f "
             "shore_import_kw=%.1f load_shed_tier=%d voyage_fuel_l=%.3f "
             "voyage_energy_kwh=%.3f voyage_distance_nm=%.3f "
             "fuel_per_nm=%.3f sfc_g_per_kwh=%.3f alarm=%s valid=%d",
             marine_mode_name(decision.mode), decision.genset_load_pct,
             decision.battery_power_kw, decision.shore_import_kw,
             decision.load_shed_tier, decision.voyage_fuel_l,
             decision.voyage_energy_kwh, decision.voyage_distance_nm,
             decision.fuel_per_nm, decision.sfc_g_per_kwh,
             marine_alarm_name(decision.alarm), decision.valid ? 1 : 0);
    const char *level = decision.alarm == MARINE_ALARM_OK
                            ? "info"
                            : decision.alarm == MARINE_ALARM_WARN ? "warn"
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
    marine_state_init(&ctx.state);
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
#endif /* !MARINE_HOST_TEST */
