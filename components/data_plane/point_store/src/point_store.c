#include "point_store.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PS_EMPTY_HANDLE UINT32_MAX
#define PS_SNAPSHOT_MAGIC 0x50534e41u /* "PSNA" */
#define PS_WAL_MAGIC 0x5053574cu      /* "PSWL" */
#define PS_FORMAT_VERSION 2u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t record_size;
    uint32_t product_cap;
    uint32_t app_cap;
    uint32_t total_cap;
    uint32_t _pad;
    uint64_t epoch;
} ps_snapshot_header_t;

typedef struct {
    uint32_t magic;
    uint32_t size;
    uint64_t epoch;
} ps_wal_header_t;

_Static_assert(sizeof(ps_snapshot_header_t) == 32, "snapshot header layout");
_Static_assert(sizeof(ps_wal_header_t) == 16, "wal header layout");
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
#else
#define PS_ATOMIC_LOAD(ptr) __atomic_load_n((ptr), __ATOMIC_ACQUIRE)
#define PS_ATOMIC_LOAD_RELAXED(ptr) __atomic_load_n((ptr), __ATOMIC_RELAXED)
#define PS_ATOMIC_STORE_RELAXED(ptr, value) __atomic_store_n((ptr), (value), __ATOMIC_RELAXED)
#define PS_ATOMIC_STORE_RELEASE(ptr, value) __atomic_store_n((ptr), (value), __ATOMIC_RELEASE)
#define PS_ATOMIC_FETCH_OR(ptr, value) __atomic_fetch_or((ptr), (value), __ATOMIC_RELEASE)
#define PS_ATOMIC_EXCHANGE(ptr, value) __atomic_exchange_n((ptr), (value), __ATOMIC_ACQ_REL)
#define PS_ATOMIC_CAS(ptr, expected, desired) \
    __atomic_compare_exchange_n((ptr), (expected), (desired), false, __ATOMIC_ACQUIRE, \
                                __ATOMIC_RELAXED)
#define PS_ATOMIC_CLEAR(ptr) __atomic_store_n((ptr), 0u, __ATOMIC_RELEASE)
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
    }
}

static void ps_unlock_subscribers(point_store_t *st) {
    PS_ATOMIC_CLEAR(&st->handler_lock);
}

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

    int rc = ps_commit(st, handle, value, POINT_STORE_NOW_NS(), value->flags);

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
        uint64_t seq2 = PS_ATOMIC_LOAD(&slot->seq);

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
            *stale = point_store_is_stale(out, POINT_STORE_NOW_NS());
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

    ps_lock_subscribers(st);
    if (st->handlers[index] == NULL) {
        rc = -ENOENT;
    } else {
        st->handlers[index] = NULL;
        st->handler_ctx[index] = NULL;
        st->handler_count--;
    }
    ps_unlock_subscribers(st);
    return rc;
}

int point_store_drain_dirty(point_store_t *st) {
    if (st == NULL) {
        return -EINVAL;
    }

    point_store_handler_fn handlers[POINT_STORE_MAX_SUBSCRIBERS];
    void *contexts[POINT_STORE_MAX_SUBSCRIBERS];

    ps_lock_subscribers(st);
    memcpy(handlers, st->handlers, sizeof(handlers));
    memcpy(contexts, st->handler_ctx, sizeof(contexts));
    ps_unlock_subscribers(st);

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

            if (point_store_read(st, handle, &slot, &stale) != 0) {
                continue;
            }
            for (uint32_t h = 0; h < POINT_STORE_MAX_SUBSCRIBERS; h++) {
                if (handlers[h] != NULL) {
                    handlers[h](contexts[h], handle, &slot);
                }
            }
            drained++;
        }
    }
    return drained;
}

void point_store_mark_dirty(point_store_t *st, uint32_t handle) {
    if (st == NULL || handle >= st->total_cap) {
        return;
    }
    ps_mark_dirty(st, handle);
}

static uint32_t ps_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;

    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8u; bit++) {
            crc = (crc >> 1) ^ ((crc & 1u) != 0 ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

/* The frame CRC covers the epoch and the record so neither can be edited
 * without detection (a stale frame must not become a fresh one). */
static uint32_t ps_wal_frame_crc(const ps_wal_header_t *header, const point_slot_t *record) {
    uint8_t covered[sizeof(header->epoch) + sizeof(point_slot_t)];

    memcpy(covered, &header->epoch, sizeof(header->epoch));
    memcpy(covered + sizeof(header->epoch), record, sizeof(*record));
    return ps_crc32(covered, sizeof(covered));
}

static int ps_write_all(int fd, const void *buf, size_t len) {
    const uint8_t *cursor = buf;

    while (len > 0) {
        ssize_t written = write(fd, cursor, len);

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -errno;
        }
        if (written == 0) {
            return -EIO;
        }
        cursor += (size_t)written;
        len -= (size_t)written;
    }
    return 0;
}

/* 0 = full read, 1 = EOF before any byte, 2 = truncated after a partial read. */
static int ps_read_exact(int fd, void *buf, size_t len) {
    uint8_t *cursor = buf;
    size_t got = 0;

    while (got < len) {
        ssize_t n = read(fd, cursor + got, len - got);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -errno;
        }
        if (n == 0) {
            return got == 0 ? 1 : 2;
        }
        got += (size_t)n;
    }
    return 0;
}

static void ps_empty_record(point_slot_t *record) {
    memset(record, 0, sizeof(*record));
    record->handle = PS_EMPTY_HANDLE;
}

int point_store_save_snapshot(point_store_t *st, const char *path) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }

    char tmp_path[PATH_MAX];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());

    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        return -ENAMETOOLONG;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    if (fd < 0) {
        return -errno;
    }

    ps_snapshot_header_t header = {
        .magic = PS_SNAPSHOT_MAGIC,
        .version = PS_FORMAT_VERSION,
        .record_size = (uint16_t)sizeof(point_slot_t),
        .product_cap = st->product_cap,
        .app_cap = st->app_cap,
        .total_cap = st->total_cap,
        .epoch = PS_ATOMIC_LOAD_RELAXED(&st->persist_epoch) + 1u,
    };
    int rc = ps_write_all(fd, &header, sizeof(header));

    for (uint32_t i = 0; rc == 0 && i < st->total_cap; i++) {
        point_slot_t record;
        bool stale;

        int read_rc = point_store_read(st, i, &record, &stale);

        if (read_rc == -ENOENT) {
            ps_empty_record(&record);
        } else if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        rc = ps_write_all(fd, &record, sizeof(record));
    }
    if (rc == 0 && fsync(fd) != 0) {
        rc = -errno;
    }
    if (close(fd) != 0 && rc == 0) {
        rc = -errno;
    }
    if (rc == 0 && rename(tmp_path, path) != 0) {
        rc = -errno;
    }
    if (rc == 0) {
        /* Only a durable snapshot advances the generation; WAL frames below it
         * are now stale and replay skips them. */
        PS_ATOMIC_STORE_RELEASE(&st->persist_epoch, header.epoch);
    } else {
        unlink(tmp_path);
    }
    return rc;
}

static int ps_validate_snapshot_record(const point_slot_t *record, uint32_t index) {
    if ((record->flags & EDGE_POINT_FLAG_VALID) == 0) {
        return 0;
    }
    if (record->handle != index || !ps_valid_type(record->value_type) ||
        !ps_valid_quality(record->quality)) {
        return -EINVAL;
    }
    return 0;
}

int point_store_load_snapshot(point_store_t *st, const char *path) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return -errno;
    }

    struct stat stbuf;
    ps_snapshot_header_t header;
    int rc = 0;

    if (fstat(fd, &stbuf) != 0) {
        rc = -errno;
    }
    size_t expected_size = sizeof(header) + (size_t)st->total_cap * sizeof(point_slot_t);

    if (rc == 0 && (uint64_t)stbuf.st_size != (uint64_t)expected_size) {
        rc = -EINVAL;
    }
    if (rc == 0 && ps_read_exact(fd, &header, sizeof(header)) != 0) {
        rc = -EINVAL;
    }
    if (rc == 0 && (header.magic != PS_SNAPSHOT_MAGIC ||
                    header.version != PS_FORMAT_VERSION ||
                    header.record_size != (uint16_t)sizeof(point_slot_t) ||
                    header.product_cap != st->product_cap || header.app_cap != st->app_cap ||
                    header.total_cap != st->total_cap)) {
        rc = -EINVAL;
    }
    for (uint32_t i = 0; rc == 0 && i < st->total_cap; i++) {
        point_slot_t record;

        if (ps_read_exact(fd, &record, sizeof(record)) != 0 ||
            ps_validate_snapshot_record(&record, i) != 0) {
            rc = -EINVAL;
        }
    }
    if (rc == 0 && lseek(fd, 0, SEEK_SET) < 0) {
        rc = -errno;
    }
    if (rc == 0 && ps_read_exact(fd, &header, sizeof(header)) != 0) {
        rc = -EINVAL;
    }

    uint32_t words = (st->total_cap + 63u) / 64u;
    bool loaded_any = false;

    for (uint32_t w = 0; rc == 0 && w < words; w++) {
        PS_ATOMIC_STORE_RELAXED(&st->dirty[w], 0ULL);
    }
    for (uint32_t i = 0; rc == 0 && i < st->total_cap; i++) {
        point_slot_t record;

        if (ps_read_exact(fd, &record, sizeof(record)) != 0) {
            rc = -EINVAL;
            break;
        }
        if ((record.flags & EDGE_POINT_FLAG_VALID) == 0) {
            rc = ps_commit(st, i, NULL, 0, 0);
        } else {
            rc = ps_commit(st, i, &record, record.server_ts_ns, record.flags);
            if (rc == 0) {
                ps_mark_dirty(st, i);
                loaded_any = true;
            }
        }
    }
    if (rc == 0) {
        /* Restored only after the full snapshot validated; wal_replay uses it
         * to discard pre-snapshot frames left by a crash before truncation. */
        PS_ATOMIC_STORE_RELEASE(&st->persist_epoch, header.epoch);
    }
    close(fd);
    if (rc == 0 && loaded_any && st->wakeup != NULL) {
        st->wakeup(st->wakeup_ctx);
    }
    return rc;
}

int point_store_wal_append(point_store_t *st, const char *path, uint32_t handle) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }
    if (handle >= st->total_cap) {
        return -ERANGE;
    }

    point_slot_t record;
    bool stale;
    int rc = point_store_read(st, handle, &record, &stale);

    if (rc != 0) {
        return rc;
    }

    uint8_t frame[sizeof(ps_wal_header_t) + sizeof(point_slot_t) + sizeof(uint32_t)];
    ps_wal_header_t header = {
        .magic = PS_WAL_MAGIC,
        .size = (uint32_t)sizeof(point_slot_t),
        .epoch = PS_ATOMIC_LOAD_RELAXED(&st->persist_epoch),
    };
    uint32_t crc = ps_wal_frame_crc(&header, &record);

    memcpy(frame, &header, sizeof(header));
    memcpy(frame + sizeof(header), &record, sizeof(record));
    memcpy(frame + sizeof(header) + sizeof(record), &crc, sizeof(crc));

    /* shortcut: WAL append assumes a serialized writer; O_APPEND keeps each
     * frame's offset atomic but callers must not interleave concurrent frames. */
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);

    if (fd < 0) {
        return -errno;
    }
    rc = ps_write_all(fd, frame, sizeof(frame));
    if (rc == 0 && fsync(fd) != 0) {
        rc = -errno;
    }
    if (close(fd) != 0 && rc == 0) {
        rc = -errno;
    }
    return rc;
}

int point_store_wal_replay(point_store_t *st, const char *path) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return -errno;
    }

    int applied = 0;
    int rc = 0;

    for (;;) {
        ps_wal_header_t header;
        int read_rc = ps_read_exact(fd, &header, sizeof(header));

        if (read_rc == 1 || read_rc == 2) {
            break; /* clean EOF or a frame torn by a crash */
        }
        if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        if (header.magic != PS_WAL_MAGIC || header.size != (uint32_t)sizeof(point_slot_t)) {
            rc = -EINVAL;
            break;
        }

        point_slot_t record;
        uint32_t stored_crc;

        read_rc = ps_read_exact(fd, &record, sizeof(record));
        if (read_rc == 1 || read_rc == 2) {
            break;
        }
        if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        read_rc = ps_read_exact(fd, &stored_crc, sizeof(stored_crc));
        if (read_rc == 1 || read_rc == 2) {
            break;
        }
        if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        if (stored_crc != ps_wal_frame_crc(&header, &record)) {
            rc = -EINVAL;
            break;
        }
        if (header.epoch < PS_ATOMIC_LOAD(&st->persist_epoch)) {
            /* Frame predates the loaded snapshot: it was left behind by a crash
             * between snapshot rename and WAL truncation. Applying it would
             * overwrite a newer snapshot value. */
            continue;
        }
        if (record.handle >= st->total_cap ||
            (record.flags & EDGE_POINT_FLAG_VALID) == 0 ||
            !ps_valid_type(record.value_type) || !ps_valid_quality(record.quality)) {
            rc = -EINVAL;
            break;
        }
        rc = ps_commit(st, record.handle, &record, record.server_ts_ns, record.flags);
        if (rc != 0) {
            break;
        }
        ps_mark_dirty(st, record.handle);
        applied++;
    }
    close(fd);
    if (rc == 0 && applied > 0 && st->wakeup != NULL) {
        st->wakeup(st->wakeup_ctx);
    }
    return rc == 0 ? applied : rc;
}
