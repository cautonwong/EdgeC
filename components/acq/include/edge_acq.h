/**
 * @file edge_acq.h
 * @brief Unified acquisition scheduler: monotonic deadlines, caller storage.
 *
 * Tasks live in a caller-allocated fixed table; a steady-state tick allocates
 * nothing. Each due task runs its callback with the monotonic time of the
 * tick, so schedulers of different products share one implementation.
 */
#ifndef EDGE_ACQ_H
#define EDGE_ACQ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_ACQ_MAX_TASKS 64u

typedef void (*edge_acq_task_fn)(void *ctx, uint32_t task_id, uint64_t now_ms);

typedef struct {
    uint32_t task_id;
    uint32_t period_ms; /**< 0 = one-shot */
    uint64_t next_due_ms;
    edge_acq_task_fn fn;
    void *ctx;
    bool used;
    bool one_shot_fired;
} edge_acq_task_t;

typedef struct edge_acq_s edge_acq_t;

size_t edge_acq_storage_size(void);
edge_acq_t *edge_acq_init_in(void *storage, size_t storage_size);

/** @brief Add a periodic task due at now_ms + period_ms. -1 when full. */
int edge_acq_add(edge_acq_t *acq, uint32_t task_id, uint32_t period_ms, uint64_t now_ms,
                 edge_acq_task_fn fn, void *ctx);

/** @brief Remove a task; -1 when unknown. */
int edge_acq_remove(edge_acq_t *acq, uint32_t task_id);

/** @brief Run every task due at now_ms; returns how many callbacks ran. */
int edge_acq_tick(edge_acq_t *acq, uint64_t now_ms);

/** @brief Re-arm a periodic task (used by callbacks that reschedule themselves). */
int edge_acq_rearm(edge_acq_t *acq, uint32_t task_id, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_ACQ_H */
