/* mining-oilgas-pack seed (.eapp, native, ABI v2): oil & gas / mining
 * production-site decision core -- load aggregation (pumpjack, compressor,
 * vent fan), demand-cap headroom / advisory shedding, cumulative energy and
 * peak hold, and CH4 (%LEL) / H2S (ppm) gas alarm classification.
 *
 * Pure C11 core: no heap, no file/network IO, no clock, no writable globals.
 * All thresholds and addresses are PLACEHOLDER examples; the site must set
 * them per applicable regulations and its own safety assessment.
 *
 * HONEST BOUNDARY: this is a placeholder seed, not field-proven equipment.
 * Gas outputs are an ALARM SURFACE ONLY -- there is no interlock, trip,
 * trip-relay or control write anywhere in this pack.  It is NOT
 * explosion-proof equipment and NOT a substitute for a Safety Instrumented
 * System (SIS).  Profiles under profiles/ are UNCHECKED placeholders with no
 * real device/site evidence; all test data is synthetic.
 *
 * Evaluation order (fail-closed, fixed):
 *   1. cfg == NULL or config invalid -> valid=false, reason=config_error,
 *      gas_alarm_level=3, ch4_level=3, h2s_level=3, total/headroom/advisory
 *      =0, energy/peak frozen at the state values (never advanced).
 *   2. inputs_valid=false, any non-finite input, any load kW<0, ch4<0 or
 *      h2s<0, age_ms>stale_limit_ms, gas_online=false, dt_s<=0 or
 *      dt_s>3600 -> valid=false, reason=invalid, gas_alarm_level=3,
 *      ch4_level=3, h2s_level=3, total/headroom/advisory=0, energy/peak
 *      frozen.  Never publish "normal" on bad gas data.
 *   3. Otherwise valid=true:
 *        total_kw   = sum of ONLINE loads only (offline loads excluded);
 *        degraded   = any load offline;
 *        reason     = degraded ? degraded_offline : ok;
 *        energy_kwh += total_kw * dt_s / 3600 (cumulative);
 *        peak_kw    = max(peak_kw, total_kw)   (hold);
 *        headroom_kw= demand_cap_kw - total_kw (signed);
 *        shed_advisory_kw = max(0, total_kw - demand_cap_kw) (ADVISORY ONLY);
 *        gas level: >100 -> overrange (level=2, fail toward alarm),
 *                   >=alarm -> 2, >=warn -> 1, else 0 (boundaries inclusive,
 *                   not invalid);
 *        gas_alarm_level = max(ch4_level, h2s_level).
 *      Gas overrange (ch4_pct_lel>100 or h2s_ppm>100) is NOT invalid: that
 *      gas is classified level=2 and overrange=true.
 */
#ifndef MINING_OILGAS_H
#define MINING_OILGAS_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Gas level vocabulary: 0 normal, 1 warn, 2 alarm, 3 unknown/fault. */
#define MINING_OILGAS_LEVEL_NORMAL 0
#define MINING_OILGAS_LEVEL_WARN 1
#define MINING_OILGAS_LEVEL_ALARM 2
#define MINING_OILGAS_LEVEL_UNKNOWN 3

typedef enum {
    MINING_OILGAS_REASON_OK = 0,
    MINING_OILGAS_REASON_DEGRADED_OFFLINE = 1,
    MINING_OILGAS_REASON_INVALID = 2,
    MINING_OILGAS_REASON_CONFIG_ERROR = 3
} mining_oilgas_reason_t;

typedef struct {
    double demand_cap_kw;      /* > 0 */
    double ch4_warn_pct_lel;   /* >= 0, < ch4_alarm */
    double ch4_alarm_pct_lel;  /* > ch4_warn, <= 100 */
    double h2s_warn_ppm;       /* >= 0, < h2s_alarm */
    double h2s_alarm_ppm;      /* > h2s_warn, <= 100 */
    double stale_limit_ms;     /* > 0; age_ms > stale_limit_ms is stale */
} mining_oilgas_config_t;

typedef struct {
    double pumpjack_kw;        /* >= 0 */
    double compressor_kw;      /* >= 0 */
    double vent_fan_kw;        /* >= 0 */
    bool pumpjack_online;
    bool compressor_online;
    bool vent_fan_online;
    double ch4_pct_lel;        /* >= 0; > 100 is overrange, not invalid */
    double h2s_ppm;            /* >= 0; > 100 is overrange, not invalid */
    bool gas_online;
    double age_ms;             /* > stale_limit_ms is stale */
    bool inputs_valid;         /* host quality flag */
    double dt_s;               /* 0 < dt_s <= 3600 */
} mining_oilgas_input_t;

typedef struct {
    double energy_kwh;         /* cumulative, kWh */
    double peak_kw;            /* hold, kW */
} mining_oilgas_state_t;

typedef struct {
    bool valid;
    double total_kw;           /* online loads only */
    double energy_kwh;         /* cumulative after this tick (frozen if !valid) */
    double peak_kw;            /* hold after this tick (frozen if !valid) */
    double headroom_kw;        /* demand_cap_kw - total_kw (signed) */
    double shed_advisory_kw;   /* max(0, total_kw - demand_cap_kw), ADVISORY */
    int ch4_level;             /* 0/1/2, or 3 unknown/fault */
    int h2s_level;             /* 0/1/2, or 3 unknown/fault */
    int gas_alarm_level;       /* max(ch4_level, h2s_level) */
    bool degraded;             /* any load offline */
    bool overrange;            /* ch4 > 100 %LEL or h2s > 100 ppm */
    mining_oilgas_reason_t reason;
} mining_oilgas_output_t;

/* Default placeholder config: cap 120 kW, CH4 warn/alarm 20/40 %LEL,
 * H2S warn/alarm 10/20 ppm, stale 5000 ms. */
extern const mining_oilgas_config_t mining_oilgas_default_config;

bool mining_oilgas_config_valid(const mining_oilgas_config_t *cfg);

/* Evaluate one tick.  `state` is read and updated only on valid ticks; a
 * NULL state is treated as zeroed storage (no persistence). */
mining_oilgas_output_t mining_oilgas_evaluate(
    const mining_oilgas_config_t *cfg, const mining_oilgas_input_t *in,
    mining_oilgas_state_t *state);

const char *mining_oilgas_reason_name(mining_oilgas_reason_t reason);

#ifdef __cplusplus
}
#endif

#endif /* MINING_OILGAS_H */
