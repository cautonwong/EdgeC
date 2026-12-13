#include "iems_app_observe.h"

#include <string.h>

#include "latest_value_bridge.h"
#include "pipe_msg.h"

iems_sample_cfg_t iems_observe_sample_cfg_default(void) {
    return (iems_sample_cfg_t){
        .grid_power = {.scale = 0.001, .invert = false, .tag_id = 1003u},
        .pv_power = {.scale = 0.001, .invert = false, .tag_id = 8001u},
        .battery_power = {.scale = 1.0, .invert = false, .tag_id = 4003u},
        .battery_soc = {.scale = 1.0, .invert = false, .tag_id = 4001u},
        .grid_reactive_power = {.scale = 1.0, .invert = false, .tag_id = 1005u},
        .grid_apparent_power = {.scale = 1.0, .invert = false, .tag_id = 1006u},
        .max_age_ms = 3000u,
    };
}

static bool tags_valid(const iems_sample_cfg_t *samples) {
    return samples->grid_power.tag_id != 0u && samples->pv_power.tag_id != 0u &&
           samples->battery_power.tag_id != 0u && samples->battery_soc.tag_id != 0u &&
           samples->grid_reactive_power.tag_id != 0u &&
           samples->grid_apparent_power.tag_id != 0u;
}

iems_observe_status_t iems_observe_init(iems_observe_ctx_t *ctx, iems_strategy_host_t *host,
                                        iems_sample_read_port_t port,
                                        iems_ev_input_port_t ev_port,
                                        const iems_sample_cfg_t *samples) {
    if (ctx == NULL || host == NULL || port.read == NULL || samples == NULL) {
        return IEMS_OBSERVE_BAD_INPUT;
    }
    if (samples->max_age_ms == 0u || !tags_valid(samples)) return IEMS_OBSERVE_BAD_INPUT;

    ctx->host = host;
    ctx->samples = *samples;
    ctx->port = port;
    ctx->ev_port = ev_port;
    ctx->last_tick_ms = 0u;
    ctx->last_log_ms = 0u;
    ctx->counters = (iems_observe_counters_t){0};
    return IEMS_OBSERVE_OK;
}

static void note_log(iems_observe_ctx_t *ctx, uint64_t now_ms, bool *log_now) {
    *log_now = ctx->counters.logs == 0u || now_ms - ctx->last_log_ms >= 1000u;
    if (*log_now) {
        ctx->last_log_ms = now_ms;
        ctx->counters.logs++;
    }
}

iems_observe_status_t iems_observe_tick(iems_observe_ctx_t *ctx, uint64_t now_ms,
                                        uint16_t minute_of_day, iems_observe_result_t *out) {
    if (ctx == NULL || out == NULL || now_ms == 0u || now_ms <= ctx->last_tick_ms) {
        return IEMS_OBSERVE_BAD_INPUT;
    }
    memset(out, 0, sizeof(*out));

    iems_sample_raw_t raw[6];
    iems_ev_power_snapshot_t ev = {0};
    iems_pcs_reading_t pcs = {0};
    double p_ev_kw = 0.0;
    bool any_pcs_online = true;
    /* C2a: read the producer port before the six samples; an empty port (both
     * callbacks NULL) keeps the legacy placeholder. A non-OK read is missing
     * data, never 0 and never offline, so it fails the beat like a bad sample. */
    const bool ev_ok =
        ctx->ev_port.read_ev_power == NULL ||
        iems_ev_input_read_ev_power(&ctx->ev_port, now_ms, ctx->samples.max_age_ms, &ev) ==
            IEMS_EV_INPUT_OK;
    const bool pcs_ok =
        ctx->ev_port.read_pcs == NULL ||
        iems_ev_input_read_pcs(&ctx->ev_port, now_ms, ctx->samples.max_age_ms, &pcs) ==
            IEMS_EV_INPUT_OK;
    if (!ev_ok || !pcs_ok || iems_samples_read(&ctx->port, &ctx->samples, raw) != IEMS_SAMPLES_OK) {
        ctx->counters.sample_invalid++;
        ctx->counters.ticks++;
        out->sample_status = IEMS_SAMPLES_INVALID;
        note_log(ctx, now_ms, &out->log_now);
        ctx->last_tick_ms = now_ms;
        return IEMS_OBSERVE_SAMPLE_INVALID;
    }
    if (ctx->ev_port.read_ev_power != NULL) p_ev_kw = ev.p_ev_kw;
    if (ctx->ev_port.read_pcs != NULL) any_pcs_online = pcs.any_pcs_online;

    /* all_online stays true in C2a: only any_pcs_online is wired, and a
     * missing roster already failed the beat instead of claiming offline. */
    if (iems_samples_build(&ctx->samples, raw, now_ms, minute_of_day, true, any_pcs_online,
                           p_ev_kw, &out->tick) != IEMS_SAMPLES_OK ||
        iems_samples_add_reactive(&pcs, ctx->pf_units, ctx->pf_out_units,
                                  IEMS_EV_INPUT_MAX_PCS, &out->tick) != IEMS_SAMPLES_OK) {
        ctx->counters.sample_invalid++;
        ctx->counters.ticks++;
        out->sample_status = IEMS_SAMPLES_INVALID;
        note_log(ctx, now_ms, &out->log_now);
        ctx->last_tick_ms = now_ms;
        return IEMS_OBSERVE_SAMPLE_INVALID;
    }

    if (iems_strategy_host_step(ctx->host, &out->tick, &out->output) != 0) {
        ctx->counters.sample_ok++;
        ctx->counters.host_rejected++;
        ctx->counters.ticks++;
        out->host_rc = -1;
        /* host_step leaves *out untouched on -1, and *out was zeroed above. */
        note_log(ctx, now_ms, &out->log_now);
        ctx->last_tick_ms = now_ms;
        return IEMS_OBSERVE_HOST_REJECTED;
    }

    ctx->counters.sample_ok++;
    ctx->counters.ticks++;
    out->host_rc = 0;
    out->sample_status = IEMS_SAMPLES_OK;
    note_log(ctx, now_ms, &out->log_now);
    ctx->last_tick_ms = now_ms;
    return IEMS_OBSERVE_OK;
}

int iems_observe_read_latest(void *user, uint32_t tag_id, iems_sample_raw_t *out) {
    if (user == NULL || out == NULL) return -1;
    const edge_latest_value_port_t *latest_value = (const edge_latest_value_port_t *)user;
    if (!latest_value || !latest_value->read) return -1;
    pipe_msg_t msg;
    const int rc = latest_value->read(latest_value->ctx, tag_id, &msg);
    if (rc != 0) {
        out->rc = rc;
        return rc;
    }
    /* A never-written slot reads back with ts 0; report it as missing so a
     * zero sample is never passed on as a value. */
    if (msg.ts == 0u) {
        out->rc = -1;
        return -1;
    }
    out->rc = 0;
    out->type = (uint8_t)msg.type;
    out->tag_id = msg.tag_id;
    out->quality = msg.quality;
    out->ts_ms = msg.ts / 1000000u;
    out->value = msg.payload.val.f;
    return 0;
}
