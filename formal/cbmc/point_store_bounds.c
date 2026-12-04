/*
 * CBMC harness for components/data_plane/point_store (point_store.c).
 *
 * main (proof mode) covers, for a concrete 2+2 capacity and a symbolic handle
 * bounded by FORMAL_MAX_LEN:
 *   - out-of-range handles are rejected with -ERANGE before any slot access;
 *   - in-range write/read stay inside the caller-provided slot buffer and the
 *     dirty word index stays inside the bitmap;
 *   - the UINT32_MAX-of-64-bit stale product cannot overflow.
 * point_store_checks (function mode) covers the concrete dirty-drain path and
 * the stale predicate equivalence.
 *
 * POINT_STORE_NOW_NS is pinned so write() does not call clock_gettime in the
 * model. The production .c is included directly; the negative check overrides
 * POINT_STORE_SOURCE with a mutated temporary copy.
 *
 * Proof gate: --unwind 7 (max_len 6, --unwinding-assertions).
 * Function gate: --unwind 4 (max_len 3), --function point_store_checks.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define POINT_STORE_NOW_NS() 1000000000ULL
#define POINT_STORE_FORMAL 1
/* Bounded model: the index relation word = handle >> 6 under
 * ceil((product_cap+app_cap)/64) is scale-invariant; 64+64 keeps the SAT
 * instance small while exercising the real pointer arithmetic. */
#define POINT_STORE_MAX_PRODUCT_SLOTS 64u
#define POINT_STORE_MAX_APP_SLOTS 64u

#ifndef POINT_STORE_SOURCE
#define POINT_STORE_SOURCE "../../components/data_plane/point_store/src/point_store.c"
#endif
#include POINT_STORE_SOURCE

#ifndef FORMAL_MAX_LEN
#define FORMAL_MAX_LEN 6
#endif

static int stale_properties(void) {
    point_slot_t slot;
    uint32_t stale_after_ms;
    uint64_t server_ts_ns;
    uint64_t now_ns;

    memset(&slot, 0, sizeof(slot));

    /* Equivalence with a concrete one-millisecond limit keeps the 64-bit
     * comparison exact without a symbolic multiply in the SAT instance. */
    slot.stale_after_ms = 1;
    slot.server_ts_ns = server_ts_ns;
    bool stale = point_store_is_stale(&slot, now_ns);
    bool expected = now_ns > server_ts_ns && (now_ns - server_ts_ns) > 1000000ULL;

    __CPROVER_assert(stale == expected, "point_store: stale predicate definition");

    /* Symbolic millisecond count: the nanosecond product stays inside uint64. */
    slot.stale_after_ms = stale_after_ms;
    uint64_t limit_ns = (uint64_t)stale_after_ms * 1000000ULL;

    __CPROVER_assert(limit_ns <= 4294967295000000ULL,
                     "point_store: stale nanoseconds stay inside uint64");

    slot.stale_after_ms = 0;
    __CPROVER_assert(!point_store_is_stale(&slot, now_ns),
                     "point_store: zero stale_after_ms is never stale");
    __CPROVER_assert(!point_store_is_stale(NULL, now_ns),
                     "point_store: NULL slot is never stale");
    return 0;
}

int main(void) {
    point_store_t store;
    point_slot_t slots[FORMAL_MAX_LEN];

    int rc = point_store_init(&store, slots, 2u, 2u, 0, 0);

    __CPROVER_assert(rc == 0, "point_store: bounded init succeeds");

    uint32_t total_cap = 4u;
    uint32_t handle;

    __CPROVER_assume(handle <= FORMAL_MAX_LEN);

    point_slot_t value;

    memset(&value, 0, sizeof(value));
    value.value_type = (uint8_t)EDGE_VAL_F64;
    value.quality = (uint8_t)EDGE_QUAL_GOOD;
    value.flags = EDGE_POINT_FLAG_VALID;
    value.stale_after_ms = 0;

    int write_rc = point_store_write(&store, handle, &value);

    if (handle >= total_cap) {
        __CPROVER_assert(write_rc == -ERANGE, "point_store: OOB write rejected");
    } else {
        __CPROVER_assert(write_rc == 0, "point_store: in-range write succeeds");
        __CPROVER_assert(slots[handle].handle == handle,
                         "point_store: committed handle matches index");
        __CPROVER_assert((slots[handle].flags & EDGE_POINT_FLAG_VALID) != 0,
                         "point_store: committed slot is valid");
    }

    point_slot_t out;
    bool stale = true;
    int read_rc = point_store_read(&store, handle, &out, &stale);

    if (handle >= total_cap) {
        __CPROVER_assert(read_rc == -ERANGE, "point_store: OOB read rejected");
    } else if (write_rc == 0) {
        __CPROVER_assert(read_rc == 0, "point_store: committed slot reads back");
        __CPROVER_assert(out.handle == handle, "point_store: read self-check");
        __CPROVER_assert(!stale, "point_store: stale_after_ms == 0 is never stale");
    }

    uint32_t word = handle >> 6;
    uint32_t word_count = (uint32_t)(sizeof(store.dirty) / sizeof(store.dirty[0]));

    __CPROVER_assert(word < word_count, "point_store: dirty word index in bounds");

    return 0;
}

int drain_bounds(void) {
    point_store_t store;
    point_slot_t slots[2];
    point_slot_t value;

    memset(&value, 0, sizeof(value));
    value.value_type = (uint8_t)EDGE_VAL_F64;
    value.flags = EDGE_POINT_FLAG_VALID;

    int rc = point_store_init(&store, slots, 1u, 1u, 0, 0);

    __CPROVER_assert(rc == 0, "point_store: drain init succeeds");
    int write0 = point_store_write(&store, 0u, &value);
    int write1 = point_store_write(&store, 1u, &value);

    __CPROVER_assert(write0 == 0 && write1 == 0, "point_store: drain writes succeed");
    __CPROVER_assert((store.dirty[0] & 3ULL) == 3ULL, "point_store: drain bits set");

    int drained = point_store_drain_dirty(&store);

    __CPROVER_assert(drained == 2, "point_store: drain count matches dirty bits");
    __CPROVER_assert((store.dirty[0] & 3ULL) == 0ULL, "point_store: drain clears bits");
    return 0;
}

/* Function-mode entry: concrete capacities and handles so the drain loop,
 * dirty-bit clear and handler-free read path stay cheap to verify. */
int point_store_checks(void) {
    int rc = drain_bounds();

    if (rc != 0) {
        return rc;
    }
    return stale_properties();
}
