/* basestation-energy-pack seed: 基站市电/油机/蓄电池/光伏混合供电 pure
 * decision core.
 *
 * Pure C11 step function: no IO, no clock, no heap, no writable globals.
 * All state lives in the caller-owned basestation_energy_state_t. The .eapp
 * shell (basestation_energy_app.c) reads synthetic tags through the SDK,
 * calls basestation_energy_evaluate(), publishes the outputs and logs one
 * line per tick. Commands are advisory publishes only: the package never
 * drives a genset, battery or PV inverter directly.
 *
 * Power sign conventions:
 *   battery_power_kw  > 0 discharge, < 0 charge
 *   grid_import_kw   >= 0 import from the grid (grid unavailable -> 0)
 *   net_load_kw       = max(load_kw - pv_kw, 0); 0 when PV covers the load
 *
 * Fail-closed order (documented in one place):
 *   1. invalid config                  -> valid=false, alarm=data_invalid,
 *                                         mode=invalid, genset_cmd=hold,
 *                                         backup_hours=-1 sentinel, zeros
 *   2. null state/input, bad quality,
 *      non-finite/out-of-range input,
 *      age_s > max_age_s, bad state    -> same fail-closed decision, and
 *                                         next_state is left untouched
 *   3. valid tick                      -> backup estimate, mode/power,
 *                                         genset command, alarm
 *
 * Backup-hours estimate: usable_kwh = max(soc-reserve,0)/100*capacity;
 * net = max(load-pv,0); net > 0 -> backup = min(usable/net, 999.0) with
 * usable == 0 -> 0.0; net == 0 -> finite sentinel 999.0 (never inf/nan).
 * In the invalid path backup_hours is the distinct sentinel -1.0 and
 * valid=false. These are estimation conventions, not a runtime guarantee.
 */
#ifndef BASESTATION_ENERGY_H
#define BASESTATION_ENERGY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Finite upper-bound sentinel for "no battery deficit under current PV"
 * (pv_kw >= load_kw) or for an estimate capped at the same ceiling. */
#define BASESTATION_ENERGY_BACKUP_HOURS_UNBOUNDED 999.0
/* Distinct sentinel emitted only on the invalid/config-error path; never a
 * real backup estimate. valid=false disambiguates it. */
#define BASESTATION_ENERGY_BACKUP_HOURS_INVALID (-1.0)
#define BASESTATION_ENERGY_SOC_MAX_PCT 100.0

typedef enum {
    BASESTATION_MODE_INVALID = 0,    /* fail-closed: bad data/config */
    BASESTATION_MODE_GRID = 1,       /* grid available, grid supplies net */
    BASESTATION_MODE_BATTERY = 2,    /* grid absent, battery supports load */
    BASESTATION_MODE_GENSET = 3,     /* grid absent, genset observed running */
    BASESTATION_MODE_PV_SURPLUS = 4  /* pv_kw >= load_kw (net == 0) */
} basestation_energy_mode_t;

typedef enum {
    BASESTATION_GENSET_HOLD = 0,
    BASESTATION_GENSET_START = 1,
    BASESTATION_GENSET_STOP = 2
} basestation_energy_genset_cmd_t;

typedef enum {
    BASESTATION_ALARM_OK = 0,
    BASESTATION_ALARM_WARN = 1,
    BASESTATION_ALARM_CRITICAL = 2,
    BASESTATION_ALARM_DATA_INVALID = 3
} basestation_energy_alarm_t;

typedef struct {
    double battery_capacity_kwh;        /* > 0 */
    double soc_reserve_pct;             /* 0 <= reserve < start */
    double soc_genset_start_pct;        /* reserve < start < stop */
    double soc_genset_stop_pct;         /* start < stop <= 100 */
    double min_genset_run_s;            /* >= 0 */
    double min_genset_off_s;            /* >= 0 */
    double battery_max_charge_kw;       /* > 0 */
    double battery_max_discharge_kw;    /* > 0 */
    double valley_charge_target_soc_pct;/* reserve <= target <= 100 */
    uint32_t peak_start_hour;           /* 0..23, half-open [start,end) */
    uint32_t peak_end_hour;             /* 0..23, != start; wrap if >start */
    uint32_t valley_start_hour;         /* 0..23, half-open [start,end) */
    uint32_t valley_end_hour;           /* 0..23, != start; wrap if >start */
    double backup_warn_hours;           /* > 0 */
    double backup_critical_hours;       /* >= 0 and <= warn */
    double max_age_s;                   /* > 0; age_s > this is stale */
    double fuel_warn_pct;               /* 0..100; fuel_pct <= this warns */
} basestation_energy_config_t;

typedef struct {
    bool grid_available;
    double load_kw;            /* >= 0 */
    double pv_kw;              /* >= 0 */
    double battery_soc_pct;    /* 0..100 */
    double fuel_pct;           /* 0..100 percent (unit chosen: percent) */
    bool genset_running;
    double now_s;              /* >= 0; hour-of-day = fmod(now_s,86400) */
    double age_s;              /* >= 0, <= max_age_s */
    bool quality_good;         /* false when any point read/quality bad */
} basestation_energy_input_t;

typedef struct {
    bool initialized;
    bool genset_running;       /* last observed genset run state */
    double state_since_s;      /* now_s when that state began */
} basestation_energy_state_t;

typedef struct {
    basestation_energy_mode_t mode;
    double backup_hours;       /* estimate or sentinel, always finite */
    double usable_kwh;         /* usable energy above reserve */
    double net_load_kw;        /* max(load - pv, 0) */
    double battery_power_kw;   /* + discharge, - charge */
    double grid_import_kw;     /* >= 0 */
    basestation_energy_genset_cmd_t genset_cmd;
    basestation_energy_alarm_t alarm;
    bool valid;
    basestation_energy_state_t next_state;
} basestation_energy_decision_t;

/* Runnable defaults for a small basestation site. Sites MUST retune
 * capacity, thresholds, power caps and hour windows before deployment. */
extern const basestation_energy_config_t basestation_energy_default_config;

bool basestation_energy_config_valid(const basestation_energy_config_t *cfg);

/* Reset caller-owned state and validate cfg (NULL cfg uses the default
 * config). Returns false on a NULL state or an invalid config; the state is
 * still reset when non-NULL. */
bool basestation_energy_init(basestation_energy_state_t *state,
                             const basestation_energy_config_t *cfg);

const char *basestation_energy_mode_name(basestation_energy_mode_t mode);
const char *basestation_energy_genset_cmd_name(
    basestation_energy_genset_cmd_t cmd);
const char *basestation_energy_alarm_name(basestation_energy_alarm_t alarm);

/* One decision step. Pure: same (cfg, state, input) -> same decision. */
basestation_energy_decision_t basestation_energy_evaluate(
    const basestation_energy_config_t *cfg,
    const basestation_energy_state_t *state,
    const basestation_energy_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* BASESTATION_ENERGY_H */
