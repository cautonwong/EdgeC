/* taiqu-pack .eapp (native, ABI v2): 配电台区单窗口实时整合面
 * （线损率 / 三相不平衡度 / 光伏群调指令 / 有序充电分配）。
 *
 * Per host tick: read the nine TAIQU_* inputs, call the pure core
 * (taiqu_pack.c), publish six points
 *   app.taiqu-pack.loss_rate_permille
 *   app.taiqu-pack.unbalance_permille
 *   app.taiqu-pack.pv_limit_w
 *   app.taiqu-pack.pv_pf_permille
 *   app.taiqu-pack.charge_alloc_w
 *   app.taiqu-pack.status_code
 * and log one line with reason=ok / reason=invalid.
 *
 * Demo wiring: one aggregated user meter (TAIQU_USER_WH), one inverter
 * (TAIQU_PV_RATED_W / TAIQU_PV_VOLTAGE_DV) and one charger
 * (TAIQU_CHARGE_DEMAND_W, priority 1, online), default transformer config.
 * Production integration replaces these with the real meter / inverter /
 * charger arrays from the tag map.  Commands are published points only:
 * this seed does not talk to real inverters or chargers.
 *
 * Fail-closed: any read failure, non-good quality, non-finite / out-of-range
 * conversion, or non-OK core status publishes status_code=1 and zero for the
 * other five points (no fake values) and logs reason=invalid.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "taiqu_pack.h"

#ifndef TAIQU_PACK_HOST_TEST
#include "edge_app_sdk.h"

#define APP_INPUT_COUNT 9
#define APP_OUTPUT_COUNT 6

static const char *const k_input_names[APP_INPUT_COUNT] = {
    "TAIQU_SUPPLY_WH",   "TAIQU_USER_WH",     "TAIQU_IA_MA",
    "TAIQU_IB_MA",       "TAIQU_IC_MA",       "TAIQU_PV_VOLTAGE_DV",
    "TAIQU_PV_RATED_W",  "TAIQU_BASE_LOAD_W", "TAIQU_CHARGE_DEMAND_W",
};

static const char *const k_output_names[APP_OUTPUT_COUNT] = {
    "app.taiqu-pack.loss_rate_permille",
    "app.taiqu-pack.unbalance_permille",
    "app.taiqu-pack.pv_limit_w",
    "app.taiqu-pack.pv_pf_permille",
    "app.taiqu-pack.charge_alloc_w",
    "app.taiqu-pack.status_code",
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
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        if (edge_app_point_resolve(ctx->sdk, k_input_names[i],
                                   &ctx->h_in[i], &access)) {
            return -1;
        }
    }
    for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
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

static int to_i64(double d, int64_t *out) {
    if (!isfinite(d) || d < -9.0e18 || d > 9.0e18) return -1;
    *out = (int64_t)llround(d);
    return 0;
}

static int to_i32(double d, int32_t *out) {
    if (!isfinite(d) || d < -2147483648.0 || d > 2147483647.0) return -1;
    *out = (int32_t)llround(d);
    return 0;
}

static int publish_value(app_ctx_t *ctx, uint32_t handle, double value) {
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

    double v[APP_INPUT_COUNT];
    int ok = 1;
    /* Read every input every tick (no short-circuit): constant host call
     * pattern and a recovering point is seen at once. */
    for (int i = 0; i < APP_INPUT_COUNT; i++) {
        v[i] = 0.0;
        if (read_number(ctx, ctx->h_in[i], &v[i]) != 0) ok = 0;
    }

    int64_t supply_wh = 0;
    int64_t user_wh = 0;
    int32_t ia_ma = 0;
    int32_t ib_ma = 0;
    int32_t ic_ma = 0;
    int32_t pv_voltage_dv = 0;
    int32_t pv_rated_w = 0;
    int32_t base_load_w = 0;
    int32_t charge_demand_w = 0;
    if (ok) {
        ok = to_i64(v[0], &supply_wh) == 0 &&
             to_i64(v[1], &user_wh) == 0 &&
             to_i32(v[2], &ia_ma) == 0 &&
             to_i32(v[3], &ib_ma) == 0 &&
             to_i32(v[4], &ic_ma) == 0 &&
             to_i32(v[5], &pv_voltage_dv) == 0 &&
             to_i32(v[6], &pv_rated_w) == 0 &&
             to_i32(v[7], &base_load_w) == 0 &&
             to_i32(v[8], &charge_demand_w) == 0;
    }

    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meter;
    taiqu_pack_inverter_t inverter;
    taiqu_pack_charger_t charger;
    meter.wh = user_wh;
    meter.valid = 1;
    inverter.rated_w = pv_rated_w;
    inverter.voltage_dv = pv_voltage_dv;
    inverter.valid = 1;
    charger.demand_w = charge_demand_w;
    charger.priority = 1;
    charger.online = 1;

    taiqu_pack_input_t input;
    memset(&input, 0, sizeof(input));
    input.supply_wh = supply_wh;
    input.ia_ma = ia_ma;
    input.ib_ma = ib_ma;
    input.ic_ma = ic_ma;
    input.base_load_w = base_load_w;
    input.meters = &meter;
    input.meter_count = 1;
    input.inverters = &inverter;
    input.inverter_count = 1;
    input.chargers = &charger;
    input.charger_count = 1;

    taiqu_pack_pv_cmd_t pv_cmd;
    memset(&pv_cmd, 0, sizeof(pv_cmd));
    int32_t alloc = 0;
    taiqu_pack_output_t out;
    memset(&out, 0, sizeof(out));
    taiqu_pack_status_t st = TAIQU_PACK_ERR_RANGE;
    int success = 0;
    if (ok) {
        st = taiqu_pack_evaluate(&cfg, &input, &pv_cmd, &alloc, &out);
        success = st == TAIQU_PACK_OK;
    }

    double p_loss = 0.0;
    double p_unbal = 0.0;
    double p_pv_limit = 0.0;
    double p_pv_pf = 0.0;
    double p_alloc = 0.0;
    double p_status = 1.0;
    if (success) {
        p_loss = (double)out.loss_rate_permille;
        p_unbal = (double)out.unbalance_permille;
        p_pv_limit = pv_cmd.cmd_valid ? (double)pv_cmd.p_limit_w : 0.0;
        p_pv_pf = pv_cmd.cmd_valid ? (double)pv_cmd.pf_permille : 0.0;
        p_alloc = (double)alloc;
        p_status = 0.0;
    }
    if (publish_value(ctx, ctx->h_out[0], p_loss) != 0 ||
        publish_value(ctx, ctx->h_out[1], p_unbal) != 0 ||
        publish_value(ctx, ctx->h_out[2], p_pv_limit) != 0 ||
        publish_value(ctx, ctx->h_out[3], p_pv_pf) != 0 ||
        publish_value(ctx, ctx->h_out[4], p_alloc) != 0 ||
        publish_value(ctx, ctx->h_out[5], p_status) != 0) {
        return 1;
    }

    char message[192];
    if (success) {
        snprintf(message, sizeof(message),
                 "taiqu-pack reason=ok loss=%d unbalance=%d pv_limit=%d "
                 "pv_pf=%d alloc=%d flags=0x%x",
                 out.loss_rate_permille, out.unbalance_permille,
                 pv_cmd.p_limit_w, pv_cmd.pf_permille, alloc,
                 (unsigned)out.flags);
        (void)edge_app_log(ctx->sdk, "info", message);
    } else if (ok) {
        snprintf(message, sizeof(message),
                 "taiqu-pack reason=invalid status=1 core=%d", (int)st);
        (void)edge_app_log(ctx->sdk, "warn", message);
    } else {
        snprintf(message, sizeof(message),
                 "taiqu-pack reason=invalid status=1 input=bad");
        (void)edge_app_log(ctx->sdk, "warn", message);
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
#endif /* !TAIQU_PACK_HOST_TEST */
