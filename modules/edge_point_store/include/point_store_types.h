#ifndef EDGE_POINT_STORE_TYPES_H
#define EDGE_POINT_STORE_TYPES_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    EDGE_VAL_F64  = 1,
    EDGE_VAL_I64  = 2,
    EDGE_VAL_U64  = 3,
    EDGE_VAL_BOOL = 4,
} edge_val_type_t;

typedef enum {
    EDGE_QUAL_GOOD      = 0,
    EDGE_QUAL_UNCERTAIN = 1,
    EDGE_QUAL_BAD       = 2,
} edge_quality_t;

#define EDGE_POINT_FLAG_VALID       0x01u
#define EDGE_POINT_FLAG_OUT_OF_RANGE 0x02u

/* GCC 11 rejects `struct _Alignas(64) { ... }` in C11 mode, so the same
 * layout is aligned through the typedef attribute. The static assertions
 * below prove sizeof == 64 and _Alignof == 64. */
typedef struct {
    uint32_t handle;          /* 0..3   dense handle self-check (UINT32_MAX = empty) */
    uint32_t owner_id;        /* 4..7   writer / app owner id */
    uint64_t source_ts_ns;    /* 8..15  device / acquisition timestamp */
    uint64_t server_ts_ns;    /* 16..23 CLOCK_MONOTONIC commit timestamp */
    uint64_t seq;             /* 24..31 per-slot even/odd seqlock */
    uint32_t stale_after_ms;  /* 32..35 0 = never stale */
    uint8_t  value_type;      /* 36     edge_val_type_t */
    uint8_t  quality;         /* 37     edge_quality_t */
    uint8_t  flags;           /* 38     bit0=valid, bit1=out_of_range */
    uint8_t  _pad0;           /* 39 */
    union {
        double   f64;
        int64_t  i64;
        uint64_t u64;
    } val;                    /* 40..47 */
    uint8_t  _pad1[16];       /* 48..63 cache-line padding (zero false sharing) */
} __attribute__((aligned(64))) point_slot_t;

_Static_assert(sizeof(point_slot_t) == 64, "point_slot_t must be 64 bytes");
_Static_assert(_Alignof(point_slot_t) == 64, "point_slot_t must be 64-byte aligned");
_Static_assert(offsetof(point_slot_t, handle) == 0, "point_slot_t.handle offset");
_Static_assert(offsetof(point_slot_t, owner_id) == 4, "point_slot_t.owner_id offset");
_Static_assert(offsetof(point_slot_t, source_ts_ns) == 8, "point_slot_t.source_ts_ns offset");
_Static_assert(offsetof(point_slot_t, server_ts_ns) == 16, "point_slot_t.server_ts_ns offset");
_Static_assert(offsetof(point_slot_t, seq) == 24, "point_slot_t.seq offset");
_Static_assert(offsetof(point_slot_t, stale_after_ms) == 32, "point_slot_t.stale_after_ms offset");
_Static_assert(offsetof(point_slot_t, value_type) == 36, "point_slot_t.value_type offset");
_Static_assert(offsetof(point_slot_t, quality) == 37, "point_slot_t.quality offset");
_Static_assert(offsetof(point_slot_t, flags) == 38, "point_slot_t.flags offset");
_Static_assert(offsetof(point_slot_t, val) == 40, "point_slot_t.val offset");
_Static_assert(offsetof(point_slot_t, _pad1) == 48, "point_slot_t._pad1 offset");

#endif /* EDGE_POINT_STORE_TYPES_H */
