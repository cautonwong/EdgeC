#ifndef NORTHBOUND_MGR_PRIV_H
#define NORTHBOUND_MGR_PRIV_H

#include <stdatomic.h>
#include <stddef.h>

#include <uv.h>

#include "north_result_queue.h"
#include "northbound_mgr.h"
#include "snf_manager.h"

/* 私有实现状态嵌在 northbound_mgr_t.priv_storage 中，由调用方随管理器一起分配。 */
typedef struct {
    uv_thread_t thread;
    /* Published for cross-thread wakeups (_nb_wake); cleared before teardown. */
    _Atomic(uv_loop_t *) loop;
    uv_loop_t loop_storage;
    uv_timer_t poll_timer;
    uv_async_t stop_async;
    uv_async_t req_async;
    uv_async_t data_async;
    struct uv__queue req_queue;
    uv_mutex_t req_lock;
    uv_mutex_t lifecycle_lock;
    north_result_queue_t receipts;
    snf_manager_storage_t snf_storage; /* owned by this manager; no process global */
} northbound_mgr_priv_t;

_Static_assert(sizeof(northbound_mgr_priv_t) <= NORTHBOUND_MGR_PRIV_BYTES,
               "northbound_mgr_priv_t exceeds NORTHBOUND_MGR_PRIV_BYTES");
_Static_assert(_Alignof(northbound_mgr_priv_t) <= _Alignof(max_align_t),
               "northbound_mgr_t storage is under-aligned for northbound_mgr_priv_t");

static inline northbound_mgr_priv_t *northbound_mgr_priv(northbound_mgr_t *mgr) {
    return (northbound_mgr_priv_t *)(void *)mgr->priv_storage;
}

typedef struct {
    edge_req_t *req;
    struct uv__queue node;
} nb_req_entry_t;

#endif /* NORTHBOUND_MGR_PRIV_H */
