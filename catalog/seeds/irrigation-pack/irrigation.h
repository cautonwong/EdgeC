/* irrigation-pack seed: agricultural irrigation pure decision core.
 *
 * Pure C11 step function: zero heap, no file/network IO, no clock, no
 * writable globals, statically bounded (max 8 zones), integer-only
 * arithmetic (deci-% moisture, seconds, deci-mm rain, deci-C air temp,
 * W, L/min).
 *
 * Units and ranges:
 *   moisture_dp  : deci-percent (0.1 %), valid [0, 1000]
 *   time         : integer seconds
 *   rain         : deci-millimetre (0.1 mm)
 *   air temp     : deci-degree Celsius (0.1 C)
 *   power        : watts
 *   flow         : litres per minute
 *
 * Semantics implemented by irrigation_tick (documented per rule):
 *
 * 1. Config validation (invalid -> IRRIGATION_ERR_CONFIG):
 *    zone_count 1..8; 0 < start_moisture_dp < stop_moisture_dp <= 1000;
 *    confirm_ticks >= 1; max_concurrent 1..zone_count;
 *    max_starts_per_tick 1..zone_count; min_on_s >= 0; min_off_s >= 0;
 *    max_run_s > 0; daily_volume_cap_l > 0; flow_l_per_min > 0;
 *    rain_skip_dmm >= 0 (0 disables rain skip); frost_temp_dc any
 *    deci-C; pump_rated_w > 0; 0 <= pv_min_w <= pump_rated_w;
 *    grid_assist any bool; no_rise_timeout_s > 0; no_rise_min_dp >= 0;
 *    max_jump_dp > 0.
 *
 * 2. Input validation, state/output untouched on error:
 *    null pointer -> IRRIGATION_ERR_INVALID_ARG;
 *    state not initialised with a valid config -> IRRIGATION_ERR_CONFIG;
 *    dt_s <= 0 -> IRRIGATION_ERR_DT;
 *    rain_dmm_tick < 0 or pv_power_w < 0 -> IRRIGATION_ERR_INVALID_ARG.
 *
 * 3. Bad sensor zone (invalid bit, moisture outside [0,1000], or jump
 *    |moisture - prev_valid| > max_jump_dp when a prev exists):
 *    valve closed, demand cleared, confirm cleared, sensor_bad and
 *    degraded bits set, bad_s += dt_s, prev valid value is NOT updated,
 *    and no threshold / no-rise decision is taken on the bad sample.
 *    If every zone is bad the pump is off (fail-closed).
 *
 * 4. Moisture threshold with hysteresis + confirmation:
 *    moisture < start -> dry_confirm++ (saturating at confirm_ticks);
 *      demand latches true once dry_confirm >= confirm_ticks.
 *    moisture >= stop -> demand cleared, dry_confirm cleared.
 *    start <= moisture < stop -> dry_confirm cleared, demand retained
 *      (a running zone does not stop when moisture recovers past start;
 *      it stops only at stop, min_on_s, or a forced stop).
 *
 * 5. Rain / forecast skip: rain_today_dmm accumulates every tick;
 *    when (rain_skip_dmm > 0 and rain_today_dmm >= rain_skip_dmm) or
 *    forecast_rain is true, new starts are forbidden; zones already
 *    running continue until stop/limit. (README states this choice.)
 *
 * 6. Frost protection: air_temp_dc <= frost_temp_dc forbids new starts
 *    and force-stops running zones (valve closed, pump may stop);
 *    demand is retained.
 *
 * 7. Rotation scheduling: candidates are zones that are healthy (not
 *    bad sensor, not valve fault, not no-rise latched, not daily
 *    volume blocked, not in alarm-protection state), have demand, are
 *    not running, and off_s >= min_off_s (initially treated as long
 *    off). Lowest moisture_dp wins; ties go to the smallest forward
 *    distance from ring_cursor. After every start cursor moves to
 *    (started zone + 1) mod zone_count. Starts per tick are capped by
 *    max_starts_per_tick and total running by max_concurrent (pump
 *    capacity). Protections (bad sensor / valve fault / pump fault /
 *    frost / PV pause) force valves closed before start selection so
 *    freed capacity can be reused by other zones in the same tick.
 *
 * 8. PV pumping gate: pump may run when pv_power_w >= pv_min_w or
 *    grid_assist is true. When closed, new starts are forbidden and
 *    running zones are paused (valve closed, paused_mask bit set,
 *    demand retained, off_s starts counting from the pause tick);
 *    restart still requires off_s >= min_off_s. pump_on is true iff
 *    running_count > 0.
 *    Energy accounting (integer numerator accumulation): when pump_on,
 *    pv_used_w = min(pv_power_w, pump_rated_w) and
 *    grid_used_w = pump_rated_w - pv_used_w. pv_energy_wh =
 *    accumulated(pv_used_w * dt_s) / 3600 and grid_energy_wh likewise.
 *    Water accounting: every running zone accumulates
 *    vol_num += flow_l_per_min * dt_s (L * 60); volume_today_l =
 *    vol_num / 60 and volume_total_l is the sum of zone volume_today_l.
 *
 * 9. Pump fault degradation: pump_fault true forces all valves closed,
 *    pump_on = 0, sets alarm + degraded for all zones, retains demand
 *    and forbids starts while active; after clearing, normal scheduling
 *    resumes (subject to min_off_s). A valve-faulted zone has its valve
 *    closed and is degraded; other zones keep rotating.
 *
 * 10. Stops: a zone stops normally only when demand is clear and
 *    run_s >= min_on_s. Forced stops ignore min_on_s and are evaluated
 *    in this order for running zones: max_run_s reached -> stop, alarm
 *    episode++, demand cleared, confirm cleared (anti-flood, must
 *    re-confirm); daily volume cap reached (volume_today_l >=
 *    daily_volume_cap_l) -> stop, blocked_mask latched for the day so
 *    the zone cannot restart today, alarm episode++; no-rise protection
 *    (run_s >= no_rise_timeout_s and current moisture <= start moisture
 *    + no_rise_min_dp) -> stop, no-rise latched for the day (no restart
 *    today), degraded + alarm, demand retained.
 *
 * 11. irrigation_new_day(): clears rain_today_dmm and per-zone daily
 *    volume_today, blocked and no-rise latches and alarm episode counts
 *    (host calls at day boundary; the core has no clock). Accumulated
 *    pv_energy_wh / grid_energy_wh are NOT cleared.
 *
 * Output masks are bitmaps over zone index 0..zone_count-1:
 *   alarm_mask: bit set for pump fault (all zones), max_run event this
 *     tick, volume-cap transition this tick, or while blocked /
 *     no-rise latched for the day.
 *   degraded_mask: bad sensor, valve fault, pump fault (all zones), or
 *     no-rise latched.
 */
#ifndef IRRIGATION_H
#define IRRIGATION_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IRRIGATION_MAX_ZONES 8

typedef enum {
    IRRIGATION_OK = 0,
    IRRIGATION_ERR_INVALID_ARG = 1,
    IRRIGATION_ERR_CONFIG = 2,
    IRRIGATION_ERR_DT = 3
} irrigation_status_t;

typedef struct {
    int32_t zone_count;            /* 1..8 */
    int32_t start_moisture_dp;     /* 0 < start < stop <= 1000, deci-% */
    int32_t stop_moisture_dp;      /* start < stop <= 1000, deci-% */
    int32_t confirm_ticks;         /* >= 1 */
    int32_t max_concurrent;        /* 1..zone_count */
    int32_t max_starts_per_tick;   /* 1..zone_count */
    int64_t min_on_s;              /* >= 0 */
    int64_t min_off_s;             /* >= 0 */
    int64_t max_run_s;             /* > 0, max continuous run */
    int64_t daily_volume_cap_l;    /* > 0, per-zone daily litres cap */
    int64_t flow_l_per_min;        /* > 0, shared per-zone flow */
    int32_t rain_skip_dmm;         /* >= 0, 0 = rain skip disabled */
    int32_t frost_temp_dc;         /* any deci-C */
    int64_t pump_rated_w;          /* > 0 */
    int64_t pv_min_w;              /* 0 <= pv_min_w <= pump_rated_w */
    bool grid_assist;              /* true = grid can power pump */
    int64_t no_rise_timeout_s;     /* > 0 */
    int32_t no_rise_min_dp;        /* >= 0 */
    int32_t max_jump_dp;           /* > 0, per-zone jump guard */
} irrigation_config_t;

typedef struct {
    int64_t dt_s;                  /* tick length in seconds, must be > 0 */
    int32_t moisture_dp[IRRIGATION_MAX_ZONES]; /* deci-% */
    uint32_t valid_mask;           /* bit i set = moisture sample valid */
    uint32_t valve_fault_mask;     /* bit i set = zone valve fault */
    bool pump_fault;
    int32_t rain_dmm_tick;         /* deci-mm this tick, >= 0 */
    int32_t air_temp_dc;           /* deci-C */
    int64_t pv_power_w;            /* watts, >= 0 */
    bool forecast_rain;
} irrigation_input_t;

typedef struct {
    bool running;
    bool demand;
    bool paused;
    bool sensor_bad;
    bool valve_fault;
    bool blocked;
    bool no_rise_latched;
    bool has_prev;
    int32_t dry_confirm;
    int32_t last_valid_moisture_dp;
    int32_t start_moisture_dp;
    int64_t run_s;
    int64_t off_s;
    int64_t bad_s;
    int64_t vol_num;               /* litres * 60 */
    uint32_t alarm_episodes;
} irrigation_zone_state_t;

typedef struct {
    irrigation_config_t cfg;
    bool config_ok;
    uint32_t ring_cursor;
    int64_t rain_today_dmm;
    int64_t pv_energy_num;         /* W * s */
    int64_t grid_energy_num;       /* W * s */
    irrigation_zone_state_t zones[IRRIGATION_MAX_ZONES];
} irrigation_state_t;

typedef struct {
    bool running;
    bool demand;
    bool sensor_bad;
    bool valve_fault;
    bool paused;
    bool blocked;
    bool no_rise_latched;
    int32_t dry_confirm;
    int32_t last_valid_moisture_dp;
    int64_t run_s;
    int64_t off_s;
    int64_t bad_s;
    int64_t volume_today_l;
    uint32_t alarm_episodes;
} irrigation_zone_output_t;

typedef struct {
    uint32_t valve_mask;
    bool pump_on;
    int32_t running_count;
    uint32_t demand_mask;
    uint32_t degraded_mask;
    uint32_t sensor_bad_mask;
    uint32_t alarm_mask;
    uint32_t paused_mask;
    uint32_t blocked_mask;
    int64_t rain_today_dmm;
    int64_t pv_energy_wh;
    int64_t grid_energy_wh;
    int64_t volume_total_l;
    irrigation_zone_output_t zones[IRRIGATION_MAX_ZONES];
} irrigation_output_t;

/* Example default config (sites MUST retune thresholds/caps). */
extern const irrigation_config_t irrigation_default_config;

/* True iff every config field is inside the ranges documented above. */
bool irrigation_config_valid(const irrigation_config_t *cfg);

/* Zero state and store cfg. Returns IRRIGATION_ERR_INVALID_ARG on NULL,
 * IRRIGATION_ERR_CONFIG if cfg is invalid (state stays zeroed with
 * config_ok=false, so later ticks fail closed with ERR_CONFIG). */
irrigation_status_t irrigation_init(irrigation_state_t *state,
                                    const irrigation_config_t *cfg);

/* One control step. Pure over (state, input). On any error status the
 * state and output structs are left byte-for-byte untouched. */
irrigation_status_t irrigation_tick(irrigation_state_t *state,
                                    const irrigation_input_t *input,
                                    irrigation_output_t *out);

/* Day-boundary reset: clears rain_today_dmm and per-zone daily volume,
 * blocked / no-rise latches and alarm episode counts. Keeps accumulated
 * pv/grid energy. NULL is a no-op. */
void irrigation_new_day(irrigation_state_t *state);

const char *irrigation_status_name(irrigation_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* IRRIGATION_H */
