/* microgrid-pack .eapp (native, ABI v2): 园区微电网 / 源网荷储 as an
 * app-platform application. See microgrid.c/.h for the pure decision core.
 *
 * Per host tick: read PV_KW / SOC_PCT / ESS_ONLINE / LOAD_CRITICAL_KW /
 * LOAD_TIER2_KW / LOAD_TIER3_KW / GRID_VOLTAGE_OK / GRID_FREQ_OK /
 * PCC_BREAKER_CLOSED / BUS_ENERGIZED (all ten, no short-circuit), evaluate
 * the pure core, publish mode_code / ess_target_kw / pv_limit_kw /
 * shed_kw / pcc_target_kw / vpp_up_kw / vpp_down_kw and log a line with
 * mode and reason. Any read failure, non-good quality or non-finite value
 * marks inputs_valid=false; boolean tags are true when != 0. age_ms is
 * passed as 0 here: freshness is judged by the host quality field, while
 * the decision core still enforces its stale check when a caller injects
 * a real age. black_start_request is not wired to a tag: bus_energized
 * false drives the black-start PLACEHOLDER only (no voltage build, no
 * synchro-check, no breaker command).
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror microgrid.c microgrid_test.c -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "microgrid.h"

#ifndef MICROGRID_HOST_TEST
#include "edge_app_sdk.h"

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t handle_pv;
    uint32_t handle_soc;
    uint32_t handle_ess_online;
    uint32_t handle_load_critical;
    uint32_t handle_load_tier2;
    uint32_t handle_load_tier3;
    uint32_t handle_grid_voltage_ok;
    uint32_t handle_grid_freq_ok;
    uint32_t handle_pcc_closed;
    uint32_t handle_bus_energized;
    uint32_t handle_mode_code;
    uint32_t handle_ess_target;
    uint32_t handle_pv_limit;
    uint32_t handle_shed;
    uint32_t handle_pcc_target;
    uint32_t handle_vpp_up;
    uint32_t handle_vpp_down;
    int resolved;
    microgrid_state_t state;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    if (edge_app_point_resolve(ctx->sdk, "PV_KW", &ctx->handle_pv,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "SOC_PCT", &ctx->handle_soc,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "ESS_ONLINE",
                               &ctx->handle_ess_online, &access) ||
        edge_app_point_resolve(ctx->sdk, "LOAD_CRITICAL_KW",
                               &ctx->handle_load_critical, &access) ||
        edge_app_point_resolve(ctx->sdk, "LOAD_TIER2_KW",
                               &ctx->handle_load_tier2, &access) ||
        edge_app_point_resolve(ctx->sdk, "LOAD_TIER3_KW",
                               &ctx->handle_load_tier3, &access) ||
        edge_app_point_resolve(ctx->sdk, "GRID_VOLTAGE_OK",
                               &ctx->handle_grid_voltage_ok, &access) ||
        edge_app_point_resolve(ctx->sdk, "GRID_FREQ_OK",
                               &ctx->handle_grid_freq_ok, &access) ||
        edge_app_point_resolve(ctx->sdk, "PCC_BREAKER_CLOSED",
                               &ctx->handle_pcc_closed, &access) ||
        edge_app_point_resolve(ctx->sdk, "BUS_ENERGIZED",
                               &ctx->handle_bus_energized, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.microgrid-pack.mode_code",
                               &ctx->handle_mode_code, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.microgrid-pack.ess_target_kw",
                               &ctx->handle_ess_target, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.microgrid-pack.pv_limit_kw",
                               &ctx->handle_pv_limit, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.microgrid-pack.shed_kw",
                               &ctx->handle_shed, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.microgrid-pack.pcc_target_kw",
                               &ctx->handle_pcc_target, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.microgrid-pack.vpp_up_kw",
                               &ctx->handle_vpp_up, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.microgrid-pack.vpp_down_kw",
                               &ctx->handle_vpp_down, &access)) {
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

    microgrid_input_t input;
    memset(&input, 0, sizeof(input));
    double ess_online = 0.0;
    double grid_voltage_ok = 0.0;
    double grid_freq_ok = 0.0;
    double pcc_closed = 0.0;
    double bus_energized = 0.0;
    /* Read every input every tick (no short-circuit): the host call
     * pattern stays constant and a recovering point is seen at once. */
    int ok_pv = read_number(ctx, ctx->handle_pv, &input.pv_kw) == 0;
    int ok_soc = read_number(ctx, ctx->handle_soc, &input.soc_pct) == 0;
    int ok_ess = read_number(ctx, ctx->handle_ess_online, &ess_online) == 0;
    int ok_lc = read_number(ctx, ctx->handle_load_critical,
                            &input.load_critical_kw) == 0;
    int ok_l2 = read_number(ctx, ctx->handle_load_tier2,
                            &input.load_tier2_kw) == 0;
    int ok_l3 = read_number(ctx, ctx->handle_load_tier3,
                            &input.load_tier3_kw) == 0;
    int ok_gv = read_number(ctx, ctx->handle_grid_voltage_ok,
                            &grid_voltage_ok) == 0;
    int ok_gf = read_number(ctx, ctx->handle_grid_freq_ok,
                            &grid_freq_ok) == 0;
    int ok_pcc = read_number(ctx, ctx->handle_pcc_closed, &pcc_closed) == 0;
    int ok_bus = read_number(ctx, ctx->handle_bus_energized,
                             &bus_energized) == 0;
    input.inputs_valid = ok_pv && ok_soc && ok_ess && ok_lc && ok_l2 &&
                         ok_l3 && ok_gv && ok_gf && ok_pcc && ok_bus;
    input.ess_online = ok_ess && ess_online != 0.0;
    input.grid_voltage_ok = ok_gv && grid_voltage_ok != 0.0;
    input.grid_freq_ok = ok_gf && grid_freq_ok != 0.0;
    input.pcc_breaker_closed = ok_pcc && pcc_closed != 0.0;
    input.bus_energized = ok_bus && bus_energized != 0.0;
    input.black_start_request = false;
    input.age_ms = 0u;

    microgrid_decision_t decision =
        microgrid_evaluate(&microgrid_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;

    const double shed_kw =
        decision.shed_tier2_kw + decision.shed_tier3_kw;
    if (publish_float(ctx, ctx->handle_mode_code,
                      (double)decision.mode) != 0 ||
        publish_float(ctx, ctx->handle_ess_target,
                      decision.ess_target_kw) != 0 ||
        publish_float(ctx, ctx->handle_pv_limit,
                      decision.pv_limit_kw) != 0 ||
        publish_float(ctx, ctx->handle_shed, shed_kw) != 0 ||
        publish_float(ctx, ctx->handle_pcc_target,
                      decision.pcc_target_kw) != 0 ||
        publish_float(ctx, ctx->handle_vpp_up, decision.vpp_up_kw) != 0 ||
        publish_float(ctx, ctx->handle_vpp_down,
                      decision.vpp_down_kw) != 0) {
        return 1;
    }

    char message[240];
    snprintf(message, sizeof(message),
             "microgrid-pack mode=%s reason=%s ess_target=%.1f "
             "pv_limit=%.1f shed=%.1f pcc_target=%.1f vpp_up=%.1f "
             "vpp_down=%.1f ess_offline=%d",
             microgrid_mode_name(decision.mode),
             microgrid_reason_name(decision.reason),
             decision.ess_target_kw, decision.pv_limit_kw, shed_kw,
             decision.pcc_target_kw, decision.vpp_up_kw,
             decision.vpp_down_kw, decision.ess_offline ? 1 : 0);
    (void)edge_app_log(ctx->sdk,
                       decision.reason == MICROGRID_REASON_INVALID ||
                               decision.reason ==
                                   MICROGRID_REASON_CONFIG_ERROR
                           ? "warn"
                           : "info",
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
    app_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sdk = sdk;
    ctx.state.mode = MICROGRID_MODE_GRID_CONNECTED;
    ctx.state.bad_steps = 0u;
    ctx.state.good_steps = 0u;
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
#endif /* !MICROGRID_HOST_TEST */
