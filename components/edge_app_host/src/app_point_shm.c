/**
 * @file app_point_shm.c
 * @brief Host side of the per-app shared-memory point hot path (#627).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "app_point_shm.h"
#include "edge_fs_sync.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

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
#ifndef F_SEAL_FUTURE_WRITE
#define F_SEAL_FUTURE_WRITE 0x0010
#endif

/* One service pass applies at most this many entries. */
#define APP_POINT_SHM_DRAIN_MAX 64u

struct app_point_shm {
    int read_fd;    /* O_RDONLY copy handed to the app */
    int read_rw_fd; /* host-owned RW description, never inherited */
    int publish_fd;
    int wake_fd;
    void *read_map;
    size_t read_size;
    void *publish_map;
    size_t publish_size;
    /* Serializes host slot writers: the loop thread (resolve/read/publish
     * refresh) and the point_store dirty-drain thread (mirror refresh)
     * would otherwise interleave seqlock increments and could leave a
     * slot sequence odd forever. Never held across apply()/callbacks. */
    pthread_mutex_t slot_lock;
};

static edge_app_point_shm_read_header_t *read_header(const app_point_shm_t *shm) {
    return (edge_app_point_shm_read_header_t *)shm->read_map;
}

static edge_app_point_shm_slot_t *read_slots(const app_point_shm_t *shm) {
    return (edge_app_point_shm_slot_t *)((char *)shm->read_map +
                                          sizeof(edge_app_point_shm_read_header_t));
}

static edge_app_point_shm_publish_header_t *publish_header(const app_point_shm_t *shm) {
    return (edge_app_point_shm_publish_header_t *)shm->publish_map;
}

static edge_app_point_shm_publish_entry_t *publish_ring(const app_point_shm_t *shm) {
    return (edge_app_point_shm_publish_entry_t *)((char *)shm->publish_map +
                                                  sizeof(edge_app_point_shm_publish_header_t));
}

static int make_segment(const char *name, size_t size, int read_only_fd, int *fd_out,
                        int *rw_fd_out, void **map_out) {
    int fd = (int)syscall(SYS_memfd_create, name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }
    void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return -1;
    }
    memset(map, 0, size);
    /* Seal after the host's own writable mapping exists: F_SEAL_FUTURE_WRITE
     * keeps that mapping writable while denying pwrite() and any new writable
     * mapping (the app's inherited read fd can do neither). The publish ring
     * is intentionally app-writable, so it only gets the size/immutability
     * seals; the SDK maps it PROT_WRITE after handoff. Seal failure is
     * fail-closed: no segment is handed out unless the seals landed. */
    int seals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL;
    if (read_only_fd) seals |= F_SEAL_FUTURE_WRITE;
    if (fcntl(fd, F_ADD_SEALS, seals) != 0) {
        munmap(map, size);
        close(fd);
        return -1;
    }
    if (read_only_fd) {
        /* The host keeps the RW mapping above; the fd handed to the app must
         * be an O_RDONLY description of the same segment. Strip the inode
         * write bits too, so the app cannot reopen /proc/self/fd/N O_RDWR. */
        int ro = edge_fs_reopen_readonly(fd);
        if (ro < 0) {
            munmap(map, size);
            close(fd);
            return -1;
        }
        if (fchmod(fd, 0400) != 0) {
            close(ro);
            munmap(map, size);
            close(fd);
            return -1;
        }
        /* Host's own RW description stays private (never inherited). */
        if (rw_fd_out) *rw_fd_out = fd;
        else close(fd);
        *fd_out = ro;
    } else {
        if (rw_fd_out) *rw_fd_out = -1;
        *fd_out = fd;
    }
    *map_out = map;
    return 0;
}

app_point_shm_t *app_point_shm_create(void) {
    app_point_shm_t *shm = calloc(1, sizeof(*shm));
    if (!shm) return NULL;
    shm->read_fd = -1;
    shm->read_rw_fd = -1;
    shm->publish_fd = -1;
    shm->wake_fd = -1;
    if (pthread_mutex_init(&shm->slot_lock, NULL) != 0) {
        free(shm);
        return NULL;
    }
    shm->read_size = edge_app_point_shm_read_size(EDGE_APP_POINT_SHM_SLOT_CAP);
    shm->publish_size = edge_app_point_shm_publish_size(EDGE_APP_POINT_SHM_RING_CAP);
    if (make_segment("edgec-point-read", shm->read_size, 1, &shm->read_fd, &shm->read_rw_fd,
                     &shm->read_map) != 0 ||
        make_segment("edgec-point-publish", shm->publish_size, 0, &shm->publish_fd, NULL,
                     &shm->publish_map) != 0) {
        app_point_shm_destroy(shm);
        return NULL;
    }
    shm->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (shm->wake_fd < 0) {
        app_point_shm_destroy(shm);
        return NULL;
    }
    edge_app_point_shm_read_header_t *rh = read_header(shm);
    rh->magic = EDGE_APP_POINT_SHM_MAGIC;
    rh->layout_version = EDGE_APP_POINT_SHM_LAYOUT_VERSION;
    rh->slot_cap = EDGE_APP_POINT_SHM_SLOT_CAP;
    rh->ring_cap = EDGE_APP_POINT_SHM_RING_CAP;
    atomic_store_explicit(&rh->grant_generation, 0, memory_order_relaxed);
    edge_app_point_shm_publish_header_t *ph = publish_header(shm);
    ph->magic = EDGE_APP_POINT_SHM_MAGIC;
    ph->layout_version = EDGE_APP_POINT_SHM_LAYOUT_VERSION;
    ph->ring_cap = EDGE_APP_POINT_SHM_RING_CAP;
    atomic_store_explicit(&ph->head, 0, memory_order_relaxed);
    atomic_store_explicit(&ph->tail, 0, memory_order_relaxed);
    return shm;
}

void app_point_shm_destroy(app_point_shm_t *shm) {
    if (!shm) return;
    if (shm->read_map) munmap(shm->read_map, shm->read_size);
    if (shm->publish_map) munmap(shm->publish_map, shm->publish_size);
    if (shm->read_fd >= 0) close(shm->read_fd);
    if (shm->read_rw_fd >= 0) close(shm->read_rw_fd);
    if (shm->publish_fd >= 0) close(shm->publish_fd);
    if (shm->wake_fd >= 0) close(shm->wake_fd);
    pthread_mutex_destroy(&shm->slot_lock);
    free(shm);
}

int app_point_shm_read_fd(const app_point_shm_t *shm) {
    return shm ? shm->read_fd : -1;
}

int app_point_shm_publish_fd(const app_point_shm_t *shm) {
    return shm ? shm->publish_fd : -1;
}

int app_point_shm_wake_fd(const app_point_shm_t *shm) {
    return shm ? shm->wake_fd : -1;
}

void app_point_shm_set_generation(app_point_shm_t *shm, uint64_t generation) {
    if (!shm) return;
    atomic_store_explicit(&read_header(shm)->grant_generation, generation, memory_order_release);
}

uint64_t app_point_shm_generation(const app_point_shm_t *shm) {
    if (!shm) return 0;
    return atomic_load_explicit(&read_header(shm)->grant_generation, memory_order_acquire);
}

static edge_app_point_shm_slot_t *find_slot(const app_point_shm_t *shm, uint32_t handle,
                                            int create) {
    edge_app_point_shm_slot_t *slots = read_slots(shm);
    edge_app_point_shm_slot_t *empty = NULL;
    for (uint32_t i = 0; i < EDGE_APP_POINT_SHM_SLOT_CAP; i++) {
        if (!(slots[i].flags & EDGE_APP_POINT_SHM_SLOT_USED)) {
            if (!empty) empty = &slots[i];
            continue;
        }
        if (slots[i].handle == handle) return &slots[i];
    }
    return create ? empty : NULL;
}

/* Seqlock write: odd, fields, checksum, even (release). */
static void slot_begin(edge_app_point_shm_slot_t *slot) {
    uint64_t seq = atomic_load_explicit(&slot->seq, memory_order_relaxed);
    atomic_store_explicit(&slot->seq, seq + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
}

static void slot_end(edge_app_point_shm_slot_t *slot) {
    slot->checksum = edge_app_point_shm_slot_checksum(slot);
    uint64_t seq = atomic_load_explicit(&slot->seq, memory_order_relaxed);
    atomic_store_explicit(&slot->seq, seq + 1u, memory_order_release);
}

void app_point_shm_note_resolved(app_point_shm_t *shm, uint32_t handle, uint32_t dense,
                                 uint8_t access, uint64_t generation) {
    if (!shm || handle == 0) return;
    pthread_mutex_lock(&shm->slot_lock);
    edge_app_point_shm_slot_t *slot = find_slot(shm, handle, 1);
    if (!slot) {
        pthread_mutex_unlock(&shm->slot_lock);
        return;
    }
    slot_begin(slot);
    if (!(slot->flags & EDGE_APP_POINT_SHM_SLOT_USED) || slot->generation != generation) {
        /* New handle, or a re-resolve after a grant change: prior value and
         * publish readiness were authorized under the old generation. */
        slot->flags = EDGE_APP_POINT_SHM_SLOT_USED;
        slot->refresh_mono_ms = 0;
    }
    slot->handle = handle;
    slot->dense = dense;
    slot->access = access;
    slot->generation = generation;
    slot_end(slot);
    pthread_mutex_unlock(&shm->slot_lock);
}

void app_point_shm_refresh(app_point_shm_t *shm, uint32_t handle, uint32_t dense,
                           const app_host_sample_t *sample, uint64_t generation,
                           uint64_t refresh_mono_ms, int publish_ready) {
    if (!shm || !sample || handle == 0) return;
    pthread_mutex_lock(&shm->slot_lock);
    edge_app_point_shm_slot_t *slot = find_slot(shm, handle, 1);
    if (!slot) {
        pthread_mutex_unlock(&shm->slot_lock);
        return;
    }
    slot_begin(slot);
    slot->handle = handle;
    slot->dense = dense;
    slot->generation = generation;
    slot->refresh_mono_ms = refresh_mono_ms;
    slot->source_ts_ms = sample->source_ts;
    slot->kind = sample->kind;
    slot->quality = sample->quality;
    if (sample->kind == APP_HOST_VALUE_INTEGER) {
        slot->val.i64 = sample->integer;
    } else if (sample->kind == APP_HOST_VALUE_BOOLEAN) {
        slot->val.i64 = sample->boolean ? 1 : 0;
    } else {
        slot->val.f64 = sample->number;
    }
    slot->flags |= EDGE_APP_POINT_SHM_SLOT_USED | EDGE_APP_POINT_SHM_SLOT_VALUE_VALID;
    if (publish_ready) slot->flags |= EDGE_APP_POINT_SHM_SLOT_PUBLISH_READY;
    slot_end(slot);
    pthread_mutex_unlock(&shm->slot_lock);
    atomic_fetch_add_explicit(&read_header(shm)->read_refreshes, 1, memory_order_relaxed);
}

int app_point_shm_slot_dense(const app_point_shm_t *shm, uint32_t handle, uint32_t *dense) {
    if (!shm || !dense) return -1;
    /* slot_lock is logically mutable; the channel object itself is not. */
    pthread_mutex_lock(&((app_point_shm_t *)shm)->slot_lock);
    edge_app_point_shm_slot_t *slot = find_slot(shm, handle, 0);
    int rc = slot ? 0 : -1;
    if (slot) *dense = slot->dense;
    pthread_mutex_unlock(&((app_point_shm_t *)shm)->slot_lock);
    return rc;
}

/* Copy one slot with a stable even seqlock and a matching checksum. Returns
 * 1 on a valid used slot, 0 when torn/invalid/empty. */
static int slot_snapshot(const edge_app_point_shm_slot_t *slot,
                         edge_app_point_shm_slot_t *out) {
    for (int attempt = 0; attempt < 8; attempt++) {
        uint64_t seq = atomic_load_explicit(&slot->seq, memory_order_acquire);
        if (seq & 1u) continue;
        memcpy(out, slot, sizeof(*out));
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&slot->seq, memory_order_acquire) != seq) continue;
        if (out->checksum != edge_app_point_shm_slot_checksum(out)) return 0;
        return (out->flags & EDGE_APP_POINT_SHM_SLOT_USED) && out->handle != 0;
    }
    return 0;
}

void app_point_shm_foreach_slot(app_point_shm_t *shm, app_point_shm_slot_cb_t cb, void *ctx) {
    if (!shm || !cb) return;
    /* Snapshot validated handles under the lock, call back unlocked: cb
     * refreshes slots, which re-takes slot_lock. dense/access are deliberately
     * not exported: the product layer recomputes both from the handle. */
    uint32_t used[EDGE_APP_POINT_SHM_SLOT_CAP];
    size_t count = 0;
    pthread_mutex_lock(&shm->slot_lock);
    edge_app_point_shm_slot_t *slots = read_slots(shm);
    for (uint32_t i = 0; i < EDGE_APP_POINT_SHM_SLOT_CAP; i++) {
        edge_app_point_shm_slot_t snap;
        if (slot_snapshot(&slots[i], &snap)) used[count++] = snap.handle;
    }
    pthread_mutex_unlock(&shm->slot_lock);
    for (size_t i = 0; i < count; i++) cb(ctx, used[i]);
}

size_t app_point_shm_drain_publish(app_point_shm_t *shm, app_point_shm_apply_fn apply, void *ctx) {
    if (!shm || !apply) return 0;
    edge_app_point_shm_publish_header_t *ph = publish_header(shm);
    edge_app_point_shm_publish_entry_t *ring = publish_ring(shm);
    uint64_t generation = app_point_shm_generation(shm);
    size_t applied = 0;
    for (size_t n = 0; n < APP_POINT_SHM_DRAIN_MAX; n++) {
        uint64_t tail = atomic_load_explicit(&ph->tail, memory_order_relaxed);
        uint64_t head = atomic_load_explicit(&ph->head, memory_order_acquire);
        if (tail >= head) break;
        if (head - tail > EDGE_APP_POINT_SHM_RING_CAP) {
            /* App forged head beyond the ring: resync to the newest window
             * and count the skipped positions as dropped. */
            uint64_t skip = (head - tail) - EDGE_APP_POINT_SHM_RING_CAP;
            atomic_fetch_add_explicit(&read_header(shm)->publish_dropped, skip,
                                      memory_order_relaxed);
            tail = head - EDGE_APP_POINT_SHM_RING_CAP;
            atomic_store_explicit(&ph->tail, tail, memory_order_release);
        }
        edge_app_point_shm_publish_entry_t *entry = &ring[tail % EDGE_APP_POINT_SHM_RING_CAP];
        uint64_t commit = atomic_load_explicit(&entry->commit, memory_order_acquire);
        if (commit != tail + 1u) {
            /* Not yet committed (producer mid-write) or torn: stop here and
             * retry on the next wake; never skip a live position. A forged
             * head with no commit stalls only this app's own ring. */
            break;
        }
        edge_app_point_shm_publish_entry_t copy;
        memcpy(&copy, entry, sizeof(copy));
        atomic_thread_fence(memory_order_acquire);
        /* The app owns this segment and can mutate an entry while we copy
         * it; a commit that moved under the copy means the fields are not
         * one committed entry. Drop it (checksum alone would also catch
         * most tears, but not a fully re-forged valid entry). */
        int torn = atomic_load_explicit(&entry->commit, memory_order_acquire) != tail + 1u;
        atomic_store_explicit(&ph->tail, tail + 1u, memory_order_release);
        int ok = !torn && copy.handle != 0 && copy.generation == generation &&
                 copy.kind <= APP_HOST_VALUE_BOOLEAN &&
                 copy.quality <= APP_HOST_QUALITY_UNCERTAIN &&
                 copy.checksum == edge_app_point_shm_entry_checksum(&copy);
        if (ok) {
            app_host_sample_t sample;
            memset(&sample, 0, sizeof(sample));
            sample.kind = copy.kind;
            sample.quality = copy.quality;
            sample.source_ts = copy.source_ts_ms;
            if (copy.kind == APP_HOST_VALUE_INTEGER) {
                sample.integer = copy.val.i64;
                sample.number = (double)copy.val.i64;
            } else if (copy.kind == APP_HOST_VALUE_BOOLEAN) {
                sample.boolean = copy.val.i64 != 0;
                sample.number = sample.boolean ? 1.0 : 0.0;
            } else {
                sample.number = copy.val.f64;
            }
            ok = apply(ctx, copy.handle, &sample) == 0;
        }
        if (ok) {
            applied++;
            atomic_fetch_add_explicit(&read_header(shm)->publish_applied, 1,
                                      memory_order_relaxed);
        } else {
            atomic_fetch_add_explicit(&read_header(shm)->publish_dropped, 1,
                                      memory_order_relaxed);
        }
    }
    return applied;
}

uint64_t app_point_shm_publish_pending(const app_point_shm_t *shm) {
    if (!shm) return 0;
    edge_app_point_shm_publish_header_t *ph = publish_header(shm);
    uint64_t tail = atomic_load_explicit(&ph->tail, memory_order_acquire);
    uint64_t head = atomic_load_explicit(&ph->head, memory_order_acquire);
    if (head <= tail) return 0;
    uint64_t pending = head - tail;
    return pending > EDGE_APP_POINT_SHM_RING_CAP ? EDGE_APP_POINT_SHM_RING_CAP : pending;
}

void app_point_shm_stats(const app_point_shm_t *shm, uint64_t *applied, uint64_t *dropped,
                         uint64_t *refreshes) {
    if (!shm) return;
    edge_app_point_shm_read_header_t *rh = read_header(shm);
    if (applied) *applied = atomic_load_explicit(&rh->publish_applied, memory_order_relaxed);
    if (dropped) *dropped = atomic_load_explicit(&rh->publish_dropped, memory_order_relaxed);
    if (refreshes) *refreshes = atomic_load_explicit(&rh->read_refreshes, memory_order_relaxed);
}
