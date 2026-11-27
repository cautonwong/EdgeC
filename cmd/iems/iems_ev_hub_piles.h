/**
 * @file iems_ev_hub_piles.h
 * @brief P5-03c: pure per-pile assembly for the EV hub run input.
 *
 * Builds the iems_ev_run_pile_t array that iems_ev_alloc_run consumes from the
 * raw per-pile samples and present flags a caller already read. Migrates the
 * per-pile assembly of v3 src/ems/evhub_management.c:598-699 (value_
 * Concentration and evhub_set_rated_power). No tag reads, no IO, no clock, no
 * globals, no allocation: the caller owns tag reading and the first-read cache.
 *
 * Rules, in the v3 order:
 * - enumerated false: the entry is all zero, valid false (v3 marks every slot
 *   it finds valid; a slot the device table lacks stays invalid).
 * - online_eff = read_ok && online; offline = !online_eff. An enumerated slot
 *   stays valid while offline.
 * - rated (online_eff only): charger_type > 1000 maps 1160 to 160, 1240 and
 *   2240 to 240, and every other type above 1000 to 160; == 6 gives
 *   rated_power_kw when rated_present else 0; 1..1000 and != 6 gives 60;
 *   <= 0 gives 0 (v3 leaves the zeroed default).
 * - min (online_eff only): min_set_power_kw when min_present else 1.0, clamped
 *   up to MIN_CHARGER_POWER 1.0 (v3:673).
 * - offline_power (any enumerated slot): offline_power_kw when present else 0,
 *   clamped up to 0.
 * - need (online_eff only): set_power_kw when present else 0, plus
 *   adjust = (((raw >> 8) & 0xFF) - 128) * (raw & 0xFF) (v3:678-679). adjust
 *   can be negative, so need can be negative.
 * - real_power (online_eff only): real_power_kw as given.
 * - charge_time_a_s = charge_min_a * 60 + charge_sec_a, and
 *   charge_time_b_s = charge_min_b * 60 + charge_sec_b. Deviation: v3:685-686
 *   adds CHARGE_TIME_SECOND_A to both, so its B time is wrong; this module
 *   uses the B seconds.
 * - an offline enumerated slot has only offline_power; need/rated/min/real and
 *   both times are 0. Deviation: v3 keeps the values from the first online
 *   read, but the run pipeline never reads them for an offline pile, and
 *   zeroing keeps the output a pure function of this sample.
 *
 * Present flags mean the caller actually read that tag. Absent is not a read
 * zero: rated absent gives 0 only for type 6 (the table is authoritative for
 * every other type), min absent takes the 1.0 floor, set_power absent adds 0,
 * and offline_power absent is 0. Absent values are never inspected, so a
 * present flag owns both the numeric check and the use.
 *
 * Deviation: offline_power is honored on a slot that has never been online
 * (present value, clamped up to 0). v3 reads the tag only inside the first
 * successful online read, so a persistently offline pile keeps 0. EdgeC lets
 * the caller pass the configured value; run reads it only for a valid offline
 * pile, as its offline_total and as the setpoint value (iems_ev_run.h), so an
 * online slot's offline_power never reaches the run.
 *
 * Validation follows the same read path as iems_ev_run (2026-11-28 EV-fix-1):
 * - non-enumerated slot: no field is inspected.
 * - enumerated offline slot: only a present offline_power_kw is inspected
 *   (finite and >= 0); rated/min/set/real and both times are not read.
 * - enumerated online slot: real_power_kw finite; a present rated_power_kw
 *   only when charger_type == 6 (finite and >= 0); a present min_set_power_kw
 *   (finite and >= 0); a present set_power_kw (finite); both charge minutes
 *   and seconds >= 0. offline_power_kw is not read and not checked.
 *
 * BAD_CONFIG: NULL io; NULL piles or out while count > 0; count above
 * IEMS_EV_RUN_MAX_PILES (30); a participating field of the class rules above
 * out of range. On BAD_CONFIG out is zeroed over min(count, 30) entries when
 * non-NULL, and the input array is never written. count == 0 is OK and writes
 * nothing, even with NULL piles and out.
 *
 * The 30-pile cap matches IEMS_EV_RUN_MAX_PILES and docs/design/
 * strategy-classification.tsv ev_allocation: 120 points/cycle at 2 reads and 2
 * writes per pile allows at most 30 piles.
 *
 * Pure: no IO, clock, globals or allocation, no stack array, at most count
 * (<= 30) entries written, same input always gives the same output.
 */

#ifndef IEMS_EV_HUB_PILES_H
#define IEMS_EV_HUB_PILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_ev_run.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool enumerated;      /* the device table has this slot */
    bool read_ok;         /* the A-group sample read succeeded */
    bool online;          /* STATE_ONLINE == 1 */
    double real_power_kw; /* this cycle's summed real power */
    int32_t charger_type; /* CHARGE_TYPE */
    bool rated_present;
    double rated_power_kw; /* RATED_POWER, type 6 only */
    bool min_present;
    double min_set_power_kw; /* MIN_POWER_STR */
    bool offline_power_present;
    double offline_power_kw;  /* OFFLINE_POWER */
    int32_t power_adjust_raw; /* POWER_ADJUST raw integer */
    bool set_power_present;
    double set_power_kw; /* SET_POWER */
    int32_t charge_min_a;
    int32_t charge_sec_a;
    int32_t charge_min_b;
    int32_t charge_sec_b;
} iems_ev_hub_pile_in_t;

typedef struct {
    const iems_ev_hub_pile_in_t *piles; /* count entries, read-only */
    size_t count;
    iems_ev_run_pile_t *out; /* count entries, caller-owned */
} iems_ev_hub_piles_io_t;

typedef enum { IEMS_EV_HUB_PILES_OK = 0, IEMS_EV_HUB_PILES_BAD_CONFIG } iems_ev_hub_piles_status_t;

iems_ev_hub_piles_status_t iems_ev_hub_piles_build(const iems_ev_hub_piles_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_HUB_PILES_H */
