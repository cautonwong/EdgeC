/* taiqu-pack host test (gcc-run, no SDK, no heap).
 *
 * Hand-computed expectations derived from the spec (taiqu_pack.h) and from
 * the task brief, NOT from implementation output.  Every numeric expectation
 * below shows its independent derivation in a comment.
 *
 * Coverage:
 *   positive: line loss, unbalance, PV Volt-Watt/Volt-Var commands,
 *             ordered charging PRIORITY + FAIR (incl. remainder rule);
 *   negative: missing meters (coverage), bad meter wh, bad PV voltage/rated,
 *             bad phase current, bad charger demand, config validation and
 *             fail-closed array clearing, base load overload, base_load < 0,
 *             count overflow, NULL pointers, negative loss.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "taiqu_pack.h"

static int g_checks;
static int g_failures;

static void check_true(const char *name, int cond) {
    g_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", name);
        g_failures++;
    }
}

static void check_eq(const char *name, int64_t got, int64_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %lld want %lld\n", name,
                (long long)got, (long long)want);
        g_failures++;
    }
}

static int output_all_zero(const taiqu_pack_output_t *out) {
    taiqu_pack_output_t zero;
    memset(&zero, 0, sizeof(zero));
    return memcmp(out, &zero, sizeof(zero)) == 0;
}

static taiqu_pack_input_t base_input(void) {
    taiqu_pack_input_t in;
    memset(&in, 0, sizeof(in));
    in.supply_wh = 100000;
    in.ia_ma = 100000;
    in.ib_ma = 100000;
    in.ic_ma = 100000;
    return in;
}

/* ---- 1. line loss ---------------------------------------------------- */

static void test_loss_positive(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meters[4] = {
        {20000, 1}, {25000, 1}, {22000, 1}, {25000, 1}};
    taiqu_pack_input_t in = base_input();
    in.meters = meters;
    in.meter_count = 4;
    taiqu_pack_output_t out;
    taiqu_pack_status_t st = taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out);
    /* sum = 20000+25000+22000+25000 = 92000;
     * loss = (100000-92000)*1000/100000 = 8000*1000/100000 = 80. */
    check_eq("loss status", st, TAIQU_PACK_OK);
    check_eq("loss coverage", out.coverage_permille, 1000);
    check_eq("loss meters_valid", out.meters_valid, 4);
    check_eq("loss meters_bad", out.meters_bad, 0);
    check_eq("loss valid", out.loss_valid, 1);
    check_eq("loss rate", out.loss_rate_permille, 80);
    check_eq("loss flags", out.flags, 0);
}

static void test_loss_coverage_rounding(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    cfg.min_coverage_permille = 600;
    taiqu_pack_meter_t meters[3] = {{20000, 1}, {25000, 1}, {0, 0}};
    taiqu_pack_input_t in = base_input();
    in.meters = meters;
    in.meter_count = 3;
    taiqu_pack_output_t out;
    taiqu_pack_status_t st = taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out);
    /* coverage = 2*1000/3 = 666.67 -> 667 (half away from zero);
     * sum = 45000; loss = (100000-45000)*1000/100000 = 550. */
    check_eq("cov-round status", st, TAIQU_PACK_OK);
    check_eq("cov-round coverage", out.coverage_permille, 667);
    check_eq("cov-round meters_valid", out.meters_valid, 2);
    check_eq("cov-round meters_bad", out.meters_bad, 0);
    check_eq("cov-round loss_valid", out.loss_valid, 1);
    check_eq("cov-round loss", out.loss_rate_permille, 550);
}

static void test_loss_negative(void) {
    /* D: supply=90000, sum=92000 => diff=-2000;
     * loss = round(-2000*1000/90000) = round(-22.222...) = -22. */
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meters[4] = {
        {20000, 1}, {25000, 1}, {22000, 1}, {25000, 1}};
    taiqu_pack_input_t in = base_input();
    in.supply_wh = 90000;
    in.meters = meters;
    in.meter_count = 4;
    taiqu_pack_output_t out;
    taiqu_pack_status_t st = taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out);
    check_eq("neg-loss status", st, TAIQU_PACK_OK);
    check_eq("neg-loss coverage", out.coverage_permille, 1000);
    check_eq("neg-loss valid", out.loss_valid, 1);
    check_eq("neg-loss rate", out.loss_rate_permille, -22);
    check_true("neg-loss flag",
               (out.flags & TAIQU_PACK_FLAG_NEGATIVE_LOSS) != 0);
    check_true("neg-loss not insufficient",
               (out.flags & TAIQU_PACK_FLAG_LOSS_INSUFFICIENT) == 0);
}

/* ---- 2. unbalance ---------------------------------------------------- */

static void test_unbalance(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    taiqu_pack_output_t out;

    /* 120/100/80 A -> 200 permille, heavy = A (0):
     * sum = 300000; dev = max(|360000-300000|, 0, |240000-300000|)
     * = 60000; 60000*1000/300000 = 200. */
    in.ia_ma = 120000;
    in.ib_ma = 100000;
    in.ic_ma = 80000;
    check_eq("unbal status", taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("unbal 120/100/80", out.unbalance_permille, 200);
    check_eq("unbal heavy A", out.heavy_phase, 0);
    check_eq("unbal valid", out.unbalance_valid, 1);
    check_eq("unbal flags", out.flags, 0);

    /* balanced 100/100/100 A -> dev 0 -> 0, heavy lowest index 0. */
    in.ia_ma = 100000;
    in.ib_ma = 100000;
    in.ic_ma = 100000;
    check_eq("unbal eval balanced",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("unbal balanced", out.unbalance_permille, 0);
    check_eq("unbal balanced heavy", out.heavy_phase, 0);
    check_eq("unbal balanced valid", out.unbalance_valid, 1);

    /* all zero: Iavg=0 -> valid=1, value 0, heavy=-1. */
    in.ia_ma = 0;
    in.ib_ma = 0;
    in.ic_ma = 0;
    check_eq("unbal eval zero",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("unbal zero", out.unbalance_permille, 0);
    check_eq("unbal zero valid", out.unbalance_valid, 1);
    check_eq("unbal zero heavy", out.heavy_phase, -1);

    /* 121/100/80 mA: sum=301; dev=max(62, 1, 61)=62;
     * 62*1000/301 = 205.98 -> 206 (round half away from zero). */
    in.ia_ma = 121;
    in.ib_ma = 100;
    in.ic_ma = 80;
    check_eq("unbal eval round",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("unbal round", out.unbalance_permille, 206);
    check_eq("unbal round heavy", out.heavy_phase, 0);

    /* tie 100/100/80 A: max is A=B=100000, tie picks lowest index 0. */
    in.ia_ma = 100000;
    in.ib_ma = 100000;
    in.ic_ma = 80000;
    check_eq("unbal eval tie",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("unbal tie heavy", out.heavy_phase, 0);

    /* boundary max current 2000000: sum=2e6; max dev = 4e6;
     * 4e6*1000/2e6 = 2000 permille, heavy A. */
    in.ia_ma = 2000000;
    in.ib_ma = 0;
    in.ic_ma = 0;
    check_eq("unbal eval max",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("unbal max", out.unbalance_permille, 2000);
    check_eq("unbal max valid", out.unbalance_valid, 1);
    check_eq("unbal max heavy", out.heavy_phase, 0);
}

/* ---- 3. PV commands -------------------------------------------------- */

/* Positive cases: rated=10000 W, default V1=2420, V2=2530, v_pf1=2350,
 * v_pf2=2420, pf1=-980, pf2=-950. */
static void check_pv_case(const char *tag, int32_t voltage, int32_t want_limit,
                          int32_t want_pf) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_inverter_t inv = {10000, voltage, 1};
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.inverters = &inv;
    in.inverter_count = 1;
    taiqu_pack_pv_cmd_t cmd;
    taiqu_pack_output_t out;
    memset(&cmd, 0x55, sizeof(cmd));
    taiqu_pack_status_t st =
        taiqu_pack_evaluate(&cfg, &in, &cmd, NULL, &out);
    check_eq(tag, st, TAIQU_PACK_OK);
    check_eq("pv cmd_valid", cmd.cmd_valid, 1);
    check_eq("pv limit", cmd.p_limit_w, want_limit);
    check_eq("pv pf", cmd.pf_permille, want_pf);
    check_eq("pv total", out.pv_limit_total_w, want_limit);
    check_eq("pv valid count", out.pv_cmds_valid, 1);
    check_eq("pv invalid count", out.pv_cmds_invalid, 0);
    check_eq("pv flags", out.flags, 0);
}

static void test_pv_positive(void) {
    /* V=2300 <= V1=2420 -> full 10000 W; V<=v_pf1=2350 -> pf=1000. */
    check_pv_case("pv 2300", 2300, 10000, 1000);
    /* V=2475: (2530-2475)/(2530-2420) = 55/110 = 0.5 -> 5000 W;
     * 2475 > v_pf2=2420 -> pf = -950. */
    check_pv_case("pv 2475", 2475, 5000, -950);
    /* V=2380 <= V1 -> 10000 W; 2350 < 2380 <= 2420 -> pf = -980. */
    check_pv_case("pv 2380", 2380, 10000, -980);
    /* V=2530 >= V2 -> 0 W; 2530 > 2420 -> pf = -950. */
    check_pv_case("pv 2530", 2530, 0, -950);
    /* V=2600 (still <= 3000 valid) >= V2 -> 0 W; pf = -950. */
    check_pv_case("pv 2600", 2600, 0, -950);
    /* V=2476: (2530-2476)/(2530-2420) = 54/110;
     * 10000*54/110 = 540000/110 = 4909.09 -> floor 4909 (conservative). */
    check_pv_case("pv 2476 floor", 2476, 4909, -950);
    /* Boundary V=2420 == V1 and == v_pf2: limit full 10000;
     * 2350 < 2420 <= 2420 -> pf1 = -980. */
    check_pv_case("pv 2420 boundary", 2420, 10000, -980);
    /* Boundary V=2350 == v_pf1: pf = 1000. */
    check_pv_case("pv 2350 boundary", 2350, 10000, 1000);
    /* V=2351 > v_pf1 -> pf1 = -980, still <= V1 -> 10000 W. */
    check_pv_case("pv 2351 boundary", 2351, 10000, -980);
    /* Boundary V=1000 (min valid): <= V1 -> 10000 W, pf 1000. */
    check_pv_case("pv 1000 boundary", 1000, 10000, 1000);
    /* Boundary V=3000 (max valid): >= V2 -> 0 W, pf -950. */
    check_pv_case("pv 3000 boundary", 3000, 0, -950);
}

/* ---- 4. ordered charging --------------------------------------------- */

static void test_charge_priority(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meter = {92000, 1};
    /* cap = 100000*(1000-100)/1000 = 90000; avail = 90000-50000 = 40000. */
    taiqu_pack_charger_t chargers[3] = {
        {30000, 1, 1}, {30000, 3, 1}, {30000, 2, 1}};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.base_load_w = 50000;
    in.chargers = chargers;
    in.charger_count = 3;
    int32_t alloc[3] = {-7, -7, -7};
    taiqu_pack_output_t out;
    taiqu_pack_status_t st =
        taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out);
    /* Priority order: idx1 (prio 3) 30000, idx2 (prio 2) 10000,
     * idx0 (prio 1) 0. Sum = 40000. */
    check_eq("charge-prio status", st, TAIQU_PACK_OK);
    check_eq("charge-prio avail", out.charge_avail_w, 40000);
    check_eq("charge-prio alloc0", alloc[0], 0);
    check_eq("charge-prio alloc1", alloc[1], 30000);
    check_eq("charge-prio alloc2", alloc[2], 10000);
    check_eq("charge-prio total", out.charge_alloc_total_w, 40000);
    check_eq("charge-prio bad", out.chargers_bad, 0);
    check_eq("charge-prio flags", out.flags, 0);

    /* Tie on priority: 2 chargers prio 2, demand 30000 each, avail 40000:
     * index ascending -> idx0 30000, idx1 10000. */
    taiqu_pack_charger_t tie[2] = {{30000, 2, 1}, {30000, 2, 1}};
    in.chargers = tie;
    in.charger_count = 2;
    int32_t alloc_tie[2] = {0, 0};
    st = taiqu_pack_evaluate(&cfg, &in, NULL, alloc_tie, &out);
    check_eq("charge-tie status", st, TAIQU_PACK_OK);
    check_eq("charge-tie alloc0", alloc_tie[0], 30000);
    check_eq("charge-tie alloc1", alloc_tie[1], 10000);
    check_eq("charge-tie total", out.charge_alloc_total_w, 40000);
}

static void test_charge_fair(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    cfg.policy = TAIQU_PACK_POLICY_FAIR;
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.base_load_w = 50000;
    in.chargers = NULL;
    in.charger_count = 0;
    taiqu_pack_output_t out;
    int32_t alloc[3];

    /* avail=40000, demands [10000,30000,60000], total=100000.
     * alloc = [10000*40000/100000, 30000*40000/100000,
     *          60000*40000/100000] = [4000, 12000, 24000];
     * sum = 40000, remainder 0. */
    taiqu_pack_charger_t c1[3] = {
        {10000, 0, 1}, {30000, 0, 1}, {60000, 0, 1}};
    in.chargers = c1;
    in.charger_count = 3;
    alloc[0] = alloc[1] = alloc[2] = -1;
    check_eq("fair status", taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out),
             TAIQU_PACK_OK);
    check_eq("fair avail", out.charge_avail_w, 40000);
    check_eq("fair alloc0", alloc[0], 4000);
    check_eq("fair alloc1", alloc[1], 12000);
    check_eq("fair alloc2", alloc[2], 24000);
    check_eq("fair total", out.charge_alloc_total_w, 40000);
    check_true("fair sum<=avail",
               out.charge_alloc_total_w <= out.charge_avail_w);

    /* Remainder rule: rated=1000, reserve=0 => cap=1000;
     * base=900 => avail=100. demands [100,100,100], total=300.
     * base alloc = floor(100*100/300) = 33 each, sum=99, rem=1;
     * index ascending -> idx0 +1 => [34,33,33], sum=100. */
    cfg.transformer_rated_w = 1000;
    cfg.reserve_permille = 0;
    in.base_load_w = 900;
    taiqu_pack_charger_t c2[3] = {
        {100, 0, 1}, {100, 0, 1}, {100, 0, 1}};
    in.chargers = c2;
    in.charger_count = 3;
    alloc[0] = alloc[1] = alloc[2] = -1;
    check_eq("fair-rem status",
             taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out),
             TAIQU_PACK_OK);
    check_eq("fair-rem avail", out.charge_avail_w, 100);
    check_eq("fair-rem alloc0", alloc[0], 34);
    check_eq("fair-rem alloc1", alloc[1], 33);
    check_eq("fair-rem alloc2", alloc[2], 33);
    check_eq("fair-rem total", out.charge_alloc_total_w, 100);

    /* avail >= total: avail=40000, demands [10000,5000,0] -> each gets
     * demand, sum=15000 < avail. */
    cfg.transformer_rated_w = 100000;
    cfg.reserve_permille = 100;
    in.base_load_w = 50000;
    taiqu_pack_charger_t c3[3] = {
        {10000, 0, 1}, {5000, 0, 1}, {0, 0, 1}};
    in.chargers = c3;
    in.charger_count = 3;
    alloc[0] = alloc[1] = alloc[2] = -1;
    check_eq("fair-enough status",
             taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out),
             TAIQU_PACK_OK);
    check_eq("fair-enough alloc0", alloc[0], 10000);
    check_eq("fair-enough alloc1", alloc[1], 5000);
    check_eq("fair-enough alloc2", alloc[2], 0);
    check_eq("fair-enough total", out.charge_alloc_total_w, 15000);
}

/* ---- negative A: missing meters -------------------------------------- */

static void test_missing_meters(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg); /* min_coverage = 800 */
    taiqu_pack_meter_t meters[4] = {
        {20000, 1}, {25000, 1}, {0, 0}, {30000, 0}};
    taiqu_pack_input_t in = base_input();
    in.meters = meters;
    in.meter_count = 4;
    taiqu_pack_output_t out;
    check_eq("missing status", taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    /* coverage = 2*1000/4 = 500 < 800 -> invalid, no fake rate. */
    check_eq("missing coverage", out.coverage_permille, 500);
    check_eq("missing meters_valid", out.meters_valid, 2);
    check_eq("missing meters_bad", out.meters_bad, 0);
    check_eq("missing loss_valid", out.loss_valid, 0);
    check_eq("missing loss_rate", out.loss_rate_permille, 0);
    check_true("missing flag",
               (out.flags & TAIQU_PACK_FLAG_LOSS_INSUFFICIENT) != 0);

    /* meter_count=0 -> coverage 0, loss invalid + flag. */
    in.meter_count = 0;
    in.meters = NULL;
    check_eq("missing0 status",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("missing0 coverage", out.coverage_permille, 0);
    check_eq("missing0 loss_valid", out.loss_valid, 0);
    check_eq("missing0 loss_rate", out.loss_rate_permille, 0);
    check_true("missing0 flag",
               (out.flags & TAIQU_PACK_FLAG_LOSS_INSUFFICIENT) != 0);

    /* supply <= 0 -> loss invalid + flag (not NEGATIVE_LOSS). */
    in.meter_count = 4;
    in.meters = meters;
    in.supply_wh = 0;
    check_eq("supply0 status",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("supply0 loss_valid", out.loss_valid, 0);
    check_eq("supply0 loss_rate", out.loss_rate_permille, 0);
    check_true("supply0 flag",
               (out.flags & TAIQU_PACK_FLAG_LOSS_INSUFFICIENT) != 0);
    check_true("supply0 no neg",
               (out.flags & TAIQU_PACK_FLAG_NEGATIVE_LOSS) == 0);
}

/* ---- negative B: bad data -------------------------------------------- */

static void test_bad_meter_wh(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    cfg.min_coverage_permille = 700;
    /* 3 good meters summing 92000 + one valid-but-bad wh=-5. */
    taiqu_pack_meter_t meters[4] = {
        {30000, 1}, {-5, 1}, {32000, 1}, {30000, 1}};
    taiqu_pack_input_t in = base_input();
    in.meters = meters;
    in.meter_count = 4;
    taiqu_pack_output_t out;
    check_eq("badwh status", taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    /* coverage = 750 >= 700; sum = 92000 -> loss = 8000*1000/100000 = 80. */
    check_eq("badwh coverage", out.coverage_permille, 750);
    check_eq("badwh meters_valid", out.meters_valid, 3);
    check_eq("badwh meters_bad", out.meters_bad, 1);
    check_eq("badwh loss_valid", out.loss_valid, 1);
    check_eq("badwh loss_rate", out.loss_rate_permille, 80);
    check_true("badwh not insufficient",
               (out.flags & TAIQU_PACK_FLAG_LOSS_INSUFFICIENT) == 0);

    /* upper bound: wh = 1000000000 allowed, 1000000001 is bad;
     * 3 meters: valid sum = 1000000000 + 500 = 1000000500;
     * supply=2000000000 -> diff=999999500;
     * loss = 999999500*1000/2000000000 = 499.99975 -> 500. */
    cfg.min_coverage_permille = 600;
    taiqu_pack_meter_t hi[3] = {
        {1000000000LL, 1}, {1000000001LL, 1}, {500, 1}};
    in.meters = hi;
    in.meter_count = 3;
    in.supply_wh = 2000000000LL;
    check_eq("meterupper status",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("meterupper coverage", out.coverage_permille, 667);
    check_eq("meterupper meters_valid", out.meters_valid, 2);
    check_eq("meterupper meters_bad", out.meters_bad, 1);
    check_eq("meterupper loss_valid", out.loss_valid, 1);
    check_eq("meterupper loss_rate", out.loss_rate_permille, 500);
}

static void test_bad_pv(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    /* V=0 and V=3500 are both out of [1000,3000] -> invalid commands;
     * the good middle inverter (V=2300) still gets full command. */
    taiqu_pack_inverter_t inv[3] = {
        {10000, 0, 1}, {10000, 2300, 1}, {10000, 3500, 1}};
    in.inverters = inv;
    in.inverter_count = 3;
    taiqu_pack_pv_cmd_t cmds[3];
    memset(cmds, 0x33, sizeof(cmds));
    taiqu_pack_output_t out;
    check_eq("badpv status", taiqu_pack_evaluate(&cfg, &in, cmds, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("badpv cmd0 invalid", cmds[0].cmd_valid, 0);
    check_eq("badpv cmd0 limit", cmds[0].p_limit_w, 0);
    check_eq("badpv cmd0 pf", cmds[0].pf_permille, 0);
    check_eq("badpv cmd1 valid", cmds[1].cmd_valid, 1);
    check_eq("badpv cmd1 limit", cmds[1].p_limit_w, 10000);
    check_eq("badpv cmd1 pf", cmds[1].pf_permille, 1000);
    check_eq("badpv cmd2 invalid", cmds[2].cmd_valid, 0);
    check_eq("badpv valid count", out.pv_cmds_valid, 1);
    check_eq("badpv invalid count", out.pv_cmds_invalid, 2);
    check_eq("badpv total", out.pv_limit_total_w, 10000);
    check_true("badpv flag",
               (out.flags & TAIQU_PACK_FLAG_PV_CMD_INVALID) != 0);

    /* rated_w <= 0, rated_w > 100000000, valid=0 all invalid. */
    taiqu_pack_inverter_t more[4] = {
        {0, 2300, 1}, {100000001, 2300, 1}, {10000, 2300, 0},
        {100000000, 2300, 1}};
    taiqu_pack_pv_cmd_t cmds4[4];
    in.inverters = more;
    in.inverter_count = 4;
    check_eq("badpv2 status",
             taiqu_pack_evaluate(&cfg, &in, cmds4, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("badpv2 valid count", out.pv_cmds_valid, 1);
    check_eq("badpv2 invalid count", out.pv_cmds_invalid, 3);
    check_eq("badpv2 total", out.pv_limit_total_w, 100000000);
    check_eq("badpv2 cmd0 invalid", cmds4[0].cmd_valid, 0);
    check_eq("badpv2 cmd1 invalid", cmds4[1].cmd_valid, 0);
    check_eq("badpv2 cmd2 invalid", cmds4[2].cmd_valid, 0);
    check_eq("badpv2 cmd3 valid", cmds4[3].cmd_valid, 1);
    check_true("badpv2 flag",
               (out.flags & TAIQU_PACK_FLAG_PV_CMD_INVALID) != 0);
}

static void test_bad_unbalance(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    taiqu_pack_output_t out;

    /* -1 mA current -> invalid, value 0, heavy -1, flag. */
    in.ia_ma = -1;
    in.ib_ma = 100000;
    in.ic_ma = 100000;
    check_eq("badcur-neg status",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("badcur-neg valid", out.unbalance_valid, 0);
    check_eq("badcur-neg value", out.unbalance_permille, 0);
    check_eq("badcur-neg heavy", out.heavy_phase, -1);
    check_true("badcur-neg flag",
               (out.flags & TAIQU_PACK_FLAG_UNBALANCE_INVALID) != 0);

    /* 2000001 mA (> 2e6 limit) -> invalid. */
    in.ia_ma = 2000001;
    in.ib_ma = 100000;
    in.ic_ma = 100000;
    check_eq("badcur-hi status",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
    check_eq("badcur-hi valid", out.unbalance_valid, 0);
    check_eq("badcur-hi value", out.unbalance_permille, 0);
    check_eq("badcur-hi heavy", out.heavy_phase, -1);
    check_true("badcur-hi flag",
               (out.flags & TAIQU_PACK_FLAG_UNBALANCE_INVALID) != 0);
}

static void test_bad_charger(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.base_load_w = 0; /* cap=90000 -> avail=90000 */
    /* online demand=-100 -> bad (alloc 0, counted); good charger still
     * gets its demand 10000; offline negative demand is not counted. */
    taiqu_pack_charger_t chargers[3] = {
        {-100, 9, 1}, {10000, 1, 1}, {-500, 1, 0}};
    in.chargers = chargers;
    in.charger_count = 3;
    int32_t alloc[3] = {-1, -1, -1};
    taiqu_pack_output_t out;
    check_eq("badchg status",
             taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out),
             TAIQU_PACK_OK);
    check_eq("badchg avail", out.charge_avail_w, 90000);
    check_eq("badchg alloc0", alloc[0], 0);
    check_eq("badchg alloc1", alloc[1], 10000);
    check_eq("badchg alloc2", alloc[2], 0);
    check_eq("badchg bad", out.chargers_bad, 1);
    check_eq("badchg total", out.charge_alloc_total_w, 10000);
    check_true("badchg flag", (out.flags & TAIQU_PACK_FLAG_CHARGE_BAD) != 0);

    /* demand > 100000000 is also bad. */
    taiqu_pack_charger_t big[1] = {{100000001, 1, 1}};
    in.chargers = big;
    in.charger_count = 1;
    in.base_load_w = 50000;
    int32_t alloc_big = -1;
    check_eq("badchg-big status",
             taiqu_pack_evaluate(&cfg, &in, NULL, &alloc_big, &out),
             TAIQU_PACK_OK);
    check_eq("badchg-big alloc", alloc_big, 0);
    check_eq("badchg-big bad", out.chargers_bad, 1);
    check_eq("badchg-big total", out.charge_alloc_total_w, 0);
    check_true("badchg-big flag",
               (out.flags & TAIQU_PACK_FLAG_CHARGE_BAD) != 0);

    /* FAIR with bad + offline: only the good charger participates.
     * avail=90000, good demand=10000 -> alloc 10000, bad counted 1. */
    cfg.policy = TAIQU_PACK_POLICY_FAIR;
    in.base_load_w = 0;
    in.chargers = chargers;
    in.charger_count = 3;
    alloc[0] = alloc[1] = alloc[2] = -1;
    check_eq("badchg-fair status",
             taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out),
             TAIQU_PACK_OK);
    check_eq("badchg-fair alloc0", alloc[0], 0);
    check_eq("badchg-fair alloc1", alloc[1], 10000);
    check_eq("badchg-fair alloc2", alloc[2], 0);
    check_eq("badchg-fair bad", out.chargers_bad, 1);
    check_eq("badchg-fair total", out.charge_alloc_total_w, 10000);
}

/* ---- negative C: config / range / null ------------------------------- */

static int expect_config_error(const char *name, const taiqu_pack_config_t *cfg) {
    taiqu_pack_inverter_t inv = {10000, 2300, 1};
    taiqu_pack_charger_t chg = {10000, 1, 1};
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.inverters = &inv;
    in.inverter_count = 1;
    in.chargers = &chg;
    in.charger_count = 1;
    taiqu_pack_pv_cmd_t cmd = {111, 222, 1};
    int32_t alloc = 777;
    taiqu_pack_output_t out;
    memset(&out, 0xA5, sizeof(out));
    taiqu_pack_status_t st = taiqu_pack_evaluate(cfg, &in, &cmd, &alloc, &out);
    int ok = st == TAIQU_PACK_ERR_CONFIG &&
             output_all_zero(&out) &&
             cmd.p_limit_w == 0 && cmd.pf_permille == 0 &&
             cmd.cmd_valid == 0 && alloc == 0;
    check_true(name, ok);
    return ok;
}

static void test_config_errors(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    cfg.reserve_permille = 1000;
    expect_config_error("cfg reserve 1000", &cfg);
    cfg = (taiqu_pack_config_t){0};
    taiqu_pack_config_default(&cfg);
    cfg.transformer_rated_w = 0;
    expect_config_error("cfg transformer 0", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.v_watt_start_dv = 2530;
    cfg.v_watt_stop_dv = 2420;
    expect_config_error("cfg V1>=V2", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.v_watt_stop_dv = cfg.v_watt_start_dv;
    expect_config_error("cfg V1==V2", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.policy = (taiqu_pack_policy_t)7;
    expect_config_error("cfg policy 7", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.min_coverage_permille = -1;
    expect_config_error("cfg mincov -1", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.min_coverage_permille = 1001;
    expect_config_error("cfg mincov 1001", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.v_pf1_dv = 999;
    expect_config_error("cfg vpf1 <1000", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.v_pf2_dv = cfg.v_pf1_dv;
    expect_config_error("cfg vpf1==vpf2", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.v_pf2_dv = 2430; /* > v_watt_start 2420 */
    expect_config_error("cfg vpf2>v1", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.v_watt_stop_dv = 3001;
    expect_config_error("cfg v2>3000", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.pf1_permille = -799;
    expect_config_error("cfg pf1 -799", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.pf1_permille = -1001;
    expect_config_error("cfg pf1 -1001", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.pf2_permille = -799;
    expect_config_error("cfg pf2 -799", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.reserve_permille = -1;
    expect_config_error("cfg reserve -1", &cfg);
    taiqu_pack_config_default(&cfg);
    cfg.transformer_rated_w = -5;
    expect_config_error("cfg transformer -5", &cfg);

    /* Valid boundaries accepted: min_cov=1000, v_pf1=1000, v_watt_stop=3000,
     * pf1=-1000, pf2=-800, reserve=0, policy=FAIR. */
    taiqu_pack_config_default(&cfg);
    cfg.min_coverage_permille = 1000;
    cfg.v_pf1_dv = 1000;
    cfg.v_pf2_dv = 2420;
    cfg.v_watt_start_dv = 2420;
    cfg.v_watt_stop_dv = 3000;
    cfg.pf1_permille = -1000;
    cfg.pf2_permille = -800;
    cfg.reserve_permille = 0;
    cfg.policy = TAIQU_PACK_POLICY_FAIR;
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    taiqu_pack_output_t out;
    check_eq("cfg boundary ok", taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);
}

static void test_overload_and_errors(void) {
    taiqu_pack_config_t cfg;
    taiqu_pack_config_default(&cfg);
    taiqu_pack_meter_t meter = {92000, 1};
    taiqu_pack_inverter_t inv = {10000, 2300, 1};
    taiqu_pack_charger_t chg[2] = {{30000, 1, 1}, {20000, 2, 1}};
    taiqu_pack_input_t in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.inverters = &inv;
    in.inverter_count = 1;
    in.chargers = chg;
    in.charger_count = 2;
    taiqu_pack_pv_cmd_t cmd;
    int32_t alloc[2];
    taiqu_pack_output_t out;

    /* base_load 95000 > cap 90000 -> avail = 0, alloc all 0,
     * CHARGE_OVERLOAD flag; status is OK (not an error code). */
    in.base_load_w = 95000;
    memset(&cmd, 0x11, sizeof(cmd));
    alloc[0] = alloc[1] = 99;
    check_eq("overload status",
             taiqu_pack_evaluate(&cfg, &in, &cmd, alloc, &out),
             TAIQU_PACK_OK);
    check_eq("overload avail", out.charge_avail_w, 0);
    check_eq("overload alloc0", alloc[0], 0);
    check_eq("overload alloc1", alloc[1], 0);
    check_eq("overload total", out.charge_alloc_total_w, 0);
    check_true("overload flag",
               (out.flags & TAIQU_PACK_FLAG_CHARGE_OVERLOAD) != 0);
    check_true("overload no bad",
               (out.flags & TAIQU_PACK_FLAG_CHARGE_BAD) == 0);

    /* base_load < 0 -> ERR_RANGE and clear output/arrays. */
    in.base_load_w = -1;
    memset(&cmd, 0x11, sizeof(cmd));
    alloc[0] = alloc[1] = 99;
    memset(&out, 0x5A, sizeof(out));
    check_eq("baseneg status",
             taiqu_pack_evaluate(&cfg, &in, &cmd, alloc, &out),
             TAIQU_PACK_ERR_RANGE);
    check_true("baseneg output zero", output_all_zero(&out));
    check_eq("baseneg cmd cleared", cmd.cmd_valid, 0);
    check_eq("baseneg alloc0", alloc[0], 0);
    check_eq("baseneg alloc1", alloc[1], 0);

    /* meter_count 513 > 512 -> ERR_RANGE, output cleared. */
    taiqu_pack_meter_t one_meter = {92000, 1};
    in = base_input();
    in.base_load_w = 0;
    in.meters = &one_meter;
    in.meter_count = 513;
    memset(&out, 0x5A, sizeof(out));
    check_eq("range meters",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_ERR_RANGE);
    check_true("range meters output zero", output_all_zero(&out));

    /* inverter_count 129 > 128 -> ERR_RANGE. */
    in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.inverters = &inv;
    in.inverter_count = 129;
    memset(&out, 0x5A, sizeof(out));
    check_eq("range inverters",
             taiqu_pack_evaluate(&cfg, &in, &cmd, NULL, &out),
             TAIQU_PACK_ERR_RANGE);
    check_true("range inverters output zero", output_all_zero(&out));

    /* charger_count 129 > 128 -> ERR_RANGE. */
    in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    in.chargers = chg;
    in.charger_count = 129;
    memset(&out, 0x5A, sizeof(out));
    check_eq("range chargers",
             taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out),
             TAIQU_PACK_ERR_RANGE);
    check_true("range chargers output zero", output_all_zero(&out));

    /* NULL required pointers. */
    in = base_input();
    in.meters = &meter;
    in.meter_count = 1;
    memset(&out, 0x5A, sizeof(out));
    check_eq("null cfg", taiqu_pack_evaluate(NULL, &in, NULL, NULL, &out),
             TAIQU_PACK_ERR_NULL);
    check_true("null cfg output zero", output_all_zero(&out));
    check_eq("null in", taiqu_pack_evaluate(&cfg, NULL, NULL, NULL, &out),
             TAIQU_PACK_ERR_NULL);
    check_eq("null out", taiqu_pack_evaluate(&cfg, &in, NULL, NULL, NULL),
             TAIQU_PACK_ERR_NULL);
    in.inverters = &inv;
    in.inverter_count = 1;
    check_eq("null pv out",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_ERR_NULL);
    in.inverters = NULL;
    in.inverter_count = 0;
    in.chargers = chg;
    in.charger_count = 1;
    check_eq("null charge out",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_ERR_NULL);
    in.chargers = NULL;
    in.charger_count = 0;
    check_eq("zero counts allow null outs",
             taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_OK);

    /* NULL input arrays with non-zero counts -> ERR_NULL. */
    in.meters = NULL;
    in.meter_count = 1;
    check_eq("null meters", taiqu_pack_evaluate(&cfg, &in, NULL, NULL, &out),
             TAIQU_PACK_ERR_NULL);
    in.meters = &meter;
    in.meter_count = 1;
    in.inverters = NULL;
    in.inverter_count = 1;
    check_eq("null inverters",
             taiqu_pack_evaluate(&cfg, &in, &cmd, NULL, &out),
             TAIQU_PACK_ERR_NULL);
    in.inverters = NULL;
    in.inverter_count = 0;
    in.chargers = NULL;
    in.charger_count = 1;
    check_eq("null chargers",
             taiqu_pack_evaluate(&cfg, &in, NULL, alloc, &out),
             TAIQU_PACK_ERR_NULL);
}

/* ---- config default sanity & NULL config default --------------------- */

static void test_config_default(void) {
    taiqu_pack_config_t cfg;
    memset(&cfg, 0x77, sizeof(cfg));
    taiqu_pack_config_default(&cfg);
    check_eq("def mincov", cfg.min_coverage_permille, 800);
    check_eq("def V1", cfg.v_watt_start_dv, 2420);
    check_eq("def V2", cfg.v_watt_stop_dv, 2530);
    check_eq("def v_pf1", cfg.v_pf1_dv, 2350);
    check_eq("def pf1", cfg.pf1_permille, -980);
    check_eq("def v_pf2", cfg.v_pf2_dv, 2420);
    check_eq("def pf2", cfg.pf2_permille, -950);
    check_eq("def rated", cfg.transformer_rated_w, 100000);
    check_eq("def reserve", cfg.reserve_permille, 100);
    check_eq("def policy", (int)cfg.policy, (int)TAIQU_PACK_POLICY_PRIORITY);
    taiqu_pack_config_default(NULL); /* must be a no-op */
    check_true("default NULL noop", 1);
}

int main(void) {
    test_config_default();
    test_loss_positive();
    test_loss_coverage_rounding();
    test_loss_negative();
    test_unbalance();
    test_pv_positive();
    test_charge_priority();
    test_charge_fair();
    test_missing_meters();
    test_bad_meter_wh();
    test_bad_pv();
    test_bad_unbalance();
    test_bad_charger();
    test_config_errors();
    test_overload_and_errors();

    if (g_failures) {
        fprintf(stderr, "taiqu-pack host test FAIL: %d/%d checks failed\n",
                g_failures, g_checks);
        return 1;
    }
    printf("taiqu-pack host test PASS: %d checks\n", g_checks);
    return 0;
}
