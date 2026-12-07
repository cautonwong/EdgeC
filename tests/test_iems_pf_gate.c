/**
 * @file test_iems_pf_gate.c
 * @brief Behavior tests for the pure PF RUNNING gate (P5-03c slice).
 *
 * Expected values are derived from the ticket five-column spec and iems_v3
 * strategy_pf_ctrl.c:38,726-768, not from a run of the implementation:
 *
 *   1. in_band && !over_compensated && settled && landing_in_band
 *        -> TO_STANDBY, both timers 0
 *   2. hold window: hold_since != 0, hold_s > 0,
 *      now < hold_since || now - hold_since < hold_s -> HOLD, state untouched
 *   3. !settled && |q| > 0.1: seed settle_since = now when 0;
 *      now < settle_since || now - settle_since < settle_max
 *        -> WAIT_SETTLE, else PROCEED with settle_since kept
 *   4. settled || |q| <= 0.1 -> PROCEED, settle_since 0
 *   rollback (now < since) keeps the gate closed and both timers untouched
 *   BAD_CONFIG: bad cfg/in/settle_max/q -> state untouched
 *
 * Hand-computed boundaries:
 *   A3: hold_since 100, hold_s 3: 101-100=1 < 3 HOLD;
 *       103-100=3 < 3 false -> PROCEED with hold cleared
 *   A4: settle_since 100, settle_max 15: 114-100=14 < 15 WAIT_SETTLE;
 *       115-100=15 < 15 false -> PROCEED with settle_since still 100
 *   A5: |0.1| > 0.1 is false in IEEE double -> PROCEED with since 0
 *   A7: now 100 < since 200 -> negative elapsed -> HOLD / WAIT_SETTLE
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_pf_gate.h"

static const char *action_name(iems_pf_gate_action_t action) {
    switch (action) {
    case IEMS_PF_GATE_PROCEED: return "PROCEED";
    case IEMS_PF_GATE_HOLD: return "HOLD";
    case IEMS_PF_GATE_WAIT_SETTLE: return "WAIT_SETTLE";
    case IEMS_PF_GATE_TO_STANDBY: return "TO_STANDBY";
    case IEMS_PF_GATE_BAD_CONFIG: return "BAD_CONFIG";
    }
    return "UNKNOWN";
}

static iems_pf_gate_cfg_t base_cfg(void) {
    iems_pf_gate_cfg_t cfg = {
        .hold_s = 3,
        .settle_max_s = IEMS_PF_GATE_SETTLE_MAX_S,
    };
    return cfg;
}

static iems_pf_gate_state_t state_of(uint64_t hold_since, uint64_t settle_since) {
    iems_pf_gate_state_t st = {
        .hold_since_s = hold_since,
        .settle_since_s = settle_since,
    };
    return st;
}

static iems_pf_gate_input_t input_of(bool in_band, bool over_compensated, bool settled,
                                     bool landing_in_band, double q_cmd_model, uint64_t now_s) {
    iems_pf_gate_input_t in = {
        .in_band = in_band,
        .over_compensated = over_compensated,
        .settled = settled,
        .landing_in_band = landing_in_band,
        .q_cmd_model = q_cmd_model,
        .now_s = now_s,
    };
    return in;
}

static void print_actual(const iems_pf_gate_cfg_t *cfg, const iems_pf_gate_state_t *state,
                         const iems_pf_gate_input_t *in, const iems_pf_gate_decision_t *d) {
    if (cfg) {
        printf("cfg={hold_s=%" PRIu64 ",settle_max_s=%" PRIu64 "} ", cfg->hold_s,
               cfg->settle_max_s);
    } else {
        printf("cfg=NULL ");
    }
    if (state) {
        printf("state={hold_since=%" PRIu64 ",settle_since=%" PRIu64 "} ", state->hold_since_s,
               state->settle_since_s);
    } else {
        printf("state=NULL ");
    }
    if (in) {
        printf("in={in_band=%d,over=%d,settled=%d,landing=%d,q=%.17g,now=%" PRIu64 "} ",
               (int)in->in_band, (int)in->over_compensated, (int)in->settled,
               (int)in->landing_in_band, in->q_cmd_model, in->now_s);
    } else {
        printf("in=NULL ");
    }
    printf("-> action=%s next={hold_since=%" PRIu64 ",settle_since=%" PRIu64 "}",
           action_name(d->action), d->next_state.hold_since_s, d->next_state.settle_since_s);
}

static iems_pf_gate_decision_t expect_step(const char *tag, const iems_pf_gate_cfg_t *cfg,
                                           const iems_pf_gate_state_t *state,
                                           const iems_pf_gate_input_t *in,
                                           iems_pf_gate_action_t want_action, uint64_t want_hold,
                                           uint64_t want_settle) {
    iems_pf_gate_decision_t d = iems_pf_gate_step(cfg, state, in);
    printf("[%s] ", tag);
    print_actual(cfg, state, in, &d);
    printf(" | expect action=%s next={hold_since=%" PRIu64 ",settle_since=%" PRIu64 "}\n",
           action_name(want_action), want_hold, want_settle);
    assert_int_equal(d.action, want_action);
    assert_int_equal(d.next_state.hold_since_s, want_hold);
    assert_int_equal(d.next_state.settle_since_s, want_settle);
    return d;
}

/* A1: four conditions -> TO_STANDBY, both timers cleared (v3 :734-741).
 * Each single false condition alone must not reach TO_STANDBY. */
static void test_convergence_exit(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    iems_pf_gate_state_t st = state_of(50, 60);
    iems_pf_gate_input_t in = input_of(true, false, true, true, 5.0, 100);
    expect_step("A1-all-true", &cfg, &st, &in, IEMS_PF_GATE_TO_STANDBY, 0, 0);

    const struct {
        bool in_band, over, settled, landing;
        double q;
        const char *why;
    } cases[] = {
        {false, false, true, true, 5.0, "A1-in-band-false"},
        {true, true, true, true, 5.0, "A1-over-true"},
        {true, false, false, true, 0.0, "A1-settled-false"},
        {true, false, true, false, 5.0, "A1-landing-false"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_pf_gate_state_t zero = state_of(0, 0);
        iems_pf_gate_input_t x =
            input_of(cases[i].in_band, cases[i].over, cases[i].settled, cases[i].landing,
                     cases[i].q, 100);
        expect_step(cases[i].why, &cfg, &zero, &x, IEMS_PF_GATE_PROCEED, 0, 0);
    }
}

/* A2: over-compensation blocks TO_STANDBY; the hold and settle gates still
 * run (v3 :727-729 comment). */
static void test_over_compensated_blocks_standby(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    iems_pf_gate_state_t zero = state_of(0, 0);
    iems_pf_gate_input_t in = input_of(true, true, true, true, 5.0, 100);
    expect_step("A2-settled", &cfg, &zero, &in, IEMS_PF_GATE_PROCEED, 0, 0);

    in = input_of(true, true, false, true, 5.0, 100);
    expect_step("A2-unsettled", &cfg, &zero, &in, IEMS_PF_GATE_WAIT_SETTLE, 0, 100);

    iems_pf_gate_state_t hold = state_of(100, 0);
    in = input_of(true, true, true, true, 5.0, 101);
    expect_step("A2-hold", &cfg, &hold, &in, IEMS_PF_GATE_HOLD, 100, 0);
}

/* A3: hold window is strict. hold_since 100, hold_s 3. */
static void test_hold_boundary(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    iems_pf_gate_state_t hold = state_of(100, 0);
    iems_pf_gate_input_t in = input_of(false, false, true, false, 0.0, 100);
    expect_step("A3-elapsed-0", &cfg, &hold, &in, IEMS_PF_GATE_HOLD, 100, 0);
    in.now_s = 101;
    expect_step("A3-elapsed-1", &cfg, &hold, &in, IEMS_PF_GATE_HOLD, 100, 0);
    in.now_s = 102;
    expect_step("A3-elapsed-2", &cfg, &hold, &in, IEMS_PF_GATE_HOLD, 100, 0);
    in.now_s = 103;
    expect_step("A3-elapsed-3", &cfg, &hold, &in, IEMS_PF_GATE_PROCEED, 0, 0);

    /* An open hold window wins over the settle gate (v3 order :749 before :757). */
    in = input_of(false, false, false, false, 5.0, 102);
    expect_step("A3-hold-over-settle", &cfg, &hold, &in, IEMS_PF_GATE_HOLD, 100, 0);
}

/* A4: settle gate; 15 s strict cap, timeout keeps settle_since. */
static void test_settle_boundary(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    cfg.settle_max_s = 15; /* ticket boundary, literal */
    iems_pf_gate_state_t st = state_of(0, 0);
    iems_pf_gate_input_t in = input_of(false, false, false, false, 5.0, 100);
    iems_pf_gate_decision_t d =
        expect_step("A4-seed", &cfg, &st, &in, IEMS_PF_GATE_WAIT_SETTLE, 0, 100);

    st = d.next_state;
    in.now_s = 114;
    d = expect_step("A4-elapsed-14", &cfg, &st, &in, IEMS_PF_GATE_WAIT_SETTLE, 0, 100);
    in.now_s = 115;
    d = expect_step("A4-elapsed-15", &cfg, &st, &in, IEMS_PF_GATE_PROCEED, 0, 100);

    /* The timeout did not refresh settle_since (still 100). */
    st = d.next_state;
    in.now_s = 116;
    expect_step("A4-after-timeout", &cfg, &st, &in, IEMS_PF_GATE_PROCEED, 0, 100);
    in.now_s = 100;
    expect_step("A4-elapsed-0", &cfg, &st, &in, IEMS_PF_GATE_WAIT_SETTLE, 0, 100);
}

/* A5: first dispatch |q| <= 0.1 skips the settle gate; exactly 0.1 skips. */
static void test_first_tick_skip(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    iems_pf_gate_state_t zero = state_of(0, 0);
    iems_pf_gate_input_t in = input_of(false, false, false, false, 0.1, 100);
    expect_step("A5-q-0.1", &cfg, &zero, &in, IEMS_PF_GATE_PROCEED, 0, 0);
    in.q_cmd_model = -0.1;
    expect_step("A5-q--0.1", &cfg, &zero, &in, IEMS_PF_GATE_PROCEED, 0, 0);
    in.q_cmd_model = nextafter(0.1, 1.0);
    expect_step("A5-q-nextafter-0.1", &cfg, &zero, &in, IEMS_PF_GATE_WAIT_SETTLE, 0, 100);
    in.q_cmd_model = 0.11;
    expect_step("A5-q-0.11", &cfg, &zero, &in, IEMS_PF_GATE_WAIT_SETTLE, 0, 100);
}

/* A6: settle or |q| <= 0.1 clears settle_since. */
static void test_settle_cleared(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    iems_pf_gate_state_t st = state_of(0, 100);
    iems_pf_gate_input_t in = input_of(false, false, true, false, 5.0, 100);
    expect_step("A6-settled", &cfg, &st, &in, IEMS_PF_GATE_PROCEED, 0, 0);
    in = input_of(false, false, false, false, 0.0, 100);
    expect_step("A6-q-small", &cfg, &st, &in, IEMS_PF_GATE_PROCEED, 0, 0);
}

/* A7: clock rollback; signed time_t keeps the gate closed, timers untouched. */
static void test_clock_rollback(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    iems_pf_gate_state_t st = state_of(200, 0);
    iems_pf_gate_input_t in = input_of(false, false, true, false, 0.0, 100);
    expect_step("A7-hold-rollback", &cfg, &st, &in, IEMS_PF_GATE_HOLD, 200, 0);

    st = state_of(0, 200);
    in = input_of(false, false, false, false, 5.0, 100);
    expect_step("A7-settle-rollback", &cfg, &st, &in, IEMS_PF_GATE_WAIT_SETTLE, 0, 200);

    st = state_of(200, 200);
    in = input_of(false, false, false, false, 5.0, 100);
    expect_step("A7-both-rollback", &cfg, &st, &in, IEMS_PF_GATE_HOLD, 200, 200);

    /* hold_s == 0 disables the hold gate entirely (ticket rule 6). */
    iems_pf_gate_cfg_t no_hold = base_cfg();
    no_hold.hold_s = 0;
    st = state_of(200, 0);
    in = input_of(false, false, true, false, 0.0, 100);
    expect_step("A7-hold-0-rollback", &no_hold, &st, &in, IEMS_PF_GATE_PROCEED, 0, 0);
}

/* A8: BAD_CONFIG leaves the state untouched; NULL state reads as zero. */
static void test_bad_config(void **state) {
    (void)state;
    iems_pf_gate_cfg_t cfg = base_cfg();
    iems_pf_gate_state_t st = state_of(100, 100);
    iems_pf_gate_input_t ok = input_of(true, false, true, true, 5.0, 100);
    expect_step("A8-cfg-null", NULL, &st, &ok, IEMS_PF_GATE_BAD_CONFIG, 100, 100);
    expect_step("A8-in-null", &cfg, &st, NULL, IEMS_PF_GATE_BAD_CONFIG, 100, 100);

    iems_pf_gate_cfg_t bad = base_cfg();
    bad.settle_max_s = 0;
    expect_step("A8-settle-max-0", &bad, &st, &ok, IEMS_PF_GATE_BAD_CONFIG, 100, 100);

    iems_pf_gate_input_t nan_in = input_of(true, false, true, true, NAN, 100);
    expect_step("A8-q-nan", &cfg, &st, &nan_in, IEMS_PF_GATE_BAD_CONFIG, 100, 100);
    nan_in.q_cmd_model = INFINITY;
    expect_step("A8-q-inf", &cfg, &st, &nan_in, IEMS_PF_GATE_BAD_CONFIG, 100, 100);
    nan_in.q_cmd_model = -INFINITY;
    expect_step("A8-q-ninf", &cfg, &st, &nan_in, IEMS_PF_GATE_BAD_CONFIG, 100, 100);
    expect_step("A8-all-null", NULL, NULL, NULL, IEMS_PF_GATE_BAD_CONFIG, 0, 0);

    iems_pf_gate_input_t wait_in = input_of(false, false, false, false, 5.0, 100);
    expect_step("A8-state-null-wait", &cfg, NULL, &wait_in, IEMS_PF_GATE_WAIT_SETTLE, 0, 100);
    iems_pf_gate_input_t standby_in = input_of(true, false, true, true, 5.0, 100);
    expect_step("A8-state-null-standby", &cfg, NULL, &standby_in, IEMS_PF_GATE_TO_STANDBY, 0, 0);

    iems_pf_gate_cfg_t no_hold = base_cfg();
    no_hold.hold_s = 0;
    iems_pf_gate_state_t hold = state_of(100, 0);
    iems_pf_gate_input_t held_in = input_of(false, false, true, false, 0.0, 101);
    expect_step("A8-hold-0", &no_hold, &hold, &held_in, IEMS_PF_GATE_PROCEED, 0, 0);
}

static uint32_t lcg_next(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

static uint64_t pick_now(uint32_t *seed, uint64_t prev) {
    uint32_t r = lcg_next(seed);
    switch (r % 8u) {
    case 0: return 0;
    case 1: return 100;
    case 2: return 200;
    case 3: return prev > 0 ? prev - 1 : 7; /* rollback */
    default: return prev + r % 4u;
    }
}

static void note_violation(int *violations, const char *why, int tick,
                           iems_pf_gate_action_t got, iems_pf_gate_action_t want,
                           const iems_pf_gate_decision_t *d, uint64_t want_hold,
                           uint64_t want_settle) {
    if (*violations < 5) {
        printf("[A9] counterexample tick %d: %s actual={%s,hold=%" PRIu64 ",settle=%" PRIu64
               "} expect={%s,hold=%" PRIu64 ",settle=%" PRIu64 "}\n",
               tick, why, action_name(got), d->next_state.hold_since_s,
               d->next_state.settle_since_s, action_name(want), want_hold, want_settle);
    }
    (*violations)++;
}

/* A9: 10k deterministic ticks with boundaries, rollbacks and zero timers.
 * The oracle below restates the ticket rules, independent of the module. */
static void test_property_10k(void **state) {
    (void)state;
    const double q_edges[] = {0.0, 0.1, -0.1, 0.10000000000000002, 0.09999999999999999,
                              5.0, -5.0, 0.30000000000000004};
    static const uint64_t marks[] = {0, 1, 99, 100, 101, 114, 115, 200, 201};
    uint32_t seed = 20261128u;
    iems_pf_gate_state_t st = state_of(0, 0);
    uint64_t now = 0;
    uint32_t action_counts[5] = {0};
    uint32_t rollback_ticks = 0;
    uint32_t timeout_ticks = 0;
    uint32_t hold0_ticks = 0;
    uint32_t q_skip_ticks = 0;
    int violations = 0;

    for (int i = 0; i < 10000; i++) {
        uint32_t r = lcg_next(&seed);
        iems_pf_gate_cfg_t cfg;
        cfg.hold_s = (r % 5u == 0u) ? 0 : (uint64_t)(1u + r % 15u);
        cfg.settle_max_s = (r % 7u == 0u) ? (uint64_t)IEMS_PF_GATE_SETTLE_MAX_S
                                          : (uint64_t)(1u + (r >> 8) % 20u);
        now = pick_now(&seed, now);
        if (i % 3 == 0) {
            st.hold_since_s = marks[lcg_next(&seed) % 9u];
            st.settle_since_s = marks[lcg_next(&seed) % 9u];
        }

        uint32_t bits = lcg_next(&seed);
        bool all_true = (i % 16) == 0;
        iems_pf_gate_input_t in;
        in.in_band = all_true || (bits & 1u) != 0u;
        in.over_compensated = !all_true && (bits & 2u) != 0u;
        in.settled = all_true || (bits & 4u) != 0u;
        in.landing_in_band = all_true || (bits & 8u) != 0u;
        in.now_s = now;
        in.q_cmd_model = (i % 4 == 0)
                             ? q_edges[lcg_next(&seed) % 8u]
                             : (double)((int32_t)(lcg_next(&seed) % 2001u) - 1000) / 100.0;

        /* Force the two coverage blind spots: an in_band=false tick kills a
         * dropped in_band term, and an exact settle-cap tick kills < -> <= at
         * elapsed == settle_max_s. */
        if (i % 5 == 0) in.in_band = false;
        if (i % 11 == 0 && st.settle_since_s != 0) {
            in.settled = false;
            in.q_cmd_model = 5.0;
            in.now_s = st.settle_since_s + cfg.settle_max_s;
            now = in.now_s;
        }

        bool invalid = (i % 997) == 996;
        if (invalid) {
            if (i % 2 == 0) cfg.settle_max_s = 0;
            else in.q_cmd_model = NAN;
        }

        iems_pf_gate_state_t in_state = st;
        iems_pf_gate_decision_t d = iems_pf_gate_step(&cfg, &in_state, &in);
        iems_pf_gate_decision_t again = iems_pf_gate_step(&cfg, &in_state, &in);

        bool is_settle_branch = !in.settled && fabs(in.q_cmd_model) > 0.1;
        uint64_t seed_since = in_state.settle_since_s == 0 ? in.now_s : in_state.settle_since_s;
        bool settle_open =
            is_settle_branch &&
            (in.now_s < seed_since || in.now_s - seed_since < cfg.settle_max_s);
        bool to_standby =
            in.in_band && !in.over_compensated && in.settled && in.landing_in_band;
        bool hold_open =
            in_state.hold_since_s != 0 && cfg.hold_s > 0 &&
            (in.now_s < in_state.hold_since_s ||
             in.now_s - in_state.hold_since_s < cfg.hold_s);

        iems_pf_gate_action_t want;
        uint64_t want_hold = 0;
        uint64_t want_settle = 0;
        if (invalid) {
            want = IEMS_PF_GATE_BAD_CONFIG;
            want_hold = in_state.hold_since_s;
            want_settle = in_state.settle_since_s;
        } else if (to_standby) {
            want = IEMS_PF_GATE_TO_STANDBY;
        } else if (hold_open) {
            want = IEMS_PF_GATE_HOLD;
            want_hold = in_state.hold_since_s;
            want_settle = in_state.settle_since_s;
        } else if (is_settle_branch) {
            want = settle_open ? IEMS_PF_GATE_WAIT_SETTLE : IEMS_PF_GATE_PROCEED;
            want_settle = seed_since;
        } else {
            want = IEMS_PF_GATE_PROCEED;
        }

        printf("[A9] i=%d ", i);
        print_actual(&cfg, &in_state, &in, &d);
        printf(" | expect action=%s next={hold_since=%" PRIu64 ",settle_since=%" PRIu64 "}\n",
               action_name(want), want_hold, want_settle);

        if (d.action >= IEMS_PF_GATE_PROCEED && d.action <= IEMS_PF_GATE_BAD_CONFIG) {
            action_counts[d.action]++;
        } else {
            note_violation(&violations, "action out of range", i, d.action, want, &d, want_hold,
                           want_settle);
        }
        if (d.action != want || d.next_state.hold_since_s != want_hold ||
            d.next_state.settle_since_s != want_settle) {
            note_violation(&violations, "decision differs from spec", i, d.action, want, &d,
                           want_hold, want_settle);
        }
        if (d.action == IEMS_PF_GATE_HOLD && !hold_open) {
            note_violation(&violations, "HOLD with closed window", i, d.action, want, &d,
                           want_hold, want_settle);
        }
        if (d.action == IEMS_PF_GATE_WAIT_SETTLE && (!is_settle_branch || !settle_open)) {
            note_violation(&violations, "WAIT_SETTLE outside its window", i, d.action, want, &d,
                           want_hold, want_settle);
        }
        if (d.action == IEMS_PF_GATE_TO_STANDBY &&
            (!to_standby || d.next_state.hold_since_s != 0 ||
             d.next_state.settle_since_s != 0)) {
            note_violation(&violations, "TO_STANDBY condition or timers", i, d.action, want, &d,
                           want_hold, want_settle);
        }
        if (d.action == IEMS_PF_GATE_HOLD &&
            (d.next_state.hold_since_s != in_state.hold_since_s ||
             d.next_state.settle_since_s != in_state.settle_since_s)) {
            note_violation(&violations, "HOLD changed the state", i, d.action, want, &d,
                           want_hold, want_settle);
        }
        if (d.action == IEMS_PF_GATE_PROCEED && is_settle_branch && !settle_open &&
            in_state.settle_since_s != 0 &&
            d.next_state.settle_since_s != in_state.settle_since_s) {
            note_violation(&violations, "settle timeout refreshed the timer", i, d.action, want,
                           &d, want_hold, want_settle);
        }
        if (d.action == IEMS_PF_GATE_PROCEED && !is_settle_branch &&
            d.next_state.settle_since_s != 0) {
            note_violation(&violations, "settle timer not cleared", i, d.action, want, &d,
                           want_hold, want_settle);
        }
        if (invalid && (d.next_state.hold_since_s != in_state.hold_since_s ||
                        d.next_state.settle_since_s != in_state.settle_since_s)) {
            note_violation(&violations, "BAD_CONFIG changed the state", i, d.action, want, &d,
                           want_hold, want_settle);
        }
        if (again.action != d.action ||
            again.next_state.hold_since_s != d.next_state.hold_since_s ||
            again.next_state.settle_since_s != d.next_state.settle_since_s) {
            note_violation(&violations, "same input decided differently", i, d.action, want, &d,
                           want_hold, want_settle);
        }

        if (!invalid) {
            if ((in_state.hold_since_s != 0 && in.now_s < in_state.hold_since_s) ||
                (in_state.settle_since_s != 0 && in.now_s < in_state.settle_since_s)) {
                rollback_ticks++;
            }
            if (is_settle_branch && in_state.settle_since_s != 0 &&
                in.now_s >= in_state.settle_since_s &&
                in.now_s - in_state.settle_since_s >= cfg.settle_max_s) {
                timeout_ticks++;
            }
            if (cfg.hold_s == 0) hold0_ticks++;
            if (!in.settled && fabs(in.q_cmd_model) <= 0.1) q_skip_ticks++;
        }
        st = d.next_state;
    }

    printf("[A9] property 10k: PROCEED=%u HOLD=%u WAIT_SETTLE=%u TO_STANDBY=%u BAD_CONFIG=%u"
           " rollback=%u timeout=%u hold0=%u q_skip=%u counterexamples=%d\n",
           action_counts[IEMS_PF_GATE_PROCEED], action_counts[IEMS_PF_GATE_HOLD],
           action_counts[IEMS_PF_GATE_WAIT_SETTLE], action_counts[IEMS_PF_GATE_TO_STANDBY],
           action_counts[IEMS_PF_GATE_BAD_CONFIG], rollback_ticks, timeout_ticks, hold0_ticks,
           q_skip_ticks, violations);
    assert_int_equal(violations, 0);
    assert_true(action_counts[IEMS_PF_GATE_PROCEED] > 0);
    assert_true(action_counts[IEMS_PF_GATE_HOLD] > 0);
    assert_true(action_counts[IEMS_PF_GATE_WAIT_SETTLE] > 0);
    assert_true(action_counts[IEMS_PF_GATE_TO_STANDBY] > 0);
    assert_true(action_counts[IEMS_PF_GATE_BAD_CONFIG] > 0);
    assert_true(rollback_ticks > 0);
    assert_true(timeout_ticks > 0);
    assert_true(hold0_ticks > 0);
    assert_true(q_skip_ticks > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_convergence_exit),
        cmocka_unit_test(test_over_compensated_blocks_standby),
        cmocka_unit_test(test_hold_boundary),
        cmocka_unit_test(test_settle_boundary),
        cmocka_unit_test(test_first_tick_skip),
        cmocka_unit_test(test_settle_cleared),
        cmocka_unit_test(test_clock_rollback),
        cmocka_unit_test(test_bad_config),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
