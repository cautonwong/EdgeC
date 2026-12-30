#define _GNU_SOURCE
#include "datahub.h"
#include "datahub_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "edge_log.h"
#include "edge_metrics.h"

static void _legacy_async_cb(uv_async_t *handle) {
    datahub_t *hub = (datahub_t *)handle->data;
    datahub_on_data_cb cb = hub ? atomic_load_explicit(&hub->legacy_cb, memory_order_acquire) : NULL;
    if (cb) {
        void *user_data = atomic_load_explicit(&hub->legacy_user_data, memory_order_relaxed);
        cb(hub, user_data);
    }
}

_Static_assert(sizeof(struct datahub_s) <= sizeof(datahub_storage_t),
               "datahub_s exceeds datahub_storage_t");
_Static_assert(alignof(struct datahub_s) <= alignof(datahub_storage_t),
               "datahub_storage_t is under-aligned for datahub_s");

/* Ring-only initialization shared by datahub_init and the SHM branch of
 * datahub_init_with_config. No shared-memory latest-value table is created:
 * products own the process-private point_store. */
static int _datahub_init_ring(datahub_t *hub, const char *name, uint32_t slots) {
    int rc = shmring_create(&hub->ring, name, slots);
    if (rc < 0) return -1;

    uv_mutex_init(&hub->sub_lock);
    hub->sub_lock_inited = true;
    uv_mutex_init(&hub->listener_lock);
    hub->listener_lock_inited = true;
    hub->next_sub_id = 1;
    memset(hub->subscribers, 0, sizeof(hub->subscribers));

    edge_metrics_register(hub, 12001, "datahub.ring.watermark",
                          "Ring buffer write_idx / slot_count ratio (0.0-1.0)");
    edge_metrics_register(hub, 12002, "datahub.ring.drop_count",
                          "Cumulative dropped message count");
    edge_metrics_register(hub, 12003, "datahub.ring.read_latency",
                          "Last shm_ring_read latency (ms)");

    if (hub->loop) {
        hub->legacy_async.data = hub;
        uv_async_init(hub->loop, &hub->legacy_async, _legacy_async_cb);
        hub->legacy_async_inited = true;
    }
    return 0;
}

int datahub_init(datahub_t *hub, uv_loop_t *loop, const char *name, uint32_t slots,
                 const edge_tag_meta_t *metadata, uint32_t metadata_len,
                 struct net_buf_pool *io_pool) {
    if (!hub) return -1;
    memset(hub, 0, sizeof(datahub_t));
    hub->loop = loop;
    hub->io_pool = io_pool;
    hub->metadata_table = metadata;
    hub->metadata_count = metadata_len;
    hub->backend_type = DATAHUB_BACKEND_SHM;

    if (slots == 0) slots = 1024;
    return _datahub_init_ring(hub, (name && name[0]) ? name : "default", slots);
}

int datahub_init_with_config(datahub_t *hub, uv_loop_t *loop, const datahub_config_t *config,
                             const edge_tag_meta_t *metadata, uint32_t metadata_len,
                             struct net_buf_pool *io_pool) {
    if (!hub || !config) return -1;
    memset(hub, 0, sizeof(datahub_t));
    hub->loop = loop;
    hub->io_pool = io_pool;
    hub->metadata_table = metadata;
    hub->metadata_count = metadata_len;

    const datahub_ops_t *backend_ops = config->backend_ops;
    if (backend_ops) {
        /* The subscription engine is backend-independent; a hub torn down
         * through datahub_destroy must not own an uninitialized mutex. */
        uv_mutex_init(&hub->sub_lock);
        hub->sub_lock_inited = true;
        uv_mutex_init(&hub->listener_lock);
        hub->listener_lock_inited = true;
        hub->next_sub_id = 1;
        hub->ops = backend_ops;
        hub->backend_type = config->backend_type;
        return hub->ops->init(hub, config);
    }

    /* SHM is the in-process event bus: no vtable, no shadow table. */
    hub->backend_type = DATAHUB_BACKEND_SHM;
    uint32_t slots = config->ring_slots > 0 ? config->ring_slots : 1024;
    const char *name = config->shm_name[0] ? config->shm_name : "default";
    return _datahub_init_ring(hub, name, slots);
}

void datahub_destroy(datahub_t *hub) {
    if (!hub) return;
    datahub_stop_metrics(hub);
    if (hub->ops && hub->ops->destroy) {
        hub->ops->destroy(hub);
    }
    shmring_destroy(&hub->ring);
    if (hub->sub_lock_inited) uv_mutex_destroy(&hub->sub_lock);
    if (hub->listener_lock_inited) uv_mutex_destroy(&hub->listener_lock);
    if (hub->legacy_async_inited && hub->loop &&
        !uv_is_closing((uv_handle_t *)&hub->legacy_async)) {
        uv_close((uv_handle_t *)&hub->legacy_async, NULL);
    }
}

/* --- [ARCH-DEEP-01] Fine-Grained Subscription Dispatch --- */
static void _dispatch_subscribers(datahub_t *hub, const pipe_msg_t *msg) {
    uv_mutex_lock(&hub->sub_lock);
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        if (!hub->subscribers[i].active) continue;
        datahub_subscriber_entry_t *sub = &hub->subscribers[i];
        const datahub_sub_filter_t *f = &sub->filter;

        // 1. Tag ID filter
        if (f->tag_id != 0 && msg->tag_id != f->tag_id) continue;
        if (f->tag_mask != 0 && (msg->tag_id & f->tag_mask) != (f->tag_id & f->tag_mask)) continue;

        // 2. Domain filter (support matching upper 16 bits or direct mask)
        if (f->domain_mask != 0) {
            uint32_t tag_domain = (msg->tag_id >> 16);
            if ((tag_domain & f->domain_mask) == 0 && (msg->tag_id & f->domain_mask) == 0) continue;
        }

        // 3. Device ID filter
        if (f->device_id != EDGE_DEVICE_ANY && msg->device_id != f->device_id) continue;

        // 4. Deadband / Report-by-Exception (RBE)
        if (f->notify_on_change_only && sub->has_last_msg) {
            bool changed = false;
            if (msg->type == PIPEMSG_TYPE_SCALAR) {
                if (fabs(msg->payload.val.f - sub->last_notified_msg.payload.val.f) > f->deadband ||
                    (f->deadband == 0.0 && msg->payload.val.i != sub->last_notified_msg.payload.val.i)) {
                    changed = true;
                }
            } else if (msg->type == PIPEMSG_TYPE_EVENT) {
                if (msg->payload.event.event_id != sub->last_notified_msg.payload.event.event_id ||
                    msg->payload.event.param != sub->last_notified_msg.payload.event.param) {
                    changed = true;
                }
            } else {
                if (memcmp(&msg->payload, &sub->last_notified_msg.payload, sizeof(msg->payload)) != 0) {
                    changed = true;
                }
            }
            if (!changed) continue;
        }

        // 5. Direct typed zero-copy callback invocation
        if (sub->callback) {
            sub->callback(hub, msg, sub->user_ctx);
        }
        sub->last_notified_msg = *msg;
        sub->has_last_msg = true;
    }
    uv_mutex_unlock(&hub->sub_lock);
}

int datahub_publish(datahub_t *hub, const pipe_msg_t *msg) {
    if (!hub || !msg) return -1;
    if (hub->ops && hub->ops->publish) {
        return hub->ops->publish(hub, msg);
    }

    /* REF/BATCH carry process-local pointers; they never enter the ring. */
    stream_event_t event;
    if (stream_event_from_msg(&event, msg) != 0) {
        return -1;
    }
    atomic_fetch_add_explicit(&hub->total_publishes, 1, memory_order_relaxed);
    shm_ring_write(&hub->ring, &event);

    _dispatch_subscribers(hub, msg);

    if (atomic_load_explicit(&hub->legacy_cb, memory_order_acquire)) {
        uv_async_send(&hub->legacy_async);
    }
    // Notify registered listeners (e.g. StreamEngine compute thread). Snapshot
    // under the listener lock, then invoke unlocked: a wakeup callback may
    // re-enter add/remove_listener or publish without deadlocking.
    edge_wakeup_fn wakeups[16];
    void *wakeup_ctxs[16];
    int lc = 0;
    if (hub->listener_lock_inited) uv_mutex_lock(&hub->listener_lock);
    lc = atomic_load(&hub->listener_count);
    if (lc < 0) lc = 0;
    if (lc > 16) lc = 16;
    for (int i = 0; i < lc; i++) {
        wakeups[i] = hub->listeners[i].wakeup;
        wakeup_ctxs[i] = hub->listeners[i].ctx;
    }
    if (hub->listener_lock_inited) uv_mutex_unlock(&hub->listener_lock);
    for (int i = 0; i < lc; i++) {
        if (wakeups[i]) wakeups[i](wakeup_ctxs[i]);
    }
    return 0;
}

void datahub_subscribe(datahub_t *hub, datahub_on_data_cb cb, void *user_data) {
    if (!hub) return;
    if (hub->ops && hub->ops->subscribe) {
        hub->ops->subscribe(hub, cb, user_data);
    } else {
        atomic_store_explicit(&hub->legacy_user_data, user_data, memory_order_relaxed);
        atomic_store_explicit(&hub->legacy_cb, cb, memory_order_release);
    }
}

int datahub_subscribe_filtered(datahub_t *hub, const datahub_sub_filter_t *filter,
                               datahub_event_cb cb, void *user_ctx) {
    if (!hub || !cb) return -1;

    uv_mutex_lock(&hub->sub_lock);
    int slot = -1;
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        if (!hub->subscribers[i].active) {
            slot = i;
            break;
        }
    }

    if (slot < 0) {
        uv_mutex_unlock(&hub->sub_lock);
        return -1; // Max subscribers reached
    }

    int sub_id = hub->next_sub_id++;
    if (hub->next_sub_id <= 0) hub->next_sub_id = 1; // Overflow wrap protection

    datahub_subscriber_entry_t *sub = &hub->subscribers[slot];
    memset(sub, 0, sizeof(datahub_subscriber_entry_t));
    sub->sub_id = sub_id;
    sub->active = true;
    if (filter) {
        sub->filter = *filter;
    } else {
        sub->filter.device_id = EDGE_DEVICE_ANY;
    }
    sub->callback = cb;
    sub->user_ctx = user_ctx;
    sub->has_last_msg = false;

    uv_mutex_unlock(&hub->sub_lock);
    return sub_id;
}

int datahub_subscribe_tag(datahub_t *hub, uint32_t tag_id, datahub_event_cb cb, void *user_ctx) {
    datahub_sub_filter_t filter = {
        .tag_id = tag_id,
        .tag_mask = 0,
        .domain_mask = 0,
        .device_id = EDGE_DEVICE_ANY,
        .notify_on_change_only = false,
        .deadband = 0.0,
    };
    return datahub_subscribe_filtered(hub, &filter, cb, user_ctx);
}

int datahub_subscribe_domain(datahub_t *hub, uint32_t domain_mask, datahub_event_cb cb, void *user_ctx) {
    datahub_sub_filter_t filter = {
        .tag_id = 0,
        .tag_mask = 0,
        .domain_mask = domain_mask,
        .device_id = EDGE_DEVICE_ANY,
        .notify_on_change_only = false,
        .deadband = 0.0,
    };
    return datahub_subscribe_filtered(hub, &filter, cb, user_ctx);
}

int datahub_unsubscribe(datahub_t *hub, int sub_id) {
    if (!hub || sub_id <= 0) return -1;

    uv_mutex_lock(&hub->sub_lock);
    for (int i = 0; i < DATAHUB_MAX_SUBSCRIBERS; i++) {
        if (hub->subscribers[i].active && hub->subscribers[i].sub_id == sub_id) {
            hub->subscribers[i].active = false;
            memset(&hub->subscribers[i], 0, sizeof(datahub_subscriber_entry_t));
            uv_mutex_unlock(&hub->sub_lock);
            return 0;
        }
    }
    uv_mutex_unlock(&hub->sub_lock);
    return -1; // Not found
}

void datahub_backend_bind(datahub_t *hub, datahub_backend_type_t type,
                          const datahub_ops_t *ops, void *backend_ctx) {
    if (!hub) return;
    hub->backend_type = type;
    hub->ops = ops;
    hub->backend_ctx = backend_ctx;
}

void *datahub_backend_ctx(const datahub_t *hub) { return hub ? hub->backend_ctx : NULL; }
void datahub_backend_unbind(datahub_t *hub) { if (hub) hub->backend_ctx = NULL; }

void datahub_backend_reset_counters(datahub_t *hub) {
    if (!hub) return;
    atomic_store(&hub->total_publishes, 0);
    atomic_store(&hub->network_packets_tx, 0);
    atomic_store(&hub->network_packets_rx, 0);
    atomic_store(&hub->backend_drops, 0);
}

void datahub_backend_count_publish(datahub_t *hub) { if (hub) atomic_fetch_add(&hub->total_publishes, 1); }
void datahub_backend_count_tx(datahub_t *hub, uint64_t count) { if (hub) atomic_fetch_add(&hub->network_packets_tx, count); }
void datahub_backend_count_rx(datahub_t *hub, uint64_t count) { if (hub) atomic_fetch_add(&hub->network_packets_rx, count); }
void datahub_backend_count_drop(datahub_t *hub) { if (hub) atomic_fetch_add(&hub->backend_drops, 1); }

void datahub_backend_set_legacy(datahub_t *hub, datahub_on_data_cb cb, void *user_data) {
    if (!hub) return;
    atomic_store_explicit(&hub->legacy_user_data, user_data, memory_order_relaxed);
    atomic_store_explicit(&hub->legacy_cb, cb, memory_order_release);
}

void datahub_backend_get_stats(const datahub_t *hub, datahub_backend_stats_t *stats) {
    if (!hub || !stats) return;
    stats->total_publishes = atomic_load(&hub->total_publishes);
    stats->network_packets_tx = atomic_load(&hub->network_packets_tx);
    stats->network_packets_rx = atomic_load(&hub->network_packets_rx);
    stats->drops = atomic_load(&hub->backend_drops);
}

int datahub_get_stats(datahub_t *hub, datahub_backend_stats_t *stats) {
    if (!hub || !stats) return -1;
    if (hub->ops && hub->ops->get_stats) {
        return hub->ops->get_stats(hub, stats);
    }
    datahub_backend_get_stats(hub, stats);
    return 0;
}

int datahub_register_ref(datahub_t *hub, uint32_t tag_id, int fd, size_t len) {
    if (!hub) return -1;
    int idx = atomic_fetch_add(&hub->ref_count, 1);
    if (idx >= 32) {
        atomic_fetch_sub(&hub->ref_count, 1);
        return -1;
    }
    hub->refs[idx].tag_id = tag_id;
    hub->refs[idx].fd = fd;
    hub->refs[idx].len = len;
    hub->refs[idx].ptr = NULL;
    return idx;
}

int datahub_add_listener(datahub_t *hub, edge_wakeup_fn wakeup, void *ctx) {
    if (!hub || !wakeup) return -1;
    if (hub->listener_lock_inited) uv_mutex_lock(&hub->listener_lock);
    int idx = atomic_load(&hub->listener_count);
    if (idx < 0 || idx >= 16) {
        if (hub->listener_lock_inited) uv_mutex_unlock(&hub->listener_lock);
        return -1;
    }
    hub->listeners[idx].wakeup = wakeup;
    hub->listeners[idx].ctx = ctx;
    atomic_store(&hub->listener_count, idx + 1);
    if (hub->listener_lock_inited) uv_mutex_unlock(&hub->listener_lock);
    return 0;
}

int datahub_remove_listener(datahub_t *hub, edge_wakeup_fn wakeup, void *ctx) {
    if (!hub || !wakeup) return -1;
    if (hub->listener_lock_inited) uv_mutex_lock(&hub->listener_lock);
    int lc = atomic_load(&hub->listener_count);
    for (int i = 0; i < lc; i++) {
        if (hub->listeners[i].wakeup == wakeup && hub->listeners[i].ctx == ctx) {
            hub->listeners[i] = hub->listeners[lc - 1];
            hub->listeners[lc - 1].wakeup = NULL;
            hub->listeners[lc - 1].ctx = NULL;
            atomic_store(&hub->listener_count, lc - 1);
            if (hub->listener_lock_inited) uv_mutex_unlock(&hub->listener_lock);
            return 0;
        }
    }
    if (hub->listener_lock_inited) uv_mutex_unlock(&hub->listener_lock);
    return -1;
}

uint32_t datahub_get_metadata_count(datahub_t *hub) {
    return hub ? hub->metadata_count : 0;
}

const edge_tag_meta_t *datahub_get_metadata_by_index(datahub_t *hub, uint32_t index) {
    if (hub && index < hub->metadata_count) return &hub->metadata_table[index];
    return NULL;
}

const edge_tag_meta_t *datahub_get_metadata_by_tag(datahub_t *hub, uint32_t tag_id) {
    if (!hub) return NULL;
    for (uint32_t i = 0; i < hub->metadata_count; i++) {
        if (hub->metadata_table[i].id == tag_id) return &hub->metadata_table[i];
    }
    return NULL;
}

uv_loop_t *datahub_get_loop(datahub_t *hub) {
    return hub ? hub->loop : NULL;
}

int datahub_read_ring(datahub_t *hub, uint64_t *inout_seq, pipe_msg_t *out_msg) {
    if (!hub || !inout_seq || !out_msg) return -1;
    stream_event_t event;
    int rc = shm_ring_read(&hub->ring, inout_seq, &event);
    if (rc < 0) return rc;
    stream_event_to_msg(out_msg, &event);
    return rc;
}

int datahub_write_ring(datahub_t *hub, const pipe_msg_t *msg) {
    if (!hub || !msg) return -1;
    stream_event_t event;
    if (stream_event_from_msg(&event, msg) != 0) return -1;
    shm_ring_write(&hub->ring, &event);
    return 0;
}

int datahub_get_ring_fd(datahub_t *hub) {
    if (!hub) return -1;
    return shmring_get_fd(&hub->ring);
}

uint64_t datahub_get_ring_total_writes(const datahub_t *hub) {
    if (!hub || !hub->ring.hdr) return 0;
    return hub->ring.hdr->total_writes;
}

uint64_t datahub_get_ring_seq(const datahub_t *hub) {
    if (!hub || !hub->ring.hdr) return 0;
    return (uint64_t)atomic_load_explicit(&hub->ring.hdr->seq, memory_order_acquire);
}

int datahub_bind_io_pool(datahub_t *hub, struct net_buf_pool *pool) {
    if (!hub) return -1;
    hub->io_pool = pool;
    return 0;
}

struct net_buf_pool *datahub_get_io_pool(const datahub_t *hub) {
    if (!hub) return NULL;
    return hub->io_pool;
}

uint32_t datahub_get_listener_count(const datahub_t *hub) {
    if (!hub) return 0;
    int count = atomic_load(&hub->listener_count);
    return count < 0 ? 0 : (uint32_t)count;
}

// --- [ADR-0001] DataHub Metrics Timer ---

static void _metrics_timer_cb(uv_timer_t *handle) {
    datahub_t *hub = (datahub_t *)handle->data;
    if (!hub || !hub->ring.hdr) return;

    ShmRingHeader *hdr = hub->ring.hdr;
    uint64_t w_idx = atomic_load_explicit(&hdr->write_idx, memory_order_relaxed);
    uint32_t slots = hdr->slot_count;
    double watermark = (slots > 0) ? (double)(w_idx & (uint64_t)(slots - 1u)) / (double)slots : 0.0;
    double drops = (double)atomic_load_explicit(&hdr->drop_count, memory_order_relaxed);

    edge_metrics_report(hub, 12001, watermark, 0);
    edge_metrics_report(hub, 12002, drops, 0);
}

int datahub_start_metrics(datahub_t *hub) {
    if (!hub || !hub->loop) return -1;
    if (hub->metrics_active) return 0;

    uv_timer_init(hub->loop, &hub->metrics_timer);
    hub->metrics_timer.data = hub;
    hub->metrics_active = 1;
    uv_timer_start(&hub->metrics_timer, _metrics_timer_cb, 100, 100);
    return 0;
}

void datahub_stop_metrics(datahub_t *hub) {
    if (!hub || !hub->metrics_active) return;
    uv_timer_stop(&hub->metrics_timer);
    if (!uv_is_closing((uv_handle_t *)&hub->metrics_timer)) {
        uv_close((uv_handle_t *)&hub->metrics_timer, NULL);
    }
    hub->metrics_active = 0;
}
