#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "shmring.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <sys/eventfd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <uv.h>

#include "edge_log.h"

// 兼容旧内核的 memfd 定义
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002U
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif

#include "edge_os_port.h"

#define SHMRING_LAYOUT_VERSION 4u

/* Positions are 64-bit; the slot index is a mask, so the count must be a power
 * of two and stay stable across the uint64 wrap. */
static bool shmring_valid_slots(uint32_t slots) {
    return slots > 0 && slots <= SHMRING_MAX_SLOTS && (slots & (slots - 1u)) == 0;
}

static size_t shmring_span(uint32_t slots) {
    size_t seq_bytes = (size_t)slots * sizeof(atomic_uint_fast64_t);
    size_t slot_bytes = (size_t)slots * sizeof(stream_event_t);
    return sizeof(ShmRingHeader) + seq_bytes + slot_bytes + 2u * seq_bytes;
}

static void shmring_bind(shm_ring_t *ring, void *base, uint32_t slots) {
    ring->hdr = (ShmRingHeader *)base;
    ring->slot_seq = (atomic_uint_fast64_t *)(ring->hdr + 1);
    ring->slots = (stream_event_t *)(ring->slot_seq + slots);
}

/* Per-slot [lo, hi] dropped-position ranges follow the slot array (layout v4).
 * Dropping writers widen them lock-free; readers use them to advance past a
 * dropped position without waiting for the next ring wrap. */
static atomic_uint_fast64_t *shmring_skip_lo(shm_ring_t *ring) {
    return (atomic_uint_fast64_t *)(ring->slots + ring->hdr->slot_count);
}

static atomic_uint_fast64_t *shmring_skip_hi(shm_ring_t *ring) {
    return shmring_skip_lo(ring) + ring->hdr->slot_count;
}

static bool shmring_pos_skipped(const shm_ring_t *ring, uint32_t idx, uint64_t pos) {
    const atomic_uint_fast64_t *lo =
        (const atomic_uint_fast64_t *)(ring->slots + ring->hdr->slot_count);
    const atomic_uint_fast64_t *hi = lo + ring->hdr->slot_count;
    /* Load hi first: a visible widened hi carries the earlier lo update. */
    uint64_t top = atomic_load_explicit(&hi[idx], memory_order_acquire);
    uint64_t bottom = atomic_load_explicit(&lo[idx], memory_order_acquire);
    return bottom <= pos && pos <= top;
}

static void shmring_mark_skipped(shm_ring_t *ring, uint32_t idx, uint64_t pos) {
    atomic_uint_fast64_t *lo = shmring_skip_lo(ring);
    atomic_uint_fast64_t *hi = shmring_skip_hi(ring);
    uint64_t bottom = atomic_load_explicit(&lo[idx], memory_order_acquire);
    while (pos < bottom &&
           !atomic_compare_exchange_weak_explicit(&lo[idx], &bottom, pos,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
    }
    uint64_t top = atomic_load_explicit(&hi[idx], memory_order_relaxed);
    while (pos > top &&
           !atomic_compare_exchange_weak_explicit(&hi[idx], &top, pos,
                                                  memory_order_release,
                                                  memory_order_relaxed)) {
    }
}

int shmring_create(shm_ring_t *ring, const char *name, uint32_t slots) {
    if (!ring || !shmring_valid_slots(slots)) {
        return -1;
    }

    size_t size = shmring_span(slots);
    size = (size + 4095) & ~4095UL;

#ifdef __ZEPHYR__
    ring->hdr = (ShmRingHeader *)EDGE_CALLOC(1, size);
    if (!ring->hdr) {
        LOG_ERROR(LOG_CAT_BUS, "Failed to allocate Zephyr memory for shm_ring");
        return -1;
    }
    ring->fd = -1;
    ring->hdr->slot_count = slots;
    shmring_bind(ring, ring->hdr, slots);
    ring->map_size = size;
    LOG_INFO(LOG_CAT_BUS, "Zephyr Static Ring created (Size: %zu Bytes)", size);
#else
    // 2. 创建匿名内存 (memfd)
    const char *mem_name = name ? name : "edge_bus";
    int fd = (int)syscall(SYS_memfd_create, mem_name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        LOG_ERROR(LOG_CAT_BUS, "memfd_create failed: %s", strerror(errno));
        return -1;
    }

    if (ftruncate(fd, (off_t)size) < 0) {
        LOG_ERROR(LOG_CAT_BUS, "ftruncate failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    // 3. 内核级密封 (Sealing)
    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);

    // 4. 建立映射
    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        LOG_ERROR(LOG_CAT_BUS, "mmap failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    ring->fd = fd;
    shmring_bind(ring, ptr, slots);
    ring->map_size = size;
    LOG_INFO(LOG_CAT_BUS, "Sealed memfd Ring created (FD: %d, Size: %zu KB)", fd, size / 1024);
#endif

    if (name) {
        strncpy(ring->name, name, sizeof(ring->name) - 1);
        ring->name[sizeof(ring->name) - 1] = '\0';
    } else {
        ring->name[0] = '\0';
    }

    // 5. 初始化元数据
    ring->hdr->magic = SHMRING_MAGIC;
    ring->hdr->slot_count = slots;
    ring->hdr->layout_version = SHMRING_LAYOUT_VERSION;
    atomic_store_explicit(&ring->hdr->seq, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->hdr->write_idx, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->hdr->drop_count, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->hdr->total_writes, 0, memory_order_relaxed);
    atomic_uint_fast64_t *skip_lo = shmring_skip_lo(ring);
    atomic_uint_fast64_t *skip_hi = shmring_skip_hi(ring);
    for (uint32_t i = 0; i < slots; i++) {
        atomic_store_explicit(&ring->slot_seq[i], 0, memory_order_relaxed);
        atomic_store_explicit(&skip_lo[i], UINT64_MAX, memory_order_relaxed);
        atomic_store_explicit(&skip_hi[i], 0, memory_order_relaxed);
    }

    // 6. [ADR-0001] eventfd 用于跨进程 O(1) 唤醒（Go watcher 通过 epoll 等待）
    ring->event_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (ring->event_fd < 0) {
        LOG_WARN(LOG_CAT_BUS, "eventfd creation failed: %s", strerror(errno));
    }

    return 0;
}

int shmring_init_from_fd(shm_ring_t *ring, int fd, size_t size) {
    if (!ring || fd < 0 || size < sizeof(ShmRingHeader)) {
        return -1;
    }

    struct stat backing;
    if (fstat(fd, &backing) != 0 || backing.st_size < 0 ||
        (uint64_t)backing.st_size < (uint64_t)size) {
        LOG_ERROR(LOG_CAT_BUS, "ShmRing FD backing store is smaller than the requested mapping");
        return -1;
    }

    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        LOG_ERROR(LOG_CAT_BUS, "mmap from FD failed: %s", strerror(errno));
        return -1;
    }

    ShmRingHeader *hdr = (ShmRingHeader *)ptr;
    if (hdr->magic != SHMRING_MAGIC || hdr->layout_version != SHMRING_LAYOUT_VERSION ||
        !shmring_valid_slots(hdr->slot_count) ||
        size < shmring_span(hdr->slot_count)) {
        LOG_ERROR(LOG_CAT_BUS, "ShmRing header rejected from FD: magic=0x%X slots=%u version=%u",
                  hdr->magic, hdr->slot_count, hdr->layout_version);
        munmap(ptr, size);
        return -1;
    }

    uint32_t slots = hdr->slot_count;
    ring->fd = fd;
    ring->event_fd = -1;
    shmring_bind(ring, ptr, slots);
    ring->map_size = size;
    ring->name[0] = '\0';

    return 0;
}

int shmring_get_fd(shm_ring_t *ring) {
    return ring ? ring->fd : -1;
}

int shmring_get_event_fd(shm_ring_t *ring) {
    return ring ? ring->event_fd : -1;
}

int shmring_open(shm_ring_t *ring, const char *name) {
    (void)ring;
    (void)name;
    LOG_WARN(LOG_CAT_BUS, "shmring_open is deprecated for anonymous memfd");
    return -1;
}

void shmring_close(shm_ring_t *ring) {
    if (ring && ring->hdr) {
        munmap(ring->hdr, ring->map_size);
        if (ring->fd >= 0) {
            close(ring->fd);
            ring->fd = -1;
        }
        if (ring->event_fd >= 0) {
            close(ring->event_fd);
            ring->event_fd = -1;
        }
        ring->hdr = NULL;
        ring->slots = NULL;
    }
}

int shmring_destroy(shm_ring_t *ring) {
    if (!ring) return -1;
    shmring_close(ring);
    return 0;
}

void shm_ring_write(shm_ring_t *ring, const stream_event_t *msg) {
    if (!ring || !ring->hdr || !msg) return;

    uint32_t count = ring->hdr->slot_count;
    if (count == 0 || (count & (count - 1u)) != 0) return;

    /* Reserve a global position first; the slot seqlock then decides whether
     * this position still owns its slot. A stalled producer whose slot was
     * reclaimed drops the write instead of corrupting the newer one. */
    uint64_t pos = atomic_fetch_add_explicit(&ring->hdr->write_idx, 1, memory_order_relaxed);
    uint32_t idx = (uint32_t)(pos & (uint64_t)(count - 1u));
    uint64_t writing = pos * 2u + 1u;
    if (shmring_pos_skipped(ring, idx, pos)) {
        atomic_fetch_add_explicit(&ring->hdr->drop_count, 1u, memory_order_relaxed);
        return;
    }
    uint64_t current = atomic_load_explicit(&ring->slot_seq[idx], memory_order_acquire);
    bool claimed = false;
    uint64_t previous = 0;
    for (unsigned spin = 0; spin < 64; spin++) {
        if (current >= writing) {
            /* A newer reservation already owns this slot. */
            break;
        }
        if ((current & 1u) == 0) {
            previous = current;
            if (atomic_compare_exchange_weak_explicit(&ring->slot_seq[idx], &current, writing,
                                                      memory_order_acq_rel,
                                                      memory_order_relaxed)) {
                claimed = true;
                break;
            }
            continue;
        }
        /* Another producer is mid-publish on this slot; give it a brief
         * window before dropping this write. */
        sched_yield();
        current = atomic_load_explicit(&ring->slot_seq[idx], memory_order_acquire);
    }
    if (!claimed) {
        /* Publish the dropped sequence so the reader can advance past it. */
        shmring_mark_skipped(ring, idx, pos);
        atomic_fetch_add_explicit(&ring->hdr->drop_count, 1u, memory_order_relaxed);
        return;
    }
    if (shmring_pos_skipped(ring, idx, pos)) {
        /* A later drop widened the skip range across this position while we
         * claimed; give the slot back untouched so the reader stays consistent. */
        uint64_t expected = writing;
        atomic_compare_exchange_strong_explicit(&ring->slot_seq[idx], &expected, previous,
                                                memory_order_release, memory_order_relaxed);
        atomic_fetch_add_explicit(&ring->hdr->drop_count, 1u, memory_order_relaxed);
        return;
    }

    atomic_thread_fence(memory_order_release);
    ring->slots[idx] = *msg;
    atomic_store_explicit(&ring->slot_seq[idx], pos * 2u + 2u, memory_order_release);
    /* seq is a high-water mark of published positions, not a commit count:
     * out-of-order producers must never push it past the newest position. */
    uint64_t want_seq = pos + 1u;
    uint64_t seen = atomic_load_explicit(&ring->hdr->seq, memory_order_relaxed);
    while (seen < want_seq &&
           !atomic_compare_exchange_weak_explicit(&ring->hdr->seq, &seen, want_seq,
                                                  memory_order_release,
                                                  memory_order_relaxed)) {
    }
    atomic_fetch_add_explicit(&ring->hdr->total_writes, 1u, memory_order_relaxed);

    // [ADR-0001] 信号 eventfd 唤醒等待者（Go watcher 等）
    if (ring->event_fd >= 0) {
        uint64_t val = 1;
        if (write(ring->event_fd, &val, sizeof(val)) < 0) {
            /* 唤醒是尽力而为：eventfd 写失败不影响已提交的槽位。 */
        }
    }
}

/* A slot is stable when its seqlock carries 2*position+2; 2*position+1 marks a
 * write in flight. A reader that sees a newer tag skips the overwritten range
 * instead of copying a torn slot. */
int shm_ring_read(shm_ring_t *ring, uint64_t *last_seq, stream_event_t *out) {
    if (!ring || !ring->hdr || !last_seq || !out) return -1;

    uint32_t count = ring->hdr->slot_count;
    if (count == 0 || (count & (count - 1u)) != 0) return -1;
    uint64_t mask = (uint64_t)(count - 1u);
    int dropped = 0;

    for (unsigned attempt = 0; attempt < 8; attempt++) {
        uint64_t head = atomic_load_explicit(&ring->hdr->seq, memory_order_acquire);
        if (head <= *last_seq) {
            return -1;
        }

        uint64_t pos = *last_seq;
        uint32_t idx = (uint32_t)(pos & mask);
        uint64_t want = pos * 2u + 2u;
        uint64_t tag = atomic_load_explicit(&ring->slot_seq[idx], memory_order_acquire);

        if (tag == want) {
            *out = ring->slots[idx];
            atomic_thread_fence(memory_order_acquire);
            if (atomic_load_explicit(&ring->slot_seq[idx], memory_order_relaxed) == want) {
                (*last_seq)++;
                return dropped;
            }
            tag = atomic_load_explicit(&ring->slot_seq[idx], memory_order_acquire);
        }

        if (tag == want - 1u) {
            /* This position's own write is still in flight. */
            return -1;
        }
        if (tag > want) {
            uint64_t newer = (tag & 1u) ? (tag >> 1) : (tag >> 1) - 1u;
            if (newer <= pos) {
                return -1;
            }
            atomic_fetch_add_explicit(&ring->hdr->drop_count, (uint32_t)(newer - pos),
                                      memory_order_relaxed);
            dropped += (int)(newer - pos);
            *last_seq = newer;
            continue;
        }
        if (shmring_pos_skipped(ring, idx, pos)) {
            /* The write for this reserved position was dropped; the writer
             * already accounted it in drop_count. */
            (*last_seq)++;
            dropped++;
            continue;
        }
        /* The reserved position has not published yet; retry after more commits. */
        return -1;
    }
    return -1;
}