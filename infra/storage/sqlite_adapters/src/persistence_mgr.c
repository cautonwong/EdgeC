#include "persistence_mgr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "shmring.h"
#include "storage_ops.h"

struct persistence_mgr {
    shm_ring_t *ring;
    uv_timer_t timer;
    uint64_t last_seq;
    uv_loop_t *loop;
    storage_driver_t *driver;
};

_Static_assert(sizeof(struct persistence_mgr) <= sizeof(persistence_mgr_storage_t),
               "persistence_mgr_storage_t size is insufficient");

persistence_mgr_t *persistence_mgr_create_in(persistence_mgr_storage_t *store,
                                             uv_loop_t *loop,
                                             shm_ring_t *ring,
                                             uint64_t interval_ms) {
    if (!store || !loop || !ring) return NULL;

    persistence_mgr_t *mgr = (persistence_mgr_t *)store->raw;
    memset(mgr, 0, sizeof(*mgr));

    if (persistence_mgr_init(mgr, loop, ring, interval_ms) != 0) {
        return NULL;
    }
    return mgr;
}

void persistence_mgr_set_driver(persistence_mgr_t *mgr, storage_driver_t *driver) {
    if (mgr) mgr->driver = driver;
}

static void persistence_tick(uv_timer_t *t) {
    persistence_mgr_t *mgr = (persistence_mgr_t *)t->data;
    if (!mgr || !mgr->ring || !mgr->driver || !mgr->driver->ops ||
        !mgr->driver->ops->insert) {
        return;
    }

    stream_event_t event;
    while (shm_ring_read(mgr->ring, &mgr->last_seq, &event) == 0) {
        PipeMsg msg;
        stream_event_to_msg(&msg, &event);
        (void)mgr->driver->ops->insert(mgr->driver, &msg);
    }
}

int persistence_mgr_init(persistence_mgr_t *mgr, uv_loop_t *loop, shm_ring_t *ring,
                         uint64_t interval_ms) {
    if (!mgr || !loop || !ring) return -1;

    mgr->ring = ring;
    mgr->loop = loop;
    mgr->last_seq = 0;

    uv_timer_init(loop, &mgr->timer);
    mgr->timer.data = mgr;
    return uv_timer_start(&mgr->timer, persistence_tick, interval_ms, interval_ms);
}

void persistence_mgr_close(persistence_mgr_t *mgr) {
    if (mgr && !uv_is_closing((uv_handle_t *)&mgr->timer)) {
        uv_close((uv_handle_t *)&mgr->timer, NULL);
    }
}
