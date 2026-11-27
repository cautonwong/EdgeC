/**
 * @file iems_ev_setpoints.h
 * @brief P5-03c: pure v3 mapping from EV allocation results to per-pile SET_POWER.
 *
 * Migrates the decision half of live v3 src/ems/evhub_management.c into one
 * pure function. The caller keeps the device write; this module only reports
 * which piles to write and with what kW.
 *
 * v3 mapping over its pile array:
 *
 * - valid, not offline: write; value = control_enabled ? assigned_kw : rated_kw.
 *   The control-on arm is set_dc_charger_power (v3:704-717); the
 *   NO_STRATEGY arm is set_dc_charger_to_rated_power (v3:719-735).
 * - valid, offline: write; value = offline_power_kw in both modes
 *   (v3:712-715 and v3:730-733).
 * - invalid: no write; value = 0. Both v3 if-chains have no else branch.
 *
 * control_enabled false means v3 NO_STRATEGY: every valid online pile goes to
 * rated power. The pile fields are pure inputs. The function performs no IO,
 * reads no clock, global or device, and allocates nothing; the same input
 * always yields the same output.
 *
 * BAD_CONFIG: NULL io, piles, write or value; count above
 * IEMS_EV_SETPOINTS_MAX_PILES; a non-finite assigned_kw, rated_kw or
 * offline_power_kw; or a negative assigned_kw, rated_kw or offline_power_kw.
 * On BAD_CONFIG every write is false and every value is 0 for min(count, 30)
 * entries, and the piles are left unchanged. count == 0 with a non-NULL piles
 * pointer is OK.
 *
 * The 30-pile cap comes from docs/design/strategy-classification.tsv
 * ev_allocation: 120 points/cycle at 2 reads + 2 writes per pile, at most 30
 * piles.
 *
 * Not in scope: allocation, strategy, base, device writes, threads, config,
 * the coordinator and app wiring.
 */

#ifndef IEMS_EV_SETPOINTS_H
#define IEMS_EV_SETPOINTS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_SETPOINTS_MAX_PILES 30

typedef struct {
    bool valid;
    bool offline;
    double assigned_kw;
    double rated_kw;
    double offline_power_kw;
} iems_ev_setpoint_pile_t;

typedef struct {
    bool control_enabled; /* false = NO_STRATEGY: rated for valid online piles */
    const iems_ev_setpoint_pile_t *piles; /* count entries, read only */
    size_t count;
    bool *write;      /* out, count entries */
    double *value_kw; /* out, count entries */
} iems_ev_setpoints_io_t;

typedef enum { IEMS_EV_SETPOINTS_OK = 0, IEMS_EV_SETPOINTS_BAD_CONFIG } iems_ev_setpoints_status_t;

iems_ev_setpoints_status_t iems_ev_setpoints_plan(const iems_ev_setpoints_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_SETPOINTS_H */
