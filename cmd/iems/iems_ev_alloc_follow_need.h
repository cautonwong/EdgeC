/**
 * @file iems_ev_alloc_follow_need.h
 * @brief P5-03c: pure FOLLOW_NEED EV charging-pile power allocation.
 *
 * Migrates the FOLLOW_NEED arm of live v3 src/ems/evhub_management.c:737-771
 * (assign_dc_charger_power_by_ratio). The caller passes the pile array, the
 * site power limit and an output array; the function writes one assigned kW
 * per pile. No IO, no clock read, no globals, no allocation: the same input
 * always gives the same output.
 *
 * Rules, from the ticket five-column spec and v3:
 * - total_need = sum of raw need over valid && !offline piles, computed here.
 *   need may be negative: v3:683 adds every online need_power into
 *   total_PCU_need_power without a positivity test, and the ticket keeps that
 *   raw sum. A negative-need pile fails the need > 0 gate and takes the idle
 *   branch (min), but still lowers the denominator the positive-need piles
 *   divide by. A total <= 0 sends every pile to the idle branch.
 *   v3:744 reads the cached evhub_ctx.total_PCU_need_power, a field the
 *   ticket says can be stale; this module recomputes the same raw sum here.
 * - For a valid && !offline pile, when need > 0 && limit > 0 && total > 0:
 *   ratio = need / total_need (divide first so ratio <= 1 and the multiply
 *   cannot overflow); power = limit * ratio; if power > rated_kw then
 *   power = rated_kw; else if power < min_kw then power = 0.0 (v3:754
 *   MIN_CHARGER_SET_POWER, evhub_management.h:13); else power.
 *   Both comparisons are strict: power == rated_kw keeps its value, and
 *   power == min_kw is kept rather than zeroed.
 * - Otherwise the pile gets min_kw (v3:763-768, the idle branch). A pile with
 *   need <= 0, a zero limit or a zero total need all land here.
 * - Non-participating piles (invalid or offline) get 0 and do not enter
 *   total_need (v3:742 only allocates valid && !offline piles).
 * - This strategy does not run the base three stages. v3:825 reaches them
 *   only through the FCFS and weighted-average strategies; FOLLOW_NEED
 *   returns before that block.
 *
 * BAD_CONFIG (ticket rule 5): NULL io, piles or assigned_kw; count above
 * IEMS_EV_NEED_MAX_PILES; a non-finite limit/need/rated/min; a negative
 * limit/rated/min. need must be finite but may be negative. BAD_CONFIG zeroes
 * at most IEMS_EV_NEED_MAX_PILES entries of assigned_kw and writes nothing
 * else. count == 0 with non-NULL piles and assigned_kw is OK and writes
 * nothing.
 *
 * The 30-pile cap comes from docs/design/strategy-classification.tsv
 * ev_allocation: 120 points/cycle at 2 reads + 2 writes per pile, at most 30
 * piles.
 */

#ifndef IEMS_EV_ALLOC_FOLLOW_NEED_H
#define IEMS_EV_ALLOC_FOLLOW_NEED_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_NEED_MAX_PILES 30

typedef struct {
    bool valid;
    bool offline;
    double need_kw;
    double rated_kw;
    double min_kw;
} iems_ev_need_pile_t;

typedef struct {
    const iems_ev_need_pile_t *piles; /* count entries, read-only */
    size_t count;
    double limit_kw;
    double *assigned_kw; /* out, count entries, caller-owned */
} iems_ev_alloc_need_io_t;

typedef enum { IEMS_EV_NEED_OK = 0, IEMS_EV_NEED_BAD_CONFIG } iems_ev_need_status_t;

iems_ev_need_status_t iems_ev_alloc_follow_need(const iems_ev_alloc_need_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_ALLOC_FOLLOW_NEED_H */
