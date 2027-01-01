/* marine-pack seed: vessel hybrid power (genset / shore / battery) pure
 * decision core.
 *
 * Sign conventions: battery_power_kw positive = discharge, negative = charge
 * (advisory point-publish value only; this package never actuates equipment).
 * mode and alarm enums are published as numeric codes; the shell also logs
 * their symbolic names.
 *
 * The evaluator is a pure step function over injected inputs: no IO, no
 * clock, no heap, no writable globals. Voyage accumulators live in the
 * caller-owned marine_state_t.
 */
#ifndef MARINE_H
#define MARINE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MARINE_MODE_INVALID = 0,
    MARINE_MODE_SHORE = 1,
    MARINE_MODE_GENSET = 2,
    MARINE_MODE_HYBRID_ASSIST = 3,
    MARINE_MODE_BATTERY_ONLY = 4,
    MARINE_MODE_SHORE_GENSET = 5
} marine_mode_t;

typedef enum {
    MARINE_ALARM_OK = 0,
    MARINE_ALARM_WARN = 1,
    MARINE_ALARM_CRITICAL = 2,
    MARINE_ALARM_DATA_INVALID = 3
} marine_alarm_t;

typedef struct {
    double genset_rated_kw;
    double shore_capacity_kw;
    double soc_reserve_pct;
    double soc_charge_target_pct;
    double battery_max_charge_kw;
    double battery_max_discharge_kw;
    double assist_load_pct;
    double shed_load_pct;
    double fuel_density_kg_per_l;
    double max_age_s;
    double max_dt_s;
} marine_config_t;

typedef struct {
    double genset_kw;
    double shore_connected;   /* exactly 0 or 1 */
    double shore_kw;
    double load_kw;
    double battery_soc_pct;   /* 0..100 */
    double fuel_flow_lph;
    double speed_kn;
    double dt_s;
    double voyage_reset;      /* exactly 0 or 1 */
    double data_age_s;
    bool quality_good;        /* false when any host read failed / bad */
} marine_input_t;

typedef struct {
    double voyage_fuel_l;
    double voyage_load_energy_kwh;
    double voyage_genset_energy_kwh; /* internal: feeds SFC, not published */
    double voyage_distance_nm;
} marine_state_t;

typedef struct {
    marine_mode_t mode;
    double genset_load_pct;
    double battery_power_kw;    /* + discharge / - charge (advisory) */
    double shore_import_kw;
    int load_shed_tier;         /* advisory: 0 none, 1 soft, 2 hard */
    double voyage_fuel_l;
    double voyage_energy_kwh;   /* load energy accumulator */
    double voyage_distance_nm;
    double fuel_per_nm;         /* -1 sentinel when no distance */
    double sfc_g_per_kwh;       /* -1 sentinel when no genset energy */
    marine_alarm_t alarm;
    bool valid;
    marine_state_t next_state;
} marine_decision_t;

/* Seed defaults (retune per vessel before deployment). */
extern const marine_config_t marine_default_config;

bool marine_config_valid(const marine_config_t *cfg);
void marine_state_init(marine_state_t *state);
const char *marine_mode_name(marine_mode_t mode);
const char *marine_alarm_name(marine_alarm_t alarm);

/* One decision step. Pure: same (cfg, state, input) -> same decision. */
marine_decision_t marine_evaluate(const marine_config_t *cfg,
                                  const marine_state_t *state,
                                  const marine_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* MARINE_H */
