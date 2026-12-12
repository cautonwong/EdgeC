/**
 * @file iems_strategy_samples.h
 * @brief P5-03b c18b: validate the six DataHub samples and build one
 * strategy tick.
 *
 * The 100 ms strategy beat re-reads six points that update once per second:
 * GRID_POWER 1003, SOLAR_POWER 8001, BATTERY_POWER 4003, BATTERY_SOC 4001,
 * GRID_REACTIVE_POWER 1005 and GRID_APPARENT_POWER 1006. This module is the
 * sampling boundary: it validates rc, type, tag, quality, timestamp, age and
 * finiteness itself, then converts by channel and derives the load and the
 * grid power factor for iems_strategy_host_tick_t.
 *
 * Validation. cfg, raw and out must be non-NULL; now_ms > 0; minute_of_day in
 * 0..1439 or UINT16_MAX (invalid wall clock, forwarded unchanged); max_age_ms
 * > 0; all six channel tag_ids non-zero; p_ev_kw finite and >= 0. Each raw
 * slot must have rc == 0, type == PIPEMSG_TYPE_SCALAR, tag_id equal to its
 * channel tag_id, quality == 0, ts_ms > 0, ts_ms <= now_ms,
 * now_ms - ts_ms <= max_age_ms and a finite value. Any failure returns
 * IEMS_SAMPLES_INVALID and leaves every byte of *out unchanged. A missing
 * sample is never replaced by 0.
 *
 * Units and sign. The caller owns the wire units and the sign convention:
 * converted = (invert ? -1 : 1) * value * scale per channel. The raw order is
 * fixed: grid power, pv power, battery power, battery SOC, grid reactive
 * power, grid apparent power. A 1003/8001 channel typically uses scale 0.001
 * (W -> kW); 4003/4001 use 1.0; 1005/1006 use 0.1 (raw count -> kvar/kVA).
 * scale == 0 or a non-finite scale is caller error and is not validated here.
 *
 * Derived grid values. grid_q_kvar/grid_s_kva are the converted q/s channels
 * with their sign. grid_pf = clamp(p_grid_kw / grid_s_kva, -1, 1) when
 * grid_s_kva > 0, else 0 (no division by zero). grid_online is derived: the
 * fail-closed validation means a built tick always has all three grid
 * channels fresh, so it is true on OK and the caller cannot claim it.
 *
 * Load. p_load_kw = p_grid_kw + p_pv_kw + p_battery_kw - p_ev_kw. It is not
 * clamped, so backfeed can make it negative.
 *
 * PF/EV are off in build(). build() writes zeros for q_avail_kvar, NULL/0 for
 * the PF arrays and false/false/0 for the three EV fields. The caller adds the
 * reactive capability with iems_samples_add_reactive() when a PCS roster is
 * available; without one the tick keeps those zeros.
 *
 * Reactive capability (v3 strategy_pf_ctrl.c:252-291,324-348). The injected
 * roster carries one row per PCS in kW. For an online, valid row with finite
 * p_kw and a finite positive p_max_kw, the available reactive capacity is
 *
 *   p_cur = |p_kw|
 *   c     = p_max > p_cur ? sqrt(p_max^2 - p_cur^2) : 0
 *
 * and q_avail_kvar is the sum of c over those rows (kvar). Each row also
 * becomes one iems_pf_alloc_unit_t with weight = producer weight (<= 0 or
 * non-finite reads as 1.0), p_max_kw, p_cur_kw = p_cur and eligible = true.
 * An offline, invalid, non-finite or p_max <= 0 row is recorded as an
 * ineligible unit with zero p_max/p_cur and contributes nothing: a missing
 * rating is never replaced by v3's 50 kW fallback. The out array is zeroed so
 * the allocator starts from a clean, caller-owned set. Units are kvar for Q
 * and kW for P; the roster boundary already carries engineering units.
 *
 * QC status (2026-11-28 survey). DataHub quality is always 0; a failed poll
 * leaves the old ts; a successful read of a slot that was never written has
 * ts == 0. That is why this boundary checks ts and age itself and why the
 * caller chooses max_age_ms.
 *
 * Pure. build has no IO, clock, globals or allocation. The read port is
 * injected; iems_samples_read is the thin shell that fills raw[6] for build.
 */

#ifndef IEMS_STRATEGY_SAMPLES_H
#define IEMS_STRATEGY_SAMPLES_H

#include <stdbool.h>
#include <stdint.h>

#include "iems_ev_input_port.h"
#include "iems_strategy_host.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t rc;      /* read port return code, 0 = OK */
    uint8_t type;    /* PIPEMSG_TYPE_SCALAR */
    uint32_t tag_id; /* expected point */
    uint8_t quality; /* 0 = good */
    uint64_t ts_ms;  /* sample timestamp, monotonic ms */
    double value;
} iems_sample_raw_t;

typedef struct {
    double scale; /* wire unit -> tick unit */
    bool invert;  /* true multiplies by -1 */
    uint32_t tag_id;
} iems_sample_channel_t;

typedef struct {
    iems_sample_channel_t grid_power, pv_power, battery_power, battery_soc;
    iems_sample_channel_t grid_reactive_power, grid_apparent_power;
    uint64_t max_age_ms; /* > 0; caller decides, e.g. 3000 */
} iems_sample_cfg_t;

typedef enum { IEMS_SAMPLES_OK = 0, IEMS_SAMPLES_INVALID } iems_samples_status_t;

/* One tick from six validated samples. INVALID leaves *out untouched. */
iems_samples_status_t iems_samples_build(const iems_sample_cfg_t *cfg,
                                         const iems_sample_raw_t raw[6], uint64_t now_ms,
                                         uint16_t minute_of_day, bool all_online,
                                         bool any_pcs_online, double p_ev_kw,
                                         iems_strategy_host_tick_t *out);

/* Fill the tick's reactive capability from the validated PCS roster (see the
 * rules above). A NULL roster or count 0 clears the fields and returns OK.
 * count > cap or NULL units/out_units/tick returns INVALID and leaves the
 * tick untouched. The arrays are caller-owned and must hold cap entries. */
iems_samples_status_t iems_samples_add_reactive(const iems_pcs_reading_t *pcs,
                                                iems_pf_alloc_unit_t *units,
                                                iems_pf_alloc_out_t *out_units, size_t cap,
                                                iems_strategy_host_tick_t *tick);

typedef struct {
    /* Returns 0 and fills *out on success; any other rc is recorded in
     * out->rc and makes the whole read fail. */
    int (*read)(void *ctx, uint32_t tag_id, iems_sample_raw_t *out);
    void *ctx;
} iems_sample_read_port_t;

/* Fills out_raw[6] in the fixed order grid power, pv power, battery power,
 * battery SOC, grid reactive power, grid apparent power. The port return code
 * is recorded in out_raw[i].rc. Returns OK only when all six reads return 0;
 * INVALID on a NULL port/read/cfg/out_raw or the first nonzero read. */
iems_samples_status_t iems_samples_read(const iems_sample_read_port_t *port,
                                        const iems_sample_cfg_t *cfg, iems_sample_raw_t out_raw[6]);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_SAMPLES_H */
