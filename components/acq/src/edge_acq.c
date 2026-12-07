#include "edge_acq.h"

#include <string.h>

struct edge_acq_s {
    edge_acq_task_t tasks[EDGE_ACQ_MAX_TASKS];
};

size_t edge_acq_storage_size(void) {
    return sizeof(edge_acq_t);
}

edge_acq_t *edge_acq_init_in(void *storage, size_t storage_size) {
    if (!storage || storage_size < sizeof(edge_acq_t)) return NULL;
    edge_acq_t *acq = (edge_acq_t *)storage;
    memset(acq, 0, sizeof(*acq));
    return acq;
}

static edge_acq_task_t *find_task(edge_acq_t *acq, uint32_t task_id) {
    for (size_t i = 0; i < EDGE_ACQ_MAX_TASKS; i++) {
        if (acq->tasks[i].used && acq->tasks[i].task_id == task_id) return &acq->tasks[i];
    }
    return NULL;
}

int edge_acq_add(edge_acq_t *acq, uint32_t task_id, uint32_t period_ms, uint64_t now_ms,
                 edge_acq_task_fn fn, void *ctx) {
    if (!acq || !fn || find_task(acq, task_id)) return -1;
    for (size_t i = 0; i < EDGE_ACQ_MAX_TASKS; i++) {
        edge_acq_task_t *task = &acq->tasks[i];
        if (task->used) continue;
        *task = (edge_acq_task_t){
            .task_id = task_id,
            .period_ms = period_ms,
            .next_due_ms = now_ms + period_ms,
            .fn = fn,
            .ctx = ctx,
            .used = true,
            .one_shot_fired = false,
        };
        return 0;
    }
    return -1;
}

int edge_acq_remove(edge_acq_t *acq, uint32_t task_id) {
    edge_acq_task_t *task = acq ? find_task(acq, task_id) : NULL;
    if (!task) return -1;
    memset(task, 0, sizeof(*task));
    return 0;
}

int edge_acq_tick(edge_acq_t *acq, uint64_t now_ms) {
    if (!acq) return -1;
    int ran = 0;
    for (size_t i = 0; i < EDGE_ACQ_MAX_TASKS; i++) {
        edge_acq_task_t *task = &acq->tasks[i];
        if (!task->used || task->one_shot_fired) continue;
        if ((int64_t)(now_ms - task->next_due_ms) < 0) continue;
        if (task->period_ms == 0u) task->one_shot_fired = true;
        ran++;
        task->fn(task->ctx, task->task_id, now_ms);
    }
    return ran;
}

int edge_acq_rearm(edge_acq_t *acq, uint32_t task_id, uint64_t now_ms) {
    edge_acq_task_t *task = acq ? find_task(acq, task_id) : NULL;
    if (!task || task->period_ms == 0u) return -1;
    task->next_due_ms = now_ms + task->period_ms;
    return 0;
}
