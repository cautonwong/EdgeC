/**
 * @file elog_writer.h
 * @brief .elog binary black-box log: writer, double-bounded snapshot swap,
 *        truncation-recovering replay reader and virtual clock (ADR-0021).
 *
 * Format v1: 16B file header ("EDGELOG" + version + start_ts_ns LE), then
 * records of 3B header (uint16_t payload len LE + uint8_t type) + payload:
 *   'F' point-table / structure definition (caller-defined payload)
 *   'P' protection-setting snapshot (caller-defined payload)
 *   'D' one 64B stream_event_t verbatim
 *   'O' explicit drop record: uint16_t dropped_ms LE + uint8_t drop_reason
 *   'S' 8B sync magic, written after the header and at every buffer swap
 *
 * The writer appends into one of two caller-owned buffers. When the byte
 * bound or the duration bound is hit (whichever first), swap_buffers seals
 * the active buffer as a snapshot and hands it to the sink port; the other
 * buffer becomes active. elog_snapshot() seals immediately (trigger events
 * such as FIRE_STAGE_2 / EMERGENCY_TRIP / app crash). Records that cannot
 * be stored are accounted and reported with an 'O' record before the next
 * successful write -- drops are never silent.
 *
 * Streaming out is capped at ELOG_LINK_QUOTA_PERCENT of the link rate by a
 * token bucket; with a link rate configured, an over-quota snapshot stays
 * sealed-pending until elog_flush_pending() can send it.
 *
 * The replay reader walks a memory image, resynchronising at the next 'S'
 * record after truncation/corruption, and can drive a virtual clock from
 * 'D' event timestamps so point_store stale semantics replay
 * deterministically. No allocation, no file IO in this module.
 */
#ifndef ELOG_WRITER_H
#define ELOG_WRITER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "edge_clock_port.h"
#include "pipe_msg.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ELOG_MAGIC "EDGELOG"
#define ELOG_VERSION 1u
#define ELOG_HEADER_SIZE 16u
#define ELOG_RECORD_HEADER_SIZE 3u
#define ELOG_SYNC_SIZE 8u
#define ELOG_LINK_QUOTA_PERCENT 70u
#define ELOG_DEFAULT_MAX_BYTES (4u * 1024u * 1024u)
#define ELOG_DEFAULT_MAX_AGE_NS (120ULL * 1000000000ULL)

#define ELOG_REC_FORMAT 'F'
#define ELOG_REC_PARAMS 'P'
#define ELOG_REC_DATA 'D'
#define ELOG_REC_DROPOUT 'O'
#define ELOG_REC_SYNC 'S'

/** The 8B sync magic carried by every 'S' record. */
extern const uint8_t elog_sync_magic[ELOG_SYNC_SIZE];

/** Snapshot sink: receives one sealed chunk (header only in the first). */
typedef struct {
    int (*write)(void *ctx, const uint8_t *data, size_t len);
    void *ctx;
} elog_sink_port_t;

typedef struct {
    uint8_t *buf_a;
    uint8_t *buf_b;
    size_t buf_cap;          /**< each buffer's capacity; byte bound */
    uint64_t max_age_ns;     /**< duration bound; 0 disables */
    uint64_t start_ts_ns;    /**< written into the file header */
    elog_sink_port_t sink;   /**< write may be NULL: snapshots stay in RAM */
    uint64_t link_rate_bps;  /**< 0 = unlimited; else 70% quota applies */
} elog_writer_config_t;

typedef struct elog_writer_s elog_writer_t;

size_t elog_writer_storage_size(void);
elog_writer_t *elog_writer_init_in(void *storage, size_t storage_size,
                                   const elog_writer_config_t *cfg);

/**
 * @brief Append one record at now_ns (monotonic).
 *
 * Triggers swap_buffers first when the duration bound expired or the
 * record would overflow the byte bound. Pending drop accounting is
 * flushed as an 'O' record ahead of this record.
 *
 * @return 0 stored (a quota-deferred sealed snapshot still counts as
 *         stored: the record lands in the new buffer), -1 argument
 *         error / record larger than an empty buffer (counted as
 *         dropped), -2 sink failure on swap, or a previous snapshot
 *         still pending so this record could not be stored (counted
 *         as dropped).
 */
int elog_write_record(elog_writer_t *w, uint8_t type, const void *payload, uint16_t len,
                      uint64_t now_ns);

/** Append one 64B stream event as a 'D' record. */
int elog_write_event(elog_writer_t *w, const stream_event_t *event, uint64_t now_ns);

/** Account an externally-detected drop; emitted as 'O' before next write. */
void elog_note_drop(elog_writer_t *w, uint16_t dropped_ms, uint8_t drop_reason);

/** Seal the active buffer now (trigger-event snapshot) and swap. */
int elog_snapshot(elog_writer_t *w, uint64_t now_ns);

/** Retry sending a quota-deferred sealed snapshot. 0 sent/none, -2 still
 * over quota or sink failure. */
int elog_flush_pending(elog_writer_t *w, uint64_t now_ns);

uint64_t elog_writer_swap_count(const elog_writer_t *w);
uint64_t elog_writer_dropped_records(const elog_writer_t *w);
bool elog_writer_has_pending(const elog_writer_t *w);

/* --- 70% link-bandwidth quota token bucket (pure logic) --- */

typedef struct {
    uint64_t quota_bps;  /**< 70% of the configured link rate */
    int64_t tokens;      /**< available bytes (may go negative as debt) */
    uint64_t last_ns;
    bool started;
} elog_rate_t;

void elog_rate_init(elog_rate_t *rate, uint64_t link_rate_bps);
/** True (and debits) when bytes fit the quota at now_ns. A zero quota
 * (unlimited) always allows. */
bool elog_rate_allow(elog_rate_t *rate, uint64_t bytes, uint64_t now_ns);

/* --- Replay reader with truncation recovery --- */

typedef struct {
    uint8_t type;
    const uint8_t *payload;
    uint16_t len;
    size_t offset; /**< record header offset in the image */
} elog_record_t;

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
    uint64_t start_ts_ns;
    uint64_t recovered_bytes; /**< bytes skipped resynchronising at 'S' */
    uint64_t records_read;
    bool header_ok;
} elog_replay_t;

/** Validate the 16B header. @return 0 ok, -1 bad magic/version/short. */
int elog_replay_init(elog_replay_t *replay, const uint8_t *buf, size_t len);

/**
 * @brief Read the next record.
 *
 * On a truncated or corrupt record the reader scans forward for the next
 * complete 'S' sync record and resumes after it, adding the skipped span
 * to recovered_bytes.
 *
 * @return 1 record read, 0 clean end, -1 unrecoverable tail (truncated
 *         with no later sync record; complete records before it were
 *         already returned).
 */
int elog_replay_next(elog_replay_t *replay, elog_record_t *out);

/* --- Virtual clock for deterministic replay --- */

typedef struct {
    uint64_t now_ns;
} elog_virtual_clock_t;

/** Adapt a virtual clock to edge_clock_port_t (mono_ns reads now_ns). */
edge_clock_port_t elog_virtual_clock_port(elog_virtual_clock_t *clock);

#ifdef __cplusplus
}
#endif

#endif /* ELOG_WRITER_H */
