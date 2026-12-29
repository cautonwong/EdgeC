#ifndef EDGE_APP_POINT_SHM_H
#define EDGE_APP_POINT_SHM_H

/*
 * Shared-memory point hot path between the product (host) and one .eapp
 * process (issue #627 lever 1). Additive ext ABI: the frozen v1 WIT surface
 * and its JSON/UDS transport stay the fallback for every case this channel
 * cannot prove safe.
 *
 * Two sealed memfd segments, split by permission so the app can never forge
 * host state:
 *
 *   read segment    host RW, app PROT_READ. Header (grant generation, stats)
 *                   plus one capability/projection slot per resolved handle.
 *                   Only the host writes it, so a capability entry is proof
 *                   the host authorized that handle at that generation.
 *   publish segment host RW, app RW. SPSC ring of fixed-size publish
 *                   entries plus a wake eventfd. The app can write anything
 *                   here, so the host re-validates every entry (checksum,
 *                   sequence, grant, ownership, rate) before applying it;
 *                   invalid entries are dropped and counted, never applied.
 *
 * Fail-closed rules (any miss falls back to the JSON/UDS call, which
 * re-authorizes on the host):
 *   - attach rejects a bad magic/layout version/size or an unsealed segment;
 *   - a local read needs a host-written slot whose generation equals the
 *     header grant generation, a stable even seqlock, a valid checksum, and
 *     a host refresh no older than EDGE_APP_POINT_SHM_READ_TTL_MS. The TTL
 *     bounds projection staleness: the host refreshes on resolve, on every
 *     JSON read/publish, on publish-ring drain and on point_store dirty
 *     drain; a slower reader simply takes the exact JSON path again.
 *   - a ring publish needs a slot the host marked publish-ready after one
 *     successful synchronous JSON publish (so the first publish still
 *     surfaces its real error), the current generation, and ring space.
 *     Ring-full, text values and every other case use JSON.
 *
 * A queued publish is accepted, not applied: return success means queued.
 * Entries queued before a grant revocation are dropped by host validation
 * at drain time; the drop is counted in the read-segment header stats.
 */

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_APP_POINT_SHM_MAGIC 0x45505348u /* "EPSH" */
#define EDGE_APP_POINT_SHM_LAYOUT_VERSION 1u
#define EDGE_APP_POINT_SHM_SLOT_CAP 256u
#define EDGE_APP_POINT_SHM_RING_CAP 256u
#define EDGE_APP_POINT_SHM_READ_TTL_MS 10u

#define EDGE_APP_POINT_SHM_READ_FD_ENV "EDGEC_POINT_SHM_READ_FD"
#define EDGE_APP_POINT_SHM_PUBLISH_FD_ENV "EDGEC_POINT_SHM_PUBLISH_FD"
#define EDGE_APP_POINT_SHM_WAKE_FD_ENV "EDGEC_POINT_SHM_WAKE_FD"

/* Slot flag bits (host-written). */
#define EDGE_APP_POINT_SHM_SLOT_USED 0x01u
#define EDGE_APP_POINT_SHM_SLOT_VALUE_VALID 0x02u
#define EDGE_APP_POINT_SHM_SLOT_PUBLISH_READY 0x04u

typedef struct {
    uint32_t magic;
    uint32_t layout_version;
    uint32_t slot_cap;
    uint32_t ring_cap;
    atomic_uint_fast64_t grant_generation;
    atomic_uint_fast64_t publish_applied;
    atomic_uint_fast64_t publish_dropped;
    atomic_uint_fast64_t read_refreshes;
    uint8_t _pad[128 - 16 - 32];
} edge_app_point_shm_read_header_t;
_Static_assert(sizeof(edge_app_point_shm_read_header_t) == 128, "read header size");

/* One resolved handle. Seqlock: host stores odd, writes fields, stores even
 * (release). Readers copy only when the sequence is even and unchanged. */
typedef struct {
    atomic_uint_fast64_t seq;
    uint32_t handle;
    uint32_t dense; /* host-side point_store handle; informational for the app */
    uint64_t generation;
    uint64_t refresh_mono_ms;
    uint64_t source_ts_ms;
    union {
        double f64;
        int64_t i64;
        uint64_t u64;
    } val;
    uint8_t access;  /* edge_app_access_t */
    uint8_t kind;    /* edge_app_value_kind_t */
    uint8_t quality; /* edge_app_quality_t */
    uint8_t flags;   /* EDGE_APP_POINT_SHM_SLOT_* */
    uint32_t checksum;
    uint8_t _pad[64 - 8 - 4 - 4 - 8 - 8 - 8 - 8 - 4 - 4];
} edge_app_point_shm_slot_t;
_Static_assert(sizeof(edge_app_point_shm_slot_t) == 64, "slot size");
_Static_assert(offsetof(edge_app_point_shm_slot_t, val) == 40, "slot val offset");

typedef struct {
    uint32_t magic;
    uint32_t layout_version;
    uint32_t ring_cap;
    uint32_t _reserved;
    atomic_uint_fast64_t head; /* next position the app will write */
    atomic_uint_fast64_t tail; /* next position the host will drain */
    uint8_t _pad[128 - 16 - 16];
} edge_app_point_shm_publish_header_t;
_Static_assert(sizeof(edge_app_point_shm_publish_header_t) == 128, "publish header size");

/* One publish entry. The app writes the fields, then release-stores
 * commit == position + 1; the host only consumes entries whose commit
 * matches the expected position, so a torn or replayed entry is dropped. */
typedef struct {
    atomic_uint_fast64_t commit;
    uint32_t handle;
    uint32_t _reserved;
    uint64_t generation;
    uint64_t source_ts_ms;
    union {
        double f64;
        int64_t i64;
        uint64_t u64;
    } val;
    uint8_t kind;    /* edge_app_value_kind_t, never text */
    uint8_t quality; /* edge_app_quality_t */
    uint8_t _pad[64 - 8 - 4 - 4 - 8 - 8 - 8 - 2 - 4];
    uint32_t checksum;
} edge_app_point_shm_publish_entry_t;
_Static_assert(sizeof(edge_app_point_shm_publish_entry_t) == 64, "publish entry size");

static inline size_t edge_app_point_shm_read_size(uint32_t slot_cap) {
    return sizeof(edge_app_point_shm_read_header_t) +
           (size_t)slot_cap * sizeof(edge_app_point_shm_slot_t);
}

static inline size_t edge_app_point_shm_publish_size(uint32_t ring_cap) {
    return sizeof(edge_app_point_shm_publish_header_t) +
           (size_t)ring_cap * sizeof(edge_app_point_shm_publish_entry_t);
}

/* FNV-1a over the covered fields. Not a MAC: the read segment is PROT_READ
 * for the app and publish entries are re-authorized by the host, so this
 * only detects torn/corrupt copies. */
static inline uint32_t edge_app_point_shm_checksum(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        hash ^= p[i];
        hash *= 16777619u;
    }
    return hash;
}

static inline uint32_t edge_app_point_shm_slot_checksum(const edge_app_point_shm_slot_t *slot) {
    /* Cover everything after seq up to (not including) checksum. */
    const uint8_t *base = (const uint8_t *)slot;
    return edge_app_point_shm_checksum(base + offsetof(edge_app_point_shm_slot_t, handle),
                                       offsetof(edge_app_point_shm_slot_t, checksum) -
                                           offsetof(edge_app_point_shm_slot_t, handle));
}

static inline uint32_t
edge_app_point_shm_entry_checksum(const edge_app_point_shm_publish_entry_t *entry) {
    const uint8_t *base = (const uint8_t *)entry;
    return edge_app_point_shm_checksum(base + offsetof(edge_app_point_shm_publish_entry_t, handle),
                                       offsetof(edge_app_point_shm_publish_entry_t, checksum) -
                                           offsetof(edge_app_point_shm_publish_entry_t, handle));
}

#ifdef __cplusplus
}
#endif

#endif /* EDGE_APP_POINT_SHM_H */
