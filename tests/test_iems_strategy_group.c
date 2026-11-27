/**
 * @file test_iems_strategy_group.c
 * @brief Behavior tests for the pure strategy-group arbitration (P5-03d c3).
 *
 * Expected values come from the ticket five-column spec (业务规则 1-9 and
 * 验收判据 A1-A8), not from a run of the implementation. The group is a pure
 * sequencer, so the observable behavior is: how many times each injected
 * strategy was called and in what order, the desired pointer the LIMIT
 * strategy received, the final result/reason/setpoints, and the P/Q channel
 * split.
 *
 * Ticket 业务规则 9 (determinism) is covered by test_determinism: the same
 * input and the same strategy replies must produce the same final.
 *
 * Each case prints its call sequence and final value; every expected number
 * below is a literal from the case setup, independent of the implementation.
 */

#include <cmocka.h>

#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_strategy_group.h"

#define SEQ_MAX 16
#define MASK_P (1u << 0)
#define MASK_Q (1u << 1)
#define MASK_PV (1u << 2)
#define MASK_PF (1u << 3)
#define MASK_EV (1u << 4)

/* Slot order used by the c4 property and alias cases: soc, economic, anti,
 * pf, ev. The EV tag is 'V' ('E' is the economic tag). */
static const char SLOT_TAG[5] = {'S', 'E', 'A', 'Q', 'V'};
static const iems_strategy_kind_t SLOT_KIND[5] = {
    IEMS_STRAT_SOC_KEEP, IEMS_STRAT_TOU, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_PF,
    IEMS_STRAT_EV_CAPACITY};
static const iems_strategy_role_t SLOT_ROLE[5] = {
    IEMS_STRAT_ROLE_OVERRIDE, IEMS_STRAT_ROLE_DECIDE, IEMS_STRAT_ROLE_LIMIT,
    IEMS_STRAT_ROLE_DECIDE, IEMS_STRAT_ROLE_LIMIT};

typedef struct {
    char tag;
    int calls;
    iems_strategy_result_t rc;
    iems_strategy_output_t reply;
    iems_strategy_input_t last_in;
    const iems_strategy_setpoints_t *desired;
    bool record_as_eco_out;   /* eco emits: save the output address for the peer check */
    bool check_peer_out;      /* anti checks: desired == &eco_output.setpoints */
    bool desired_is_eco_out;
    bool suppress_out_on_non_ok; /* contract 4.3: a failing strategy leaves out untouched */
} strat_double_t;

static char g_seq[SEQ_MAX];
static size_t g_seq_len;
static const iems_strategy_output_t *g_eco_out;

static void seq_reset(void) {
    memset(g_seq, 0, sizeof g_seq);
    g_seq_len = 0;
    g_eco_out = NULL;
}

static void seq_push(char tag) {
    if (g_seq_len + 1 < sizeof g_seq) {
        g_seq[g_seq_len++] = tag;
        g_seq[g_seq_len] = '\0';
    }
}

static iems_strategy_result_t double_step(void *self, const iems_strategy_input_t *in,
                                          iems_strategy_output_t *out) {
    strat_double_t *d = self;
    d->calls++;
    seq_push(d->tag);
    d->last_in = *in;
    d->desired = in->desired;
    if (d->check_peer_out) d->desired_is_eco_out = in->desired == &g_eco_out->setpoints;
    if (d->record_as_eco_out) g_eco_out = out;
    if (!(d->rc != IEMS_STRAT_OK && d->suppress_out_on_non_ok)) *out = d->reply;
    return d->rc;
}

static const iems_strategy_ops_t DOUBLE_OPS = { .step = double_step };

static void dbl_init(strat_double_t *d, char tag, iems_strategy_result_t rc,
                     iems_strategy_output_t reply) {
    memset(d, 0, sizeof *d);
    d->tag = tag;
    d->rc = rc;
    d->reply = reply;
}

static iems_strategy_t make_strategy(strat_double_t *d, iems_strategy_kind_t kind,
                                     iems_strategy_role_t role) {
    iems_strategy_t s;
    memset(&s, 0, sizeof s);
    s.ops = &DOUBLE_OPS;
    s.kind = kind;
    s.role = role;
    s.self = d;
    return s;
}

static iems_strategy_output_t make_out(iems_strategy_result_t result, uint32_t mask,
                                       double p_kw, double q_kvar, double pv_limit_kw,
                                       double pf_target, double ev_limit_kw,
                                       uint64_t ts_ms, const char *reason) {
    iems_strategy_output_t o;
    memset(&o, 0, sizeof o);
    o.result = result;
    o.setpoints.valid_mask = mask;
    o.setpoints.pcs_p_kw = p_kw;
    o.setpoints.pcs_q_kvar = q_kvar;
    o.setpoints.pv_limit_kw = pv_limit_kw;
    o.setpoints.pf_target = pf_target;
    o.setpoints.ev_limit_kw = ev_limit_kw;
    o.setpoints.ts_ms = ts_ms;
    o.reason = reason;
    return o;
}

static iems_strategy_input_t make_in(uint64_t ts_ms) {
    iems_strategy_input_t in;
    memset(&in, 0, sizeof in);
    in.clock.ts_ms = ts_ms;
    in.auto_mode = true;
    return in;
}

static void report(const char *id, iems_strategy_result_t rc,
                   const iems_strategy_output_t *f) {
    printf("%s seq=%s rc=%d result=%d mask=0x%02x p=%.1f q=%.1f pv=%.1f pf=%.2f "
           "ev=%.1f ts=%llu reason=%s\n",
           id, g_seq, (int)rc, (int)f->result, (unsigned)f->setpoints.valid_mask,
           f->setpoints.pcs_p_kw, f->setpoints.pcs_q_kvar, f->setpoints.pv_limit_kw,
           f->setpoints.pf_target, f->setpoints.ev_limit_kw,
           (unsigned long long)f->setpoints.ts_ms,
           f->reason != NULL ? f->reason : "(null)");
}

static void assert_output_equal(const iems_strategy_output_t *a,
                                const iems_strategy_output_t *b) {
    assert_int_equal(a->result, b->result);
    assert_int_equal(a->setpoints.valid_mask, b->setpoints.valid_mask);
    assert_true(a->setpoints.pcs_p_kw == b->setpoints.pcs_p_kw);
    assert_true(a->setpoints.pcs_q_kvar == b->setpoints.pcs_q_kvar);
    assert_true(a->setpoints.pv_limit_kw == b->setpoints.pv_limit_kw);
    assert_true(a->setpoints.pf_target == b->setpoints.pf_target);
    assert_true(a->setpoints.ev_limit_kw == b->setpoints.ev_limit_kw);
    assert_true(a->setpoints.ts_ms == b->setpoints.ts_ms);
    assert_string_equal(a->reason, b->reason);
}

/* A1: SOC returns OK -> P channel from soc, economic and anti_rev not called,
 * PF called once and only Q merged (业务规则 2/6, 不变量 3). */
static void test_a1_soc_override(void **state) {
    (void)state;
    seq_reset();
    strat_double_t soc_d, eco_d, anti_d, pf_d;
    dbl_init(&soc_d, 'S', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_PV, 50.0, -9.0, 30.0, 0.95, 7.0,
                      1111, "soc:keep"));
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 40.0, 0.0, 0.0, 0.90, 0.0, 2222, "eco:run"));
    dbl_init(&anti_d, 'A', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 33.0, 0.0, 0.0, 0.90, 0.0, 3333, "anti:cap"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_Q | MASK_PV | MASK_EV, 999.0, 12.5,
                      999.0, 0.50, 999.0, 4444, "pf:q"));

    iems_strategy_t soc_s = make_strategy(&soc_d, IEMS_STRAT_SOC_KEEP, IEMS_STRAT_ROLE_OVERRIDE);
    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t anti_s = make_strategy(&anti_d, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .soc_keep = &soc_s, .economic = &eco_s,
                                .anti_rev = &anti_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A1", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(final.result, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "soc:keep");
    assert_int_equal(final.setpoints.valid_mask, MASK_P | MASK_PV | MASK_Q);
    assert_true(final.setpoints.pcs_p_kw == 50.0);
    assert_true(final.setpoints.pcs_q_kvar == 12.5);
    assert_true(final.setpoints.pv_limit_kw == 30.0);
    assert_true(final.setpoints.pf_target == 0.0); /* P source has no PF channel */
    assert_true(final.setpoints.ev_limit_kw == 0.0); /* P source has no EV channel */
    assert_true(final.setpoints.ts_ms == 1111);
    assert_int_equal(soc_d.calls, 1);
    assert_int_equal(eco_d.calls, 0);
    assert_int_equal(anti_d.calls, 0);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "SQ");
}

/* A2: SOC non-OK -> output ignored; economic once; anti receives
 * desired == &eco.setpoints and its OK output wins; PF merges Q
 * (业务规则 3/5/6). */
static void test_a2_soc_non_ok(void **state) {
    (void)state;
    seq_reset();
    strat_double_t soc_d, eco_d, anti_d, pf_d;
    dbl_init(&soc_d, 'S', IEMS_STRAT_STALE,
             make_out(IEMS_STRAT_STALE, MASK_P, -77.0, 0.0, 0.0, 0.0, 0.0, 2222,
                      "soc:stale"));
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_PV, 40.0, 0.0, 25.0, 0.93, 1.0,
                      3333, "eco:run"));
    dbl_init(&anti_d, 'A', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_PV, 33.0, 1.0, 20.0, 0.97, 2.0,
                      4444, "anti:cap"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 6.5, 0.0, 0.0, 0.0, 5555, "pf:q"));
    eco_d.record_as_eco_out = true;
    anti_d.check_peer_out = true;

    iems_strategy_t soc_s = make_strategy(&soc_d, IEMS_STRAT_SOC_KEEP, IEMS_STRAT_ROLE_OVERRIDE);
    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t anti_s = make_strategy(&anti_d, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .soc_keep = &soc_s, .economic = &eco_s,
                                .anti_rev = &anti_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A2", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(final.result, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "anti:cap");
    assert_int_equal(final.setpoints.valid_mask, MASK_P | MASK_PV | MASK_Q);
    assert_true(final.setpoints.pcs_p_kw == 33.0);
    assert_true(final.setpoints.pcs_q_kvar == 6.5);
    assert_true(final.setpoints.pv_limit_kw == 20.0);
    assert_true(final.setpoints.pf_target == 0.0); /* P source has no PF channel */
    assert_true(final.setpoints.ev_limit_kw == 0.0); /* P source has no EV channel */
    assert_true(final.setpoints.ts_ms == 4444);
    assert_int_equal(soc_d.calls, 1);
    assert_int_equal(eco_d.calls, 1);
    assert_int_equal(anti_d.calls, 1);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "SEAQ");
    assert_non_null(anti_d.desired);
    assert_true(anti_d.desired_is_eco_out);
}

/* A3: anti_rev returns non-OK -> the economic output wins even though the
 * anti reply itself looks OK; PF still merges (业务规则 5/6, A9 mutation d). */
static void test_a3_anti_non_ok(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d, anti_d, pf_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 41.0, 0.0, 0.0, 0.92, 0.0, 3333, "eco:run"));
    dbl_init(&anti_d, 'A', IEMS_STRAT_INTERNAL_FAULT,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_PV, 99.0, 0.0, 88.0, 0.80, 0.0,
                      4444, "anti:ignored"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 4.0, 0.0, 0.0, 0.0, 5555, "pf:q"));

    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t anti_s = make_strategy(&anti_d, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s, .anti_rev = &anti_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A3", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(final.result, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "eco:run");
    assert_int_equal(final.setpoints.valid_mask, MASK_P | MASK_Q);
    assert_true(final.setpoints.pcs_p_kw == 41.0);
    assert_true(final.setpoints.pcs_q_kvar == 4.0);
    assert_true(final.setpoints.pv_limit_kw == 0.0);
    assert_true(final.setpoints.ts_ms == 3333);
    assert_int_equal(eco_d.calls, 1);
    assert_int_equal(anti_d.calls, 1);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "EAQ");
}

/* A4: economic non-OK (contract-compliant: it leaves out untouched) -> the
 * group carries the step return code, not the zeroed buffer, and does not
 * adopt any setpoints; anti_rev is not called, PF still merges. */
static void test_a4_economic_non_ok(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d, anti_d, pf_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_INPUT_FAULT, make_out(IEMS_STRAT_OK, 0, 0.0, 0.0, 0.0, 0.0,
                                                           0.0, 0, NULL));
    eco_d.suppress_out_on_non_ok = true;
    dbl_init(&anti_d, 'A', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 7.0, 0.0, 0.0, 0.0, 0.0, 4444,
                      "anti:must-not-run"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 3.0, 0.0, 0.0, 0.0, 5555, "pf:q"));

    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t anti_s = make_strategy(&anti_d, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s, .anti_rev = &anti_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A4", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_INPUT_FAULT);
    assert_int_equal(final.result, IEMS_STRAT_INPUT_FAULT);
    assert_null(final.reason);
    assert_int_equal(final.setpoints.valid_mask, MASK_Q);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 3.0);
    assert_true(final.setpoints.ts_ms == 0);
    assert_int_equal(eco_d.calls, 1);
    assert_int_equal(anti_d.calls, 0);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "EQ");
}

/* A4b: a non-compliant failing economic writes a target and OK; the return
 * code still wins and its setpoints are not adopted. */
static void test_a4b_economic_non_ok_ignores_written_output(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d, pf_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_INPUT_FAULT,
             make_out(IEMS_STRAT_OK, MASK_P, 12.0, 0.0, 0.0, 0.0, 0.0, 3333,
                      "eco:fault"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 3.0, 0.0, 0.0, 0.0, 5555, "pf:q"));

    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A4b", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_INPUT_FAULT);
    assert_int_equal(final.result, IEMS_STRAT_INPUT_FAULT);
    assert_null(final.reason);
    assert_int_equal(final.setpoints.valid_mask, MASK_Q);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 3.0);
    assert_true(final.setpoints.ts_ms == 0);
    assert_int_equal(eco_d.calls, 1);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "EQ");
}

/* A5: no economic -> IDLE, zero setpoints (except ts_ms from the clock), the
 * group's static reason; PF may still merge Q (业务规则 3/6/7). */
static void test_a5_no_economic(void **state) {
    (void)state;
    seq_reset();
    iems_strategy_group_t empty = {0};
    iems_strategy_input_t in = make_in(777);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&empty, &in, &final);
    report("A5a", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(final.result, IEMS_STRAT_IDLE);
    assert_string_equal(final.reason, "group:no-economic");
    assert_int_equal(final.setpoints.valid_mask, 0);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 0.0);
    assert_true(final.setpoints.pv_limit_kw == 0.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ev_limit_kw == 0.0);
    assert_true(final.setpoints.ts_ms == 777);
    assert_string_equal(g_seq, "");

    seq_reset();
    strat_double_t pf_d;
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 5.0, 0.0, 0.0, 0.0, 4444, "pf:q"));
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t pf_only = { .pf = &pf_s };
    memset(&final, 0xA5, sizeof final);

    rc = iems_strategy_group_step(&pf_only, &in, &final);
    report("A5b", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(final.result, IEMS_STRAT_IDLE);
    assert_string_equal(final.reason, "group:no-economic");
    assert_int_equal(final.setpoints.valid_mask, MASK_Q);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 5.0);
    assert_true(final.setpoints.ts_ms == 777);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "Q");
}

/* A5c: anti present without economic -> IDLE, anti not called; the LIMIT slot
 * only wraps an economic output (业务规则 4/5). */
static void test_a5c_anti_without_economic(void **state) {
    (void)state;
    seq_reset();
    strat_double_t anti_d;
    dbl_init(&anti_d, 'A', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 7.0, 0.0, 0.0, 0.0, 0.0, 4444,
                      "anti:must-not-run"));
    iems_strategy_t anti_s = make_strategy(&anti_d, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t g = { .anti_rev = &anti_s };
    iems_strategy_input_t in = make_in(777);
    iems_strategy_output_t final;
    memset(&final, 0, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A5c", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(final.result, IEMS_STRAT_IDLE);
    assert_string_equal(final.reason, "group:no-economic");
    assert_int_equal(anti_d.calls, 0);
    assert_string_equal(g_seq, "");
}

/* A8b: aliasing one instance into two slots would call it twice in a step and
 * break "each non-NULL slot at most once"; reject the group before any call. */
static void test_a8b_aliased_strategy_rejected(void **state) {
    (void)state;
    seq_reset();
    strat_double_t d;
    dbl_init(&d, 'X', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 10.0, 0.0, 0.0, 0.0, 0.0, 1111, "x"));
    iems_strategy_t s = make_strategy(&d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .soc_keep = &s, .pf = &s };
    iems_strategy_input_t in = make_in(777);
    iems_strategy_output_t final;
    iems_strategy_output_t zero;
    memset(&final, 0xAA, sizeof final);
    memset(&zero, 0, sizeof zero);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);

    assert_int_equal(rc, IEMS_STRAT_BAD_CONFIG);
    assert_memory_equal(&final, &zero, sizeof final);
    report("A8b", rc, &final);
    assert_int_equal(d.calls, 0);
    assert_string_equal(g_seq, "");
}

/* C8-A7: the reject path zeroes final, so a caller that ignores the return
 * code can still branch on the output. Prefill 0xAA and alias ev==pf: the
 * group must return BAD_CONFIG, write an all-zero final, and call nothing. */
static void test_c8_a7_alias_zeroes_final(void **state) {
    (void)state;
    seq_reset();
    strat_double_t d;
    dbl_init(&d, 'X', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 10.0, 0.0, 0.0, 0.0, 0.0, 1111, "x"));
    iems_strategy_t s = make_strategy(&d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .pf = &s, .ev = &s };
    iems_strategy_input_t in = make_in(777);
    iems_strategy_output_t final;
    iems_strategy_output_t zero;
    memset(&final, 0xAA, sizeof final);
    memset(&zero, 0, sizeof zero);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);

    assert_int_equal(rc, IEMS_STRAT_BAD_CONFIG);
    assert_memory_equal(&final, &zero, sizeof final);
    report("C8-A7", rc, &final);
    assert_int_equal(d.calls, 0);
    assert_string_equal(g_seq, "");
}

/* A6: PF non-OK -> Q bit not set, pcs_q_kvar keeps the P channel's value, and
 * the P result/reason are unchanged (业务规则 6, 不变量 2). */
static void test_a6_pf_non_ok(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d, pf_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 20.0, 0.0, 0.0, 0.90, 0.0, 3333, "eco:run"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_STALE,
             make_out(IEMS_STRAT_STALE, MASK_Q, 0.0, 77.0, 0.0, 0.0, 0.0, 4444, "pf:stale"));

    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A6", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(final.result, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "eco:run");
    assert_int_equal(final.setpoints.valid_mask, MASK_P);
    assert_true(final.setpoints.pcs_p_kw == 20.0);
    assert_true(final.setpoints.pcs_q_kvar == 0.0);
    assert_true(final.setpoints.ts_ms == 3333);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "EQ");
}

/* A7: PF reply carries P/Q/PV/EV bits -> only the Q bit and pcs_q_kvar merge;
 * P, PV and EV values and the P reason are untouched (业务规则 6, A9 mutation c). */
static void test_a7_pf_whole_mask(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d, pf_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 20.0, 0.0, 10.0, 0.90, 2.0, 3333, "eco:run"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_Q | MASK_PV | MASK_EV, 555.0, 8.0,
                      555.0, 0.50, 555.0, 4444, "pf:q"));

    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("A7", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(final.result, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "eco:run");
    assert_int_equal(final.setpoints.valid_mask, MASK_P | MASK_Q);
    assert_true(final.setpoints.pcs_p_kw == 20.0);
    assert_true(final.setpoints.pcs_q_kvar == 8.0);
    assert_true(final.setpoints.pv_limit_kw == 10.0);
    assert_true(final.setpoints.pf_target == 0.0); /* P source PF value stripped */
    assert_true(final.setpoints.ev_limit_kw == 0.0); /* P source EV value stripped */
    assert_true(final.setpoints.ts_ms == 3333);
    assert_int_equal(pf_d.calls, 1);
    assert_string_equal(g_seq, "EQ");
}

/* B4 (PF-fix-B 规则 3/A4): the adopted P source owns only the P and PV
 * channels. Its Q/PF/EV bits and values are stripped before the PF/EV slots
 * merge, so those channels can only come from their own slots. */
static void test_b4_p_source_strips_other_channels(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_Q | MASK_PV | MASK_PF | MASK_EV,
                      20.0, 50.0, 10.0, 0.50, 40.0, 3333, "eco:run"));
    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("B4-eco", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(final.result, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "eco:run");
    assert_int_equal(final.setpoints.valid_mask, MASK_P | MASK_PV);
    assert_true(final.setpoints.pcs_p_kw == 20.0);
    assert_true(final.setpoints.pv_limit_kw == 10.0);
    assert_true(final.setpoints.pcs_q_kvar == 0.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ev_limit_kw == 0.0);
    assert_true(final.setpoints.ts_ms == 3333);

    /* The same P vector plus PF/EV slots: Q and EV come only from the slots. */
    seq_reset();
    strat_double_t pf_d, ev_d;
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_Q | MASK_PF, 999.0, 8.0, 0.0, 0.70, 0.0,
                      4444, "pf:q"));
    dbl_init(&ev_d, 'V', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_EV, 0.0, 0.0, 0.0, 0.0, 30.0, 5555,
                      "ev:limit"));
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t ev_s = make_strategy(&ev_d, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t both = { .economic = &eco_s, .pf = &pf_s, .ev = &ev_s };
    memset(&final, 0xA5, sizeof final);

    rc = iems_strategy_group_step(&both, &in, &final);
    report("B4-slots", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "eco:run");
    assert_int_equal(final.setpoints.valid_mask, MASK_P | MASK_PV | MASK_Q | MASK_EV);
    assert_true(final.setpoints.pcs_p_kw == 20.0);
    assert_true(final.setpoints.pv_limit_kw == 10.0);
    assert_true(final.setpoints.pcs_q_kvar == 8.0);
    assert_true(final.setpoints.ev_limit_kw == 30.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ts_ms == 3333);
    assert_string_equal(g_seq, "EQV");

    /* SOC override owns P the same way, including a claimed Q/EV bit. */
    seq_reset();
    strat_double_t soc_d, soc_pf_d, soc_ev_d;
    dbl_init(&soc_d, 'S', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_Q | MASK_PV | MASK_PF | MASK_EV,
                      50.0, 9.0, 30.0, 0.95, 7.0, 1111, "soc:keep"));
    dbl_init(&soc_pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 12.5, 0.0, 0.0, 0.0, 4444, "pf:q"));
    dbl_init(&soc_ev_d, 'V', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_EV, 0.0, 0.0, 0.0, 0.0, 30.0, 5555, "ev:limit"));
    iems_strategy_t soc_s = make_strategy(&soc_d, IEMS_STRAT_SOC_KEEP, IEMS_STRAT_ROLE_OVERRIDE);
    iems_strategy_t soc_pf_s = make_strategy(&soc_pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t soc_ev_s =
        make_strategy(&soc_ev_d, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t soc_group = { .soc_keep = &soc_s, .pf = &soc_pf_s, .ev = &soc_ev_s };
    memset(&final, 0xA5, sizeof final);

    rc = iems_strategy_group_step(&soc_group, &in, &final);
    report("B4-soc", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_string_equal(final.reason, "soc:keep");
    assert_int_equal(final.setpoints.valid_mask, MASK_P | MASK_PV | MASK_Q | MASK_EV);
    assert_true(final.setpoints.pcs_p_kw == 50.0);
    assert_true(final.setpoints.pv_limit_kw == 30.0);
    assert_true(final.setpoints.pcs_q_kvar == 12.5);
    assert_true(final.setpoints.ev_limit_kw == 30.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ts_ms == 1111);
    assert_string_equal(g_seq, "SQV");
}

/* A8: any NULL of g/in/final -> BAD_CONFIG, final not written, no strategy
 * called, no crash (业务规则 8). */
static void test_a8_null_args(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d, pf_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 1.0, 0.0, 0.0, 0.0, 0.0, 1, "eco:run"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 1.0, 0.0, 0.0, 0.0, 2, "pf:q"));
    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t final;
    iems_strategy_output_t before;

    memset(&final, 0xA5, sizeof final);
    before = final;
    assert_int_equal(iems_strategy_group_step(NULL, &in, &final), IEMS_STRAT_BAD_CONFIG);
    assert_memory_equal(&final, &before, sizeof final);

    memset(&final, 0xA5, sizeof final);
    before = final;
    assert_int_equal(iems_strategy_group_step(&g, NULL, &final), IEMS_STRAT_BAD_CONFIG);
    assert_memory_equal(&final, &before, sizeof final);
    assert_int_equal(eco_d.calls, 0);
    assert_int_equal(pf_d.calls, 0);

    assert_int_equal(iems_strategy_group_step(&g, &in, NULL), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(eco_d.calls, 0);
    assert_int_equal(pf_d.calls, 0);
    assert_string_equal(g_seq, "");
    printf("A8 seq=%s (all BAD_CONFIG, no calls)\n", g_seq);
}

/* 业务规则 9: same input and same strategy replies -> identical final. */
static void test_determinism(void **state) {
    (void)state;
    seq_reset();
    strat_double_t eco_d, anti_d, pf_d;
    dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 40.0, 0.0, 0.0, 0.93, 0.0, 3333, "eco:run"));
    dbl_init(&anti_d, 'A', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P, 33.0, 0.0, 0.0, 0.97, 0.0, 4444, "anti:cap"));
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, 6.5, 0.0, 0.0, 0.0, 5555, "pf:q"));
    iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t anti_s = make_strategy(&anti_d, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t g = { .economic = &eco_s, .anti_rev = &anti_s, .pf = &pf_s };
    iems_strategy_input_t in = make_in(999);
    iems_strategy_output_t first;
    iems_strategy_output_t second;
    memset(&first, 0xA5, sizeof first);
    memset(&second, 0x5A, sizeof second);

    assert_int_equal(iems_strategy_group_step(&g, &in, &first), IEMS_STRAT_OK);
    assert_int_equal(iems_strategy_group_step(&g, &in, &second), IEMS_STRAT_OK);
    printf("determinism seq=%s reason=%s\n", g_seq, first.reason);

    assert_output_equal(&first, &second);
    assert_string_equal(g_seq, "EAQEAQ");
    assert_int_equal(eco_d.calls, 2);
    assert_int_equal(anti_d.calls, 2);
    assert_int_equal(pf_d.calls, 2);
}

/* C4-A2: EV alone returns OK with only EV_LIMIT -> the group still has no P
 * source (IDLE, group:no-economic); the EV bit and value merge, no P/Q/PV
 * bit appears and ts_ms stays the group's clock copy (业务规则 3, A2). */
static void test_c4_a2_ev_only(void **state) {
    (void)state;
    seq_reset();
    strat_double_t ev_d;
    dbl_init(&ev_d, 'V', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_EV, 0.0, 0.0, 0.0, 0.0, 50.0, 4444,
                      "ev:limit"));
    iems_strategy_t ev_s = make_strategy(&ev_d, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t g = { .ev = &ev_s };
    iems_strategy_input_t in = make_in(777);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("C4-A2", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(final.result, IEMS_STRAT_IDLE);
    assert_string_equal(final.reason, "group:no-economic");
    assert_int_equal(final.setpoints.valid_mask, MASK_EV);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 0.0);
    assert_true(final.setpoints.pv_limit_kw == 0.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ev_limit_kw == 50.0);
    assert_true(final.setpoints.ts_ms == 777);
    assert_int_equal(ev_d.calls, 1);
    assert_string_equal(g_seq, "V");
}

/* C4-A3: PF Q and EV are independent channels; both merge into one final
 * with their own values, the P bit stays clear, EV runs after PF
 * (业务规则 3, A3). */
static void test_c4_a3_ev_with_pf(void **state) {
    (void)state;
    seq_reset();
    strat_double_t pf_d, ev_d;
    dbl_init(&pf_d, 'Q', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_Q, 0.0, -3.5, 0.0, 0.0, 0.0, 5555, "pf:q"));
    dbl_init(&ev_d, 'V', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_EV, 0.0, 0.0, 0.0, 0.0, 50.0, 4444,
                      "ev:limit"));
    iems_strategy_t pf_s = make_strategy(&pf_d, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t ev_s = make_strategy(&ev_d, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t g = { .pf = &pf_s, .ev = &ev_s };
    iems_strategy_input_t in = make_in(777);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("C4-A3", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(final.result, IEMS_STRAT_IDLE);
    assert_string_equal(final.reason, "group:no-economic");
    assert_int_equal(final.setpoints.valid_mask, MASK_Q | MASK_EV);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == -3.5);
    assert_true(final.setpoints.pv_limit_kw == 0.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ev_limit_kw == 50.0);
    assert_true(final.setpoints.ts_ms == 777);
    assert_int_equal(pf_d.calls, 1);
    assert_int_equal(ev_d.calls, 1);
    assert_string_equal(g_seq, "QV");
}

/* C4-A4: EV non-OK -> not a single byte of final changes, even when the
 * failing strategy wrote setpoints and OK in its buffer (业务规则 3,
 * 不变量 3, A4). Both a fault code and IDLE are exercised. */
static void test_c4_a4_ev_non_ok_ignored(void **state) {
    (void)state;
    const iems_strategy_result_t ev_rc[2] = {IEMS_STRAT_BAD_CONFIG, IEMS_STRAT_IDLE};
    for (size_t c = 0; c < 2; c++) {
        seq_reset();
        strat_double_t eco_d, ev_d;
        dbl_init(&eco_d, 'E', IEMS_STRAT_OK,
                 make_out(IEMS_STRAT_OK, MASK_P | MASK_PV, 20.0, 0.0, 10.0, 0.90, 2.0,
                          3333, "eco:run"));
        dbl_init(&ev_d, 'V', ev_rc[c],
                 make_out(IEMS_STRAT_OK, MASK_P | MASK_Q | MASK_PV | MASK_PF | MASK_EV,
                          555.0, 555.0, 555.0, 0.50, 555.0, 4444, "ev:ignored"));
        iems_strategy_t eco_s = make_strategy(&eco_d, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
        iems_strategy_t ev_s =
            make_strategy(&ev_d, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_LIMIT);
        iems_strategy_group_t g4 = { .economic = &eco_s };
        iems_strategy_group_t g5 = { .economic = &eco_s, .ev = &ev_s };
        iems_strategy_input_t in = make_in(777);
        iems_strategy_output_t without, with_ev;
        memset(&without, 0xA5, sizeof without);
        memset(&with_ev, 0xA5, sizeof with_ev);

        iems_strategy_result_t rc4 = iems_strategy_group_step(&g4, &in, &without);
        seq_reset();
        iems_strategy_result_t rc5 = iems_strategy_group_step(&g5, &in, &with_ev);
        report("C4-A4", rc5, &with_ev);

        assert_int_equal(rc4, IEMS_STRAT_OK);
        assert_int_equal(rc5, rc4);
        assert_memory_equal(&with_ev, &without, sizeof with_ev);
        assert_int_equal(ev_d.calls, 1);
        assert_string_equal(g_seq, "EV");
    }
}

/* C4-A5: an EV reply that claims P/Q/PV/PF bits and values too -> only the
 * EV_LIMIT bit and ev_limit_kw appear; no other bit or value reaches final
 * (业务规则 3, 不变量 1, A5). With no P source this also proves EV alone
 * cannot create a P/Q/PV channel. */
static void test_c4_a5_ev_extra_bits_ignored(void **state) {
    (void)state;
    seq_reset();
    strat_double_t ev_d;
    dbl_init(&ev_d, 'V', IEMS_STRAT_OK,
             make_out(IEMS_STRAT_OK, MASK_P | MASK_Q | MASK_PV | MASK_PF | MASK_EV,
                      555.0, 555.0, 555.0, 0.50, 50.0, 4444, "ev:limit"));
    iems_strategy_t ev_s = make_strategy(&ev_d, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t g = { .ev = &ev_s };
    iems_strategy_input_t in = make_in(777);
    iems_strategy_output_t final;
    memset(&final, 0xA5, sizeof final);

    iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
    report("C4-A5", rc, &final);

    assert_int_equal(rc, IEMS_STRAT_IDLE);
    assert_int_equal(final.result, IEMS_STRAT_IDLE);
    assert_string_equal(final.reason, "group:no-economic");
    assert_int_equal(final.setpoints.valid_mask, MASK_EV);
    assert_true(final.setpoints.pcs_p_kw == 0.0);
    assert_true(final.setpoints.pcs_q_kvar == 0.0);
    assert_true(final.setpoints.pv_limit_kw == 0.0);
    assert_true(final.setpoints.pf_target == 0.0);
    assert_true(final.setpoints.ev_limit_kw == 50.0);
    assert_true(final.setpoints.ts_ms == 777);
    assert_int_equal(ev_d.calls, 1);
    assert_string_equal(g_seq, "V");
}

/* C4-A6: the EV slot joins the alias set; ev==pf and ev==soc are rejected
 * before any of the five strategies is called (业务规则 2, 不变量 2, A6). */
static void test_c4_a6_ev_alias_rejected(void **state) {
    (void)state;
    for (int c = 0; c < 2; c++) {
        seq_reset();
        strat_double_t d[5];
        iems_strategy_t s[5];
        for (int k = 0; k < 5; k++) {
            dbl_init(&d[k], SLOT_TAG[k], IEMS_STRAT_OK,
                     make_out(IEMS_STRAT_OK, MASK_P, 10.0, 0.0, 0.0, 0.0, 0.0, 1111,
                              "alias:must-not-run"));
            s[k] = make_strategy(&d[k], SLOT_KIND[k], SLOT_ROLE[k]);
        }
        iems_strategy_group_t g = { .soc_keep = &s[0], .economic = &s[1],
                                    .anti_rev = &s[2], .pf = &s[3], .ev = &s[4] };
        if (c == 0) {
            g.pf = g.ev;
        } else {
            g.soc_keep = g.ev;
        }
        iems_strategy_input_t in = make_in(777);
        iems_strategy_output_t final;
        iems_strategy_output_t zero;
        memset(&final, 0xA5, sizeof final);
        memset(&zero, 0, sizeof zero);

        iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);

        assert_int_equal(rc, IEMS_STRAT_BAD_CONFIG);
        assert_memory_equal(&final, &zero, sizeof final);
        report(c == 0 ? "C4-A6 ev==pf" : "C4-A6 ev==soc", rc, &final);
        for (int k = 0; k < 5; k++) assert_int_equal(d[k].calls, 0);
        assert_string_equal(g_seq, "");
    }
}

/* C4-A7: property over 10k random groups. Oracle from the spec: the no-EV run
 * is the c3 result; with EV, an OK reply adds exactly (mask & EV_LIMIT) to
 * valid_mask plus ev_limit_kw and nothing else; a non-OK reply changes
 * nothing; any aliased pair rejects with zero calls. */
static uint32_t g_prng = 0x5EED1234u;

static uint32_t prng_next(void) {
    g_prng ^= g_prng << 13;
    g_prng ^= g_prng >> 17;
    g_prng ^= g_prng << 5;
    return g_prng;
}

static double prng_double(void) {
    return (double)(prng_next() % 4001u) - 2000.0;
}

static void test_c4_a7_ev_property(void **state) {
    (void)state;
    const iems_strategy_result_t results[6] = {
        IEMS_STRAT_OK,        IEMS_STRAT_IDLE,          IEMS_STRAT_STALE,
        IEMS_STRAT_BAD_CONFIG, IEMS_STRAT_INPUT_FAULT,  IEMS_STRAT_INTERNAL_FAULT};
    const char *reasons[2] = {"prop:out", NULL};
    int alias_cases = 0;
    int ev_present = 0;

    for (int it = 0; it < 10000; it++) {
        seq_reset();
        strat_double_t d[5];
        iems_strategy_t s[5];
        for (int k = 0; k < 5; k++) {
            iems_strategy_result_t r = results[prng_next() % 6u];
            dbl_init(&d[k], SLOT_TAG[k], r,
                     make_out(r, prng_next() % 32u, prng_double(), prng_double(),
                              prng_double(), prng_double(), prng_double(),
                              (uint64_t)prng_next(), reasons[prng_next() & 1u]));
            s[k] = make_strategy(&d[k], SLOT_KIND[k], SLOT_ROLE[k]);
        }
        const iems_strategy_t *slot[5];
        for (int k = 0; k < 5; k++) slot[k] = (prng_next() & 1u) ? &s[k] : NULL;

        int alias_i = -1;
        int alias_j = -1;
        if ((prng_next() & 7u) == 0) {
            alias_i = (int)(prng_next() % 5u);
            alias_j = (alias_i + 1 + (int)(prng_next() % 4u)) % 5;
            slot[alias_i] = &s[alias_i];
            slot[alias_j] = &s[alias_i];
        }
        iems_strategy_group_t g = { .soc_keep = slot[0], .economic = slot[1],
                                    .anti_rev = slot[2], .pf = slot[3], .ev = slot[4] };
        iems_strategy_input_t in = make_in(700 + (uint64_t)it);
        iems_strategy_output_t final;
        memset(&final, 0xA5, sizeof final);

        if (alias_i >= 0) {
            iems_strategy_output_t zero;
            memset(&zero, 0, sizeof zero);
            iems_strategy_result_t rc = iems_strategy_group_step(&g, &in, &final);
            assert_int_equal(rc, IEMS_STRAT_BAD_CONFIG);
            assert_memory_equal(&final, &zero, sizeof final);
            for (int k = 0; k < 5; k++) assert_int_equal(d[k].calls, 0);
            assert_string_equal(g_seq, "");
            alias_cases++;
            continue;
        }

        iems_strategy_group_t g4 = g;
        g4.ev = NULL;
        iems_strategy_output_t f4;
        memset(&f4, 0xA5, sizeof f4);
        iems_strategy_result_t rc4 = iems_strategy_group_step(&g4, &in, &f4);
        char seq4[SEQ_MAX];
        snprintf(seq4, sizeof seq4, "%s", g_seq);
        int calls4[5];
        for (int k = 0; k < 5; k++) calls4[k] = d[k].calls;

        seq_reset();
        iems_strategy_output_t f5;
        memset(&f5, 0xA5, sizeof f5);
        iems_strategy_result_t rc5 = iems_strategy_group_step(&g, &in, &f5);

        for (int k = 0; k < 5; k++) {
            int expected = k == 4 ? (slot[4] != NULL ? 1 : 0) : calls4[k];
            assert_int_equal(d[k].calls - calls4[k], expected);
        }
        if (slot[4] == NULL) {
            assert_int_equal(rc5, rc4);
            assert_memory_equal(&f5, &f4, sizeof f5);
            assert_string_equal(g_seq, seq4);
            continue;
        }
        ev_present++;
        char expect_seq[SEQ_MAX + 1];
        snprintf(expect_seq, sizeof expect_seq, "%sV", seq4);
        assert_string_equal(g_seq, expect_seq);
        if (d[4].rc == IEMS_STRAT_OK) {
            uint32_t ev_mask = d[4].reply.setpoints.valid_mask;
            assert_int_equal(rc5, rc4);
            assert_int_equal(f5.result, f4.result);
            assert_true(f5.reason == f4.reason);
            assert_int_equal(f5.setpoints.valid_mask,
                             f4.setpoints.valid_mask | (ev_mask & MASK_EV));
            assert_true(f5.setpoints.pcs_p_kw == f4.setpoints.pcs_p_kw);
            assert_true(f5.setpoints.pcs_q_kvar == f4.setpoints.pcs_q_kvar);
            assert_true(f5.setpoints.pv_limit_kw == f4.setpoints.pv_limit_kw);
            assert_true(f5.setpoints.pf_target == f4.setpoints.pf_target);
            assert_true(f5.setpoints.ev_limit_kw == d[4].reply.setpoints.ev_limit_kw);
            assert_true(f5.setpoints.ts_ms == f4.setpoints.ts_ms);
        } else {
            assert_int_equal(rc5, rc4);
            assert_memory_equal(&f5, &f4, sizeof f5);
        }
    }
    printf("C4-A7 10000 cases: aliased=%d ev_present=%d, no counterexample\n",
           alias_cases, ev_present);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_soc_override),
        cmocka_unit_test(test_a2_soc_non_ok),
        cmocka_unit_test(test_a3_anti_non_ok),
        cmocka_unit_test(test_a4_economic_non_ok),
        cmocka_unit_test(test_a4b_economic_non_ok_ignores_written_output),
        cmocka_unit_test(test_a5_no_economic),
        cmocka_unit_test(test_a5c_anti_without_economic),
        cmocka_unit_test(test_a6_pf_non_ok),
        cmocka_unit_test(test_a7_pf_whole_mask),
        cmocka_unit_test(test_b4_p_source_strips_other_channels),
        cmocka_unit_test(test_a8_null_args),
        cmocka_unit_test(test_a8b_aliased_strategy_rejected),
        cmocka_unit_test(test_c8_a7_alias_zeroes_final),
        cmocka_unit_test(test_c4_a2_ev_only),
        cmocka_unit_test(test_c4_a3_ev_with_pf),
        cmocka_unit_test(test_c4_a4_ev_non_ok_ignored),
        cmocka_unit_test(test_c4_a5_ev_extra_bits_ignored),
        cmocka_unit_test(test_c4_a6_ev_alias_rejected),
        cmocka_unit_test(test_c4_a7_ev_property),
        cmocka_unit_test(test_determinism),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
