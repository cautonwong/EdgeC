/* irrigation-pack .eapp (native, ABI v2): irrigation scheduling shell.
 * See irrigation.c/.h for the pure decision core.
 *
 * Per host tick: read IRRIGATION_MOISTURE_DP, IRRIGATION_VALID_MASK,
 * IRRIGATION_VALVE_FAULT_MASK, IRRIGATION_PUMP_FAULT, IRRIGATION_RAIN_DMM,
 * IRRIGATION_AIR_TEMP_DC, IRRIGATION_PV_POWER_W, IRRIGATION_FORECAST_RAIN
 * (all eight, no short-circuit), run one core tick (dt = 60 s) with
 * irrigation_default_config (4 zones) and publish valve_mask / pump_on /
 * running_count / degraded_mask / alarm_mask / volume_total_l /
 * pv_energy_wh plus one log line.
 *
 * Encoding convention (fixed 4-zone demo, single MOISTURE_DP tag):
 *   - IRRIGATION_MOISTURE_DP: four 10-bit unsigned deci-% lanes packed in
 *     one integer, zone i in bits [10*i, 10*i+9] (0..1000 each);
 *     value = m0 | (m1 << 10) | (m2 << 20) | (m3 << 30) (40 bits,
 *     exact in IEEE-754 double).
 *   - masks: bit i (i = 0..3) is zone i; higher bits are ignored.
 *   - IRRIGATION_PUMP_FAULT / IRRIGATION_FORECAST_RAIN: nonzero = true.
 *   - IRRIGATION_RAIN_DMM / IRRIGATION_AIR_TEMP_DC / IRRIGATION_PV_POWER_W:
 *     integer deci-mm / deci-C (signed) / watts; 1 tick = 60 s.
 * A bad-quality / failed / non-finite / malformed read feeds the core's
 * bad-sensor path for every zone (valid_mask = 0, valve faults cleared,
 * no pump fault, no rain/forecast, PV gate closed): valves close, pump off,
 * degraded bits set for all zones, accumulated volume/energy are kept,
 * and the log reports status=invalid.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror irrigation.c irrigation_test.c
 */
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "irrigation.h"

#ifndef IRRIGATION_HOST_TEST
#include "edge_app_sdk.h"

#define DEMO_DT_S 60
#define DEMO_ZONES 4

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t handle_moisture;
    uint32_t handle_valid_mask;
    uint32_t handle_valve_fault;
    uint32_t handle_pump_fault;
    uint32_t handle_rain;
    uint32_t handle_air_temp;
    uint32_t handle_pv_power;
    uint32_t handle_forecast;
    uint32_t handle_valve_mask;
    uint32_t handle_pump_on;
    uint32_t handle_running_count;
    uint32_t handle_degraded_mask;
    uint32_t handle_alarm_mask;
    uint32_t handle_volume;
    uint32_t handle_pv_energy;
    int resolved;
    irrigation_state_t state;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    if (edge_app_point_resolve(ctx->sdk, "IRRIGATION_MOISTURE_DP",
                               &ctx->handle_moisture, &access) ||
        edge_app_point_resolve(ctx->sdk, "IRRIGATION_VALID_MASK",
                               &ctx->handle_valid_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "IRRIGATION_VALVE_FAULT_MASK",
                               &ctx->handle_valve_fault, &access) ||
        edge_app_point_resolve(ctx->sdk, "IRRIGATION_PUMP_FAULT",
                               &ctx->handle_pump_fault, &access) ||
        edge_app_point_resolve(ctx->sdk, "IRRIGATION_RAIN_DMM",
                               &ctx->handle_rain, &access) ||
        edge_app_point_resolve(ctx->sdk, "IRRIGATION_AIR_TEMP_DC",
                               &ctx->handle_air_temp, &access) ||
        edge_app_point_resolve(ctx->sdk, "IRRIGATION_PV_POWER_W",
                               &ctx->handle_pv_power, &access) ||
        edge_app_point_resolve(ctx->sdk, "IRRIGATION_FORECAST_RAIN",
                               &ctx->handle_forecast, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.irrigation-pack.valve_mask",
                               &ctx->handle_valve_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.irrigation-pack.pump_on",
                               &ctx->handle_pump_on, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.irrigation-pack.running_count",
                               &ctx->handle_running_count, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.irrigation-pack.degraded_mask",
                               &ctx->handle_degraded_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.irrigation-pack.alarm_mask",
                               &ctx->handle_alarm_mask, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.irrigation-pack.volume_total_l",
                               &ctx->handle_volume, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.irrigation-pack.pv_energy_wh",
                               &ctx->handle_pv_energy, &access)) {
        return -1;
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

static int publish_float(app_ctx_t *ctx, uint32_t handle, double value) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = value;
    sample.quality = "good";
    sample.source_ts = 0;
    return edge_app_point_publish(ctx->sdk, handle, &sample) ? -1 : 0;
}

static int as_uint32(double v, uint32_t *out) {
    if (v < 0.0 || v > 4294967295.0 || v != floor(v)) return -1;
    *out = (uint32_t)v;
    return 0;
}

static int as_int32(double v, int32_t *out) {
    if (v < -2147483648.0 || v > 2147483647.0 || v != floor(v)) return -1;
    *out = (int32_t)v;
    return 0;
}

static int as_nonneg_i64(double v, int64_t *out) {
    if (v < 0.0 || v > 9007199254740992.0 || v != floor(v)) return -1;
    *out = (int64_t)v;
    return 0;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    double moisture_v = 0.0;
    double valid_v = 0.0;
    double valve_fault_v = 0.0;
    double pump_fault_v = 0.0;
    double rain_v = 0.0;
    double air_temp_v = 0.0;
    double pv_power_v = 0.0;
    double forecast_v = 0.0;
    /* Read every input every tick (no short-circuit). */
    int ok_moisture =
        read_number(ctx, ctx->handle_moisture, &moisture_v) == 0;
    int ok_valid =
        read_number(ctx, ctx->handle_valid_mask, &valid_v) == 0;
    int ok_valve_fault =
        read_number(ctx, ctx->handle_valve_fault, &valve_fault_v) == 0;
    int ok_pump_fault =
        read_number(ctx, ctx->handle_pump_fault, &pump_fault_v) == 0;
    int ok_rain = read_number(ctx, ctx->handle_rain, &rain_v) == 0;
    int ok_air_temp =
        read_number(ctx, ctx->handle_air_temp, &air_temp_v) == 0;
    int ok_pv_power =
        read_number(ctx, ctx->handle_pv_power, &pv_power_v) == 0;
    int ok_forecast =
        read_number(ctx, ctx->handle_forecast, &forecast_v) == 0;
    int reads_ok = ok_moisture && ok_valid && ok_valve_fault &&
                   ok_pump_fault && ok_rain && ok_air_temp && ok_pv_power &&
                   ok_forecast;

    irrigation_input_t input;
    memset(&input, 0, sizeof(input));
    input.dt_s = DEMO_DT_S;
    input.air_temp_dc = 250; /* above the default 2.0 C frost threshold */
    if (reads_ok) {
        uint32_t valid_u = 0;
        uint32_t valve_fault_u = 0;
        int32_t air_temp_i = 0;
        int64_t rain_i = 0;
        int64_t pv_power_i = 0;
        if (moisture_v < 0.0 || moisture_v > 1099511627775.0 ||
            moisture_v != floor(moisture_v) ||
            as_uint32(valid_v, &valid_u) != 0 ||
            as_uint32(valve_fault_v, &valve_fault_u) != 0 ||
            as_int32(air_temp_v, &air_temp_i) != 0 ||
            as_nonneg_i64(rain_v, &rain_i) != 0 ||
            as_nonneg_i64(pv_power_v, &pv_power_i) != 0) {
            reads_ok = 0;
        } else {
            uint64_t packed = (uint64_t)moisture_v;
            for (int i = 0; i < DEMO_ZONES; i++) {
                input.moisture_dp[i] =
                    (int32_t)((packed >> (10u * (uint32_t)i)) & 0x3FFu);
            }
            input.valid_mask = valid_u;
            input.valve_fault_mask = valve_fault_u;
            input.pump_fault = pump_fault_v != 0.0;
            input.rain_dmm_tick = (int32_t)rain_i;
            input.air_temp_dc = air_temp_i;
            input.pv_power_w = pv_power_i;
            input.forecast_rain = forecast_v != 0.0;
        }
    }
    if (!reads_ok) {
        /* Fail-safe: every zone invalid, no fault/rain flags, gate closed. */
        memset(&input, 0, sizeof(input));
        input.dt_s = DEMO_DT_S;
        input.valid_mask = 0;
        input.air_temp_dc = 250;
        input.pv_power_w = 0;
    }

    irrigation_output_t out;
    memset(&out, 0, sizeof(out));
    irrigation_status_t status = irrigation_tick(&ctx->state, &input, &out);
    const char *status_text =
        !reads_ok ? "invalid" : (status == IRRIGATION_OK ? "ok" : "error");
    if (status != IRRIGATION_OK) memset(&out, 0, sizeof(out));

    if (publish_float(ctx, ctx->handle_valve_mask,
                      (double)out.valve_mask) != 0 ||
        publish_float(ctx, ctx->handle_pump_on, out.pump_on ? 1.0 : 0.0) !=
            0 ||
        publish_float(ctx, ctx->handle_running_count,
                      (double)out.running_count) != 0 ||
        publish_float(ctx, ctx->handle_degraded_mask,
                      (double)out.degraded_mask) != 0 ||
        publish_float(ctx, ctx->handle_alarm_mask,
                      (double)out.alarm_mask) != 0 ||
        publish_float(ctx, ctx->handle_volume,
                      (double)out.volume_total_l) != 0 ||
        publish_float(ctx, ctx->handle_pv_energy,
                      (double)out.pv_energy_wh) != 0) {
        return 1;
    }

    char message[224];
    snprintf(message, sizeof(message),
             "irrigation-pack status=%s valve_mask=%u pump_on=%d "
             "running_count=%d degraded_mask=%u alarm_mask=%u "
             "volume_total_l=%" PRId64 " pv_energy_wh=%" PRId64,
             status_text, out.valve_mask, out.pump_on ? 1 : 0,
             out.running_count, out.degraded_mask, out.alarm_mask,
             out.volume_total_l, out.pv_energy_wh);
    (void)edge_app_log(ctx->sdk,
                       strcmp(status_text, "ok") == 0 ? "info" : "warn",
                       message);
    return 0;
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
    if (irrigation_init(&ctx.state, &irrigation_default_config) !=
        IRRIGATION_OK) {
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
#endif /* !IRRIGATION_HOST_TEST */
