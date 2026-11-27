/**
 * @file iems_ev_alloc_fcfs.h
 * @brief P5-03c: pure FCFS EV charging-pile power allocation.
 *
 * Migrates the FCFS arm of live v3 src/ems/evhub_management.c:43-95
 * (compare_pcu_by_charge_time + FCFS_assignPower). The caller passes the pile
 * array, the site power limit and the offline total; the function writes one
 * assigned kW per pile and the unspent remainder. No IO, no clock read, no
 * globals, no allocation: the same input always gives the same output.
 *
 * Rules, from v3:
 * - remain = max(limit_kw - offline_total_kw, 0) (v3:60-61).
 * - Order: descending max(charge_time_a_s, charge_time_b_s) (v3:43-55).
 *   v3 qsort leaves ties undefined; EdgeC breaks a tie by ascending original
 *   index so the same input always produces the same allocation (ticket rule
 *   3, a deliberate deviation for reproducibility).
 * - Walk the order while remain > 0. Only valid && !offline && need_kw > 0
 *   piles participate (v3:70). power = need_kw; if power > rated_kw then
 *   power = rated_kw; else if power < min_kw then power = min_kw (v3:72-84).
 *   assigned = min(power, remain); remain -= assigned (v3:85-86).
 * - assigned_kw is written by the original index, so the caller never
 *   restores the sorted order. Non-participating piles and piles reached
 *   after remain hits 0 get 0.
 * - The 30-pile cap comes from docs/design/strategy-classification.tsv
 *   ev_allocation: 120 points/cycle at 2 reads + 2 writes per pile, at most
 *   30 piles. The sort uses a 30-entry index array on the stack.
 *
 * BAD_CONFIG (ticket rule 5): NULL in, piles or assigned_kw; count above
 * IEMS_EV_ALLOC_MAX_PILES; a non-finite limit/offline/need/rated/min; a
 * negative limit, offline total, rated or min. Negative rated or min is
 * rejected because rule 4 would emit a negative assignment for it, which
 * breaks the non-negative-assigned invariant. BAD_CONFIG writes 0 to at most
 * IEMS_EV_ALLOC_MAX_PILES entries of assigned_kw (never more than the module
 * can index, even when the caller claims a larger count) and 0 to
 * remaining_kw. count == 0 is OK with a non-NULL piles/assigned_kw, and
 * remaining_kw may always be NULL.
 */

#ifndef IEMS_EV_ALLOC_FCFS_H
#define IEMS_EV_ALLOC_FCFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_EV_ALLOC_MAX_PILES 30

typedef struct {
    bool valid;
    bool offline;
    double need_kw;
    double rated_kw;
    double min_kw;
    int64_t charge_time_a_s;
    int64_t charge_time_b_s;
} iems_ev_pile_t;

typedef struct {
    const iems_ev_pile_t *piles;
    size_t count;
    double limit_kw;
    double offline_total_kw;
    double *assigned_kw;  /* count entries, caller-owned */
    double *remaining_kw; /* out; NULL allowed */
} iems_ev_alloc_input_t;

typedef enum { IEMS_EV_ALLOC_OK = 0, IEMS_EV_ALLOC_BAD_CONFIG } iems_ev_alloc_status_t;

iems_ev_alloc_status_t iems_ev_alloc_fcfs(const iems_ev_alloc_input_t *in);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_ALLOC_FCFS_H */
