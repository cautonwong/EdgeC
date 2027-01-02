/* hvac-coldchain-pack seed: cold-chain multi-zone temperature adjudication +
 * AHU energy-saving advisory state machine, pure C11 decision core.
 *
 * Two coupled parts, both advisory only (this core never drives equipment):
 *
 * 1. Cold-chain zone adjudication (up to HVAC_MAX_ZONES = 4 configured
 *    zones, each with its own target band [low_c, high_c] and hysteresis
 *    margin hyst_c):
 *      zone_state: IN_BAND -> HIGH when temp > high; IN_BAND -> LOW when
 *                  temp < low;
 *                  HIGH leaves when temp < high - hyst (to LOW if temp < low,
 *                  else IN_BAND); LOW leaves when temp > low + hyst (to HIGH
 *                  if temp > high, else IN_BAND).
 *      excursion_s[i]            cumulative dt while zone i is out of band
 *                                (never resets; state lifetime accumulator);
 *      continuous_excursion_s[i] contiguous out-of-band seconds, reset to 0
 *                                as soon as zone i is IN_BAND.
 *    Worst zone on a valid tick = argmax over zones of
 *      dev_i = max(temp_i - high_i, low_i - temp_i)  (ties: lowest index).
 *    excursion_s output is the worst zone's cumulative excursion seconds.
 *
 * 2. AHU energy-saving advisory state machine (NORMAL / ECONOMY / ALARM /
 *    SAFE):
 *      SAT reset: hottest_dev = max_i(temp_i - mid_i), mid_i =
 *      (low_i + high_i)/2. Linear reset inside [sat_min_c, sat_max_c]:
 *        sat = sat_max - (sat_max - sat_min) * clamp(hottest_dev / span, 0, 1)
 *      (hottest_dev <= 0 -> sat_max; >= span -> sat_min; span/2 -> midpoint).
 *      DCV: CO2 -> damper opening piecewise linear:
 *        co2 <= co2_low_ppm -> damper_min_pct
 *        co2 >= co2_high_ppm -> damper_max_pct
 *        else linear in between.
 *      ECONOMY (low load) latch: enter when co2_ppm <= economy_co2_enter_ppm
 *      AND load_dev_c <= economy_dev_enter_c; exit when co2_ppm >=
 *      economy_co2_exit_ppm OR load_dev_c >= economy_dev_exit_c, where
 *      load_dev_c = max(hottest_dev, return_air_temp_c - mid_hot), mid_hot
 *      being the midpoint of the hottest zone.
 *      ALARM: latched true once any continuous_excursion_s[i] >=
 *      excursion_alarm_s, cleared when all zones are IN_BAND.
 *      Precedence on valid ticks: ALARM > ECONOMY > NORMAL.
 *      SAFE (data invalid): any invalid input/config/state immediately
 *      enters SAFE; outputs hold safe values (SAT = midpoint of
 *      [sat_min_c, sat_max_c], damper = damper_min_pct, valid = false) while
 *      preserving zone states, cumulative excursions and the economy latch
 *      (state is not polluted). Recovery requires safe_recovery_ticks
 *      consecutive valid ticks; the tick that reaches the threshold exits
 *      SAFE and runs a normal evaluation.
 *
 * Pure C11: no heap, no clock, no file/network IO, no writable globals.
 * All storage is caller-owned (hvac_state_t); hvac_state_init() must be
 * called first. All faults fail closed (valid=0, mode=SAFE, alarm
 * DATA_INVALID, sat/damper sentinels or safe defaults) with a distinct
 * reason enum.
 */
#ifndef HVAC_COLDCHAIN_H
#define HVAC_COLDCHAIN_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HVAC_MAX_ZONES 4u
#define HVAC_STATE_MAGIC 0x48564143u /* "HVAC" */

typedef enum {
    HVAC_ZONE_IN_BAND = 0,
    HVAC_ZONE_HIGH = 1,
    HVAC_ZONE_LOW = 2
} hvac_zone_state_t;

typedef enum {
    HVAC_MODE_NORMAL = 0,
    HVAC_MODE_ECONOMY = 1,
    HVAC_MODE_ALARM = 2,
    HVAC_MODE_SAFE = 3
} hvac_mode_t;

typedef enum {
    HVAC_ALARM_OK = 0,
    HVAC_ALARM_EXCURSION = 1,
    HVAC_ALARM_DATA_INVALID = 2
} hvac_alarm_t;

typedef enum {
    HVAC_REASON_OK = 0,
    HVAC_REASON_QUALITY = 1,        /* quality_good false / host read failed */
    HVAC_REASON_STALE = 2,          /* data_age_s > max_age_s */
    HVAC_REASON_RANGE = 3,          /* NaN/Inf/range/dt/age bound violation */
    HVAC_REASON_CONFIG = 4,         /* NULL or invalid config */
    HVAC_REASON_ARG = 5,            /* NULL/uninitialised/tampered state or input */
    HVAC_REASON_SAFE_RECOVERING = 6 /* valid tick, still counting SAFE recovery */
} hvac_reason_t;

typedef struct {
    unsigned zone_count;              /* 1..HVAC_MAX_ZONES */
    double zone_low_c[HVAC_MAX_ZONES];
    double zone_high_c[HVAC_MAX_ZONES];
    double zone_hyst_c[HVAC_MAX_ZONES]; /* >=0; high - low > 2*hyst */
    double sat_min_c;                 /* < sat_max_c */
    double sat_max_c;
    double sat_reset_span_c;          /* >0; hottest_dev for full reset */
    double co2_low_ppm;               /* >=0, < co2_high_ppm */
    double co2_high_ppm;
    double damper_min_pct;            /* >=0, < damper_max_pct <= 100 */
    double damper_max_pct;
    double excursion_alarm_s;         /* >0; continuous out-of-band alarm */
    double economy_co2_enter_ppm;     /* >=0, < economy_co2_exit_ppm */
    double economy_co2_exit_ppm;
    double economy_dev_enter_c;       /* >=0, < economy_dev_exit_c */
    double economy_dev_exit_c;
    double max_age_s;                 /* >0 */
    double max_dt_s;                  /* >0 */
    unsigned safe_recovery_ticks;     /* 1..1000 consecutive valid ticks */
} hvac_config_t;

typedef struct {
    double zone_temp_c[HVAC_MAX_ZONES]; /* used entries: 0..zone_count-1 */
    double co2_ppm;
    double return_air_temp_c;
    double dt_s;
    double data_age_s;
    bool quality_good;                  /* false when any host read failed */
} hvac_input_t;

typedef struct {
    uint32_t magic;
    hvac_zone_state_t zone_state[HVAC_MAX_ZONES];
    double excursion_s[HVAC_MAX_ZONES];
    double continuous_excursion_s[HVAC_MAX_ZONES];
    bool alarm_active;
    bool economy_active;
    hvac_mode_t mode;
    unsigned recovery_count; /* consecutive valid ticks while in SAFE */
} hvac_state_t;

typedef struct {
    hvac_zone_state_t zone_states[HVAC_MAX_ZONES];
    int zone_worst_index; /* 0..zone_count-1 */
    hvac_zone_state_t zone_worst_state;
    double excursion_s; /* cumulative out-of-band seconds of worst zone */
    double sat_setpoint_c;
    double damper_pct;
    hvac_mode_t ahu_mode;
    hvac_alarm_t alarm;
    bool valid;
    hvac_reason_t reason;
    hvac_state_t next_state;
} hvac_decision_t;

/* Seed defaults: 4 zones (zones 1-2 chilled 2..8 degC, zones 3-4 frozen
 * -25..-18 degC, hysteresis 0.5 degC), SAT 12..18 degC with 3 degC reset
 * span, DCV CO2 600..1200 ppm -> damper 10..100 %, excursion alarm 300 s,
 * economy enter <=800 ppm / <=0.5 degC, exit >=1000 ppm / >=1.5 degC,
 * max age 60 s, max dt 600 s, 2-tick SAFE recovery. Retune per site. */
extern const hvac_config_t hvac_default_config;

bool hvac_config_valid(const hvac_config_t *cfg);
void hvac_state_init(hvac_state_t *state);
bool hvac_state_valid(const hvac_state_t *state);
const char *hvac_zone_state_name(hvac_zone_state_t state);
const char *hvac_mode_name(hvac_mode_t mode);
const char *hvac_alarm_name(hvac_alarm_t alarm);
const char *hvac_reason_name(hvac_reason_t reason);

/* One decision tick. Pure: same (cfg, state, input) -> same decision.
 * Fail-closed ticks never advance zone states, cumulative excursions or the
 * economy latch; only mode=SAFE and recovery_count are reset. */
hvac_decision_t hvac_evaluate(const hvac_config_t *cfg,
                              const hvac_state_t *state,
                              const hvac_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* HVAC_COLDCHAIN_H */
