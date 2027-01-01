/* coldchain-pack seed (.eapp, native, ABI v2): cold-room / cold-chain group
 * control core -- up to 8 cold rooms, integer deci-degree temperatures
 * (0.1 degC), demand hysteresis, rotation / anti-short-cycle compressor
 * scheduling, valley precooling, peak setpoint raise, peak-deferred defrost
 * scheduling and high-temperature excursion recording.
 *
 * Pure C11 core: no heap, no file/network IO, no writable globals, all storage
 * statically bounded (COLDCHAIN_MAX_ROOMS = 8).  All arithmetic is integer.
 *
 * HONEST BOUNDARY: this is an in-memory control/recording core, NOT a real
 * cold-room controller and NOT a food-safety / HACCP record system.  There is
 * no persistence, no timestamp integrity and no audit signature; the
 * excursion/alarm record surface is a volatile in-memory accumulator only.
 * There is no brand adapter code; any brand profile status is UNCHECKED.
 *
 * Per-tick semantics (dt_s > 0; invalid dt or tariff leaves state unchanged):
 *   eff = VALLEY ? max(floor_dc, setpoint_dc - precool_delta_dc)
 *       : PEAK   ? setpoint_dc + peak_raise_dc
 *                : setpoint_dc
 *   sensor bad := !valid || temp_dc < -600 || temp_dc > 600
 *   demand latch (valid rooms): temp > eff + band -> demand;
 *       temp < eff - band -> no demand; otherwise hold.
 *   bad rooms: compressor/defrost commanded off, demand latch cleared,
 *       sensor_bad + degraded bits set, sensor_bad_s += dt, excursion and
 *       alarm cleared, max_temp not updated (no fabricated data).
 *   fault rooms: compressor/defrost commanded off, fault + degraded bits set.
 *   excursion/alarm: if temp > alarm_high_dc, excursion_s and total += dt and
 *       continuous_over_s += dt; when continuous_over_s > alarm_delay_s +
 *       (door_open ? door_grace_s : 0) the alarm bit latches and the rising
 *       edge increments alarm_episodes.  temp <= alarm_high clears continuous
 *       and the alarm bit.  Door grace does NOT hide excursion seconds.
 *   defrost: each non-defrosting, healthy room accumulates dt in
 *       defrost_elapsed_s (a room waiting for another room's defrost keeps
 *       accumulating).  On defrost completion defrost_elapsed_s resets to 0.
 *       If no room is defrosting, a healthy room with
 *       defrost_elapsed_s >= defrost_interval_s is due: under non-PEAK the
 *       most overdue room starts (ties lowest index); under PEAK it is
 *       deferred until defrost_elapsed_s >= defrost_interval_s +
 *       defrost_max_defer_s, then forced.  Only one room defrosts at a time.
 *       During defrost run is off and defrost bit is on for defrost_duration_s.
 *       Scheduling rule for peak: if a defrost finishes during a PEAK tick,
 *       no new defrost starts in that same tick (it starts next tick), so
 *       peak forced defrosts never stack back-to-back within one tick.
 *   starts: candidates are healthy, non-defrosting, not-running rooms with
 *       latched demand and off_s >= min_off_s (initial state counts as long
 *       stopped).  Priority: excess = temp - (eff + band) descending, ties by
 *       ascending ring distance from cursor (cursor moves to room+1 after each
 *       start).  Starts per tick <= max_starts_per_tick and running total <=
 *       max_running.  Defrost starts do not consume max_starts_per_tick.
 *       Starts are selected before demand-clear stops in a tick, so a slot
 *       freed by a normal stop is reusable on the next tick.
 *   stops: a running room stops only when demand is clear and
 *       run_s >= min_on_s.  Bad/fault/defrost force the compressor off first,
 *       freeing capacity for other rooms in the same tick.
 */
#ifndef COLDCHAIN_H
#define COLDCHAIN_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COLDCHAIN_MAX_ROOMS 8

typedef enum {
    COLDCHAIN_OK = 0,
    COLDCHAIN_ERR_INVALID_ARG = 1,
    COLDCHAIN_ERR_CONFIG = 2,
    COLDCHAIN_ERR_DT = 3,
    COLDCHAIN_ERR_TARIFF = 4
} coldchain_status_t;

typedef enum {
    COLDCHAIN_TARIFF_VALLEY = 0,
    COLDCHAIN_TARIFF_FLAT = 1,
    COLDCHAIN_TARIFF_PEAK = 2
} coldchain_tariff_t;

typedef struct {
    int32_t room_count;            /* 1..COLDCHAIN_MAX_ROOMS */
    int32_t setpoint_dc;           /* deci-degC */
    int32_t band_dc;               /* > 0, hysteresis half-band */
    int32_t floor_dc;              /* <= setpoint_dc, valley precool floor */
    int32_t alarm_high_dc;         /* >= setpoint_dc */
    int32_t precool_delta_dc;      /* >= 0 */
    int32_t peak_raise_dc;         /* >= 0; setpoint + raise <= alarm_high */
    int32_t max_running;           /* 1..room_count */
    int32_t max_starts_per_tick;   /* 1..room_count */
    int64_t min_on_s;              /* >= 0 */
    int64_t min_off_s;             /* >= 0 */
    int64_t defrost_interval_s;    /* > 0 */
    int64_t defrost_duration_s;    /* 0 < duration < interval */
    int64_t defrost_max_defer_s;   /* >= 0, PEAK defer budget */
    int64_t alarm_delay_s;         /* >= 0 */
    int64_t door_grace_s;          /* >= 0, extra delay while door open */
} coldchain_config_t;

typedef struct {
    int32_t temp_dc;        /* deci-degC; valid range [-600, 600] */
    bool valid;             /* false -> sensor bad */
    bool door_open;
    bool compressor_fault;
} coldchain_room_input_t;

typedef struct {
    uint32_t run_mask;
    uint32_t defrost_mask;
    uint32_t alarm_high_mask;
    uint32_t sensor_bad_mask;
    uint32_t fault_mask;
    uint32_t degraded_mask;
    int32_t running_count;
    int32_t starts_this_tick;
    int32_t eff_setpoint_dc;
    int64_t excursion_total_s;
} coldchain_output_t;

typedef struct {
    int64_t excursion_s;
    int64_t alarm_episodes;
    int32_t max_temp_dc;
    bool has_max_temp;
    int64_t sensor_bad_s;
} coldchain_room_record_t;

typedef struct {
    bool running;
    bool demand;
    bool defrosting;
    bool alarm_high;
    bool sensor_bad;
    bool fault;
    int64_t run_s;
    int64_t off_s;
    int64_t defrost_elapsed_s;
    int64_t defrost_left_s;
    int64_t continuous_over_s;
    int64_t excursion_s;
    int64_t alarm_episodes;
    int64_t sensor_bad_s;
    int32_t max_temp_dc;
    bool has_max_temp;
} coldchain_room_t;

typedef struct {
    coldchain_config_t cfg;
    coldchain_room_t rooms[COLDCHAIN_MAX_ROOMS];
    int cursor;
    int64_t excursion_total_s;
} coldchain_t;

const char *coldchain_status_name(coldchain_status_t status);
const char *coldchain_tariff_name(coldchain_tariff_t tariff);

/* Validate config; on any violation returns COLDCHAIN_ERR_CONFIG without
 * producing state that could emit commands. */
coldchain_status_t coldchain_init(coldchain_t *st,
                                  const coldchain_config_t *cfg);

/* Effective setpoint for a tariff (no mutation). */
int32_t coldchain_eff_setpoint(const coldchain_config_t *cfg,
                               coldchain_tariff_t tariff);

/* Run one control tick.  inputs has st->cfg.room_count entries.
 * dt_s <= 0 -> COLDCHAIN_ERR_DT; invalid tariff -> COLDCHAIN_ERR_TARIFF.
 * On any error state is unchanged and out is zeroed. */
coldchain_status_t coldchain_tick(coldchain_t *st, int64_t dt_s,
                                  coldchain_tariff_t tariff,
                                  const coldchain_room_input_t *inputs,
                                  coldchain_output_t *out);

/* Per-room recording surface (in-memory only). */
coldchain_status_t coldchain_get_room_record(const coldchain_t *st, int room,
                                             coldchain_room_record_t *out);

#ifdef __cplusplus
}
#endif

#endif /* COLDCHAIN_H */
