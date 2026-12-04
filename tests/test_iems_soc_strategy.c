/**
 * @file test_iems_soc_strategy.c
 * @brief Behavior tests for the iems_strategy_t SOC-keep adapter (P5-03b c5).
 *
 * Expected values come from the ticket five-column spec (业务规则 1-5, 不变量,
 * 验收判据 A0-A11) and iems_v3 strategy_sockeep.c:44,55-130, not from a run of
 * the implementation. Each tick prints SOC / thresholds / state / reason / P.
 *
 * A0 is the data-shape check, A1-A7 the worked vectors, A8 the 10k property
 * (singleton replay determinism), A11 the group-integration vector, and A4b /
 * A4c the zero-max and singleton rules.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_soc_strategy.h"

static iems_strategy_t g_soc_strategy_storage;
#include "iems_strategy_group.h"

#define EPS 1e-9
#define CHARGE_MAX_KW 20.0
#define MASK_P IEMS_STRAT_OUT_PCS_P
#define MASK_Q IEMS_STRAT_OUT_PCS_Q

typedef struct {
    bool enable;
    double active_soc;
    double inactive_soc;
    double charge_kw;
    uint16_t debounce_ms;
} soc_settings_t;

static iems_strategy_config_t make_cfg(soc_settings_t s) {
    iems_strategy_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.u.soc_keep.enable = s.enable;
    cfg.u.soc_keep.active_soc = s.active_soc;
    cfg.u.soc_keep.inactive_soc = s.inactive_soc;
    cfg.u.soc_keep.charge_kw = s.charge_kw;
    cfg.u.soc_keep.debounce_ms = s.debounce_ms;
    return cfg;
}

static iems_strategy_input_t make_in(uint64_t ts_ms, double soc_pct,
                                     const iems_strategy_config_t *cfg) {
    iems_strategy_input_t in;
    memset(&in, 0, sizeof in);
    in.clock.ts_ms = ts_ms;
    in.system.soc_pct = soc_pct;
    in.limits.pcs_charge_max_kw = CHARGE_MAX_KW;
    in.cfg = cfg;
    in.auto_mode = true;
    return in;
}

static const char *status_name(iems_soc_keep_status_t status) {
    switch (status) {
        case IEMS_SOC_KEEP_STATUS_INACTIVE:
            return "INACTIVE";
        case IEMS_SOC_KEEP_STATUS_PENDING_ON:
            return "PENDING_ON";
        case IEMS_SOC_KEEP_STATUS_ACTIVE:
            return "ACTIVE";
        case IEMS_SOC_KEEP_STATUS_PENDING_OFF:
            return "PENDING_OFF";
    }
    return "?";
}

static const char *result_name(iems_strategy_result_t result) {
    switch (result) {
        case IEMS_STRAT_OK:
            return "OK";
        case IEMS_STRAT_IDLE:
            return "IDLE";
        case IEMS_STRAT_STALE:
            return "STALE";
        case IEMS_STRAT_BAD_CONFIG:
            return "BAD_CONFIG";
        case IEMS_STRAT_INPUT_FAULT:
            return "INPUT_FAULT";
        case IEMS_STRAT_INTERNAL_FAULT:
            return "INTERNAL_FAULT";
    }
    return "?";
}

static iems_strategy_result_t tick_max(const char *tag, const iems_strategy_t *s,
                                       iems_soc_strategy_ctx_t *ctx, uint64_t ts_ms, double soc_pct,
                                       const iems_strategy_config_t *cfg, bool auto_mode,
                                       double max_kw, iems_strategy_output_t *out) {
    iems_strategy_input_t in = make_in(ts_ms, soc_pct, cfg);
    in.auto_mode = auto_mode;
    in.limits.pcs_charge_max_kw = max_kw;
    memset(out, 0, sizeof *out);
    iems_strategy_result_t rc = s->ops->step(s->self, &in, out);
    printf("%-5s ts=%5llu soc=%6.2f ", tag, (unsigned long long)ts_ms, soc_pct);
    if (cfg != NULL) {
        printf("active=%5.1f inactive=%5.1f charge=%5.1f max=%5.1f deb=%4u auto=%d ",
               cfg->u.soc_keep.active_soc, cfg->u.soc_keep.inactive_soc, cfg->u.soc_keep.charge_kw,
               max_kw, (unsigned)cfg->u.soc_keep.debounce_ms, (int)auto_mode);
    } else {
        printf("cfg=NULL max=%5.1f auto=%d ", max_kw, (int)auto_mode);
    }
    printf("-> rc=%s state=%s reason=%s mask=0x%02x p=%.3f\n", result_name(rc),
           status_name(ctx->state.status), out->reason != NULL ? out->reason : "(null)",
           (unsigned)out->setpoints.valid_mask, out->setpoints.pcs_p_kw);
    return rc;
}

static iems_strategy_result_t tick(const char *tag, const iems_strategy_t *s,
                                   iems_soc_strategy_ctx_t *ctx, uint64_t ts_ms, double soc_pct,
                                   const iems_strategy_config_t *cfg, bool auto_mode,
                                   iems_strategy_output_t *out) {
    return tick_max(tag, s, ctx, ts_ms, soc_pct, cfg, auto_mode, CHARGE_MAX_KW, out);
}

static void assert_idle(const iems_strategy_output_t *out, uint64_t ts_ms) {
    assert_int_equal(out->result, IEMS_STRAT_IDLE);
    assert_int_equal(out->setpoints.valid_mask, 0u);
    assert_string_equal(out->reason, "soc:idle");
    assert_true(out->setpoints.ts_ms == ts_ms);
}

static void assert_ok_p(const iems_strategy_output_t *out, double p_kw, uint64_t ts_ms,
                        const char *reason) {
    assert_int_equal(out->result, IEMS_STRAT_OK);
    assert_int_equal(out->setpoints.valid_mask, MASK_P);
    assert_float_equal(out->setpoints.pcs_p_kw, p_kw, EPS);
    assert_true(out->setpoints.ts_ms == ts_ms);
    assert_string_equal(out->reason, reason);
}

/* A0: the factory shape from ticket 业务规则 1. */
static void test_a0_descriptor(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    assert_non_null(s);
    assert_non_null(s->ops);
    assert_non_null(s->ops->step);
    assert_int_equal(s->kind, IEMS_STRAT_SOC_KEEP);
    assert_int_equal(s->role, IEMS_STRAT_ROLE_OVERRIDE);
    assert_int_equal(s->period_ms, 500u);
    assert_true(s->self == &ctx);
    assert_int_equal(ctx.strategy_type, IEMS_SOC_KEEP_STRATEGY_PERIOD_CTRL);
}

/* A1: soc=50, active=20, inactive=25 -> IDLE, no bits, static reason. */
static void test_a1_steady_idle(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_output_t out;

    assert_int_equal(tick("A1", s, &ctx, 1000u, 50.0, &cfg, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 1000u);
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_INACTIVE);
}

/* A2: enter at soc=19: PENDING_ON at once, 2999 ms still IDLE, 3000 ms ACTIVE
 * with P = -charge (10 kW). Hand calc: pending starts at 1000, 1000+2999=3999
 * is short, 1000+3000=4000 hits the >= delay switch. */
static void test_a2_enter_delay(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_output_t out;

    assert_int_equal(tick("A2", s, &ctx, 0u, 50.0, &cfg, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 0u);

    assert_int_equal(tick("A2", s, &ctx, 1000u, 19.0, &cfg, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 1000u);
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_PENDING_ON);

    assert_int_equal(tick("A2", s, &ctx, 3999u, 19.0, &cfg, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 3999u);
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_PENDING_ON);

    assert_int_equal(tick("A2", s, &ctx, 4000u, 19.0, &cfg, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 4000u, "soc:active-charge");
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_ACTIVE);
}

/* A3: soc=26 >= inactive 25 -> PENDING_OFF still charges P=-10; 2999 ms later
 * still PENDING_OFF; 3000 ms later INACTIVE and IDLE. */
static void test_a3_exit_delay_keeps_charging(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_output_t out;

    assert_int_equal(tick("A3", s, &ctx, 1000u, 19.0, &cfg, true, &out), IEMS_STRAT_IDLE);
    assert_int_equal(tick("A3", s, &ctx, 4000u, 19.0, &cfg, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 4000u, "soc:active-charge");

    assert_int_equal(tick("A3", s, &ctx, 5000u, 26.0, &cfg, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 5000u, "soc:pending-off");
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_PENDING_OFF);

    assert_int_equal(tick("A3", s, &ctx, 7999u, 26.0, &cfg, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 7999u, "soc:pending-off");

    assert_int_equal(tick("A3", s, &ctx, 8000u, 26.0, &cfg, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 8000u);
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_INACTIVE);
}

/* A4: charge 10 -> 12 while ACTIVE: first tick resets to init and re-times from
 * the new cfg (PENDING_ON, IDLE); the next tick at +3000 is ACTIVE with -12.
 * An unchanged cfg on the following tick keeps the state. */
static void test_a4_cfg_change_resets_state(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg10 = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_config_t cfg12 = make_cfg((soc_settings_t){true, 20.0, 25.0, 12.0, 3000u});
    iems_strategy_output_t out;

    assert_int_equal(tick("A4", s, &ctx, 0u, 19.0, &cfg10, true, &out), IEMS_STRAT_IDLE);
    assert_int_equal(tick("A4", s, &ctx, 3000u, 19.0, &cfg10, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 3000u, "soc:active-charge");

    assert_int_equal(tick("A4", s, &ctx, 4000u, 19.0, &cfg12, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 4000u);
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_PENDING_ON);

    assert_int_equal(tick("A4", s, &ctx, 7000u, 19.0, &cfg12, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -12.0, 7000u, "soc:active-charge");

    assert_int_equal(tick("A4", s, &ctx, 7001u, 19.0, &cfg12, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -12.0, 7001u, "soc:active-charge");
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_ACTIVE);
}

/* A4 user epoch vs per-tick limit sample: max_charge is sampled every tick, so
 * alternating 10/20 must not restart the 3000 ms pending timer. 61 ticks at
 * 50 ms reach 3000 ms and ACTIVE. */
static void test_a4_user_epoch_vs_limit_sample(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_output_t out;

    for (unsigned i = 0; i <= 60u; i++) {
        uint64_t ts_ms = (uint64_t)i * 50u;
        double max_kw = (i % 2u == 0u) ? 10.0 : 20.0;
        iems_strategy_result_t rc =
            tick_max("A4max", s, &ctx, ts_ms, 19.0, &cfg, true, max_kw, &out);
        if (ts_ms < 3000u) {
            assert_int_equal(rc, IEMS_STRAT_IDLE);
            assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_PENDING_ON);
        } else {
            assert_int_equal(rc, IEMS_STRAT_OK);
            assert_ok_p(&out, -10.0, ts_ms, "soc:active-charge");
        }
    }
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_ACTIVE);
}

/* A4b: max_charge <= 0 is a bad limit sample. BAD_CONFIG, no bits, and the
 * carried state is untouched, so a valid sample on the next tick resumes. */
static void test_a4b_zero_max_bad_config(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_output_t out;

    assert_int_equal(tick_max("A4b", s, &ctx, 0u, 19.0, &cfg, true, 10.0, &out), IEMS_STRAT_IDLE);
    assert_int_equal(tick_max("A4b", s, &ctx, 3000u, 19.0, &cfg, true, 10.0, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 3000u, "soc:active-charge");

    assert_int_equal(tick_max("A4b", s, &ctx, 4000u, 19.0, &cfg, true, 0.0, &out),
                     IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.result, IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0u);
    assert_string_equal(out.reason, "soc:bad-config");
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_ACTIVE);

    assert_int_equal(tick_max("A4b", s, &ctx, 4001u, 19.0, &cfg, true, 10.0, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 4001u, "soc:active-charge");
}

/* A4c: the descriptor is a process singleton. A second factory call returns
 * the same object and retargets self for every holder, so only one SOC-keep
 * instance may be live per process. */
static void test_a4c_singleton_descriptor(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx_a;
    iems_soc_strategy_ctx_t ctx_b;
    memset(&ctx_a, 0, sizeof ctx_a);
    memset(&ctx_b, 0, sizeof ctx_b);
    const iems_strategy_t *sa = iems_soc_strategy(&ctx_a, &g_soc_strategy_storage);
    assert_true(sa->self == &ctx_a);
    const iems_strategy_t *sb = iems_soc_strategy(&ctx_b, &g_soc_strategy_storage);
    assert_true(sa == sb);
    assert_true(sb->self == &ctx_b);
    assert_true(sa->self == &ctx_b);

    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_input_t in = make_in(1000u, 19.0, &cfg);
    iems_strategy_output_t out;
    memset(&out, 0, sizeof out);
    assert_int_equal(sa->ops->step(sa->self, &in, &out), IEMS_STRAT_IDLE);
    assert_int_equal(ctx_b.state.status, IEMS_SOC_KEEP_STATUS_PENDING_ON);
    assert_int_equal(ctx_a.state.status, IEMS_SOC_KEEP_STATUS_INACTIVE);
}

/* A5: debounce 0 maps to the v3 3000 ms default; debounce 500 is used as is;
 * charge > 5 uses charge, charge <= 5 uses max_charge (v3 line 65-72). */
static void test_a5_debounce_and_charge_mapping(void **state) {
    (void)state;
    iems_strategy_output_t out;

    iems_soc_strategy_ctx_t ctx0;
    memset(&ctx0, 0, sizeof ctx0);
    const iems_strategy_t *s0 = iems_soc_strategy(&ctx0, &g_soc_strategy_storage);
    iems_strategy_config_t cfg0 = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 0u});
    assert_int_equal(tick("A5", s0, &ctx0, 1000u, 19.0, &cfg0, true, &out), IEMS_STRAT_IDLE);
    assert_int_equal(tick("A5", s0, &ctx0, 3999u, 19.0, &cfg0, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 3999u);
    assert_int_equal(tick("A5", s0, &ctx0, 4000u, 19.0, &cfg0, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 4000u, "soc:active-charge");

    iems_soc_strategy_ctx_t ctx500;
    memset(&ctx500, 0, sizeof ctx500);
    const iems_strategy_t *s500 = iems_soc_strategy(&ctx500, &g_soc_strategy_storage);
    iems_strategy_config_t cfg500 = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 500u});
    assert_int_equal(tick("A5", s500, &ctx500, 1000u, 19.0, &cfg500, true, &out), IEMS_STRAT_IDLE);
    assert_int_equal(tick("A5", s500, &ctx500, 1499u, 19.0, &cfg500, true, &out), IEMS_STRAT_IDLE);
    assert_idle(&out, 1499u);
    assert_int_equal(tick("A5", s500, &ctx500, 1500u, 19.0, &cfg500, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -10.0, 1500u, "soc:active-charge");

    iems_soc_strategy_ctx_t ctx5;
    memset(&ctx5, 0, sizeof ctx5);
    const iems_strategy_t *s5 = iems_soc_strategy(&ctx5, &g_soc_strategy_storage);
    iems_strategy_config_t cfg5 = make_cfg((soc_settings_t){true, 20.0, 25.0, 5.0, 3000u});
    assert_int_equal(tick("A5", s5, &ctx5, 1000u, 19.0, &cfg5, true, &out), IEMS_STRAT_IDLE);
    assert_int_equal(tick("A5", s5, &ctx5, 4000u, 19.0, &cfg5, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -CHARGE_MAX_KW, 4000u, "soc:active-charge");

    iems_soc_strategy_ctx_t ctx6;
    memset(&ctx6, 0, sizeof ctx6);
    const iems_strategy_t *s6 = iems_soc_strategy(&ctx6, &g_soc_strategy_storage);
    iems_strategy_config_t cfg6 = make_cfg((soc_settings_t){true, 20.0, 25.0, 6.0, 3000u});
    assert_int_equal(tick("A5", s6, &ctx6, 1000u, 19.0, &cfg6, true, &out), IEMS_STRAT_IDLE);
    assert_int_equal(tick("A5", s6, &ctx6, 4000u, 19.0, &cfg6, true, &out), IEMS_STRAT_OK);
    assert_ok_p(&out, -6.0, 4000u, "soc:active-charge");
}

/* A6: enable=false, unsupported strategy type, auto_mode=false and bad cfg are
 * classified per 业务规则 2; NULL arguments are BAD_CONFIG. */
static void test_a6_classification_and_bad_config(void **state) {
    (void)state;
    iems_strategy_output_t out;

    iems_soc_strategy_ctx_t disabled_ctx;
    memset(&disabled_ctx, 0, sizeof disabled_ctx);
    const iems_strategy_t *disabled_s = iems_soc_strategy(&disabled_ctx, &g_soc_strategy_storage);
    iems_strategy_config_t disabled_cfg =
        make_cfg((soc_settings_t){false, 20.0, 25.0, 10.0, 3000u});
    assert_int_equal(tick("A6", disabled_s, &disabled_ctx, 1000u, 19.0, &disabled_cfg, true, &out),
                     IEMS_STRAT_IDLE);
    assert_idle(&out, 1000u);

    iems_soc_strategy_ctx_t unsupported_ctx;
    memset(&unsupported_ctx, 0, sizeof unsupported_ctx);
    unsupported_ctx.strategy_type = (iems_soc_keep_strategy_t)1;
    const iems_strategy_t *unsupported_s = iems_soc_strategy(&unsupported_ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    assert_int_equal(tick("A6", unsupported_s, &unsupported_ctx, 1000u, 19.0, &cfg, true, &out),
                     IEMS_STRAT_IDLE);
    assert_idle(&out, 1000u);

    iems_soc_strategy_ctx_t manual_ctx;
    memset(&manual_ctx, 0, sizeof manual_ctx);
    const iems_strategy_t *manual_s = iems_soc_strategy(&manual_ctx, &g_soc_strategy_storage);
    assert_int_equal(tick("A6", manual_s, &manual_ctx, 1000u, 19.0, &cfg, false, &out),
                     IEMS_STRAT_IDLE);
    assert_idle(&out, 1000u);

    iems_soc_strategy_ctx_t bad_ctx;
    memset(&bad_ctx, 0, sizeof bad_ctx);
    const iems_strategy_t *bad_s = iems_soc_strategy(&bad_ctx, &g_soc_strategy_storage);
    iems_strategy_config_t crossed = make_cfg((soc_settings_t){true, 30.0, 20.0, 10.0, 3000u});
    assert_int_equal(tick("A6", bad_s, &bad_ctx, 1000u, 19.0, &crossed, true, &out),
                     IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.result, IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0u);

    iems_strategy_config_t nan_cfg = make_cfg((soc_settings_t){true, NAN, 25.0, 10.0, 3000u});
    assert_int_equal(tick("A6", bad_s, &bad_ctx, 2000u, 19.0, &nan_cfg, true, &out),
                     IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0u);

    iems_strategy_input_t in = make_in(3000u, 19.0, &cfg);
    in.limits.pcs_charge_max_kw = -1.0;
    memset(&out, 0, sizeof out);
    assert_int_equal(bad_s->ops->step(bad_s->self, &in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0u);

    in = make_in(4000u, 19.0, NULL);
    memset(&out, 0, sizeof out);
    assert_int_equal(bad_s->ops->step(bad_s->self, &in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(out.setpoints.valid_mask, 0u);

    in = make_in(5000u, 19.0, &cfg);
    memset(&out, 0, sizeof out);
    assert_int_equal(bad_s->ops->step(NULL, &in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(bad_s->ops->step(bad_s->self, NULL, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(bad_s->ops->step(bad_s->self, &in, NULL), IEMS_STRAT_BAD_CONFIG);
}

/* A7: valid_mask can only ever contain PCS_P; a dirty output buffer cannot leak
 * Q/PV/PF/EV bits, and IDLE carries no bits at all. */
static void test_a7_only_p_bit(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *s = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    iems_strategy_output_t out;

    assert_int_equal(tick("A7", s, &ctx, 1000u, 19.0, &cfg, true, &out), IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0u);

    assert_int_equal(tick("A7", s, &ctx, 4000u, 19.0, &cfg, true, &out), IEMS_STRAT_OK);
    assert_int_equal(out.setpoints.valid_mask & ~(uint32_t)MASK_P, 0u);

    iems_soc_strategy_ctx_t idle_ctx;
    memset(&idle_ctx, 0, sizeof idle_ctx);
    const iems_strategy_t *idle_s = iems_soc_strategy(&idle_ctx, &g_soc_strategy_storage);
    iems_strategy_input_t in = make_in(5000u, 50.0, &cfg);
    memset(&out, 0xff, sizeof out);
    assert_int_equal(idle_s->ops->step(idle_s->self, &in, &out), IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0u);
}

typedef struct {
    uint32_t x;
} rng_t;

static uint32_t rng_next(rng_t *r) {
    r->x = r->x * 1664525u + 1013904223u;
    return r->x;
}

static double rng_unit(rng_t *r) {
    return (double)(rng_next(r) % 100001u) / 100000.0;
}

static double rng_range(rng_t *r, double lo, double hi) {
    return lo + (hi - lo) * rng_unit(r);
}

/* v3 strategy_sockeep.c:65-72: > 5 kW uses -fabs(charge), otherwise the max. */
static double expected_charge_kw(double charge_kw, double max_kw) {
    double power = charge_kw > 5.0 ? -fabs(charge_kw) : -max_kw;
    return power < 0.0 ? power : 0.0;
}

/* A8: 10k random ticks with a per-tick max sample and a user-cfg epoch. The
 * ticket invariants: OK => P bit only and p = -charge <= 0; IDLE => no bits;
 * BAD_CONFIG => no bits. The factory is a singleton, so the replay retargets
 * it to ctx_b before each step; identical inputs must yield identical
 * outputs. */
static void test_a8_property_10k(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx_a;
    iems_soc_strategy_ctx_t ctx_b;
    memset(&ctx_a, 0, sizeof ctx_a);
    memset(&ctx_b, 0, sizeof ctx_b);
    rng_t rng = {0x12345678u};
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});
    soc_settings_t settings = {true, 20.0, 25.0, 10.0, 3000u};
    uint64_t base_ts = 0;
    double soc_walk = 50.0;
    unsigned ok_count = 0;
    unsigned idle_count = 0;
    unsigned bad_count = 0;

    for (unsigned i = 0; i < 10000u; i++) {
        if (i % 211u == 0u) {
            static const uint16_t debounce_choices[5] = {0u, 250u, 500u, 3000u, 5000u};
            uint32_t flavor = rng_next(&rng) % 100u;
            double active = rng_range(&rng, 0.0, 85.0);
            settings.enable = rng_next(&rng) % 5u != 0u;
            settings.active_soc = active;
            settings.inactive_soc = fmin(active + rng_range(&rng, 1.0, 14.0), 100.0);
            settings.charge_kw = rng_range(&rng, -2.0, 20.0);
            settings.debounce_ms = debounce_choices[rng_next(&rng) % 5u];
            if (flavor < 6u) {
                settings.active_soc = NAN;
            } else if (flavor < 12u) {
                settings.inactive_soc = active - 1.0;
            }
            cfg = make_cfg(settings);
        }
        soc_walk += rng_range(&rng, -4.0, 4.0);
        if (soc_walk < 0.0) soc_walk = 0.0;
        if (soc_walk > 100.0) soc_walk = 100.0;
        if (rng_next(&rng) % 200u == 0u) soc_walk = rng_unit(&rng) * 100.0;
        double soc_pct = soc_walk;
        if (rng_next(&rng) % 50u == 0u) soc_pct = NAN;
        bool auto_mode = rng_next(&rng) % 20u != 0u;
        uint32_t type_flavor = rng_next(&rng) % 10u;
        iems_soc_keep_strategy_t strategy_type =
            (iems_soc_keep_strategy_t)(type_flavor < 8u ? (type_flavor % 2u == 0u ? 0 : 3) : 1);
        ctx_a.strategy_type = strategy_type;
        ctx_b.strategy_type = strategy_type;

        base_ts += 1u + rng_next(&rng) % 700u;
        uint64_t ts_ms = base_ts;
        if (base_ts > 5000u && rng_next(&rng) % 97u == 0u) {
            ts_ms = base_ts - rng_next(&rng) % 5000u;
        }
        const iems_strategy_config_t *cfg_ptr = rng_next(&rng) % 100u == 0u ? NULL : &cfg;
        double max_kw = rng_range(&rng, 0.5, 30.0);

        iems_strategy_input_t in = make_in(ts_ms, soc_pct, cfg_ptr);
        in.limits.pcs_charge_max_kw = max_kw;
        in.auto_mode = auto_mode;

        iems_strategy_output_t out_a;
        iems_strategy_output_t out_b;
        memset(&out_a, 0, sizeof out_a);
        memset(&out_b, 0, sizeof out_b);
        const iems_strategy_t *sa = iems_soc_strategy(&ctx_a, &g_soc_strategy_storage);
        iems_strategy_result_t rc_a = sa->ops->step(sa->self, &in, &out_a);
        const iems_strategy_t *sb = iems_soc_strategy(&ctx_b, &g_soc_strategy_storage);
        iems_strategy_result_t rc_b = sb->ops->step(sb->self, &in, &out_b);

        assert_int_equal(rc_a, rc_b);
        assert_int_equal(rc_a, out_a.result);
        assert_int_equal(out_a.result, out_b.result);
        assert_int_equal(out_a.setpoints.valid_mask, out_b.setpoints.valid_mask);
        assert_true(out_a.setpoints.pcs_p_kw == out_b.setpoints.pcs_p_kw);
        assert_true(out_a.setpoints.ts_ms == out_b.setpoints.ts_ms);
        assert_true(out_a.reason == out_b.reason);

        if (out_a.result == IEMS_STRAT_OK) {
            assert_int_equal(out_a.setpoints.valid_mask, MASK_P);
            assert_true(out_a.setpoints.pcs_p_kw <= 0.0);
            assert_float_equal(out_a.setpoints.pcs_p_kw,
                               expected_charge_kw(settings.charge_kw, max_kw), EPS);
            assert_true(out_a.setpoints.ts_ms == ts_ms);
            ok_count++;
        } else if (out_a.result == IEMS_STRAT_IDLE) {
            assert_int_equal(out_a.setpoints.valid_mask, 0u);
            assert_string_equal(out_a.reason, "soc:idle");
            idle_count++;
        } else {
            assert_int_equal(out_a.result, IEMS_STRAT_BAD_CONFIG);
            assert_int_equal(out_a.setpoints.valid_mask, 0u);
            assert_non_null(out_a.reason);
            bad_count++;
        }
    }
    printf("A8 property 10k: ok=%u idle=%u bad_config=%u counterexamples=0\n", ok_count, idle_count,
           bad_count);
    assert_true(ok_count > 0u);
    assert_true(idle_count > 0u);
    assert_true(bad_count > 0u);
}

typedef struct {
    int calls;
    iems_strategy_result_t rc;
    iems_strategy_output_t reply;
} fake_strategy_t;

static iems_strategy_result_t fake_step(void *self, const iems_strategy_input_t *in,
                                        iems_strategy_output_t *out) {
    fake_strategy_t *fake = self;
    (void)in;
    fake->calls++;
    *out = fake->reply;
    return fake->rc;
}

static const iems_strategy_ops_t FAKE_OPS = {.step = fake_step};

static iems_strategy_t fake_strategy(fake_strategy_t *fake, iems_strategy_kind_t kind,
                                     iems_strategy_role_t role) {
    iems_strategy_t s;
    memset(&s, 0, sizeof s);
    s.ops = &FAKE_OPS;
    s.kind = kind;
    s.role = role;
    s.self = fake;
    return s;
}

/* A11: the adapter fills the group SOC slot. While SOC is PENDING_ON the group
 * falls back to economic; once ACTIVE the SOC -charge overrides economic and
 * anti_reverse, the PF Q merge is unchanged, and the reason is the SOC one. */
static void test_a11_group_integration(void **state) {
    (void)state;
    iems_soc_strategy_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    const iems_strategy_t *soc = iems_soc_strategy(&ctx, &g_soc_strategy_storage);
    iems_strategy_config_t cfg = make_cfg((soc_settings_t){true, 20.0, 25.0, 10.0, 3000u});

    fake_strategy_t eco = {0};
    eco.rc = IEMS_STRAT_OK;
    eco.reply.result = IEMS_STRAT_OK;
    eco.reply.setpoints.valid_mask = MASK_P;
    eco.reply.setpoints.pcs_p_kw = 5.0;
    eco.reply.reason = "eco";
    iems_strategy_t eco_strategy = fake_strategy(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);

    fake_strategy_t anti = {0};
    anti.rc = IEMS_STRAT_OK;
    anti.reply.result = IEMS_STRAT_OK;
    anti.reply.setpoints.valid_mask = MASK_P;
    anti.reply.setpoints.pcs_p_kw = 4.0;
    anti.reply.reason = "anti";
    iems_strategy_t anti_strategy =
        fake_strategy(&anti, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);

    fake_strategy_t pf = {0};
    pf.rc = IEMS_STRAT_OK;
    pf.reply.result = IEMS_STRAT_OK;
    pf.reply.setpoints.valid_mask = MASK_Q;
    pf.reply.setpoints.pcs_q_kvar = -3.5;
    pf.reply.reason = "pf";
    iems_strategy_t pf_strategy = fake_strategy(&pf, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);

    iems_strategy_group_t group = {
        .soc_keep = soc, .economic = &eco_strategy, .anti_rev = &anti_strategy, .pf = &pf_strategy};

    iems_strategy_input_t in = make_in(1000u, 19.0, &cfg);
    iems_strategy_output_t final;
    iems_strategy_result_t rc = iems_strategy_group_step(&group, &in, &final);
    printf(
        "A11 ts=1000 econ_calls=%d anti_calls=%d pf_calls=%d rc=%s mask=0x%02x p=%.2f q=%.2f "
        "reason=%s\n",
        eco.calls, anti.calls, pf.calls, result_name(rc), (unsigned) final.setpoints.valid_mask,
        final.setpoints.pcs_p_kw, final.setpoints.pcs_q_kvar,
        final.reason != NULL ? final.reason : "(null)");
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(eco.calls, 1);
    assert_int_equal(anti.calls, 1);
    /* The fallback P is economic (5.0) enveloped by anti_reverse (4.0). */
    assert_float_equal(final.setpoints.pcs_p_kw, 4.0, EPS);
    assert_string_equal(final.reason, "anti");
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_PENDING_ON);

    in = make_in(4000u, 19.0, &cfg);
    rc = iems_strategy_group_step(&group, &in, &final);
    printf(
        "A11 ts=4000 econ_calls=%d anti_calls=%d pf_calls=%d rc=%s mask=0x%02x p=%.2f q=%.2f "
        "reason=%s\n",
        eco.calls, anti.calls, pf.calls, result_name(rc), (unsigned) final.setpoints.valid_mask,
        final.setpoints.pcs_p_kw, final.setpoints.pcs_q_kvar,
        final.reason != NULL ? final.reason : "(null)");
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(eco.calls, 1);
    assert_int_equal(anti.calls, 1);
    assert_int_equal(pf.calls, 2);
    assert_int_equal(final.setpoints.valid_mask & MASK_P, MASK_P);
    assert_float_equal(final.setpoints.pcs_p_kw, -10.0, EPS);
    assert_int_equal(final.setpoints.valid_mask & MASK_Q, MASK_Q);
    assert_float_equal(final.setpoints.pcs_q_kvar, -3.5, EPS);
    assert_true(final.setpoints.ts_ms == 4000u);
    assert_string_equal(final.reason, "soc:active-charge");
    assert_int_equal(ctx.state.status, IEMS_SOC_KEEP_STATUS_ACTIVE);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a0_descriptor),
        cmocka_unit_test(test_a1_steady_idle),
        cmocka_unit_test(test_a2_enter_delay),
        cmocka_unit_test(test_a3_exit_delay_keeps_charging),
        cmocka_unit_test(test_a4_cfg_change_resets_state),
        cmocka_unit_test(test_a4_user_epoch_vs_limit_sample),
        cmocka_unit_test(test_a4b_zero_max_bad_config),
        cmocka_unit_test(test_a4c_singleton_descriptor),
        cmocka_unit_test(test_a5_debounce_and_charge_mapping),
        cmocka_unit_test(test_a6_classification_and_bad_config),
        cmocka_unit_test(test_a7_only_p_bit),
        cmocka_unit_test(test_a8_property_10k),
        cmocka_unit_test(test_a11_group_integration),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
