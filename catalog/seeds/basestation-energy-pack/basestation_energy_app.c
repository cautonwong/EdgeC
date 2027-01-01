/* basestation-energy-pack .eapp (native, ABI v2): 基站市电/油机/蓄电池/光伏
 * 混合供电监测 as an app-platform application. See basestation_energy.h/.c
 * for the pure C11 decision core.
 *
 * Per host tick:
 *   1. resolve eight input tags and nine output points once on the first
 *      tick (GRID_AVAILABLE, LOAD_KW, PV_KW, BATTERY_SOC_PCT, FUEL_PCT,
 *      GENSET_RUNNING, NOW_S, DATA_AGE_S; then the app.basestation-energy-pack
 *      outputs),
 *   2. read every input (no short-circuit); any read failure, non-good
 *      quality or non-finite value sets quality_good=false so the core fails
 *      closed (valid=false, alarm=data_invalid, genset_cmd=hold),
 *   3. evaluate the pure core with the caller-owned state, carry next_state,
 *   4. publish the nine outputs and log one line with the symbolic
 *      mode/genset_cmd/alarm names.
 *
 * All input tags are synthetic in CI and in this seed: no real grid, genset,
 * battery or PV hardware is connected. Genset/battery commands are advisory
 * point publishes only; the package never actuates equipment directly.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror basestation_energy.c \
 *       basestation_energy_test.c -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "basestation_energy.h"

#ifndef BASESTATION_ENERGY_HOST_TEST
#include "edge_app_sdk.h"

enum {
    APP_IN_GRID = 0,
    APP_IN_LOAD,
    APP_IN_PV,
    APP_IN_SOC,
    APP_IN_FUEL,
    APP_IN_GENSET,
    APP_IN_NOW,
    APP_IN_AGE,
    APP_INPUT_COUNT
};

enum {
    APP_OUT_MODE = 0,
    APP_OUT_BACKUP,
    APP_OUT_USABLE,
    APP_OUT_NET,
    APP_OUT_BATTERY,
    APP_OUT_GRID,
    APP_OUT_GENSET_CMD,
    APP_OUT_ALARM,
    APP_OUT_VALID,
    APP_OUTPUT_COUNT
};

static const char *const kInputNames[APP_INPUT_COUNT] = {
    "GRID_AVAILABLE", "LOAD_KW", "PV_KW", "BATTERY_SOC_PCT",
    "FUEL_PCT", "GENSET_RUNNING", "NOW_S", "DATA_AGE_S"
};

static const char *const kOutputNames[APP_OUTPUT_COUNT] = {
    "app.basestation-energy-pack.mode",
    "app.basestation-energy-pack.backup_hours",
    "app.basestation-energy-pack.usable_kwh",
    "app.basestation-energy-pack.net_load_kw",
    "app.basestation-energy-pack.battery_power_kw",
    "app.basestation-energy-pack.grid_import_kw",
    "app.basestation-energy-pack.genset_cmd",
    "app.basestation-energy-pack.alarm",
    "app.basestation-energy-pack.valid"
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[APP_INPUT_COUNT];
    uint32_t h_out[APP_OUTPUT_COUNT];
    int resolved;
    basestation_energy_state_t state;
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

    basestation_energy_input_t input;
    memset(&input, 0, sizeof(input));
    input.grid_available = ok[APP_IN_GRID] && values[APP_IN_GRID] != 0.0;
    input.load_kw = values[APP_IN_LOAD];
    input.pv_kw = values[APP_IN_PV];
    input.battery_soc_pct = values[APP_IN_SOC];
    input.fuel_pct = values[APP_IN_FUEL];
    input.genset_running =
        ok[APP_IN_GENSET] && values[APP_IN_GENSET] != 0.0;
    input.now_s = values[APP_IN_NOW];
    input.age_s = values[APP_IN_AGE];
    input.quality_good = all_ok != 0;

    basestation_energy_decision_t decision = basestation_energy_evaluate(
        &basestation_energy_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;

    double outputs[APP_OUTPUT_COUNT];
    outputs[APP_OUT_MODE] = (double)decision.mode;
    outputs[APP_OUT_BACKUP] = decision.backup_hours;
    outputs[APP_OUT_USABLE] = decision.usable_kwh;
    outputs[APP_OUT_NET] = decision.net_load_kw;
    outputs[APP_OUT_BATTERY] = decision.battery_power_kw;
    outputs[APP_OUT_GRID] = decision.grid_import_kw;
    outputs[APP_OUT_GENSET_CMD] = (double)decision.genset_cmd;
    outputs[APP_OUT_ALARM] = (double)decision.alarm;
    outputs[APP_OUT_VALID] = decision.valid ? 1.0 : 0.0;

    int errors = 0;
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (publish_float(ctx, i, outputs[i]) != 0) errors++;
    }

    char message[320];
    snprintf(message, sizeof(message),
             "basestation-energy-pack mode=%s backup_hours=%.3f "
             "usable_kwh=%.3f net_load_kw=%.3f battery_power_kw=%.3f "
             "grid_import_kw=%.3f genset_cmd=%s alarm=%s valid=%d",
             basestation_energy_mode_name(decision.mode),
             decision.backup_hours, decision.usable_kwh, decision.net_load_kw,
             decision.battery_power_kw, decision.grid_import_kw,
             basestation_energy_genset_cmd_name(decision.genset_cmd),
             basestation_energy_alarm_name(decision.alarm),
             decision.valid ? 1 : 0);
    const char *level = decision.alarm == BASESTATION_ALARM_OK
                            ? "info"
                            : decision.alarm == BASESTATION_ALARM_WARN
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
    (void)basestation_energy_init(&ctx.state,
                                  &basestation_energy_default_config);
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
#endif /* !BASESTATION_ENERGY_HOST_TEST */
