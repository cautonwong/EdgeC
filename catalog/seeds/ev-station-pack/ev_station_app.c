/* ev-station-pack .eapp (native, ABI v2): EV charging station energy
 * management shell. See ev_station.c/.h for the pure decision core.
 *
 * Per host tick: read EV_TRANSFORMER_CAPACITY_W and EV_OTHER_LOAD_W (both,
 * no short-circuit), rebuild the fixed demo station with those two values,
 * evaluate the pure core, publish total_alloc_w / total_energy_wh /
 * vpp_up_w / vpp_down_w and log a line with the seed name and reason.
 *
 * Fixed demo setup (hand-computable, 1 tick = 60 s):
 *   - 3 piles "brand-b-dc60kw" (rated 60000 W each), pile ids 1..3;
 *   - requests 50000 / 30000 / 10000 W, guarantees 5000 W each;
 *   - safety margin 5000 W, heartbeat timeout 30000 ms;
 *   - evaluation timestamp fixed at 02:00 (7,200,000 ms) -> VALLEY tariff,
 *     100% cap. Energy is only billed when a transaction stops with a
 *     meterStop; the shell does not synthesize OCPP meter frames, so
 *     total_energy_wh stays 0 (never fabricated).
 * Any read failure, bad quality, non-finite or out-of-range value is
 * fail-safe: all four published points are 0.0 and the log says
 * reason=invalid.
 *
 * Host-side compile (decision core only, no SDK):
 *   gcc -std=c11 -Wall -Wextra -Werror ev_station.c ev_station_test.c
 */
#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ev_station.h"

#ifndef EV_STATION_HOST_TEST
#include "edge_app_sdk.h"

#define DEMO_NOW_MS 7200000ULL /* 02:00 -> EV_TARIFF_VALLEY, cap 100% */
#define DEMO_DT_S 60ULL
#define DEMO_MARGIN_W 5000
#define DEMO_HEARTBEAT_MS 30000
#define DEMO_PILE_COUNT 3

typedef struct {
    edge_app_sdk_t *sdk;
    uint32_t handle_capacity;
    uint32_t handle_other_load;
    uint32_t handle_total_alloc;
    uint32_t handle_total_energy;
    uint32_t handle_vpp_up;
    uint32_t handle_vpp_down;
    int resolved;
} app_ctx_t;

static int resolve_points(app_ctx_t *ctx) {
    if (ctx->resolved) return 0;
    const char *access = NULL;
    if (edge_app_point_resolve(ctx->sdk, "EV_TRANSFORMER_CAPACITY_W",
                               &ctx->handle_capacity, &access) ||
        edge_app_point_resolve(ctx->sdk, "EV_OTHER_LOAD_W",
                               &ctx->handle_other_load, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.ev-station-pack.total_alloc_w",
                               &ctx->handle_total_alloc, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.ev-station-pack.total_energy_wh",
                               &ctx->handle_total_energy, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.ev-station-pack.vpp_up_w",
                               &ctx->handle_vpp_up, &access) ||
        edge_app_point_resolve(ctx->sdk, "app.ev-station-pack.vpp_down_w",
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

static ev_status_t send_ocpp(ev_station_t *st, int pile, const char *uid,
                             const char *action, const char *payload) {
    char frame[EV_FRAME_MAX];
    char resp[EV_FRAME_MAX];
    size_t flen = 0;
    size_t rlen = 0;
    ev_status_t rc =
        ev_ocpp_encode_call(uid, action, payload, frame, sizeof(frame), &flen);
    if (rc != EV_OK) return rc;
    return ev_station_handle_frame(st, pile, frame, flen, DEMO_NOW_MS, resp,
                                   sizeof(resp), &rlen);
}

static int setup_demo_station(ev_station_t *st) {
    static const int32_t requests[DEMO_PILE_COUNT] = {50000, 30000, 10000};
    static const char boot_payload[] =
        "{\"chargePointVendor\":\"demo\",\"chargePointModel\":\"dc60kw\"}";
    static const char start_payload[] =
        "{\"connectorId\":1,\"idTag\":\"demo\",\"meterStart\":0,"
        "\"timestamp\":\"2027-01-01T00:00:00Z\"}";
    for (int i = 0; i < DEMO_PILE_COUNT; i++) {
        int pile_id = i + 1;
        if (ev_station_add_pile(st, pile_id, "brand-b-dc60kw") != EV_OK ||
            ev_station_set_request(st, pile_id, requests[i]) != EV_OK ||
            ev_station_set_guarantee(st, pile_id, 5000) != EV_OK) {
            return -1;
        }
        char uid[16];
        snprintf(uid, sizeof(uid), "b%d", pile_id);
        if (send_ocpp(st, pile_id, uid, "BootNotification", boot_payload) !=
            EV_OK) {
            return -1;
        }
        snprintf(uid, sizeof(uid), "s%d", pile_id);
        if (send_ocpp(st, pile_id, uid, "StartTransaction", start_payload) !=
            EV_OK) {
            return -1;
        }
    }
    return 0;
}

static int on_event(void *ctx_v, const char *event_json) {
    app_ctx_t *ctx = (app_ctx_t *)ctx_v;
    if (!event_json || !strstr(event_json, "\"tick\"")) return 0;
    if (resolve_points(ctx) != 0) return 1;

    double capacity = 0.0;
    double other_load = 0.0;
    /* Read both inputs every tick (no short-circuit). */
    int ok_capacity =
        read_number(ctx, ctx->handle_capacity, &capacity) == 0;
    int ok_other =
        read_number(ctx, ctx->handle_other_load, &other_load) == 0;
    int inputs_ok = ok_capacity && ok_other;
    if (inputs_ok) {
        if (capacity < 0.0 || capacity > (double)EV_POWER_MAX_W ||
            other_load < 0.0 || other_load > (double)EV_POWER_MAX_W ||
            capacity != floor(capacity) || other_load != floor(other_load)) {
            inputs_ok = 0;
        }
    }

    int64_t total_alloc_w = 0;
    int64_t total_energy_wh = 0;
    int64_t vpp_up_w = 0;
    int64_t vpp_down_w = 0;
    const char *reason = "invalid";
    if (inputs_ok) {
        ev_station_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.transformer_capacity_w = (int64_t)capacity;
        cfg.other_load_w = (int64_t)other_load;
        cfg.safety_margin_w = DEMO_MARGIN_W;
        cfg.heartbeat_timeout_ms = DEMO_HEARTBEAT_MS;
        ev_station_t st;
        ev_vpp_capacity_t vpp;
        if (ev_station_init(&st, &cfg) == EV_OK &&
            setup_demo_station(&st) == 0 &&
            ev_station_allocate(&st, DEMO_NOW_MS) == EV_OK &&
            ev_station_vpp_capacity(&st, DEMO_NOW_MS, &vpp) == EV_OK) {
            total_alloc_w = st.total_alloc_w;
            total_energy_wh = st.total_energy_wh;
            vpp_up_w = vpp.up_w;
            vpp_down_w = vpp.down_w;
            reason = "ok";
        }
    }

    if (publish_float(ctx, ctx->handle_total_alloc, (double)total_alloc_w) !=
            0 ||
        publish_float(ctx, ctx->handle_total_energy,
                      (double)total_energy_wh) != 0 ||
        publish_float(ctx, ctx->handle_vpp_up, (double)vpp_up_w) != 0 ||
        publish_float(ctx, ctx->handle_vpp_down, (double)vpp_down_w) != 0) {
        return 1;
    }

    char message[200];
    snprintf(message, sizeof(message),
             "ev-station-pack reason=%s total_alloc_w=%" PRId64
             " total_energy_wh=%" PRId64 " vpp_up_w=%" PRId64
             " vpp_down_w=%" PRId64 " tick_s=%llu",
             reason, total_alloc_w, total_energy_wh, vpp_up_w, vpp_down_w,
             (unsigned long long)DEMO_DT_S);
    (void)edge_app_log(ctx->sdk, strcmp(reason, "ok") == 0 ? "info" : "warn",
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
#endif /* !EV_STATION_HOST_TEST */
