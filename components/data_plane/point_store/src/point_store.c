#include "point_store.h"

#include <errno.h>
#include <sched.h>
#include <string.h>
#include <time.h>

#define PS_EMPTY_HANDLE UINT32_MAX

_Static_assert(sizeof(point_slot_t) == 64, "slot record size");

/* Single-threaded CBMC cannot model __atomic_*; POINT_STORE_FORMAL swaps them
 * for plain accesses. The proven properties (bounds, handle rejection, stale
 * arithmetic) do not depend on atomicity, and production never defines it. */
#ifdef POINT_STORE_FORMAL
#define PS_ATOMIC_LOAD(ptr) (*(ptr))
#define PS_ATOMIC_LOAD_RELAXED(ptr) (*(ptr))
#define PS_ATOMIC_STORE_RELAXED(ptr, value) (*(ptr) = (value))
#define PS_ATOMIC_STORE_RELEASE(ptr, value) (*(ptr) = (value))
#define PS_ATOMIC_FETCH_OR(ptr, value) (*(ptr) |= (value))
static inline uint64_t ps_formal_exchange_u64(uint64_t *ptr, uint64_t value) {
    uint64_t old = *ptr;
    *ptr = value;
    return old;
}
#define PS_ATOMIC_EXCHANGE(ptr, value) ps_formal_exchange_u64((ptr), (value))
#define PS_ATOMIC_CAS(ptr, expected, desired) \
    ((*(expected) == *(ptr)) ? (*(ptr) = (desired), true) : (*(expected) = *(ptr), false))
#define PS_ATOMIC_CLEAR(ptr) (*(ptr) = 0u)
#else
#define PS_ATOMIC_LOAD(ptr) __atomic_load_n((ptr), __ATOMIC_ACQUIRE)
#define PS_ATOMIC_LOAD_RELAXED(ptr) __atomic_load_n((ptr), __ATOMIC_RELAXED)
#define PS_ATOMIC_STORE_RELAXED(ptr, value) __atomic_store_n((ptr), (value), __ATOMIC_RELAXED)
#define PS_ATOMIC_STORE_RELEASE(ptr, value) __atomic_store_n((ptr), (value), __ATOMIC_RELEASE)
#define PS_ATOMIC_FETCH_OR(ptr, value) __atomic_fetch_or((ptr), (value), __ATOMIC_RELEASE)
#define PS_ATOMIC_EXCHANGE(ptr, value) __atomic_exchange_n((ptr), (value), __ATOMIC_ACQ_REL)
#define PS_ATOMIC_CAS(ptr, expected, desired) \
    __atomic_compare_exchange_n((ptr), (expected), (desired), false, __ATOMIC_ACQ_REL, \
                                __ATOMIC_RELAXED)
#define PS_ATOMIC_CLEAR(ptr) __atomic_store_n((ptr), 0u, __ATOMIC_RELEASE)
#endif

#ifdef POINT_STORE_FORMAL
#define PS_FENCE_RELEASE() ((void)0)
#define PS_FENCE_ACQUIRE() ((void)0)
#define PS_ATOMIC_ADD(ptr, value) (*(ptr) += (value))
#define PS_ATOMIC_SUB(ptr, value) (*(ptr) -= (value))
#else
#define PS_FENCE_RELEASE() __atomic_thread_fence(__ATOMIC_RELEASE)
#define PS_FENCE_ACQUIRE() __atomic_thread_fence(__ATOMIC_ACQUIRE)
#define PS_ATOMIC_ADD(ptr, value) __atomic_add_fetch((ptr), (value), __ATOMIC_ACQ_REL)
#define PS_ATOMIC_SUB(ptr, value) __atomic_sub_fetch((ptr), (value), __ATOMIC_RELEASE)
#endif

/* Thread identity for drain reentrancy tracking; unused in the single-threaded
 * formal model. */
#ifndef POINT_STORE_FORMAL
#include <sys/syscall.h>
#include <unistd.h>

/* Short spin hint for user-space lock/retry loops without yielding the CPU. */
static inline void ps_cpu_relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

static uint64_t ps_thread_id(void) {
    return (uint64_t)(unsigned long)syscall(SYS_gettid);
}
#endif

#ifndef POINT_STORE_NOW_NS
static uint64_t ps_system_now_ns(void) {
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
#define POINT_STORE_NOW_NS() ps_system_now_ns()
#endif

/* ADR-0021: injected clock wins; NULL mono_ns keeps CLOCK_MONOTONIC. */
static uint64_t ps_now_ns(const point_store_t *st) {
    if (st != NULL && st->clock.mono_ns != NULL) {
        return st->clock.mono_ns(st->clock.ctx);
    }
    return POINT_STORE_NOW_NS();
}

void point_store_set_clock(point_store_t *st, const edge_clock_port_t *clock) {
    if (st == NULL) {
        return;
    }
    if (clock != NULL) {
        st->clock = *clock;
    } else {
        st->clock.ctx = NULL;
        st->clock.mono_ns = NULL;
        st->clock.wall_ms = NULL;
    }
}

uint64_t point_store_now_ns(const point_store_t *st) {
    return ps_now_ns(st);
}

static bool ps_valid_type(uint8_t type) {
    return type >= (uint8_t)EDGE_VAL_F64 && type <= (uint8_t)EDGE_VAL_BOOL;
}

static bool ps_valid_quality(uint8_t quality) {
    return quality <= (uint8_t)EDGE_QUAL_BAD;
}

static void ps_mark_dirty(point_store_t *st, uint32_t handle) {
    uint32_t word = handle >> 6;
    uint64_t mask = 1ULL << (handle & 63u);

    PS_ATOMIC_FETCH_OR(&st->dirty[word], mask);
}

static void ps_lock_subscribers(point_store_t *st) {
    uint32_t expected = 0;

    while (!PS_ATOMIC_CAS(&st->handler_lock, &expected, 1u)) {
        expected = 0;
        ps_cpu_relax();
    }
}

static void ps_unlock_subscribers(point_store_t *st) {
    PS_ATOMIC_CLEAR(&st->handler_lock);
}

/* The formal model is single-threaded and never unsubscribes from inside a
 * drain, so the per-thread reentrancy bookkeeping is a no-op there. Keeping it
 * out of the CBMC path also keeps the function-mode proof inside its budget. */
#ifdef POINT_STORE_FORMAL
static int ps_drain_enter(point_store_t *st) {
    (void)st;
    return 0;
}

static void ps_drain_leave(point_store_t *st) {
    (void)st;
}

static uint32_t ps_drain_depth(point_store_t *st) {
    (void)st;
    return 0;
}
#else
/* Record/release one drain for this thread and store. Four threads may drain
 * the same store concurrently; each thread's depth covers its own reentrant
 * drains. Beyond four concurrent draining threads the drain fails instead of
 * risking a self-deadlock in unsubscribe. */
static int ps_drain_enter(point_store_t *st) {
    uint64_t tid = ps_thread_id();
    int free_slot = -1;

    ps_lock_subscribers(st);
    for (uint32_t i = 0; i < POINT_STORE_MAX_DRAIN_TRACKERS; i++) {
        if (st->drain_trackers[i].depth != 0 && st->drain_trackers[i].tid == tid) {
            st->drain_trackers[i].depth++;
            ps_unlock_subscribers(st);
            return 0;
        }
        if (free_slot < 0 && st->drain_trackers[i].depth == 0) {
            free_slot = (int)i;
        }
    }
    if (free_slot < 0) {
        ps_unlock_subscribers(st);
        return -EOVERFLOW;
    }
    st->drain_trackers[free_slot].tid = tid;
    st->drain_trackers[free_slot].depth = 1;
    ps_unlock_subscribers(st);
    return 0;
}

static void ps_drain_leave(point_store_t *st) {
    uint64_t tid = ps_thread_id();

    ps_lock_subscribers(st);
    for (uint32_t i = 0; i < POINT_STORE_MAX_DRAIN_TRACKERS; i++) {
        if (st->drain_trackers[i].depth != 0 && st->drain_trackers[i].tid == tid) {
            if (--st->drain_trackers[i].depth == 0) {
                st->drain_trackers[i].tid = 0;
            }
            break;
        }
    }
    ps_unlock_subscribers(st);
}

static uint32_t ps_drain_depth(point_store_t *st) {
    uint64_t tid = ps_thread_id();
    uint32_t depth = 0;

    ps_lock_subscribers(st);
    for (uint32_t i = 0; i < POINT_STORE_MAX_DRAIN_TRACKERS; i++) {
        if (st->drain_trackers[i].depth != 0 && st->drain_trackers[i].tid == tid) {
            depth = st->drain_trackers[i].depth;
            break;
        }
    }
    ps_unlock_subscribers(st);
    return depth;
}
#endif /* POINT_STORE_FORMAL */

/* Commit one slot behind the seqlock. The caller owns handle validation. */
static int ps_commit(point_store_t *st, uint32_t handle, const point_slot_t *value,
                     uint64_t server_ts_ns, uint8_t flags) {
    point_slot_t *slot = &st->slots[handle];
    uint64_t expected = PS_ATOMIC_LOAD_RELAXED(&slot->seq);
    unsigned attempt = 0;

    while ((expected & 1u) != 0 ||
           !PS_ATOMIC_CAS(&slot->seq, &expected, expected + 1u)) {
        if (++attempt >= POINT_STORE_READ_RETRIES) {
            return -EAGAIN;
        }
    }

    /* Publish the odd sequence before the payload stores; the release store of
     * the even sequence publishes the payload to readers. */
    PS_FENCE_RELEASE();

    if (value != NULL) {
        PS_ATOMIC_STORE_RELAXED(&slot->handle, handle);
        PS_ATOMIC_STORE_RELAXED(&slot->owner_id, value->owner_id);
        PS_ATOMIC_STORE_RELAXED(&slot->source_ts_ns, value->source_ts_ns);
        PS_ATOMIC_STORE_RELAXED(&slot->server_ts_ns, server_ts_ns);
        PS_ATOMIC_STORE_RELAXED(&slot->stale_after_ms, value->stale_after_ms);
        PS_ATOMIC_STORE_RELAXED(&slot->value_type, value->value_type);
        PS_ATOMIC_STORE_RELAXED(&slot->quality, value->quality);
        PS_ATOMIC_STORE_RELAXED(&slot->flags, (uint8_t)(flags | EDGE_POINT_FLAG_VALID));
        PS_ATOMIC_STORE_RELAXED(&slot->val.u64, value->val.u64);
    } else {
        PS_ATOMIC_STORE_RELAXED(&slot->handle, PS_EMPTY_HANDLE);
        PS_ATOMIC_STORE_RELAXED(&slot->owner_id, 0u);
        PS_ATOMIC_STORE_RELAXED(&slot->source_ts_ns, 0ULL);
        PS_ATOMIC_STORE_RELAXED(&slot->server_ts_ns, 0ULL);
        PS_ATOMIC_STORE_RELAXED(&slot->stale_after_ms, 0u);
        PS_ATOMIC_STORE_RELAXED(&slot->value_type, 0u);
        PS_ATOMIC_STORE_RELAXED(&slot->quality, 0u);
        PS_ATOMIC_STORE_RELAXED(&slot->flags, 0u);
        PS_ATOMIC_STORE_RELAXED(&slot->val.u64, 0ULL);
    }
    PS_ATOMIC_STORE_RELEASE(&slot->seq, expected + 2u);
    return 0;
}

int point_store_init(point_store_t *st, point_slot_t *slots_buf, uint32_t product_cap,
                     uint32_t app_cap, edge_wakeup_fn wakeup, void *wakeup_ctx) {
    if (st == NULL || slots_buf == NULL) {
        return -EINVAL;
    }
    if (product_cap > POINT_STORE_MAX_PRODUCT_SLOTS || app_cap > POINT_STORE_MAX_APP_SLOTS) {
        return -ERANGE;
    }

    uint32_t total_cap = product_cap + app_cap;

    if (total_cap > POINT_STORE_MAX_SLOTS) {
        return -ERANGE;
    }
    memset(st, 0, sizeof(*st));
    st->slots = slots_buf;
    st->product_cap = product_cap;
    st->app_cap = app_cap;
    st->total_cap = total_cap;
    st->wakeup = wakeup;
    st->wakeup_ctx = wakeup_ctx;
    for (uint32_t i = 0; i < total_cap; i++) {
        memset(&slots_buf[i], 0, sizeof(slots_buf[i]));
        slots_buf[i].handle = PS_EMPTY_HANDLE;
    }
    return 0;
}

int point_store_write(point_store_t *st, uint32_t handle, const point_slot_t *value) {
    if (st == NULL || value == NULL) {
        return -EINVAL;
    }
    if (handle >= st->total_cap) {
        return -ERANGE;
    }
    if (!ps_valid_type(value->value_type) || !ps_valid_quality(value->quality)) {
        return -EINVAL;
    }

    int rc = ps_commit(st, handle, value, ps_now_ns(st), value->flags);

    if (rc != 0) {
        return rc;
    }
    ps_mark_dirty(st, handle);
    if (st->wakeup != NULL) {
        st->wakeup(st->wakeup_ctx);
    }
    return 0;
}

int point_store_read(point_store_t *st, uint32_t handle, point_slot_t *out, bool *stale) {
    if (st == NULL || out == NULL) {
        return -EINVAL;
    }
    if (handle >= st->total_cap) {
        return -ERANGE;
    }

    const point_slot_t *slot = &st->slots[handle];

    for (unsigned attempt = 0; attempt < POINT_STORE_READ_RETRIES; attempt++) {
        uint64_t seq1 = PS_ATOMIC_LOAD(&slot->seq);

        if ((seq1 & 1u) != 0) {
            continue;
        }

        point_slot_t tmp;

        tmp.handle = PS_ATOMIC_LOAD_RELAXED(&slot->handle);
        tmp.owner_id = PS_ATOMIC_LOAD_RELAXED(&slot->owner_id);
        tmp.source_ts_ns = PS_ATOMIC_LOAD_RELAXED(&slot->source_ts_ns);
        tmp.server_ts_ns = PS_ATOMIC_LOAD_RELAXED(&slot->server_ts_ns);
        tmp.stale_after_ms = PS_ATOMIC_LOAD_RELAXED(&slot->stale_after_ms);
        tmp.value_type = PS_ATOMIC_LOAD_RELAXED(&slot->value_type);
        tmp.quality = PS_ATOMIC_LOAD_RELAXED(&slot->quality);
        tmp.flags = PS_ATOMIC_LOAD_RELAXED(&slot->flags);
        tmp.val.u64 = PS_ATOMIC_LOAD_RELAXED(&slot->val.u64);
        /* Order the payload loads before the second sequence load; otherwise
         * a relaxed load could be hoisted past seq2 on a weakly ordered CPU. */
        PS_FENCE_ACQUIRE();
        uint64_t seq2 = PS_ATOMIC_LOAD_RELAXED(&slot->seq);

        if (seq1 != seq2 || (seq2 & 1u) != 0) {
            continue;
        }
        if ((tmp.flags & EDGE_POINT_FLAG_VALID) == 0) {
            return -ENOENT;
        }
        tmp.seq = seq2;
        tmp._pad0 = 0;
        memset(tmp._pad1, 0, sizeof(tmp._pad1));
        *out = tmp;
        if (stale != NULL) {
            *stale = point_store_is_stale(out, ps_now_ns(st));
        }
        return 0;
    }
    return -EAGAIN;
}

#ifdef POINT_STORE_FORMAL
/* CBMC does not model __builtin_ctzll. The proven property is memory safety,
 * which only needs an index inside the 64-bit word; whichever set bit is
 * picked, bits &= bits-1 removes one bit per iteration. */
static unsigned ps_ctz64(uint64_t bits) {
    unsigned bit;

    __CPROVER_assume(bit < 64u);
    __CPROVER_assume((bits & (1ULL << bit)) != 0ULL);
    return bit;
}
#else
static unsigned ps_ctz64(uint64_t bits) {
    return (unsigned)__builtin_ctzll(bits);
}
#endif

bool point_store_is_stale(const point_slot_t *slot, uint64_t now_ns) {
    if (slot == NULL || slot->stale_after_ms == 0) {
        return false;
    }
    if (now_ns <= slot->server_ts_ns) {
        return false;
    }

    uint64_t stale_ns = (uint64_t)slot->stale_after_ms * 1000000ULL;

    return (now_ns - slot->server_ts_ns) > stale_ns;
}

int point_store_subscribe(point_store_t *st, point_store_handler_fn handler, void *ctx) {
    int token = -ENOSPC;

    if (st == NULL || handler == NULL) {
        return -EINVAL;
    }
    ps_lock_subscribers(st);
    for (uint32_t i = 0; i < POINT_STORE_MAX_SUBSCRIBERS; i++) {
        if (st->handlers[i] == NULL) {
            st->handlers[i] = handler;
            st->handler_ctx[i] = ctx;
            st->handler_count++;
            token = (int)i + 1;
            break;
        }
    }
    ps_unlock_subscribers(st);
    return token;
}

int point_store_unsubscribe(point_store_t *st, int token) {
    if (st == NULL || token <= 0 || (uint32_t)token > POINT_STORE_MAX_SUBSCRIBERS) {
        return -EINVAL;
    }

    uint32_t index = (uint32_t)token - 1u;
    int rc = 0;
    bool removed = false;

    ps_lock_subscribers(st);
    if (st->handlers[index] == NULL) {
        rc = -ENOENT;
    } else {
        st->handlers[index] = NULL;
        st->handler_ctx[index] = NULL;
        st->handler_count--;
        removed = true;
    }
    ps_unlock_subscribers(st);

    /* Wait for other threads' drains to finish. This thread's own active
     * drains are excluded (ps_drain_depth(st)): a handler may unsubscribe itself,
     * and the drain re-reads the table before every invocation, so it will not
     * call the removed handler again. */
    if (removed) {
        while (PS_ATOMIC_LOAD(&st->drain_active) > ps_drain_depth(st)) {
            ps_cpu_relax();
        }
    }
    return rc;
}

int point_store_drain_dirty(point_store_t *st) {
    if (st == NULL) {
        return -EINVAL;
    }

    int enter_rc = ps_drain_enter(st);
    if (enter_rc != 0) {
        return enter_rc;
    }
    PS_ATOMIC_ADD(&st->drain_active, 1u);

    uint32_t words = (st->total_cap + 63u) / 64u;
    int drained = 0;

    for (uint32_t w = 0; w < words; w++) {
        uint64_t bits = PS_ATOMIC_EXCHANGE(&st->dirty[w], 0ULL);

        while (bits != 0) {
            unsigned bit = ps_ctz64(bits);

            bits &= bits - 1ULL;
            uint32_t handle = (uint32_t)((w << 6) | bit);

            if (handle >= st->total_cap) {
                continue;
            }

            point_slot_t slot;
            bool stale;
            int rc = point_store_read(st, handle, &slot, &stale);

            if (rc == -EAGAIN) {
                /* A writer held the seqlock for the whole retry window. Keep
                 * the notification instead of silently dropping the update. */
                ps_mark_dirty(st, handle);
                continue;
            }
            if (rc != 0) {
                continue;
            }
#ifndef POINT_STORE_FORMAL
            /* The formal harness registers no subscribers; the handler table
             * lives outside the single-threaded model to keep CBMC inside its
             * function-mode budget. */
            for (uint32_t h = 0; h < POINT_STORE_MAX_SUBSCRIBERS; h++) {
                /* Re-read the table per invocation: a handler may unsubscribe
                 * itself, and its context must not be used again afterwards. */
                ps_lock_subscribers(st);
                point_store_handler_fn handler = st->handlers[h];
                void *ctx = st->handler_ctx[h];
                ps_unlock_subscribers(st);

                if (handler != NULL) {
                    handler(ctx, handle, &slot);
                }
            }
#endif
            drained++;
        }
    }

    PS_ATOMIC_SUB(&st->drain_active, 1u);
    ps_drain_leave(st);
    return drained;
}

void point_store_mark_dirty(point_store_t *st, uint32_t handle) {
    if (st == NULL || handle >= st->total_cap) {
        return;
    }
    ps_mark_dirty(st, handle);
}

uint64_t point_store_persist_epoch(const point_store_t *st) {
    if (st == NULL) {
        return 0;
    }
    return PS_ATOMIC_LOAD(&st->persist_epoch);
}

void point_store_set_persist_epoch(point_store_t *st, uint64_t epoch) {
    if (st != NULL) {
        PS_ATOMIC_STORE_RELEASE(&st->persist_epoch, epoch);
    }
}

int point_store_restore_slot(point_store_t *st, uint32_t handle, const point_slot_t *record) {
    if (st == NULL) {
        return -EINVAL;
    }
    if (handle >= st->total_cap) {
        return -ERANGE;
    }
    if (record == NULL) {
        return ps_commit(st, handle, NULL, 0, 0);
    }
    if ((record->flags & EDGE_POINT_FLAG_VALID) == 0 ||
        !ps_valid_type(record->value_type) || !ps_valid_quality(record->quality)) {
        return -EINVAL;
    }
    int rc = ps_commit(st, handle, record, record->server_ts_ns, record->flags);
    if (rc == 0) {
        ps_mark_dirty(st, handle);
    }
    return rc;
}
