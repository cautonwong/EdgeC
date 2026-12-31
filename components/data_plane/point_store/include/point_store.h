#ifndef EDGE_POINT_STORE_H
#define EDGE_POINT_STORE_H

#include <stdbool.h>
#include <stdint.h>

#include "edge_clock_port.h"
#include "point_store_types.h"

/* Product slots carry the static product profile; app slots are the reserved
 * dynamic region [product_cap, product_cap + app_cap). */
#ifndef POINT_STORE_MAX_PRODUCT_SLOTS
#define POINT_STORE_MAX_PRODUCT_SLOTS 131072u
#endif
#ifndef POINT_STORE_MAX_APP_SLOTS
#define POINT_STORE_MAX_APP_SLOTS 4096u
#endif
#define POINT_STORE_MAX_SLOTS (POINT_STORE_MAX_PRODUCT_SLOTS + POINT_STORE_MAX_APP_SLOTS)
#define POINT_STORE_MAX_SUBSCRIBERS 32u
#define POINT_STORE_MAX_DRAIN_TRACKERS 4u
#define POINT_STORE_READ_RETRIES 64u

typedef void (*edge_wakeup_fn)(void *ctx);
typedef void (*point_store_handler_fn)(void *ctx, uint32_t handle, const point_slot_t *slot);

/* Caller-allocated. point_store_init() performs zero heap allocation; the hot
 * path (write/read/drain) allocates nothing either. */
typedef struct {
    point_slot_t *slots;
    uint32_t product_cap;
    uint32_t app_cap;
    uint32_t total_cap;
    edge_wakeup_fn wakeup;
    void *wakeup_ctx;
    uint64_t dirty[(POINT_STORE_MAX_SLOTS + 63u) / 64u];
    point_store_handler_fn handlers[POINT_STORE_MAX_SUBSCRIBERS];
    void *handler_ctx[POINT_STORE_MAX_SUBSCRIBERS];
    uint32_t handler_count;
    uint32_t handler_lock;
    /* Active drain callers (atomic). unsubscribe waits for drains that copied
     * a handler before clearing it, so a handler context cannot be freed
     * while another drain is still calling it. */
    uint32_t drain_active;
    /* Per-thread drain reentrancy, so unsubscribe excludes its own drain
     * without a process-wide thread-local. Guarded by handler_lock. */
    struct {
        uint64_t tid;
        uint32_t depth;
    } drain_trackers[POINT_STORE_MAX_DRAIN_TRACKERS];
    /* Monotonic persistence generation: WAL frames older than this snapshot
     * epoch are skipped on replay. Snapshot saves and WAL appends may run on
     * different threads, so access it through the PS_ATOMIC_* macros. */
    uint64_t persist_epoch;
    /* Optional injected clock (ADR-0021). mono_ns == NULL (the init
     * default) reads CLOCK_MONOTONIC; replay binds a virtual clock so
     * server timestamps and stale checks follow event time. */
    edge_clock_port_t clock;
} point_store_t;

/* Returns 0 or -errno. product_cap/app_cap beyond the reserved maxima are
 * rejected with -ERANGE. */
int point_store_init(point_store_t *st, point_slot_t *slots_buf, uint32_t product_cap,
                     uint32_t app_cap, edge_wakeup_fn wakeup, void *wakeup_ctx);

/* Lock-free seqlock commit. handle >= total_cap -> -ERANGE; a reader that was
 * never written returns -ENOENT; an exhausted seqlock retry returns -EAGAIN.
 * The wakeup callback runs after the commit, outside every lock. */
int point_store_write(point_store_t *st, uint32_t handle, const point_slot_t *value);
int point_store_read(point_store_t *st, uint32_t handle, point_slot_t *out, bool *stale);

/* Bind an optional clock port (ADR-0021). Passing NULL or a port with
 * mono_ns == NULL restores the CLOCK_MONOTONIC default. Not thread-safe
 * against concurrent write/read: bind before use or while quiesced. */
void point_store_set_clock(point_store_t *st, const edge_clock_port_t *clock);

/* Current time from the bound clock (or CLOCK_MONOTONIC by default). */
uint64_t point_store_now_ns(const point_store_t *st);

/* Pure stale predicate: stale iff stale_after_ms != 0 and
 * now_ns - server_ts_ns > stale_after_ms * 1e6. */
bool point_store_is_stale(const point_slot_t *slot, uint64_t now_ns);

/* Dirty-bit consumers. point_store_drain_dirty() re-reads the subscriber
 * table before each invocation and holds no lock during the callback, so a
 * handler may subscribe, unsubscribe, write, or drain again without
 * deadlocking. unsubscribe waits for other threads' in-flight drains, so the
 * handler context may be freed once it returns. Returns the number of handles
 * drained or -errno. */
int point_store_subscribe(point_store_t *st, point_store_handler_fn handler, void *ctx);
int point_store_unsubscribe(point_store_t *st, int token);
int point_store_drain_dirty(point_store_t *st);
/* Re-queue a handle for the next drain (e.g. after a failed WAL append). */
void point_store_mark_dirty(point_store_t *st, uint32_t handle);

/* Persistence of committed point_slot_t records. Snapshots (format v3) are
 * written to a unique O_EXCL sibling temp file, fsync'ed, renamed, and the
 * parent directory is fsync'ed; the header carries a monotonic epoch and a
 * CRC32 over the header plus every record. Loading verifies the full snapshot
 * before committing any record (all-or-nothing); legacy v2 snapshots without
 * a CRC are rejected. WAL frames carry the epoch they were appended under and
 * their CRC32 covers the epoch and the record. Replay tolerates a truncated
 * tail left by a crash, rejects a checksum mismatch, and skips valid frames
 * older than the loaded snapshot epoch so a crash between snapshot and WAL
 * truncate cannot overwrite a newer snapshot value. */
int point_store_save_snapshot(point_store_t *st, const char *path);
int point_store_load_snapshot(point_store_t *st, const char *path);
int point_store_wal_append(point_store_t *st, const char *path, uint32_t handle);
int point_store_wal_replay(point_store_t *st, const char *path);

/* Persistence-adapter support (the file IO lives in infra/storage). The
 * component owns the generation word; the adapter reads and advances it here
 * so the atomic access rules stay in one place. */
uint64_t point_store_persist_epoch(const point_store_t *st);
void point_store_set_persist_epoch(point_store_t *st, uint64_t epoch);

/* Restore one persisted record verbatim: NULL clears the slot (empty snapshot
 * record), otherwise commits record->server_ts_ns/flags and marks it dirty.
 * Returns 0, -ERANGE for a bad handle, or -EINVAL for an invalid record. */
int point_store_restore_slot(point_store_t *st, uint32_t handle, const point_slot_t *record);

#endif /* EDGE_POINT_STORE_H */
