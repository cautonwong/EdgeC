/* ess-pv-pack .eapp (native, ABI v2): 工商业储能 + 分布式光伏 as an
 * app-platform application. See ess_pv.c/.h for the pure decision core.
 *
 * Per host tick: read GRID_KW / PV_KW / DEMAND_KW / SOC_PCT / PCS_ONLINE
 * (all five, no short-circuit), evaluate the pure core, publish
 * pcs_target_kw / pv_limit_kw / vpp_up_kw / vpp_down_kw and log a line
 * with the reason. Any read failure, non-good quality or non-finite
 * value marks inputs_valid=false; PCS_ONLINE != 0 means online. age_ms
 * is passed as 0 here: freshness is judged by the host quality field,
 * while the decision core still enforces its stale check when a caller
 * injects a real age. Point reads/publish go through the SDK, so the
 * shared-memory hot path applies automatically when the host inherits
 * the segment fds.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror ess_pv.c ess_pv_test.c -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ess_pv.h"

#ifndef ESS_PV_HOST_TEST
#include "edge_app_sdk.h"

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t handle_grid;
    uint32_t handle_pv;
    uint32_t handle_demand;
    uint32_t handle_soc;
    uint32_t handle_online;
    uint32_t handle_target;
    uint32_t handle_pv_limit;
    uint32_t handle_vpp_up;
    uint32_t handle_vpp_down;
    int resolved;
    ess_pv_state_t state;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    if (edge_app_point_resolve(ctx->sdk, "GRID_KW", &ctx->handle_grid,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "PV_KW", &ctx->handle_pv,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "DEMAND_KW", &ctx->handle_demand,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "SOC_PCT", &ctx->handle_soc,
                               &access) ||
        edge_app_point_resolve(ctx->sdk, "PCS_ONLINE", &ctx->handle_online,
                               &access) ||
        edge_app_point_resolve(ctx->sdk,
                               "app.ess-pv-pack.pcs_target_kw",
                               &ctx->handle_target, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.ess-pv-pack.pv_limit_kw",
                               &ctx->handle_pv_limit, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.ess-pv-pack.vpp_up_kw",
                               &ctx->handle_vpp_up, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.ess-pv-pack.vpp_down_kw",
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

    ess_pv_input_t input;
    memset(&input, 0, sizeof(input));
    double online = 0.0;
    /* Read every input every tick (no short-circuit): the host call
     * pattern stays constant and a recovering point is seen at once. */
    int ok_grid = read_number(ctx, ctx->handle_grid, &input.grid_kw) == 0;
    int ok_pv = read_number(ctx, ctx->handle_pv, &input.pv_kw) == 0;
    int ok_demand =
        read_number(ctx, ctx->handle_demand, &input.demand_kw) == 0;
    int ok_soc = read_number(ctx, ctx->handle_soc, &input.soc_pct) == 0;
    int ok_online = read_number(ctx, ctx->handle_online, &online) == 0;
    input.inputs_valid =
        ok_grid && ok_pv && ok_demand && ok_soc && ok_online;
    input.pcs_online = ok_online && online != 0.0;
    input.age_ms = 0u;

    ess_pv_decision_t decision =
        ess_pv_evaluate(&ess_pv_default_config, &ctx->state, &input);
    ctx->state = decision.next_state;
    if (publish_float(ctx, ctx->handle_target, decision.target_kw) != 0 ||
        publish_float(ctx, ctx->handle_pv_limit, decision.pv_limit_kw) != 0 ||
        publish_float(ctx, ctx->handle_vpp_up, decision.vpp_up_kw) != 0 ||
        publish_float(ctx, ctx->handle_vpp_down, decision.vpp_down_kw) != 0) {
        return 1;
    }

    char message[200];
    snprintf(message, sizeof(message),
             "ess-pv-pack target=%.1f pv_limit=%.1f vpp_up=%.1f "
             "vpp_down=%.1f shaved=%.1f reason=%s export_unresolved=%d",
             decision.target_kw, decision.pv_limit_kw, decision.vpp_up_kw,
             decision.vpp_down_kw, decision.demand_shaved_kw,
             ess_pv_reason_name(decision.reason),
             decision.export_unresolved ? 1 : 0);
    (void)edge_app_log(ctx->sdk,
                       decision.export_unresolved ? "warn" : "info", message);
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
#endif /* !ESS_PV_HOST_TEST */
