/* datacenter-pack .eapp (native, ABI v2): small/medium data-center power
 * distribution monitoring (dual utility feeds, UPS, PDU branch circuits),
 * PUE snapshot, branch overload / three-phase unbalance alarms and the
 * configurable UPS backup-runtime APPROXIMATION.  See datacenter_pack.h for
 * the contract and the explicit approximation statement.
 *
 * Per host tick: resolve the 18 input points and 6 output points once, read
 * every input (no short-circuit), call dcp_evaluate() with the default
 * config, publish
 *   app.datacenter-pack.pue
 *   app.datacenter-pack.ups_runtime_min
 *   app.datacenter-pack.max_branch_load_permille
 *   app.datacenter-pack.max_unbalance_permille
 *   app.datacenter-pack.alarm_flags
 *   app.datacenter-pack.status_code
 * and log one line reason=ok / reason=invalid.
 *
 * Fail-closed: any read failure, non-good quality, non-finite value, bad
 * core status or inconsistent measurement (IT load <= 0, total facility
 * power < IT load, UPS output <= 0) publishes status_code=1 and zero for
 * the other five points (no fake numbers) and logs a warn line.
 *
 * Host-side compile:
 *   gcc -std=c11 -Wall -Wextra -Werror -I sdk/c -I
 *   catalog/seeds/datacenter-pack -I .local/linux-x86_64/include
 *   datacenter_pack_app.c datacenter_pack.c sdk/c/edge_app_sdk.c
 *   .local/linux-x86_64/lib/libcjson.a -lm
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "datacenter_pack.h"
#include "edge_app_sdk.h"

#define APP_INPUT_COUNT (5u + DCP_BRANCH_COUNT * 3u)
#define APP_OUTPUT_COUNT 6u

static const char *const k_input_names[APP_INPUT_COUNT] = {
    "DC_FEED_A_W",     "DC_FEED_B_W",     "DC_UPS_INPUT_W",
    "DC_UPS_OUTPUT_W", "DC_IT_LOAD_W",    "DC_BRANCH1_IA_A",
    "DC_BRANCH1_IB_A", "DC_BRANCH1_IC_A", "DC_BRANCH2_IA_A",
    "DC_BRANCH2_IB_A", "DC_BRANCH2_IC_A", "DC_BRANCH3_IA_A",
    "DC_BRANCH3_IB_A", "DC_BRANCH3_IC_A", "DC_BRANCH4_IA_A",
    "DC_BRANCH4_IB_A", "DC_BRANCH4_IC_A",
};

static const char *const k_output_names[APP_OUTPUT_COUNT] = {
    "app.datacenter-pack.pue",
    "app.datacenter-pack.ups_runtime_min",
    "app.datacenter-pack.max_branch_load_permille",
    "app.datacenter-pack.max_unbalance_permille",
    "app.datacenter-pack.alarm_flags",
    "app.datacenter-pack.status_code",
};

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t h_in[APP_INPUT_COUNT];
    uint32_t h_out[APP_OUTPUT_COUNT];
    int resolved;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    for (unsigned i = 0; i < APP_INPUT_COUNT; i++) {
        if (edge_app_point_resolve(ctx->sdk, k_input_names[i],
                                   &ctx->h_in[i], &access)) {
            return -1;
        }
    }
    for (unsigned i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (edge_app_point_resolve(ctx->sdk, k_output_names[i],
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

static int publish_float(app_ctx_t *ctx, int index, double value) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = value;
    sample.quality = "good";
    sample.source_ts = 0;
    return edge_app_point_publish(ctx->sdk, ctx->h_out[index], &sample) ? -1
                                                                        : 0;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    double v[APP_INPUT_COUNT];
    int bad_inputs = 0;
    for (unsigned i = 0; i < APP_INPUT_COUNT; i++) {
        v[i] = 0.0;
        /* Read every input every tick (no short-circuit): constant host
         * call pattern and a recovering point is seen at once. */
        if (read_number(ctx, ctx->h_in[i], &v[i]) != 0) bad_inputs++;
    }

    dcp_input_t in;
    memset(&in, 0, sizeof(in));
    in.feed_a_w = v[0];
    in.feed_b_w = v[1];
    in.ups_input_w = v[2];
    in.ups_output_w = v[3];
    in.it_load_w = v[4];
    for (unsigned b = 0; b < DCP_BRANCH_COUNT; b++) {
        for (unsigned p = 0; p < 3u; p++) {
            in.branch_phase_a[b][p] = v[5u + b * 3u + p];
        }
    }

    dcp_config_t cfg;
    dcp_config_default(&cfg);
    dcp_output_t out;
    memset(&out, 0, sizeof(out));
    dcp_status_t st = DCP_ERR_RANGE;
    int success = 0;
    if (bad_inputs == 0) {
        st = dcp_evaluate(&cfg, &in, &out);
        success = st == DCP_OK;
    }

    double pub[APP_OUTPUT_COUNT];
    memset(pub, 0, sizeof(pub));
    if (success) {
        pub[0] = out.pue;
        pub[1] = out.ups_runtime_min;
        pub[2] = (double)out.max_branch_load_permille;
        pub[3] = (double)out.max_unbalance_permille;
        pub[4] = (double)out.alarm_flags;
    } else {
        pub[5] = 1.0;
    }
    for (unsigned i = 0; i < APP_OUTPUT_COUNT; i++) {
        if (publish_float(ctx, (int)i, pub[i]) != 0) return 1;
    }

    char message[256];
    if (success) {
        snprintf(message, sizeof(message),
                 "datacenter-pack reason=ok pue=%.4f runtime_min=%.0f "
                 "max_branch_permille=%d max_unbalance_permille=%d "
                 "alarms=0x%x",
                 out.pue, out.ups_runtime_min,
                 (int)out.max_branch_load_permille,
                 (int)out.max_unbalance_permille, (unsigned)out.alarm_flags);
        if (edge_app_log(ctx->sdk, "info", message)) return 1;
    } else if (bad_inputs > 0) {
        snprintf(message, sizeof(message),
                 "datacenter-pack reason=invalid status=1 input_bad=%d",
                 bad_inputs);
        if (edge_app_log(ctx->sdk, "warn", message)) return 1;
    } else {
        snprintf(message, sizeof(message),
                 "datacenter-pack reason=invalid status=1 core=%d",
                 (int)st);
        if (edge_app_log(ctx->sdk, "warn", message)) return 1;
    }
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
