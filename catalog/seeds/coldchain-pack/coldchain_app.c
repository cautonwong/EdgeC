/* coldchain-pack .eapp (native, ABI v2): cold-room group control shell.
 * See coldchain.c/.h for the pure decision core.
 *
 * Per host tick: read COLDCHAIN_TARIFF, COLDCHAIN_ROOM_TEMP_DC,
 * COLDCHAIN_DOOR_MASK, COLDCHAIN_FAULT_MASK, COLDCHAIN_VALID_MASK (all
 * five, no short-circuit), run one core tick (dt = 60 s) and publish
 * run_mask / defrost_mask / alarm_high_mask / degraded_mask /
 * running_count / excursion_total_s plus one log line.
 *
 * Encoding convention (fixed 2-room demo, matching the single-tag manifest):
 *   - COLDCHAIN_TARIFF: 0 = VALLEY, 1 = FLAT, 2 = PEAK.
 *   - COLDCHAIN_ROOM_TEMP_DC: two signed 16-bit deci-degC lanes packed in
 *     one integer: room 0 in bits 0..15, room 1 in bits 16..31
 *     (value = (uint16_t)t0 | ((uint32_t)(uint16_t)t1 << 16)).
 *     Negative temperatures are two's complement (e.g. -50 -> 0xFFCE).
 *   - COLDCHAIN_DOOR_MASK / COLDCHAIN_FAULT_MASK / COLDCHAIN_VALID_MASK:
 *     bit i (i = 0,1) is room i; higher bits are ignored.
 *   - 1 tick = 60 s of core time.
 * Fixed config: 2 rooms, setpoint 20, band 10, floor 0, alarm_high 80,
 * precool 20, peak_raise 20, max_running 1, max_starts_per_tick 1,
 * min_on 60, min_off 60, defrost 3600/600/1800, alarm_delay 300,
 * door_grace 600 (deci-degC / seconds, same as the core test defaults).
 * A bad-quality / failed / non-finite / malformed read marks every room
 * sensor invalid (valid bit 0), so the core takes its bad-sensor path:
 * compressors/defrost off, sensor_bad+degraded bits set, excursion frozen,
 * and the log reports status=invalid.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror coldchain.c coldchain_test.c
 */
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coldchain.h"

#ifndef COLDCHAIN_HOST_TEST
#include "edge_app_sdk.h"

#define DEMO_ROOM_COUNT 2
#define DEMO_DT_S 60

static const coldchain_config_t DEMO_CFG = {
    .room_count = DEMO_ROOM_COUNT,
    .setpoint_dc = 20,
    .band_dc = 10,
    .floor_dc = 0,
    .alarm_high_dc = 80,
    .precool_delta_dc = 20,
    .peak_raise_dc = 20,
    .max_running = 1,
    .max_starts_per_tick = 1,
    .min_on_s = 60,
    .min_off_s = 60,
    .defrost_interval_s = 3600,
    .defrost_duration_s = 600,
    .defrost_max_defer_s = 1800,
    .alarm_delay_s = 300,
    .door_grace_s = 600,
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t handle_tariff;
    uint32_t handle_room_temp;
    uint32_t handle_door_mask;
    uint32_t handle_fault_mask;
    uint32_t handle_valid_mask;
    uint32_t handle_run_mask;
    uint32_t handle_defrost_mask;
    uint32_t handle_alarm_mask;
    uint32_t handle_degraded_mask;
    uint32_t handle_running_count;
    uint32_t handle_excursion;
    int resolved;
    coldchain_t state;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    if (edge_app_point_resolve(ctx->sdk, "COLDCHAIN_TARIFF",
                               &ctx->handle_tariff, &access) ||
        edge_app_point_resolve(ctx->sdk, "COLDCHAIN_ROOM_TEMP_DC",
                               &ctx->handle_room_temp, &access) ||
        edge_app_point_resolve(ctx->sdk, "COLDCHAIN_DOOR_MASK",
                               &ctx->handle_door_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "COLDCHAIN_FAULT_MASK",
                               &ctx->handle_fault_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "COLDCHAIN_VALID_MASK",
                               &ctx->handle_valid_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.coldchain-pack.run_mask",
                               &ctx->handle_run_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.coldchain-pack.defrost_mask",
                               &ctx->handle_defrost_mask, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.coldchain-pack.alarm_high_mask",
                               &ctx->handle_alarm_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.coldchain-pack.degraded_mask",
                               &ctx->handle_degraded_mask, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.coldchain-pack.running_count",
                               &ctx->handle_running_count, &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.coldchain-pack.excursion_total_s",
                               &ctx->handle_excursion, &access)) {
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

static int32_t unpack_s16(uint32_t packed, int lane) {
    uint32_t u = (packed >> (16u * (uint32_t)lane)) & 0xFFFFu;
    return u & 0x8000u ? (int32_t)u - 65536 : (int32_t)u;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    double tariff_v = 0.0;
    double temps_v = 0.0;
    double door_v = 0.0;
    double fault_v = 0.0;
    double valid_v = 0.0;
    /* Read every input every tick (no short-circuit). */
    int ok_tariff = read_number(ctx, ctx->handle_tariff, &tariff_v) == 0;
    int ok_temps = read_number(ctx, ctx->handle_room_temp, &temps_v) == 0;
    int ok_door = read_number(ctx, ctx->handle_door_mask, &door_v) == 0;
    int ok_fault = read_number(ctx, ctx->handle_fault_mask, &fault_v) == 0;
    int ok_valid = read_number(ctx, ctx->handle_valid_mask, &valid_v) == 0;
    int reads_ok = ok_tariff && ok_temps && ok_door && ok_fault && ok_valid;

    uint32_t tariff_u = 1;
    uint32_t temps_u = 0;
    uint32_t door_u = 0;
    uint32_t fault_u = 0;
    uint32_t valid_u = 0;
    if (reads_ok) {
        if (as_uint32(tariff_v, &tariff_u) != 0 || tariff_u > 2 ||
            as_uint32(temps_v, &temps_u) != 0 ||
            as_uint32(door_v, &door_u) != 0 ||
            as_uint32(fault_v, &fault_u) != 0 ||
            as_uint32(valid_v, &valid_u) != 0) {
            reads_ok = 0;
        }
    }

    coldchain_tariff_t tariff =
        tariff_u == 0 ? COLDCHAIN_TARIFF_VALLEY
                      : (tariff_u == 2 ? COLDCHAIN_TARIFF_PEAK
                                       : COLDCHAIN_TARIFF_FLAT);
    coldchain_room_input_t inputs[DEMO_ROOM_COUNT];
    memset(inputs, 0, sizeof(inputs));
    for (int i = 0; i < DEMO_ROOM_COUNT; i++) {
        if (reads_ok) {
            inputs[i].temp_dc = unpack_s16(temps_u, i);
            inputs[i].valid = ((valid_u >> (unsigned)i) & 1u) != 0;
            inputs[i].door_open = ((door_u >> (unsigned)i) & 1u) != 0;
            inputs[i].compressor_fault =
                ((fault_u >> (unsigned)i) & 1u) != 0;
        } else {
            inputs[i].valid = false;
        }
    }

    coldchain_output_t out;
    memset(&out, 0, sizeof(out));
    coldchain_status_t status =
        coldchain_tick(&ctx->state, DEMO_DT_S, tariff, inputs, &out);
    const char *status_text =
        !reads_ok ? "invalid" : (status == COLDCHAIN_OK ? "ok" : "error");
    if (status != COLDCHAIN_OK) memset(&out, 0, sizeof(out));

    if (publish_float(ctx, ctx->handle_run_mask, (double)out.run_mask) != 0 ||
        publish_float(ctx, ctx->handle_defrost_mask,
                      (double)out.defrost_mask) != 0 ||
        publish_float(ctx, ctx->handle_alarm_mask,
                      (double)out.alarm_high_mask) != 0 ||
        publish_float(ctx, ctx->handle_degraded_mask,
                      (double)out.degraded_mask) != 0 ||
        publish_float(ctx, ctx->handle_running_count,
                      (double)out.running_count) != 0 ||
        publish_float(ctx, ctx->handle_excursion,
                      (double)out.excursion_total_s) != 0) {
        return 1;
    }

    char message[224];
    snprintf(message, sizeof(message),
             "coldchain-pack status=%s run_mask=%u defrost_mask=%u "
             "alarm_high_mask=%u degraded_mask=%u running_count=%d "
             "excursion_total_s=%" PRId64,
             status_text, out.run_mask, out.defrost_mask,
             out.alarm_high_mask, out.degraded_mask, out.running_count,
             out.excursion_total_s);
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
    if (coldchain_init(&ctx.state, &DEMO_CFG) != COLDCHAIN_OK) {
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
#endif /* !COLDCHAIN_HOST_TEST */
