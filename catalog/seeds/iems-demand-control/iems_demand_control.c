/* iems-demand-control .eapp (native, ABI v2): 需量控制 / 防逆流 /
 * 峰谷调度 as an app-platform application, not iems main-binary code.
 *
 * Per host tick: read GRID_KW / DEMAND_KW / SOC_PCT / SECOND_OF_DAY,
 * evaluate the pure decision core (demand_control.c), publish the PCS
 * target to app.iems-demand-control.pcs_target_kw and log the reason.
 * Any read failure or non-good quality publishes standby 0 (fail-safe)
 * instead of holding the last target. Point reads/publish go through
 * the SDK, so the shared-memory hot path applies automatically when
 * the host inherits the segment fds (direct-spawn or launcher sandbox).
 *
 * Host test: gcc -DIEMS_DEMAND_CONTROL_HOST_TEST demand_control.c \
 *   iems_demand_control.c -lm  (decision-core assertions, no SDK).
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demand_control.h"

#ifndef IEMS_DEMAND_CONTROL_HOST_TEST
#include "edge_app_sdk.h"

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t handle_grid;
    uint32_t handle_demand;
    uint32_t handle_soc;
    uint32_t handle_second;
    uint32_t handle_target;
    int resolved;
    idc_state_t state;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    if (edge_app_point_resolve(ctx->sdk, "GRID_KW", &ctx->handle_grid, &access) ||
        edge_app_point_resolve(ctx->sdk, "DEMAND_KW", &ctx->handle_demand, &access) ||
        edge_app_point_resolve(ctx->sdk, "SOC_PCT", &ctx->handle_soc, &access) ||
        edge_app_point_resolve(ctx->sdk, "SECOND_OF_DAY", &ctx->handle_second, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.iems-demand-control.pcs_target_kw",
                               &ctx->handle_target, &access)) {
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

static int publish_target(app_ctx_t *ctx, double target_kw) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = target_kw;
    sample.quality = "good";
    sample.source_ts = 0;
    return edge_app_point_publish(ctx->sdk, ctx->handle_target, &sample) ? -1 : 0;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    idc_input_t input;
    memset(&input, 0, sizeof(input));
    double second = 0.0;
    /* Read every input every tick (no short-circuit): the host call
     * pattern stays constant and a recovering point is seen at once. */
    int ok_grid = read_number(ctx, ctx->handle_grid, &input.grid_kw) == 0;
    int ok_demand = read_number(ctx, ctx->handle_demand, &input.demand_kw) == 0;
    int ok_soc = read_number(ctx, ctx->handle_soc, &input.soc_pct) == 0;
    int ok_second = read_number(ctx, ctx->handle_second, &second) == 0;
    input.inputs_valid = ok_grid && ok_demand && ok_soc && ok_second &&
                         second >= 0.0 && second < 86400.0;
    input.second_of_day = input.inputs_valid ? (uint32_t)second : 0u;

    idc_decision_t decision = idc_evaluate(&idc_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;
    if (publish_target(ctx, decision.target_kw) != 0) return 1;

    char message[160];
    snprintf(message, sizeof(message),
             "iems-demand-control target=%.1f reason=%s demand_active=%d "
             "export_unresolved=%d",
             decision.target_kw, idc_reason_name(decision.reason),
             decision.demand_active ? 1 : 0, decision.export_unresolved ? 1 : 0);
    (void)edge_app_log(ctx->sdk, decision.export_unresolved ? "warn" : "info", message);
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
#endif /* !IEMS_DEMAND_CONTROL_HOST_TEST */

#ifdef IEMS_DEMAND_CONTROL_HOST_TEST
static int failures;

static void expect(const char *name, idc_decision_t decision, double target,
                   idc_reason_t reason) {
    if (fabs(decision.target_kw - target) > 1e-9 || decision.reason != reason) {
        fprintf(stderr, "FAIL %s: target=%.3f reason=%s, want %.3f/%s\n", name,
                decision.target_kw, idc_reason_name(decision.reason), target,
                idc_reason_name(reason));
        failures++;
    }
}

static idc_input_t input_at(uint32_t hour, double grid, double demand, double soc) {
    idc_input_t input = {.second_of_day = hour * 3600u,
                         .grid_kw = grid,
                         .demand_kw = demand,
                         .soc_pct = soc,
                         .inputs_valid = true};
    return input;
}

int main(void) {
    const idc_config_t *cfg = &idc_default_config;
    idc_state_t state = {0.0, false};
    idc_input_t in;
    idc_decision_t d;

    /* 谷段充电 with ramp: 0 -> -60 baseline, ramp 100 allows it whole. */
    in = input_at(2, 100.0, 100.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("valley-charge", d, -60.0, IDC_REASON_TOU_CHARGE);
    state = d.next_state;

    /* 峰段放电, anti-reverse cap not binding (grid 300). */
    state.prev_target_kw = 80.0;
    in = input_at(9, 300.0, 300.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("peak-discharge", d, 80.0, IDC_REASON_TOU_DISCHARGE);

    /* 需量: flat period, metric 460 > limit 400 -> discharge 60. */
    state.prev_target_kw = 60.0;
    state.demand_latched = false;
    in = input_at(12, 460.0, 440.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("demand-over", d, 60.0, IDC_REASON_DEMAND_DISCHARGE);
    if (!d.demand_active) failures++;
    state = d.next_state;
    /* Latched taper inside the release band: 390 -> 390-380 = 10. */
    in = input_at(12, 390.0, 390.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("demand-taper", d, 10.0, IDC_REASON_DEMAND_DISCHARGE);
    state = d.next_state;
    /* Below the band: latch releases, flat standby. */
    in = input_at(12, 370.0, 370.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("demand-release", d, 0.0, IDC_REASON_TOU_STANDBY);
    if (d.demand_active) failures++;

    /* Valley charge inhibited near the demand limit. */
    state.prev_target_kw = 0.0;
    state.demand_latched = false;
    in = input_at(2, 390.0, 395.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("charge-inhibit", d, 0.0, IDC_REASON_DEMAND_CHARGE_INHIBIT);

    /* 防逆流 cap: peak wants +80 but grid import is only 50, margin 10. */
    state.prev_target_kw = 40.0;
    in = input_at(9, 50.0, 50.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("anti-reverse-cap", d, 40.0, IDC_REASON_ANTI_REVERSE);

    /* Already exporting 80: forced absorption -90, protection bypasses
     * the ramp (prev 0, ramp 100 would allow -90 anyway; prev +80
     * proves the bypass: delta -170 in one step). */
    state.prev_target_kw = 80.0;
    in = input_at(12, -80.0, 0.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("export-absorb", d, -90.0, IDC_REASON_ANTI_REVERSE);
    if (d.export_unresolved) failures++;

    /* Export with a full battery: standby + unresolved flag, not hidden. */
    state.prev_target_kw = 0.0;
    in = input_at(12, -40.0, 0.0, 96.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("export-soc-full", d, 0.0, IDC_REASON_SOC_LIMIT);
    if (!d.export_unresolved) failures++;

    /* SOC floor blocks peak discharge. */
    state.prev_target_kw = 0.0;
    in = input_at(9, 300.0, 300.0, 9.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("soc-floor", d, 0.0, IDC_REASON_SOC_LIMIT);

    /* Invalid input: immediate standby regardless of prev target. */
    state.prev_target_kw = 80.0;
    in = input_at(9, NAN, 300.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("invalid-nan", d, 0.0, IDC_REASON_INVALID);
    in = input_at(9, 300.0, 300.0, 50.0);
    in.inputs_valid = false;
    d = idc_evaluate(cfg, &state, &in);
    expect("invalid-quality", d, 0.0, IDC_REASON_INVALID);

    /* Ramp limits economics moves: valley -60 from prev +80 -> -20. */
    state.prev_target_kw = 80.0;
    state.demand_latched = false;
    in = input_at(2, 100.0, 100.0, 50.0);
    d = idc_evaluate(cfg, &state, &in);
    expect("ramp-limit", d, -20.0, IDC_REASON_TOU_CHARGE);

    /* Ramp must not penetrate protection (audit regression): real ramp
     * 20, prev discharge 80, flat period, grid drops to 30 with margin
     * 10 -> cap 20, no export, no unresolved flag.  The old order
     * emitted 60 kW and manufactured 30 kW of reverse flow. */
    {
        idc_config_t slow = idc_default_config;
        slow.ramp_kw_per_step = 20.0;
        state.prev_target_kw = 80.0;
        state.demand_latched = false;
        in = input_at(12, 30.0, 30.0, 50.0);
        d = idc_evaluate(&slow, &state, &in);
        expect("ramp-anti-reverse", d, 20.0, IDC_REASON_ANTI_REVERSE);
        if (d.export_unresolved) failures++;
        /* Same ramp-down at the SOC floor: no discharge at all. */
        in = input_at(12, 300.0, 300.0, 9.0);
        d = idc_evaluate(&slow, &state, &in);
        expect("ramp-soc-floor", d, 0.0, IDC_REASON_SOC_LIMIT);
    }

    if (failures) {
        fprintf(stderr, "iems-demand-control host test: %d failures\n", failures);
        return 1;
    }
    printf("iems-demand-control smoke PASS (tou/demand/anti-reverse/soc/"
           "invalid/ramp)\n");
    return 0;
}
#endif /* IEMS_DEMAND_CONTROL_HOST_TEST */
