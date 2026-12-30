/**
 * @file edge_wal_ring.h
 * @brief Power-loss-safe circular record store (CBB: wal-ring-store).
 *
 * Freeze-curve and event records in a fixed-capacity ring of fixed-size
 * frames over a consumer-owned block port. The component never opens files
 * (same split as point_store: the component owns the format, the adapter
 * owns POSIX IO); the caller binds the port to a file, a raw partition, or
 * a test double.
 *
 * Extracted from verified in-tree behaviour, not invented:
 *  - frame discipline of infra/storage point_store_persist.c: magic header,
 *    IEEE CRC32 over header fields + record, single frame write + fsync,
 *    torn tail tolerated on replay, CRC mismatch never applied;
 *  - monotonic sequence + explicit, observable overflow from
 *    components/event edge_event_ring (drops are counted, never silent);
 *  - caller-allocated storage, zero heap, consumer port (both of the above).
 *
 * What is new here is only the ring geometry: when the ring wraps, the
 * oldest frame is overwritten. A power loss during that overwrite leaves
 * exactly one slot torn; recovery scans every slot, keeps every CRC-valid
 * frame that fits the newest frame's window, and reports the rest as
 * empty / corrupted / stale instead of guessing.
 *
 * Port contract: write() + sync() must make the frame durable and ordered
 * (a later synced frame must not survive while an earlier synced frame is
 * lost). A torn write may leave any prefix/mixture of old and new bytes in
 * the slot; the CRC is what detects it.
 */
#ifndef EDGE_WAL_RING_H
#define EDGE_WAL_RING_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_WAL_RING_PAYLOAD_MAX 64u
/** Serialized frame size: 32-byte header + 64-byte payload area. */
#define EDGE_WAL_RING_FRAME_SIZE 96u

/** Record kinds. Any non-zero kind is stored verbatim; these two are the
 *  freeze-curve / event vocabulary this CBB was extracted for. */
#define EDGE_WAL_KIND_FREEZE_CURVE 1u
#define EDGE_WAL_KIND_EVENT 2u

enum {
    EDGE_WAL_OK = 0,
    EDGE_WAL_NOT_FOUND = 1,   /**< seq outside the recovered window */
    EDGE_WAL_SLOT_CORRUPT = 2, /**< seq in window, slot torn/corrupted */
    EDGE_WAL_ERR_ARG = -1,
    EDGE_WAL_ERR_STATE = -2, /**< append before recover, or after an IO error */
    EDGE_WAL_ERR_IO = -3,    /**< port read/write/sync failed */
};

/** Consumer-owned block port; offsets are byte offsets into the ring area,
 *  which must hold capacity_slots * EDGE_WAL_RING_FRAME_SIZE bytes. */
typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint64_t offset, void *buf, size_t len);
    int (*write)(void *ctx, uint64_t offset, const void *buf, size_t len);
    int (*sync)(void *ctx);
} edge_wal_block_port_t;

typedef struct {
    uint32_t capacity_slots; /**< >= 2 */
    uint16_t epoch; /**< format generation (point_store persist epoch pattern):
                         frames from another epoch recover as stale, so
                         bumping it logically formats the ring */
    edge_wal_block_port_t port;
} edge_wal_ring_config_t;

typedef struct {
    uint64_t seq;    /**< assigned by append, starts at 1, monotonic */
    uint64_t ts_ms;  /**< caller timestamp; order is by seq, not ts */
    uint16_t kind;   /**< non-zero */
    uint16_t len;    /**< payload bytes used, <= EDGE_WAL_RING_PAYLOAD_MAX */
    uint8_t payload[EDGE_WAL_RING_PAYLOAD_MAX];
} edge_wal_record_t;

typedef struct {
    uint32_t valid;       /**< CRC-valid frames inside the newest window */
    uint32_t empty;       /**< all-zero / all-0xFF slots (never written) */
    uint32_t corrupted;   /**< torn or CRC/format-invalid slots */
    uint32_t stale;       /**< CRC-valid but outside the newest window
                               (capacity changed, duplicate seq, old cycle) */
    uint64_t oldest_seq;  /**< window start seq, 0 when no valid frame; the
                               frame at oldest_seq itself may be a gap */
    uint64_t newest_seq;  /**< 0 when the ring holds no valid frame */
    uint64_t next_seq;    /**< seq the next append will assign */
    uint64_t gap_count;   /**< missing seqs inside [oldest, newest] */
    uint64_t dropped_before_oldest; /**< oldest_seq - 1 (overwritten or lost) */
} edge_wal_ring_stats_t;

typedef struct edge_wal_ring_s edge_wal_ring_t;

size_t edge_wal_ring_storage_size(void);
edge_wal_ring_t *edge_wal_ring_init_in(void *storage, size_t storage_size,
                                       const edge_wal_ring_config_t *cfg);

/**
 * @brief Scan all slots and rebuild the append position. Must succeed
 *        before append/read; call again after any EDGE_WAL_ERR_IO (the
 *        frame may or may not be durable, recovery reconciles either way).
 *        Erased media (all 0x00 or all 0xFF) recovers as an empty ring.
 */
int edge_wal_ring_recover(edge_wal_ring_t *ring, edge_wal_ring_stats_t *stats_out);

/**
 * @brief Append one record: assign seq, write the frame over the oldest
 *        slot, sync. On IO error the ring refuses further appends until
 *        recover() runs, because durability of this frame is unknown.
 */
int edge_wal_ring_append(edge_wal_ring_t *ring, uint16_t kind, uint64_t ts_ms,
                         const void *payload, uint16_t len, uint64_t *seq_out);

/** @brief Read one seq: EDGE_WAL_OK, NOT_FOUND, SLOT_CORRUPT, or negative. */
int edge_wal_ring_read_seq(edge_wal_ring_t *ring, uint64_t seq, edge_wal_record_t *out);

/** @brief Visit valid records oldest -> newest, skipping corrupt gaps.
 *        The visitor returns 0 to continue, non-zero to stop early.
 *        visited_out (optional) receives how many records were delivered. */
int edge_wal_ring_foreach(edge_wal_ring_t *ring,
                          int (*visit)(void *ctx, const edge_wal_record_t *record),
                          void *ctx, uint32_t *visited_out);

/** @brief Stats as of the last recover/append; 0-filled before recover. */
void edge_wal_ring_stats(const edge_wal_ring_t *ring, edge_wal_ring_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_WAL_RING_H */
