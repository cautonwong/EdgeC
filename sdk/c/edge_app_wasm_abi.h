/**
 * @file edge_app_wasm_abi.h
 * @brief Host ABI v1 imports for wasm apps.
 *
 * app-host registers these under the "env" module. Handles come from
 * point_resolve; access is 0 for read and 1 for publish. point_read fills the
 * value, quality (0 good, 1 bad, 2 uncertain) and source timestamp in ms.
 * Errors are the EDGE_APP_ERR_* indices of the WIT error-code enum, offset by
 * one so that 0 means success.
 */
#ifndef EDGE_APP_WASM_ABI_H
#define EDGE_APP_WASM_ABI_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__wasm__)
#define EDGE_APP_IMPORT(name) __attribute__((import_module("env"), import_name(name)))
#else
/* Native includers (host tests) only need the layout and validators. */
#define EDGE_APP_IMPORT(name)
#endif

enum {
    EDGE_APP_OK = 0,
    EDGE_APP_ERR_DENIED_NOT_GRANTED = 1,
    EDGE_APP_ERR_DENIED_SCOPE = 2,
    EDGE_APP_ERR_DENIED_EXPIRED = 3,
    EDGE_APP_ERR_DENIED_REVOKED = 4,
    EDGE_APP_ERR_DENIED_POLICY = 5,
    EDGE_APP_ERR_DENIED_QUOTA = 6,
    EDGE_APP_ERR_DENIED_PACKAGE_MISMATCH = 7,
    EDGE_APP_ERR_DENIED_ABI = 8,
    EDGE_APP_ERR_INVALID_MANIFEST = 9,
    EDGE_APP_ERR_NOT_FOUND = 10,
    EDGE_APP_ERR_STALE = 11,
    EDGE_APP_ERR_BUSY = 12,
    EDGE_APP_ERR_INVALID = 13,
    EDGE_APP_ERR_INTERNAL = 14,
    /* Ext-only: no value and no default. Not in the frozen WIT error enum. */
    EDGE_APP_ERR_NOT_SET = 15,
    /* Ext-only: the host product has no settings store. */
    EDGE_APP_ERR_NOT_SUPPORTED = 16,
};

EDGE_APP_IMPORT("point_resolve")
int edge_abi_point_resolve(const char *name, uint32_t *handle, uint32_t *access);

EDGE_APP_IMPORT("point_read")
int edge_abi_point_read(uint32_t handle, double *value, uint32_t *quality, uint64_t *source_ts);

EDGE_APP_IMPORT("point_subscribe")
int edge_abi_point_subscribe(uint32_t handle, double deadband, uint32_t min_interval_ms,
                             uint32_t max_interval_ms, uint32_t *subscription);

EDGE_APP_IMPORT("point_publish")
int edge_abi_point_publish(uint32_t handle, double value, uint32_t quality, uint64_t source_ts);

EDGE_APP_IMPORT("app_log")
void edge_abi_log(uint32_t level, const char *message);

EDGE_APP_IMPORT("app_now")
uint64_t edge_abi_now(void);

/* Ext import, not part of the frozen WIT host interface. Writes the setting as
 * NUL-terminated JSON text. Returns 0 or an EDGE_APP_ERR_* code. */
EDGE_APP_IMPORT("setting_get")
int edge_abi_setting_get_raw(const char *key, uint32_t key_len, char *out, uint32_t cap);

static inline int edge_abi_setting_get(const char *key, char *out, uint32_t cap) {
    return edge_abi_setting_get_raw(key, (uint32_t)strlen(key), out, cap);
}

/* Ext import, not part of the frozen WIT host interface. Asks the host to
 * deliver settings_changed events for later operator writes on this connection. */
EDGE_APP_IMPORT("setting_watch")
int edge_abi_setting_watch(void);

/* ADR-0024 (edgeos:app@2.1): 64B fixed-size batch slices. One call moves up
 * to EDGE_APP_SLICE_MAX_COUNT points (16 KiB) with no JSON and no per-point
 * string lookup. These are the wasm_symbol forms of the v2 batch/stream
 * functions (point_read_batch / point_publish_batch / stream_pull).
 *
 * The slice shares the host point_slot_t size (64B) and the offsets of
 * handle / timestamps / seq / stale_after_ms / value_type / val, but it is
 * NOT byte-isomorphic with point_slot_t: bytes 4..7 are slice flags (host:
 * owner_id), bytes 38..39 are the per-item status (host: flags + padding),
 * and quality uses the slice encoding below (host edge_quality_t orders
 * uncertain/bad the other way round). Do not memcpy between the two.
 *
 * value_type encoding matches the host edge_val_type_t (domain_common.h
 * EDGE_VAL_*): 1=f64, 2=i64, 3=u64, 4=bool (bool rides in val.u64 as 0/1).
 * 0 and any other value are invalid: point_publish_slice rejects such an
 * item per-item with EDGE_APP_ERR_INVALID and does not publish it. */
#define EDGE_APP_SLICE_MAX_COUNT 256u
#define EDGE_APP_SLICE_FLAG_VALID 0x01u
#define EDGE_APP_SLICE_FLAG_OUT_OF_RANGE 0x02u
#define EDGE_APP_SLICE_FLAG_STALE 0x04u

enum {
    EDGE_APP_SLICE_VALUE_F64 = 1,  /* == EDGE_VAL_F64 */
    EDGE_APP_SLICE_VALUE_I64 = 2,  /* == EDGE_VAL_I64 */
    EDGE_APP_SLICE_VALUE_U64 = 3,  /* == EDGE_VAL_U64 */
    EDGE_APP_SLICE_VALUE_BOOL = 4, /* == EDGE_VAL_BOOL */
};

static inline int edge_wasm_slice_value_type_valid(uint8_t value_type) {
    return value_type >= EDGE_APP_SLICE_VALUE_F64 && value_type <= EDGE_APP_SLICE_VALUE_BOOL;
}

typedef struct {
    uint32_t handle;         /* 0..3   handle from point_resolve */
    uint32_t flags;          /* 4..7   EDGE_APP_SLICE_FLAG_* */
    uint64_t source_ts_ns;   /* 8..15  device acquisition timestamp (ns) */
    uint64_t server_ts_ns;   /* 16..23 host commit timestamp (ns) */
    uint64_t seq;            /* 24..31 snapshot version / stream cursor */
    uint32_t stale_after_ms; /* 32..35 0 = never stale */
    uint8_t value_type;      /* 36     EDGE_APP_SLICE_VALUE_* (1=f64, 2=i64, 3=u64, 4=bool) */
    uint8_t quality;         /* 37     0=good, 1=bad, 2=uncertain */
    uint16_t status;         /* 38..39 per-item EDGE_APP_ERR_* (0=OK) */
    union {
        double f64;
        int64_t i64;
        uint64_t u64;
    } val;                   /* 40..47 */
    uint8_t _reserved[16];   /* 48..63 cache-line padding, must be zero */
} edge_wasm_point_slice_t;

_Static_assert(sizeof(edge_wasm_point_slice_t) == 64, "ABI slice must be 64 bytes");
_Static_assert(offsetof(edge_wasm_point_slice_t, handle) == 0, "slice.handle offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, flags) == 4, "slice.flags offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, source_ts_ns) == 8, "slice.source_ts_ns offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, server_ts_ns) == 16, "slice.server_ts_ns offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, seq) == 24, "slice.seq offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, stale_after_ms) == 32, "slice.stale_after_ms offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, value_type) == 36, "slice.value_type offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, quality) == 37, "slice.quality offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, status) == 38, "slice.status offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, val) == 40, "slice.val offset");
_Static_assert(offsetof(edge_wasm_point_slice_t, _reserved) == 48, "slice._reserved offset");

/* Host zero-copy validation contract, pure and unit-testable: count in
 * 1..EDGE_APP_SLICE_MAX_COUNT, handles 4-byte aligned, slots 8-byte
 * aligned (the struct alignment), both ranges fully inside guest memory.
 * Any violation rejects the whole batch (no partial writes). Returns
 * EDGE_APP_OK or EDGE_APP_ERR_INVALID. Offsets are guest linear-memory
 * offsets; the host additionally runs its runtime range validation once
 * per range before mapping to native pointers. */
static inline int edge_wasm_slice_validate(uint32_t count, uint32_t handles_off,
                                           uint32_t slots_off, uint32_t mem_size) {
    if (count == 0 || count > EDGE_APP_SLICE_MAX_COUNT) return EDGE_APP_ERR_INVALID;
    if ((handles_off & 3u) != 0 || (slots_off & 7u) != 0) return EDGE_APP_ERR_INVALID;
    uint64_t handles_end = (uint64_t)handles_off + (uint64_t)count * 4u;
    uint64_t slots_end = (uint64_t)slots_off + (uint64_t)count * 64u;
    if (handles_end > mem_size || slots_end > mem_size) return EDGE_APP_ERR_INVALID;
    return EDGE_APP_OK;
}

/* Validate one auxiliary range (out-count / cursor) the same way. */
static inline int edge_wasm_range_validate(uint32_t off, uint32_t bytes, uint32_t align,
                                           uint32_t mem_size) {
    if (bytes == 0 || align == 0 || (off & (align - 1u)) != 0) return EDGE_APP_ERR_INVALID;
    if ((uint64_t)off + bytes > mem_size) return EDGE_APP_ERR_INVALID;
    return EDGE_APP_OK;
}

EDGE_APP_IMPORT("point_read_slice")
int edge_abi_point_read_slice(const uint32_t *handles, uint32_t count,
                              edge_wasm_point_slice_t *out_slots, uint32_t *out_written);

EDGE_APP_IMPORT("point_publish_slice")
int edge_abi_point_publish_slice(edge_wasm_point_slice_t *in_slots, uint32_t count,
                                 uint32_t *out_accepted);

EDGE_APP_IMPORT("stream_pull_slice")
int edge_abi_stream_pull_slice(uint64_t after_cursor, uint32_t max_count,
                               edge_wasm_point_slice_t *out_events, uint32_t *out_count,
                               uint64_t *out_next_cursor);

#endif /* EDGE_APP_WASM_ABI_H */
