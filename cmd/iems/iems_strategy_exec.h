/**
 * @file iems_strategy_exec.h
 * @brief P2-04a-s1: pure strategy-output -> product-command execution bridge.
 *
 * The caller injects one read port (app-owned point -> sample) and one write
 * port (product control tag -> command), plus a fixed map table. tick() reads
 * each map's source, applies the freshness/deadband/heartbeat rules and, at
 * most once per map per tick, writes the sampled value to the mapped product
 * tag. No heap, no clock, no locks, no mutable globals: the caller owns the
 * clock and the single-threaded tick loop.
 *
 * Handles are distinct C types and create checks their ranges, so a product
 * tag cannot be a source and an app point cannot be a dest.
 *
 * Per-map decision, in order:
 *   read_app_point != IO_OK                       -> SKIPPED_STALE (no write)
 *   stale_after_ms > 0 && (now < ts ||
 *       now - ts > stale_after_ms)                -> SKIPPED_STALE (no write)
 *   never written/accepted a value                -> write
 *   |value - last_value| > deadband               -> write
 *   heartbeat_ms > 0 && now >= last_write_ms &&
 *       now - last_write_ms >= heartbeat_ms       -> write
 *   otherwise                                     -> SKIPPED_DEADBAND
 *
 * A backward caller clock never triggers a heartbeat write: the subtraction is
 * guarded by now >= last_write_ms. A future sample timestamp is rejected by the
 * staleness check when stale_after_ms > 0; stale_after_ms == 0 trusts the read
 * port.
 *
 * Write outcomes:
 *   IO_OK     -> WROTE; last_value/last_write_ms/have_last update.
 *   IO_DENIED -> DENIED; the same last update, so the same value is not
 *                retried until it changes or the heartbeat elapses.
 *   IO_FAILED -> FAILED; the last state is untouched, so the next tick
 *                retries the same value.
 * The value handed to the write port is always the sample just read; the
 * deadband/heartbeat rules only decide whether it is sent.
 *
 * Result DTO: only entries [0, map_count) are meaningful; the rest are zero.
 * entry.value is the sample the read port returned, or 0 when the read port
 * returned non-OK. It is reported even when the freshness check rejects the
 * sample, so the caller can log why. The per-tick counters sum to map_count.
 *
 * Create contract (any invalid field fails the whole create with NULL and a
 * stable static error string; no half-initialized instance):
 *   map_count 1..8; source.value >= app_base; 0 < dest.value < app_base;
 *   dest unique (one product point, one command source); proto non-NULL,
 *   non-empty and at most 15 chars (copied into a fixed 16-byte buffer);
 *   deadband >= 0 and finite; both port functions non-NULL.
 * heartbeat_ms and stale_after_ms are uint64_t, so a non-finite value is
 * unrepresentable; 0 disables the rule (stale_after_ms == 0 trusts the read
 * port's timestamp).
 *
 * Error codes (out_error, optional):
 *   "config"          storage or cfg is NULL
 *   "maps"            cfg->maps is NULL
 *   "map_count"       map_count outside 1..8
 *   "io"              read_app_point or write_product is NULL
 *   "source"          source.value < app_base
 *   "dest"            dest.value is 0 or >= app_base
 *   "dest_duplicate"  dest already used by an earlier map
 *   "proto"           proto NULL, empty, or longer than 15 chars
 *   "deadband"        deadband negative, NaN or infinite
 */

#ifndef IEMS_STRATEGY_EXEC_H
#define IEMS_STRATEGY_EXEC_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_STRATEGY_EXEC_MAX_MAPS 8
#define IEMS_STRATEGY_EXEC_PROTO_MAX 16

/* Caller-owned storage; the internal layout stays private. A static assert in
 * iems_strategy_exec.c pins sizeof(struct iems_strategy_exec_s) below this. */
#define IEMS_STRATEGY_EXEC_STORAGE_BYTES 2048

typedef struct {
    alignas(max_align_t) uint8_t raw[IEMS_STRATEGY_EXEC_STORAGE_BYTES];
} iems_strategy_exec_storage_t;

typedef struct iems_strategy_exec_s iems_strategy_exec_t;

typedef struct {
    uint32_t value; /* >= app_base */
} iems_app_point_handle_t;

typedef struct {
    uint32_t value; /* 0 < value < app_base */
} iems_product_tag_t;

typedef enum {
    IEMS_STRATEGY_EXEC_WROTE = 0,
    IEMS_STRATEGY_EXEC_SKIPPED_STALE,
    IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND,
    IEMS_STRATEGY_EXEC_DENIED,
    IEMS_STRATEGY_EXEC_FAILED
} iems_strategy_exec_status_t;

typedef enum {
    IEMS_STRATEGY_EXEC_IO_OK = 0,
    IEMS_STRATEGY_EXEC_IO_DENIED,
    IEMS_STRATEGY_EXEC_IO_FAILED
} iems_strategy_exec_io_status_t;

typedef struct {
    iems_app_point_handle_t source;
    iems_product_tag_t dest;
    int bus_id;
    uint32_t slave_id;
    uint32_t device_id;
    const char *proto; /* copied into the bridge's fixed buffer at create */
    double deadband;   /* >= 0, finite */
    uint64_t heartbeat_ms; /* 0 = no heartbeat */
} iems_strategy_exec_map_t;

typedef struct {
    void *ctx;
    /* Borrowed out-params; both must be non-NULL. */
    iems_strategy_exec_io_status_t (*read_app_point)(void *ctx,
                                                     iems_app_point_handle_t source,
                                                     double *value,
                                                     uint64_t *sample_ts_ms);
    /* map is borrowed for this call only; map->proto points at the bridge's
     * internal copy and must not be retained. */
    iems_strategy_exec_io_status_t (*write_product)(void *ctx,
                                                    const iems_strategy_exec_map_t *map,
                                                    double value);
} iems_strategy_exec_io_t;

typedef struct {
    uint32_t app_base;      /* product tags are below it, app points at/above */
    uint64_t stale_after_ms; /* 0 = trust the read port */
    iems_strategy_exec_io_t io;
    const iems_strategy_exec_map_t *maps; /* copied at create */
    size_t map_count;                     /* 1..8 */
} iems_strategy_exec_config_t;

typedef struct {
    iems_strategy_exec_status_t status;
    double value;
} iems_strategy_exec_map_result_t;

typedef struct {
    iems_strategy_exec_map_result_t map[IEMS_STRATEGY_EXEC_MAX_MAPS];
    uint32_t wrote;
    uint32_t denied;
    uint32_t failed;
    uint32_t stale;
    uint32_t deadband;
} iems_strategy_exec_result_t;

/* Returns NULL on any invalid config or missing port function. On success
 * out_error (when given) is set to NULL. The same storage may be reused after
 * destroy. */
iems_strategy_exec_t *iems_strategy_exec_create_in(iems_strategy_exec_storage_t *storage,
                                                   const iems_strategy_exec_config_t *cfg,
                                                   const char **out_error);

/* Idempotent; NULL-safe; does not free caller storage. */
void iems_strategy_exec_destroy(iems_strategy_exec_t *exec);

/* One cycle over every map. Returns 0 (per-map results in out) or -1 when
 * exec or out is NULL. */
int iems_strategy_exec_tick(iems_strategy_exec_t *exec, uint64_t now_ms,
                            iems_strategy_exec_result_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_EXEC_H */
