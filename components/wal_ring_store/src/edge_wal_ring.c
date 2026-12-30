/**
 * @file edge_wal_ring.c
 * @brief wal-ring-store: see edge_wal_ring.h for the extraction sources.
 *
 * Frame layout (little-endian, serialized byte-wise so the format does not
 * depend on host struct packing):
 *   0  magic u32 "EWAL"     4  version u16 = 1    6  kind u16
 *   8  seq u64             16  ts_ms u64         24  len u16, epoch u16
 *  28  crc32 u32 (IEEE, over bytes 0..27 with this field excluded, then the
 *      full 64-byte payload area, so a torn payload tail is also detected)
 *  32  payload[64]
 */
#include "edge_wal_ring.h"

#include <stdbool.h>
#include <string.h>

#define WAL_MAGIC 0x4C415745u /* "EWAL" little-endian */
#define WAL_VERSION 1u
#define WAL_HEADER_SIZE 32u

struct edge_wal_ring_s {
    edge_wal_ring_config_t cfg;
    edge_wal_ring_stats_t stats;
    uint32_t write_slot;  /* slot the next append overwrites */
    uint32_t newest_slot; /* slot holding stats.newest_seq, if any */
    bool recovered;
    uint8_t frame[EDGE_WAL_RING_FRAME_SIZE]; /* scratch, keeps stack small */
};

/* IEEE CRC32, same bitwise form as point_store_persist.c ps_crc32 and
 * rt_ipc_frame.c rt_ipc_crc32 (foundation only ships CRC16 today). */
static uint32_t wal_crc32(const uint8_t *data, size_t len, uint32_t crc) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void put_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p) {
    uint32_t v = 0;
    for (int i = 3; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static uint64_t get_u64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static uint32_t frame_crc(const uint8_t *frame) {
    uint32_t crc = wal_crc32(frame, 28, 0);
    return wal_crc32(frame + WAL_HEADER_SIZE, EDGE_WAL_RING_PAYLOAD_MAX, crc);
}

typedef enum { SLOT_EMPTY, SLOT_VALID, SLOT_CORRUPT } slot_class_t;

static slot_class_t classify_frame(const uint8_t *frame, uint16_t epoch,
                                   edge_wal_record_t *out, bool *wrong_epoch) {
    if (wrong_epoch) *wrong_epoch = false;
    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 0; i < EDGE_WAL_RING_FRAME_SIZE; i++) {
        if (frame[i] != 0x00) all_zero = false;
        if (frame[i] != 0xFF) all_ff = false;
    }
    if (all_zero || all_ff) return SLOT_EMPTY;
    if (get_u32(frame) != WAL_MAGIC || get_u16(frame + 4) != WAL_VERSION) return SLOT_CORRUPT;
    uint16_t kind = get_u16(frame + 6);
    uint16_t len = get_u16(frame + 24);
    if (kind == 0 || len > EDGE_WAL_RING_PAYLOAD_MAX) return SLOT_CORRUPT;
    /* CRC before epoch: a torn frame that damaged the epoch bytes is
     * corruption, not a stale old-format frame. */
    if (get_u32(frame + 28) != frame_crc(frame)) return SLOT_CORRUPT;
    if (get_u16(frame + 26) != epoch) {
        if (wrong_epoch) *wrong_epoch = true;
        return SLOT_CORRUPT;
    }
    if (get_u64(frame + 8) == 0) return SLOT_CORRUPT;
    if (out) {
        memset(out, 0, sizeof(*out));
        out->seq = get_u64(frame + 8);
        out->ts_ms = get_u64(frame + 16);
        out->kind = kind;
        out->len = len;
        memcpy(out->payload, frame + WAL_HEADER_SIZE, EDGE_WAL_RING_PAYLOAD_MAX);
    }
    return SLOT_VALID;
}

static int read_slot(edge_wal_ring_t *ring, uint32_t slot) {
    uint64_t offset = (uint64_t)slot * EDGE_WAL_RING_FRAME_SIZE;
    if (ring->cfg.port.read(ring->cfg.port.ctx, offset, ring->frame,
                            EDGE_WAL_RING_FRAME_SIZE) != 0) {
        return EDGE_WAL_ERR_IO;
    }
    return EDGE_WAL_OK;
}

static void build_frame(edge_wal_ring_t *ring, uint16_t kind, uint64_t ts_ms,
                        const void *payload, uint16_t len) {
    uint8_t *frame = ring->frame;
    memset(frame, 0, EDGE_WAL_RING_FRAME_SIZE);
    put_u32(frame, WAL_MAGIC);
    put_u16(frame + 4, WAL_VERSION);
    put_u16(frame + 6, kind);
    put_u64(frame + 8, ring->stats.next_seq);
    put_u64(frame + 16, ts_ms);
    put_u16(frame + 24, len);
    put_u16(frame + 26, ring->cfg.epoch);
    if (len > 0) memcpy(frame + WAL_HEADER_SIZE, payload, len);
    put_u32(frame + 28, frame_crc(frame));
}

size_t edge_wal_ring_storage_size(void) {
    return sizeof(edge_wal_ring_t);
}

edge_wal_ring_t *edge_wal_ring_init_in(void *storage, size_t storage_size,
                                       const edge_wal_ring_config_t *cfg) {
    if (!storage || storage_size < sizeof(edge_wal_ring_t) || !cfg) return NULL;
    if (cfg->capacity_slots < 2u) return NULL;
    if (!cfg->port.read || !cfg->port.write || !cfg->port.sync) return NULL;
    edge_wal_ring_t *ring = (edge_wal_ring_t *)storage;
    memset(ring, 0, sizeof(*ring));
    ring->cfg = *cfg;
    ring->stats.next_seq = 1;
    return ring;
}

int edge_wal_ring_recover(edge_wal_ring_t *ring, edge_wal_ring_stats_t *stats_out) {
    if (!ring) return EDGE_WAL_ERR_ARG;
    ring->recovered = false;
    edge_wal_ring_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    stats.next_seq = 1;

    /* Pass 1: newest CRC-valid frame anchors the window. */
    uint64_t newest_seq = 0;
    uint32_t newest_slot = 0;
    for (uint32_t slot = 0; slot < ring->cfg.capacity_slots; slot++) {
        int rc = read_slot(ring, slot);
        if (rc != EDGE_WAL_OK) return rc;
        edge_wal_record_t rec;
        bool wrong_epoch = false;
        slot_class_t cls = classify_frame(ring->frame, ring->cfg.epoch, &rec, &wrong_epoch);
        if (cls == SLOT_EMPTY) {
            stats.empty++;
        } else if (cls == SLOT_CORRUPT && wrong_epoch) {
            stats.stale++;
        } else if (cls == SLOT_CORRUPT) {
            stats.corrupted++;
        } else if (rec.seq > newest_seq) {
            newest_seq = rec.seq;
            newest_slot = slot;
        }
    }

    if (newest_seq == 0) {
        ring->stats = stats;
        ring->write_slot = 0;
        ring->newest_slot = 0;
        ring->recovered = true;
        if (stats_out) *stats_out = stats;
        return EDGE_WAL_OK;
    }

    /* Pass 2: a valid frame belongs to the window iff its seq is within
     * capacity behind the newest AND it sits in the slot that seq implies.
     * Anything else is stale (old cycle / duplicate / capacity changed). */
    uint64_t oldest_seq =
        newest_seq >= ring->cfg.capacity_slots ? newest_seq - ring->cfg.capacity_slots + 1u : 1u;
    for (uint32_t slot = 0; slot < ring->cfg.capacity_slots; slot++) {
        int rc = read_slot(ring, slot);
        if (rc != EDGE_WAL_OK) return rc;
        edge_wal_record_t rec;
        if (classify_frame(ring->frame, ring->cfg.epoch, &rec, NULL) != SLOT_VALID) continue;
        uint64_t behind = newest_seq - rec.seq;
        uint32_t expected = (uint32_t)((newest_slot + ring->cfg.capacity_slots -
                                        (behind % ring->cfg.capacity_slots)) %
                                       ring->cfg.capacity_slots);
        if (behind >= ring->cfg.capacity_slots || expected != slot) {
            stats.stale++;
            continue;
        }
        stats.valid++;
    }

    stats.oldest_seq = oldest_seq;
    stats.newest_seq = newest_seq;
    stats.next_seq = newest_seq + 1u;
    stats.gap_count = (newest_seq - oldest_seq + 1u) - stats.valid;
    stats.dropped_before_oldest = oldest_seq - 1u;
    ring->stats = stats;
    ring->newest_slot = newest_slot;
    ring->write_slot = (newest_slot + 1u) % ring->cfg.capacity_slots;
    ring->recovered = true;
    if (stats_out) *stats_out = stats;
    return EDGE_WAL_OK;
}

int edge_wal_ring_append(edge_wal_ring_t *ring, uint16_t kind, uint64_t ts_ms,
                         const void *payload, uint16_t len, uint64_t *seq_out) {
    if (!ring || kind == 0 || len > EDGE_WAL_RING_PAYLOAD_MAX || (len > 0 && !payload)) {
        return EDGE_WAL_ERR_ARG;
    }
    if (!ring->recovered) return EDGE_WAL_ERR_STATE;

    uint8_t *frame = ring->frame;
    memset(frame, 0, EDGE_WAL_RING_FRAME_SIZE);
    put_u32(frame, WAL_MAGIC);
    put_u16(frame + 4, WAL_VERSION);
    put_u16(frame + 6, kind);
    put_u64(frame + 8, ring->stats.next_seq);
    put_u64(frame + 16, ts_ms);
    put_u16(frame + 24, len);
    put_u16(frame + 26, ring->cfg.epoch);
    if (len > 0) memcpy(frame + WAL_HEADER_SIZE, payload, len);
    put_u32(frame + 28, frame_crc(frame));

    /* Wrapping appends overwrite the seq-capacity slot; read it first so
     * the valid count stays exact when that slot was a corrupt gap. */
    bool overwrites_valid = false;
    if (ring->stats.next_seq > ring->cfg.capacity_slots) {
        int rc = read_slot(ring, ring->write_slot);
        if (rc != EDGE_WAL_OK) {
            ring->recovered = false;
            return rc;
        }
        edge_wal_record_t old;
        overwrites_valid =
            classify_frame(ring->frame, ring->cfg.epoch, &old, NULL) == SLOT_VALID &&
            old.seq == ring->stats.next_seq - ring->cfg.capacity_slots;
        build_frame(ring, kind, ts_ms, payload, len); /* scratch was clobbered */
    }
    uint64_t offset = (uint64_t)ring->write_slot * EDGE_WAL_RING_FRAME_SIZE;
    if (ring->cfg.port.write(ring->cfg.port.ctx, offset, frame, EDGE_WAL_RING_FRAME_SIZE) != 0 ||
        ring->cfg.port.sync(ring->cfg.port.ctx) != 0) {
        /* Durability unknown: refuse more appends until recover() decides
         * whether this frame landed. Never guess. */
        ring->recovered = false;
        return EDGE_WAL_ERR_IO;
    }

    uint64_t seq = ring->stats.next_seq;
    if (!overwrites_valid) ring->stats.valid++;
    ring->stats.newest_seq = seq;
    ring->stats.oldest_seq =
        seq >= ring->cfg.capacity_slots ? seq - ring->cfg.capacity_slots + 1u : 1u;
    ring->stats.next_seq = seq + 1u;
    ring->stats.gap_count =
        (ring->stats.newest_seq - ring->stats.oldest_seq + 1u) - ring->stats.valid;
    ring->stats.dropped_before_oldest = ring->stats.oldest_seq - 1u;
    /* empty/corrupted/stale are recover()-time counts, refreshed there. */
    ring->newest_slot = ring->write_slot;
    ring->write_slot = (ring->write_slot + 1u) % ring->cfg.capacity_slots;
    if (seq_out) *seq_out = seq;
    return EDGE_WAL_OK;
}

int edge_wal_ring_read_seq(edge_wal_ring_t *ring, uint64_t seq, edge_wal_record_t *out) {
    if (!ring || !out) return EDGE_WAL_ERR_ARG;
    if (!ring->recovered) return EDGE_WAL_ERR_STATE;
    if (ring->stats.valid == 0 || seq < ring->stats.oldest_seq ||
        seq > ring->stats.newest_seq) {
        return EDGE_WAL_NOT_FOUND;
    }
    uint64_t behind = ring->stats.newest_seq - seq;
    uint32_t slot = (uint32_t)((ring->newest_slot + ring->cfg.capacity_slots -
                                (behind % ring->cfg.capacity_slots)) %
                               ring->cfg.capacity_slots);
    int rc = read_slot(ring, slot);
    if (rc != EDGE_WAL_OK) return rc;
    edge_wal_record_t rec;
    if (classify_frame(ring->frame, ring->cfg.epoch, &rec, NULL) != SLOT_VALID ||
        rec.seq != seq) {
        return EDGE_WAL_SLOT_CORRUPT;
    }
    *out = rec;
    return EDGE_WAL_OK;
}

int edge_wal_ring_foreach(edge_wal_ring_t *ring,
                          int (*visit)(void *ctx, const edge_wal_record_t *record), void *ctx,
                          uint32_t *visited_out) {
    if (!ring || !visit) return EDGE_WAL_ERR_ARG;
    if (!ring->recovered) return EDGE_WAL_ERR_STATE;
    uint32_t visited = 0;
    for (uint64_t seq = ring->stats.oldest_seq;
         ring->stats.valid > 0 && seq <= ring->stats.newest_seq; seq++) {
        edge_wal_record_t rec;
        int rc = edge_wal_ring_read_seq(ring, seq, &rec);
        if (rc == EDGE_WAL_SLOT_CORRUPT) continue; /* gap stays observable in stats */
        if (rc != EDGE_WAL_OK) return rc;
        visited++;
        if (visit(ctx, &rec) != 0) break;
    }
    if (visited_out) *visited_out = visited;
    return EDGE_WAL_OK;
}

void edge_wal_ring_stats(const edge_wal_ring_t *ring, edge_wal_ring_stats_t *out) {
    if (!out) return;
    if (!ring) {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = ring->stats;
}
