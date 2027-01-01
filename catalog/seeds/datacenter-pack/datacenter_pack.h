/* datacenter-pack seed: small/medium data-center power distribution core.
 *
 * Single-window snapshot, pure C11, no SDK, no heap, no file, no locks, no
 * writable globals.  All state is caller-owned; the .eapp shell
 * (datacenter_pack_app.c) reads the host points, feeds this core once per
 * tick, and publishes the snapshot.
 *
 * Scope (specification):
 *   1. Dual utility feeds (feed A / feed B active power, W) plus UPS input /
 *      output active power (W) and PDU / IT load (W) monitoring.
 *   2. PUE = (feed_a_w + feed_b_w) / it_load_w.  Total facility power is
 *      measured at the two utility feeds; IT load is measured at the PDU
 *      output, so UPS and cooling losses are included in the numerator.
 *      A tick with it_load_w <= 0 or total facility power < IT load is
 *      physically inconsistent and fails closed (DCP_ERR_RANGE).
 *   3. Per-PDU-branch (4 branches) phase-current monitoring (A/B/C):
 *        load_permille = round_half_up(max(ia,ib,ic) * 1000 / rated_a)
 *        unbalance_permille = round_half_up(
 *            max(|3*ia-sum|, |3*ib-sum|, |3*ic-sum|) * 1000 / sum)
 *        sum = ia + ib + ic; sum == 0 -> unbalance 0 (valid, no alarm).
 *      Alarm (strict >) when branch load_permille > overload_permille or
 *      unbalance_permille > unbalance_limit_permille.
 *   4. UPS backup runtime ESTIMATE (explicitly approximate, configuration
 *      driven): usable battery Wh = battery_wh * dod_permille/1000 *
 *      aging_permille/1000; AC-equivalent Wh = usable * efficiency/1000;
 *      runtime_min = floor(AC-equivalent Wh * 60 / ups_output_w).
 *      The model assumes a constant load and a constant effective battery
 *      voltage/discharge curve: it ignores Peukert's law, temperature,
 *      battery age nonlinearity, inverter overload/efficiency curves and
 *      breaker coordination.  Every coefficient is configurable in
 *      dcp_config_t; it is an engineering estimate, NOT a guaranteed
 *      runtime or a vendor battery datasheet curve.
 *
 * Outputs (one dcp_output_t snapshot):
 *   pue, ups_runtime_min (floored whole minutes), max_branch_load_permille,
 *   max_unbalance_permille, alarm_flags (bitmask below).
 *
 * Alarm flag bits:
 *   DCP_ALARM_OVERLOAD     any branch load_permille > overload_permille
 *   DCP_ALARM_UNBALANCE    any branch unbalance_permille > limit
 *   DCP_ALARM_LOW_RUNTIME  ups_runtime_min < runtime_alarm_min
 *   DCP_ALARM_PUE_HIGH     (total_facility_w * 1000) > (it_load_w * pue_alarm_permille)
 *
 * Invariants when dcp_evaluate returns DCP_OK:
 *   - outputs are finite; pue >= 1.0; ups_runtime_min >= 0.0;
 *   - max_branch_load_permille / max_unbalance_permille are the exact max
 *     over all 4 branches (0 if all zero); alarm bits correspond exactly
 *     to the strict threshold comparisons above;
 *   - evaluation is stateless: same config+input yields same output.
 * On any non-OK return (NULL / invalid config / out-of-range or
 * inconsistent input), out is zeroed in full (fail-closed, no fake data).
 *
 * Non-goals: no energy accumulation/TOU billing, no harmonic/THD analysis,
 * no breaker trip control, no Modbus/SNMP/Redfish drivers, no real battery
 * management system model, no certification claim (PUE/runtime are
 * monitoring estimates).
 */
#ifndef DATACENTER_PACK_H
#define DATACENTER_PACK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DCP_BRANCH_COUNT 4u
#define DCP_MIN_RATED_CURRENT_A 0.1
#define DCP_MAX_CURRENT_A 2000.0
#define DCP_MAX_POWER_W 1000000000.0
#define DCP_MAX_BATTERY_WH 1000000.0

#define DCP_ALARM_OVERLOAD 0x01u
#define DCP_ALARM_UNBALANCE 0x02u
#define DCP_ALARM_LOW_RUNTIME 0x04u
#define DCP_ALARM_PUE_HIGH 0x08u

typedef enum {
    DCP_OK = 0,
    DCP_ERR_NULL = -1,
    DCP_ERR_CONFIG = -2,
    DCP_ERR_RANGE = -3 /* input out of range or inconsistent */
} dcp_status_t;

typedef struct {
    /* Example PDU branch breaker ratings in amps; retune per site/panel. */
    double branch_rated_a[DCP_BRANCH_COUNT];
    int32_t overload_permille;        /* 1..2000, default 1000 (100%) */
    int32_t unbalance_limit_permille; /* 1..1000, default 200 (20%) */
    int32_t pue_alarm_permille;       /* 1000..10000, default 1500 */
    /* UPS runtime APPROXIMATION inputs (see formula above). */
    double ups_battery_wh;            /* (0, 1e6] */
    int32_t ups_dod_permille;         /* 1..1000, default 800 (80% DoD) */
    int32_t ups_efficiency_permille;  /* 1..1000, default 950 (95%) */
    int32_t ups_aging_permille;       /* 1..1000, default 900 (90%) */
    int32_t runtime_alarm_min;        /* 0..1440, default 10; 0 disables */
} dcp_config_t;

typedef struct {
    double feed_a_w;  /* utility feed A active power, W, [0, 1e9] */
    double feed_b_w;  /* utility feed B active power, W, [0, 1e9] */
    double ups_input_w;  /* UPS input active power, W, [0, 1e9]; 0 ok */
    double ups_output_w; /* UPS output active power, W, (0, 1e9] */
    double it_load_w;    /* PDU / IT load power, W, (0, 1e9] */
    double branch_phase_a[DCP_BRANCH_COUNT][3]; /* [branch][A,B,C] amps */
} dcp_input_t;

typedef struct {
    double pue; /* total facility / IT load */
    double ups_runtime_min; /* floored whole minutes, approximate */
    int32_t max_branch_load_permille;
    int32_t max_unbalance_permille;
    uint32_t alarm_flags;
} dcp_output_t;

/* Fill cfg with example defaults (branch ratings 32/32/16/16 A, thresholds
 * above, battery 1000 Wh @ 800permille DoD, 950permille eff, 900permille
 * aging).  NULL is a no-op. */
void dcp_config_default(dcp_config_t *cfg);

/* Validate cfg and in, then compute one snapshot into out.  Returns DCP_OK
 * on success; otherwise out is zeroed and DCP_ERR_NULL / DCP_ERR_CONFIG /
 * DCP_ERR_RANGE is returned. */
dcp_status_t dcp_evaluate(const dcp_config_t *cfg, const dcp_input_t *in,
                          dcp_output_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DATACENTER_PACK_H */
