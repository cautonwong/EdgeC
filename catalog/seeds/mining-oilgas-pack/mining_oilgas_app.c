/* mining-oilgas-pack .eapp (native, ABI v2): oil & gas / mining site
 * energy and gas-alarm decision shell. See mining_oilgas.c/.h for the core.
 *
 * Per host tick: read PUMPJACK_KW, COMPRESSOR_KW, VENT_FAN_KW,
 * CH4_PCT_LEL, H2S_PPM (all five, no short-circuit), evaluate the pure
 * core with mining_oilgas_default_config and publish total_kw /
 * energy_kwh / peak_kw / headroom_kw / shed_advisory_kw /
 * gas_alarm_level plus one log line.
 *
 * Fixed demo conventions (hand-computable):
 *   - 1 tick = 60 s (dt_s = 60); age_ms = 0 (freshness judged by the host
 *     quality field).
 *   - The manifest exposes no online flags: all three loads and the gas
 *     detector are treated as online whenever all five reads are good.
 *     Any read failure / bad quality / non-finite value sets
 *     inputs_valid=false and gas_online=false, so the core takes its
 *     fail-closed invalid path (total/headroom/advisory 0, gas level 3
 *     unknown, energy/peak frozen) and the log reports reason=invalid.
 *   - Alarm surface only: the shell never writes control points.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror mining_oilgas.c mining_oilgas_test.c
 */
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mining_oilgas.h"

#ifndef MINING_OILGAS_HOST_TEST
#include "edge_app_sdk.h"

#define DEMO_DT_S 60.0

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t handle_pumpjack;
    uint32_t handle_compressor;
    uint32_t handle_vent_fan;
    uint32_t handle_ch4;
    uint32_t handle_h2s;
    uint32_t handle_total;
    uint32_t handle_energy;
    uint32_t handle_peak;
    uint32_t handle_headroom;
    uint32_t handle_shed;
    uint32_t handle_gas_level;
    int resolved;
    mining_oilgas_state_t state;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    if (edge_app_point_resolve(ctx->sdk, "PUMPJACK_KW",
                               &ctx->handle_pumpjack, &access) ||
        edge_app_point_resolve(ctx->sdk, "COMPRESSOR_KW",
                               &ctx->handle_compressor, &access) ||
        edge_app_point_resolve(ctx->sdk, "VENT_FAN_KW",
                               &ctx->handle_vent_fan, &access) ||
        edge_app_point_resolve(ctx->sdk, "CH4_PCT_LEL", &ctx->handle_ch4,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "H2S_PPM", &ctx->handle_h2s,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "app.mining-oilgas-pack.total_kw",
                               &ctx->handle_total, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.mining-oilgas-pack.energy_kwh",
                               &ctx->handle_energy, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.mining-oilgas-pack.peak_kw",
                               &ctx->handle_peak, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.mining-oilgas-pack.headroom_kw",
                               &ctx->handle_headroom, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.mining-oilgas-pack.shed_advisory_kw",
                               &ctx->handle_shed, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.mining-oilgas-pack.gas_alarm_level",
                               &ctx->handle_gas_level, &access)) {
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

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    mining_oilgas_input_t input;
    memset(&input, 0, sizeof(input));
    /* Read every input every tick (no short-circuit). */
    int ok_pump =
        read_number(ctx, ctx->handle_pumpjack, &input.pumpjack_kw) == 0;
    int ok_comp =
        read_number(ctx, ctx->handle_compressor, &input.compressor_kw) == 0;
    int ok_fan =
        read_number(ctx, ctx->handle_vent_fan, &input.vent_fan_kw) == 0;
    int ok_ch4 = read_number(ctx, ctx->handle_ch4, &input.ch4_pct_lel) == 0;
    int ok_h2s = read_number(ctx, ctx->handle_h2s, &input.h2s_ppm) == 0;
    int reads_ok = ok_pump && ok_comp && ok_fan && ok_ch4 && ok_h2s;

    input.inputs_valid = reads_ok;
    input.pumpjack_online = reads_ok;
    input.compressor_online = reads_ok;
    input.vent_fan_online = reads_ok;
    input.gas_online = reads_ok;
    input.age_ms = 0.0;
    input.dt_s = DEMO_DT_S;

    mining_oilgas_output_t out =
        mining_oilgas_evaluate(&mining_oilgas_default_config, &input,
                               &ctx->state);

    if (publish_float(ctx, ctx->handle_total, out.total_kw) != 0 ||
        publish_float(ctx, ctx->handle_energy, out.energy_kwh) != 0 ||
        publish_float(ctx, ctx->handle_peak, out.peak_kw) != 0 ||
        publish_float(ctx, ctx->handle_headroom, out.headroom_kw) != 0 ||
        publish_float(ctx, ctx->handle_shed, out.shed_advisory_kw) != 0 ||
        publish_float(ctx, ctx->handle_gas_level,
                      (double)out.gas_alarm_level) != 0) {
        return 1;
    }

    const char *reason = mining_oilgas_reason_name(out.reason);
    char message[200];
    snprintf(message, sizeof(message),
             "mining-oilgas-pack reason=%s valid=%d total_kw=%.1f "
             "energy_kwh=%.3f peak_kw=%.1f headroom_kw=%.1f "
             "shed_advisory_kw=%.1f gas_alarm_level=%d",
             reason, out.valid ? 1 : 0, out.total_kw, out.energy_kwh,
             out.peak_kw, out.headroom_kw, out.shed_advisory_kw,
             out.gas_alarm_level);
    (void)edge_app_log(ctx->sdk,
                       out.valid ? "info" : "warn", message);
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
#endif /* !MINING_OILGAS_HOST_TEST */
