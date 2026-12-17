/**
 * @file test_iems_strategy_samples.c
 * @brief P5-03b c18b: six-channel sample validation and tick construction.
 *
 * Expected values come from the ticket's five-column spec, never from a run of
 * iems_strategy_samples.c. Hand calculations:
 * A1: grid 10000 W * 0.001 = 10 kW, pv 50000 W * 0.001 = 50 kW, battery
 *   10 kW * 1.0 = 10 kW, SOC 55 % * 1.0 = 55, EV 5 kW -> load =
 *   10 + 50 + 10 - 5 = 65 kW. q 30 * 0.1 = 3 kvar, s 104.4 * 0.1 = 10.44 kVA,
 *   pf = 10 / 10.44 = 0.9578544.
 * A2: grid p -10 kW, q -30 * 0.1 = -3 kvar, s 104.4 * 0.1 = 10.44 kVA ->
 *   pf = -10 / 10.44 = -0.9578544. The pf sign follows grid P (pf = p / s),
 *   so positive P with negative q stays positive; q keeps its own sign.
 * A3: s = 0 -> pf = 0, no division.
 * A5: no clamp of load, so backfeed stays negative: -200 + 10 - 5 - 2 = -197 kW.
 * A4: age == max_age and now == ts are accepted; age + 1 and ts > now are
 *   rejected; minute UINT16_MAX is forwarded unchanged.
 *
 * The file also holds the independent reference for the A7 property loop: it
 * re-derives validity, q/s/pf and every output field from the spec above.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_strategy_samples.h"
#include "pipe_msg.h"

#define TAG_GRID 1003u
#define TAG_PV 8001u
#define TAG_BATTERY_POWER 4003u
#define TAG_BATTERY_SOC 4001u
#define TAG_GRID_Q 1005u
#define TAG_GRID_S 1006u
#define NOW_MS 1000000ULL
#define MAX_AGE_MS 3000ULL
#define EPS 1e-9
#define OUT_FILL 0xA5

static void assert_close(double actual, double expected) {
    if (!isfinite(actual) || fabs(actual - expected) > EPS * fmax(1.0, fabs(expected))) {
        print_message("close failed: actual=%.12f expected=%.12f\n", actual, expected);
    }
    assert_true(isfinite(actual));
    assert_true(fabs(actual - expected) <= EPS * fmax(1.0, fabs(expected)));
}

static double clamp_ref(double value) {
    if (value > 1.0) return 1.0;
    if (value < -1.0) return -1.0;
    return value;
}

static iems_sample_cfg_t valid_cfg(void) {
    iems_sample_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.grid_power = (iems_sample_channel_t){.scale = 0.001, .invert = false, .tag_id = TAG_GRID};
    cfg.pv_power = (iems_sample_channel_t){.scale = 0.001, .invert = false, .tag_id = TAG_PV};
    cfg.battery_power =
        (iems_sample_channel_t){.scale = 1.0, .invert = false, .tag_id = TAG_BATTERY_POWER};
    cfg.battery_soc =
        (iems_sample_channel_t){.scale = 1.0, .invert = false, .tag_id = TAG_BATTERY_SOC};
    cfg.grid_reactive_power =
        (iems_sample_channel_t){.scale = 0.1, .invert = false, .tag_id = TAG_GRID_Q};
    cfg.grid_apparent_power =
        (iems_sample_channel_t){.scale = 0.1, .invert = false, .tag_id = TAG_GRID_S};
    cfg.max_age_ms = MAX_AGE_MS;
    return cfg;
}

static void fill_raw(iems_sample_raw_t raw[6], const iems_sample_cfg_t *cfg, uint64_t now_ms) {
    memset(raw, 0, 6u * sizeof raw[0]);
    raw[0] = (iems_sample_raw_t){.rc = 0,
                                 .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
                                 .tag_id = cfg->grid_power.tag_id,
                                 .quality = 0,
                                 .ts_ms = now_ms - 500u,
                                 .value = 10000.0};
    raw[1] = (iems_sample_raw_t){.rc = 0,
                                 .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
                                 .tag_id = cfg->pv_power.tag_id,
                                 .quality = 0,
                                 .ts_ms = now_ms - 500u,
                                 .value = 50000.0};
    raw[2] = (iems_sample_raw_t){.rc = 0,
                                 .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
                                 .tag_id = cfg->battery_power.tag_id,
                                 .quality = 0,
                                 .ts_ms = now_ms - 500u,
                                 .value = 10.0};
    raw[3] = (iems_sample_raw_t){.rc = 0,
                                 .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
                                 .tag_id = cfg->battery_soc.tag_id,
                                 .quality = 0,
                                 .ts_ms = now_ms - 500u,
                                 .value = 55.0};
    raw[4] = (iems_sample_raw_t){.rc = 0,
                                 .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
                                 .tag_id = cfg->grid_reactive_power.tag_id,
                                 .quality = 0,
                                 .ts_ms = now_ms - 500u,
                                 .value = 30.0};
    raw[5] = (iems_sample_raw_t){.rc = 0,
                                 .type = (uint8_t)PIPEMSG_TYPE_SCALAR,
                                 .tag_id = cfg->grid_apparent_power.tag_id,
                                 .quality = 0,
                                 .ts_ms = now_ms - 500u,
                                 .value = 104.4};
}

static void assert_tick_fields(const iems_strategy_host_tick_t *out, uint64_t now_ms,
                               uint16_t minute_of_day, double grid_kw, double pv_kw, double load_kw,
                               double ev_kw, double soc_pct, double q_kvar, double s_kva,
                               double grid_pf, bool all_online, bool any_pcs_online) {
    assert_true(out->now_ms == now_ms);
    assert_true(out->minute_of_day == minute_of_day);
    assert_close(out->p_grid_kw, grid_kw);
    assert_close(out->p_pv_kw, pv_kw);
    assert_close(out->p_load_kw, load_kw);
    assert_close(out->p_ev_kw, ev_kw);
    assert_close(out->soc_pct, soc_pct);
    assert_close(out->grid_q_kvar, q_kvar);
    assert_close(out->grid_s_kva, s_kva);
    assert_close(out->grid_pf, grid_pf);
    /* Six fresh samples is the only way build succeeds, so a built tick is
     * always online for the three grid channels. */
    assert_true(out->grid_online);
    assert_true(out->all_online == all_online);
    assert_true(out->any_pcs_online == any_pcs_online);
    assert_close(out->q_avail_kvar, 0.0);
    assert_true(out->pf_units == NULL);
    assert_true(out->pf_out_units == NULL);
    assert_true(out->pf_unit_count == 0u);
    assert_true(out->ev_bess_active == false);
    assert_true(out->ev_grid_power_stable == false);
    assert_close(out->ev_max_grid_kw, 0.0);
}

static void test_a1_normal(void **state) {
    (void)state;
    const iems_sample_cfg_t cfg = valid_cfg();
    iems_sample_raw_t raw[6];
    fill_raw(raw, &cfg, NOW_MS);
    iems_strategy_host_tick_t out;
    memset(&out, 0, sizeof out);

    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 600, false, true, 5.0, &out),
                     IEMS_SAMPLES_OK);
    assert_tick_fields(&out, NOW_MS, 600, 10.0, 50.0, 65.0, 5.0, 55.0, 3.0, 10.44, 10.0 / 10.44,
                       false, true);

    iems_strategy_host_tick_t again;
    memset(&again, 0, sizeof again);
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 600, false, true, 5.0, &again),
                     IEMS_SAMPLES_OK);
    assert_memory_equal(&out, &again, sizeof out);
}

static void test_a2_q_sign_and_pf(void **state) {
    (void)state;
    iems_sample_cfg_t cfg = valid_cfg();
    iems_sample_raw_t raw[6];
    iems_strategy_host_tick_t out;
    fill_raw(raw, &cfg, NOW_MS);

    /* A2: p = -10 kW, q = -3 kvar, s = 10.44 kVA -> pf = -0.958. The formula
     * is pf = clamp(p / s), so the sign follows grid P; q keeps its own sign. */
    raw[0].value = -10000.0;
    raw[4].value = -30.0;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_close(out.p_grid_kw, -10.0);
    assert_close(out.grid_q_kvar, -3.0);
    assert_close(out.grid_s_kva, 10.44);
    assert_close(out.grid_pf, -10.0 / 10.44);

    /* Positive P with negative q stays positive: q does not flip the pf sign. */
    raw[0].value = 10000.0;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_close(out.grid_pf, 10.0 / 10.44);

    /* invert flips a wire value; scale 1.0 passes the value through. */
    fill_raw(raw, &cfg, NOW_MS);
    cfg.grid_reactive_power.invert = true;
    cfg.grid_reactive_power.scale = 1.0;
    raw[4].value = 3.0;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_close(out.grid_q_kvar, -3.0);
}

/* p/s above 1 is clamped both ways; s <= 0 gives pf 0 instead of a division. */
static void test_a2_pf_clamp_and_zero_s(void **state) {
    (void)state;
    const iems_sample_cfg_t cfg = valid_cfg();
    iems_sample_raw_t raw[6];
    iems_strategy_host_tick_t out;
    fill_raw(raw, &cfg, NOW_MS);

    raw[0].value = 12000.0; /* 12 kW over 10.44 kVA -> clamped to 1 */
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_close(out.grid_pf, 1.0);

    raw[0].value = -12000.0;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_close(out.grid_pf, -1.0);

    /* A3: s = 0 is not a division by zero. */
    raw[0].value = 10000.0;
    raw[5].value = 0.0;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_close(out.grid_s_kva, 0.0);
    assert_close(out.grid_pf, 0.0);
    assert_close(out.grid_q_kvar, 3.0);

    /* Negative s from an inverted channel is not a valid magnitude: pf 0. */
    raw[5].value = 104.4;
    iems_sample_cfg_t inverted = cfg;
    inverted.grid_apparent_power.invert = true;
    assert_int_equal(iems_samples_build(&inverted, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_close(out.grid_s_kva, -10.44);
    assert_close(out.grid_pf, 0.0);
}

static void expect_invalid(const iems_sample_cfg_t *cfg, const iems_sample_raw_t raw[6],
                           uint64_t now_ms, uint16_t minute_of_day, double p_ev_kw) {
    iems_strategy_host_tick_t out;
    iems_strategy_host_tick_t before;
    memset(&out, OUT_FILL, sizeof out);
    before = out;
    assert_int_equal(iems_samples_build(cfg, raw, now_ms, minute_of_day, true, false, p_ev_kw, &out),
                     IEMS_SAMPLES_INVALID);
    assert_memory_equal(&out, &before, sizeof out);
}

static void test_a4_validation_matrix(void **state) {
    (void)state;
    const iems_sample_cfg_t base = valid_cfg();
    iems_sample_raw_t raw[6];
    iems_sample_raw_t r[6];
    iems_sample_cfg_t cfg;
    fill_raw(raw, &base, NOW_MS);

    memcpy(r, raw, sizeof r);
    r[0].rc = -1;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    memcpy(r, raw, sizeof r);
    r[0].type = (uint8_t)PIPEMSG_TYPE_REF;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    memcpy(r, raw, sizeof r);
    r[0].tag_id = TAG_PV;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    for (size_t i = 0; i < 6u; ++i) {
        memcpy(r, raw, sizeof r);
        r[i].quality = 1;
        expect_invalid(&base, r, NOW_MS, 600, 5.0);
    }

    /* A4: a stale q or s sample fails the whole beat, no fabricated zero. */
    for (size_t i = 4; i < 6u; ++i) {
        memcpy(r, raw, sizeof r);
        r[i].ts_ms = NOW_MS - MAX_AGE_MS - 1u;
        expect_invalid(&base, r, NOW_MS, 600, 5.0);
    }

    memcpy(r, raw, sizeof r);
    r[0].ts_ms = 0;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    memcpy(r, raw, sizeof r);
    r[0].ts_ms = NOW_MS + 1u;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    memcpy(r, raw, sizeof r);
    r[0].ts_ms = NOW_MS - MAX_AGE_MS - 1u;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    memcpy(r, raw, sizeof r);
    r[0].value = NAN;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    memcpy(r, raw, sizeof r);
    r[0].value = INFINITY;
    expect_invalid(&base, r, NOW_MS, 600, 5.0);

    expect_invalid(&base, raw, NOW_MS, 600, -1.0);
    expect_invalid(&base, raw, NOW_MS, 600, NAN);
    expect_invalid(&base, raw, NOW_MS, 600, INFINITY);

    cfg = base;
    cfg.max_age_ms = 0;
    expect_invalid(&cfg, raw, NOW_MS, 600, 5.0);

    cfg = base;
    cfg.battery_soc.tag_id = 0;
    expect_invalid(&cfg, raw, NOW_MS, 600, 5.0);

    cfg = base;
    cfg.grid_reactive_power.tag_id = 0;
    expect_invalid(&cfg, raw, NOW_MS, 600, 5.0);

    cfg = base;
    cfg.grid_apparent_power.tag_id = 0;
    expect_invalid(&cfg, raw, NOW_MS, 600, 5.0);

    expect_invalid(&base, raw, 0, 600, 5.0);
    expect_invalid(&base, raw, NOW_MS, 1440, 5.0);

    iems_strategy_host_tick_t out;
    iems_strategy_host_tick_t before;
    memset(&out, OUT_FILL, sizeof out);
    before = out;
    assert_int_equal(iems_samples_build(NULL, raw, NOW_MS, 600, true, false, 5.0, &out),
                     IEMS_SAMPLES_INVALID);
    assert_memory_equal(&out, &before, sizeof out);
    assert_int_equal(iems_samples_build(&base, NULL, NOW_MS, 600, true, false, 5.0, &out),
                     IEMS_SAMPLES_INVALID);
    assert_memory_equal(&out, &before, sizeof out);
    assert_int_equal(iems_samples_build(&base, raw, NOW_MS, 600, true, false, 5.0, NULL),
                     IEMS_SAMPLES_INVALID);
}

static void test_a4_boundaries(void **state) {
    (void)state;
    const iems_sample_cfg_t cfg = valid_cfg();
    iems_sample_raw_t raw[6];
    iems_strategy_host_tick_t out;

    fill_raw(raw, &cfg, NOW_MS);
    for (size_t i = 0; i < 6u; ++i) raw[i].ts_ms = NOW_MS - MAX_AGE_MS;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 1439, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_true(out.minute_of_day == 1439);

    fill_raw(raw, &cfg, NOW_MS);
    for (size_t i = 0; i < 6u; ++i) raw[i].ts_ms = NOW_MS;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 0, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);

    fill_raw(raw, &cfg, NOW_MS);
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, UINT16_MAX, true, true, 0.0, &out),
                     IEMS_SAMPLES_OK);
    assert_true(out.minute_of_day == UINT16_MAX);
}

static void test_a5_negative_load(void **state) {
    (void)state;
    const iems_sample_cfg_t cfg = valid_cfg();
    iems_sample_raw_t raw[6];
    iems_strategy_host_tick_t out;
    fill_raw(raw, &cfg, NOW_MS);
    raw[0].value = -200000.0; /* -200 kW backfeed */
    raw[1].value = 10000.0;   /* 10 kW pv */
    raw[2].value = -5.0;      /* -5 kW battery */
    raw[3].value = 40.0;
    assert_int_equal(iems_samples_build(&cfg, raw, NOW_MS, 600, true, true, 2.0, &out),
                     IEMS_SAMPLES_OK);
    assert_tick_fields(&out, NOW_MS, 600, -200.0, 10.0, -197.0, 2.0, 40.0, 3.0, 10.44, -1.0, true,
                       true);
}

typedef struct {
    int calls;
    int fail_at;
    uint32_t tags[6];
    iems_sample_raw_t samples[6];
} fake_port_t;

static int fake_read(void *ctx, uint32_t tag_id, iems_sample_raw_t *out) {
    fake_port_t *fake = ctx;
    const int index = fake->calls;
    assert_true(index < 6);
    fake->tags[index] = tag_id;
    fake->calls = index + 1;
    if (index == fake->fail_at) return -7;
    *out = fake->samples[index];
    return 0;
}

static void test_a6_read_port(void **state) {
    (void)state;
    const iems_sample_cfg_t cfg = valid_cfg();
    iems_sample_raw_t expected[6];
    fill_raw(expected, &cfg, NOW_MS);

    fake_port_t fake;
    memset(&fake, 0, sizeof fake);
    fake.fail_at = -1;
    memcpy(fake.samples, expected, sizeof expected);
    iems_sample_read_port_t port = {.read = fake_read, .ctx = &fake};
    iems_sample_raw_t got[6];

    assert_int_equal(iems_samples_read(&port, &cfg, got), IEMS_SAMPLES_OK);
    assert_int_equal(fake.calls, 6);
    assert_true(fake.tags[0] == TAG_GRID);
    assert_true(fake.tags[1] == TAG_PV);
    assert_true(fake.tags[2] == TAG_BATTERY_POWER);
    assert_true(fake.tags[3] == TAG_BATTERY_SOC);
    assert_true(fake.tags[4] == TAG_GRID_Q);
    assert_true(fake.tags[5] == TAG_GRID_S);
    assert_memory_equal(got, expected, sizeof expected);

    iems_strategy_host_tick_t tick;
    assert_int_equal(iems_samples_build(&cfg, got, NOW_MS, 600, false, true, 5.0, &tick),
                     IEMS_SAMPLES_OK);
    assert_close(tick.p_load_kw, 65.0);
    assert_close(tick.grid_q_kvar, 3.0);
    assert_close(tick.grid_pf, 10.0 / 10.44);

    fake.calls = 0;
    fake.fail_at = 1;
    memset(got, 0, sizeof got);
    assert_int_equal(iems_samples_read(&port, &cfg, got), IEMS_SAMPLES_INVALID);
    assert_int_equal(fake.calls, 2);
    assert_int_equal(got[1].rc, -7);

    /* A failed q read stops before s. */
    fake.calls = 0;
    fake.fail_at = 4;
    memset(got, 0, sizeof got);
    assert_int_equal(iems_samples_read(&port, &cfg, got), IEMS_SAMPLES_INVALID);
    assert_int_equal(fake.calls, 5);
    assert_int_equal(got[4].rc, -7);

    assert_int_equal(iems_samples_read(NULL, &cfg, got), IEMS_SAMPLES_INVALID);
    assert_int_equal(iems_samples_read(&port, NULL, got), IEMS_SAMPLES_INVALID);
    assert_int_equal(iems_samples_read(&port, &cfg, NULL), IEMS_SAMPLES_INVALID);
    const iems_sample_read_port_t no_read = {.read = NULL, .ctx = &fake};
    assert_int_equal(iems_samples_read(&no_read, &cfg, got), IEMS_SAMPLES_INVALID);
}

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static uint64_t rnd64(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

static double rnd_range(double lo, double hi) {
    return lo + (hi - lo) * (double)(rnd64() >> 11) / 9007199254740992.0;
}

static double scaled_ref(const iems_sample_channel_t *ch, double value) {
    return (ch->invert ? -1.0 : 1.0) * value * ch->scale;
}

static bool ref_channel_ok(const iems_sample_channel_t *ch, const iems_sample_raw_t *raw,
                           uint64_t now_ms, uint64_t max_age_ms) {
    return ch->tag_id != 0u && raw->rc == 0 && raw->type == (uint8_t)PIPEMSG_TYPE_SCALAR &&
           raw->tag_id == ch->tag_id && raw->quality == 0u && raw->ts_ms != 0u &&
           raw->ts_ms <= now_ms && now_ms - raw->ts_ms <= max_age_ms && isfinite(raw->value);
}

static bool ref_ok(const iems_sample_cfg_t *cfg, const iems_sample_raw_t raw[6], uint64_t now_ms,
                   uint16_t minute_of_day, double p_ev_kw) {
    if (now_ms == 0u || (minute_of_day > 1439u && minute_of_day != UINT16_MAX) ||
        cfg->max_age_ms == 0u) {
        return false;
    }
    if (!isfinite(p_ev_kw) || p_ev_kw < 0.0) return false;
    return ref_channel_ok(&cfg->grid_power, &raw[0], now_ms, cfg->max_age_ms) &&
           ref_channel_ok(&cfg->pv_power, &raw[1], now_ms, cfg->max_age_ms) &&
           ref_channel_ok(&cfg->battery_power, &raw[2], now_ms, cfg->max_age_ms) &&
           ref_channel_ok(&cfg->battery_soc, &raw[3], now_ms, cfg->max_age_ms) &&
           ref_channel_ok(&cfg->grid_reactive_power, &raw[4], now_ms, cfg->max_age_ms) &&
           ref_channel_ok(&cfg->grid_apparent_power, &raw[5], now_ms, cfg->max_age_ms);
}

static void test_a7_property(void **state) {
    (void)state;
    for (int iter = 0; iter < 10000; ++iter) {
        iems_sample_cfg_t cfg;
        memset(&cfg, 0, sizeof cfg);
        const uint32_t tags[6] = {TAG_GRID, TAG_PV,        TAG_BATTERY_POWER,
                                  TAG_BATTERY_SOC, TAG_GRID_Q, TAG_GRID_S};
        iems_sample_channel_t *channels[6] = {&cfg.grid_power,           &cfg.pv_power,
                                              &cfg.battery_power,        &cfg.battery_soc,
                                              &cfg.grid_reactive_power, &cfg.grid_apparent_power};
        for (int c = 0; c < 6; ++c) {
            switch (rnd64() % 8u) {
                case 0:
                    channels[c]->tag_id = 0u;
                    break;
                case 1:
                    channels[c]->tag_id = tags[c] + 1u;
                    break;
                default:
                    channels[c]->tag_id = tags[c];
                    break;
            }
            channels[c]->invert = (rnd64() & 1u) != 0u;
            channels[c]->scale = (rnd64() % 4u == 0u) ? 1.0 : 0.001;
        }
        cfg.max_age_ms = (rnd64() % 16u == 0u) ? 0u : 1u + rnd64() % 5000u;
        const uint64_t now_ms = (rnd64() % 32u == 0u) ? 0u : 1u + rnd64() % 10000000u;

        iems_sample_raw_t raw[6];
        memset(raw, 0, sizeof raw);
        for (int c = 0; c < 6; ++c) {
            raw[c].rc = (rnd64() % 8u == 0u) ? (int32_t)(rnd64() % 5u) + 1 : 0;
            raw[c].type = (uint8_t)((rnd64() % 8u == 0u) ? PIPEMSG_TYPE_REF : PIPEMSG_TYPE_SCALAR);
            raw[c].tag_id = (rnd64() % 8u == 0u) ? channels[c]->tag_id + 1u : channels[c]->tag_id;
            raw[c].quality = (uint8_t)((rnd64() % 8u == 0u) ? 1u : 0u);
            switch (rnd64() % 10u) {
                case 0:
                    raw[c].ts_ms = 0;
                    break;
                case 1:
                    raw[c].ts_ms = now_ms + 1u + rnd64() % 1000u;
                    break;
                case 2:
                    raw[c].ts_ms = now_ms > cfg.max_age_ms + 1u ? now_ms - cfg.max_age_ms - 1u : 0u;
                    break;
                default: {
                    const uint64_t span = rnd64() % (cfg.max_age_ms + 2u);
                    raw[c].ts_ms = now_ms > span ? now_ms - span : 0u;
                    break;
                }
            }
            switch (rnd64() % 16u) {
                case 0:
                    raw[c].value = NAN;
                    break;
                case 1:
                    raw[c].value = INFINITY;
                    break;
                case 2:
                    raw[c].value = -INFINITY;
                    break;
                default:
                    raw[c].value = rnd_range(-1.0e6, 1.0e6);
                    break;
            }
        }

        double p_ev_kw;
        switch (rnd64() % 16u) {
            case 0:
                p_ev_kw = -rnd_range(0.0, 10.0) - 1.0;
                break;
            case 1:
                p_ev_kw = NAN;
                break;
            case 2:
                p_ev_kw = INFINITY;
                break;
            default:
                p_ev_kw = rnd_range(0.0, 100.0);
                break;
        }
        uint16_t minute_of_day;
        switch (rnd64() % 16u) {
            case 0:
                minute_of_day = UINT16_MAX;
                break;
            case 1:
                minute_of_day = (uint16_t)(1440u + rnd64() % 1000u);
                break;
            default:
                minute_of_day = (uint16_t)(rnd64() % 1440u);
                break;
        }
        const bool all_online = (rnd64() & 1u) != 0u;
        const bool any_pcs_online = (rnd64() & 1u) != 0u;

        iems_strategy_host_tick_t out;
        iems_strategy_host_tick_t before;
        memset(&out, OUT_FILL, sizeof out);
        before = out;
        const bool want_ok = ref_ok(&cfg, raw, now_ms, minute_of_day, p_ev_kw);
        const iems_samples_status_t got =
            iems_samples_build(&cfg, raw, now_ms, minute_of_day, all_online, any_pcs_online, p_ev_kw,
                               &out);
        assert_int_equal(got, want_ok ? IEMS_SAMPLES_OK : IEMS_SAMPLES_INVALID);
        if (!want_ok) {
            assert_memory_equal(&out, &before, sizeof out);
            continue;
        }
        const double grid_kw = scaled_ref(&cfg.grid_power, raw[0].value);
        const double pv_kw = scaled_ref(&cfg.pv_power, raw[1].value);
        const double battery_kw = scaled_ref(&cfg.battery_power, raw[2].value);
        const double q_kvar = scaled_ref(&cfg.grid_reactive_power, raw[4].value);
        const double s_kva = scaled_ref(&cfg.grid_apparent_power, raw[5].value);
        const double grid_pf = s_kva > 0.0 ? clamp_ref(grid_kw / s_kva) : 0.0;
        assert_tick_fields(&out, now_ms, minute_of_day, grid_kw, pv_kw,
                           grid_kw + pv_kw + battery_kw - p_ev_kw, p_ev_kw,
                           scaled_ref(&cfg.battery_soc, raw[3].value), q_kvar, s_kva, grid_pf,
                           all_online, any_pcs_online);
    }
}

/* A8: reactive availability = sum sqrt(p_max^2 - |p|^2) over online rows
 * (v3 strategy_pf_ctrl.c:252-291). Hand calculation: 100 kW at 60 kW gives
 * sqrt(100^2 - 60^2) = 80 kvar; 50 kW at 50 kW gives 0; the offline row adds
 * nothing. p_cur is |p|, so -60 kW has the same capacity. */
static void test_a8_reactive_q_availability(void **state) {
    (void)state;
    iems_pcs_reading_t pcs;
    memset(&pcs, 0, sizeof pcs);
    pcs.count = 3u;
    pcs.pcs[0] = (iems_pcs_snapshot_t){.pcs_id = 1u,
                                       .p_kw = 60.0,
                                       .p_max_kw = 100.0,
                                       .weight = 0.0, /* v3 default: 1.0 */
                                       .online = true,
                                       .ts_ms = 1u,
                                       .valid = true};
    pcs.pcs[1] = (iems_pcs_snapshot_t){.pcs_id = 2u,
                                       .p_kw = -50.0,
                                       .p_max_kw = 50.0,
                                       .online = true,
                                       .ts_ms = 1u,
                                       .valid = true};
    pcs.pcs[2] = (iems_pcs_snapshot_t){.pcs_id = 3u,
                                       .p_kw = 10.0,
                                       .p_max_kw = 100.0,
                                       .online = false,
                                       .ts_ms = 1u,
                                       .valid = true};

    iems_pf_alloc_unit_t units[IEMS_EV_INPUT_MAX_PCS];
    iems_pf_alloc_out_t out_units[IEMS_EV_INPUT_MAX_PCS];
    iems_strategy_host_tick_t tick;
    memset(&tick, 0, sizeof tick);
    memset(units, 0xA5, sizeof units);
    memset(out_units, 0xA5, sizeof out_units);

    assert_int_equal(iems_samples_add_reactive(&pcs, units, out_units, IEMS_EV_INPUT_MAX_PCS, &tick),
                     IEMS_SAMPLES_OK);
    assert_close(tick.q_avail_kvar, 80.0);
    assert_int_equal(tick.pf_unit_count, 3u);
    assert_ptr_equal(tick.pf_units, units);
    assert_ptr_equal(tick.pf_out_units, out_units);

    assert_true(units[0].eligible);
    assert_close(units[0].p_max_kw, 100.0);
    assert_close(units[0].p_cur_kw, 60.0);
    assert_close(units[0].weight, 1.0);
    assert_true(units[1].eligible);
    assert_close(units[1].p_cur_kw, 50.0); /* |−50| kW */
    assert_false(units[2].eligible);
    assert_close(units[2].p_max_kw, 0.0);
    assert_close(units[2].p_cur_kw, 0.0);
    assert_close(out_units[0].pct, 0.0);
    assert_close(out_units[0].actual_q, 0.0);

    /* Direction: the capacity depends on |P|, so charge and discharge at the
     * same magnitude yield the same kvar. */
    pcs.pcs[0].p_kw = -60.0;
    assert_int_equal(iems_samples_add_reactive(&pcs, units, out_units, IEMS_EV_INPUT_MAX_PCS, &tick),
                     IEMS_SAMPLES_OK);
    assert_close(tick.q_avail_kvar, 80.0);
}

/* A9: the derived units feed the PF allocator. 100@60 -> c=80 (weight 1),
 * 100@80 -> c=60 (weight 2), q_avail = 140. A 200 kvar request clips to 140;
 * w_c = 80 and 120, so q_i = 56 and 84; pct = 70.0 and 84/60*100 = 140 ->
 * the per-unit clamp is 100, leaving actual_q = 56 + 60 = 116. */
static void test_a9_reactive_units_feed_allocator(void **state) {
    (void)state;
    iems_pcs_reading_t pcs;
    memset(&pcs, 0, sizeof pcs);
    pcs.count = 2u;
    pcs.pcs[0] = (iems_pcs_snapshot_t){.pcs_id = 1u,
                                       .p_kw = 60.0,
                                       .p_max_kw = 100.0,
                                       .weight = 1.0,
                                       .online = true,
                                       .ts_ms = 1u,
                                       .valid = true};
    pcs.pcs[1] = (iems_pcs_snapshot_t){.pcs_id = 2u,
                                       .p_kw = 80.0,
                                       .p_max_kw = 100.0,
                                       .weight = 2.0,
                                       .online = true,
                                       .ts_ms = 1u,
                                       .valid = true};

    iems_pf_alloc_unit_t units[IEMS_EV_INPUT_MAX_PCS];
    iems_pf_alloc_out_t out_units[IEMS_EV_INPUT_MAX_PCS];
    iems_strategy_host_tick_t tick;
    memset(&tick, 0, sizeof tick);
    assert_int_equal(iems_samples_add_reactive(&pcs, units, out_units, IEMS_EV_INPUT_MAX_PCS, &tick),
                     IEMS_SAMPLES_OK);
    assert_close(tick.q_avail_kvar, 140.0);
    assert_close(units[1].weight, 2.0);

    iems_pf_alloc_result_t result;
    assert_int_equal(iems_pf_alloc_plan(units, tick.pf_unit_count, 200.0, tick.q_avail_kvar,
                                        out_units, &result),
                     IEMS_PF_ALLOC_OK);
    assert_true(result.clipped);
    assert_close(result.available_q, 140.0);
    assert_close(out_units[0].pct, 70.0);
    assert_close(out_units[1].pct, 100.0);
    assert_close(result.actual_q, 116.0);
    assert_close(result.max_abs_pct, 100.0);
    assert_int_equal(result.dispatch_ok, 2u);
}

/* A10: no roster keeps the fail-closed zeros; a malformed row is ineligible,
 * and v3's 50 kW fallback is not invented for a missing rating. */
static void test_a10_reactive_empty_and_bad_roster(void **state) {
    (void)state;
    iems_pf_alloc_unit_t units[1];
    iems_pf_alloc_out_t out_units[1];
    iems_strategy_host_tick_t tick;
    memset(&tick, 0, sizeof tick);
    tick.q_avail_kvar = 5.0;
    tick.pf_unit_count = 7u;
    assert_int_equal(iems_samples_add_reactive(NULL, units, out_units, 1u, &tick), IEMS_SAMPLES_OK);
    assert_close(tick.q_avail_kvar, 0.0);
    assert_int_equal(tick.pf_unit_count, 0u);
    assert_null(tick.pf_units);
    assert_null(tick.pf_out_units);

    iems_pcs_reading_t pcs;
    memset(&pcs, 0, sizeof pcs);
    pcs.count = 2u;
    tick.q_avail_kvar = 5.0;
    tick.pf_unit_count = 7u;
    assert_int_equal(iems_samples_add_reactive(&pcs, units, out_units, 1u, &tick),
                     IEMS_SAMPLES_INVALID);
    assert_close(tick.q_avail_kvar, 5.0);
    assert_int_equal(tick.pf_unit_count, 7u);
    assert_int_equal(iems_samples_add_reactive(&pcs, units, out_units, 1u, NULL),
                     IEMS_SAMPLES_INVALID);

    pcs.count = 1u;
    pcs.pcs[0] = (iems_pcs_snapshot_t){.pcs_id = 1u,
                                       .p_kw = NAN,
                                       .p_max_kw = 100.0,
                                       .online = true,
                                       .ts_ms = 1u,
                                       .valid = true};
    assert_int_equal(iems_samples_add_reactive(&pcs, units, out_units, 1u, &tick), IEMS_SAMPLES_OK);
    assert_close(tick.q_avail_kvar, 0.0);
    assert_false(units[0].eligible);

    pcs.pcs[0].p_kw = 10.0;
    pcs.pcs[0].p_max_kw = 0.0;
    assert_int_equal(iems_samples_add_reactive(&pcs, units, out_units, 1u, &tick), IEMS_SAMPLES_OK);
    assert_close(tick.q_avail_kvar, 0.0);
    assert_false(units[0].eligible);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_normal),
        cmocka_unit_test(test_a2_q_sign_and_pf),
        cmocka_unit_test(test_a2_pf_clamp_and_zero_s),
        cmocka_unit_test(test_a4_validation_matrix),
        cmocka_unit_test(test_a4_boundaries),
        cmocka_unit_test(test_a5_negative_load),
        cmocka_unit_test(test_a6_read_port),
        cmocka_unit_test(test_a7_property),
        cmocka_unit_test(test_a8_reactive_q_availability),
        cmocka_unit_test(test_a9_reactive_units_feed_allocator),
        cmocka_unit_test(test_a10_reactive_empty_and_bad_roster),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
