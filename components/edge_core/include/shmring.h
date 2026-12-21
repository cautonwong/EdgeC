#ifndef SHMRING_H
#define SHMRING_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "edge_common.h"
#include "pipe_msg.h"

#define SHMRING_MAGIC 0x53484D33u /* layout v4: per-slot seqlock, 64-bit positions, skip ranges */
#define CACHELINE_SIZE 64
#define SHMRING_MAX_SLOTS 65536

typedef enum {
    TRACE_CREATED = 0x01,
    TRACE_IN_SHM = 0x02,
    TRACE_PROCESSING = 0x03,
    TRACE_STORED = 0x04,
    TRACE_EXPORTED = 0x05,
    TRACE_DROP_BUSY = 0x10,
    TRACE_DROP_STALE = 0x11,
    TRACE_DROP_FILTER = 0x12
} TraceState;


typedef struct {
    uint32_t magic;
    uint32_t slot_count;
    atomic_uint_fast64_t seq;        /* committed writes, best effort for early-out */
    atomic_uint_fast64_t write_idx;  /* next reservation position */
    atomic_uint drop_count;
    atomic_uint_fast64_t total_writes;
    uint32_t layout_version;
    uint8_t _pad[CACHELINE_SIZE - 44];
} ShmRingHeader;
_Static_assert(sizeof(ShmRingHeader) == CACHELINE_SIZE, "ShmRingHeader must stay one cache line");

/* The cross-process ring slot type. It mirrors the scalar/event part of PipeMsg
 * and deliberately has no pointer field, so a REF or BATCH payload cannot be
 * pushed into the ring: shm_ring_write() only accepts this type. */
typedef struct {
    uint64_t ts;          /* 0..7 */
    uint32_t tag_id;      /* 8..11 */
    uint32_t device_id;   /* 12..15 */
    uint16_t type;        /* 16..17 */
    uint16_t state;       /* 18..19 */
    uint32_t drop_reason; /* 20..23 */
    uint8_t quality;      /* 24 */
    PipeMsgAttr attr;     /* 25..31 */
    union {
        struct { double f; int64_t i; } val;         /* 32..47 */
        struct { uint32_t event_id; uint32_t param; } event; /* 32..39 */
    } payload;            /* 32..47 */
    uint8_t _res[16];     /* 48..63 */
} stream_event_t;

_Static_assert(sizeof(stream_event_t) == 64, "stream_event_t must be 64 bytes");
_Static_assert(offsetof(stream_event_t, payload) == 32, "stream_event_t.payload offset");

/* REF and BATCH carry process-local pointers and are rejected before they can
 * reach the ring. The ring slot type has no pointer member, so the boundary is
 * enforced by the compiler as well as this runtime check. */
static inline int stream_event_from_msg(stream_event_t *event, const PipeMsg *msg) {
    if (!event || !msg) return -1;
    if (msg->type == PIPEMSG_TYPE_REF || msg->type == PIPEMSG_TYPE_BATCH) return -1;
    memset(event, 0, sizeof(*event));
    event->ts = msg->ts;
    event->tag_id = msg->tag_id;
    event->device_id = msg->device_id;
    event->type = msg->type;
    event->state = msg->state;
    event->drop_reason = msg->drop_reason;
    event->quality = msg->quality;
    event->attr = msg->attr;
    if (msg->type == PIPEMSG_TYPE_EVENT) {
        event->payload.event.event_id = msg->payload.event.event_id;
        event->payload.event.param = msg->payload.event.param;
    } else {
        event->payload.val.f = msg->payload.val.f;
        event->payload.val.i = msg->payload.val.i;
    }
    return 0;
}

static inline void stream_event_to_msg(PipeMsg *msg, const stream_event_t *event) {
    if (!msg || !event) return;
    memset(msg, 0, sizeof(*msg));
    msg->ts = event->ts;
    msg->tag_id = event->tag_id;
    msg->device_id = event->device_id;
    msg->type = event->type;
    msg->state = event->state;
    msg->drop_reason = event->drop_reason;
    msg->quality = event->quality;
    msg->attr = event->attr;
    if (event->type == PIPEMSG_TYPE_EVENT) {
        msg->payload.event.event_id = event->payload.event.event_id;
        msg->payload.event.param = event->payload.event.param;
    } else {
        msg->payload.val.f = event->payload.val.f;
        msg->payload.val.i = event->payload.val.i;
    }
}

typedef struct {
    ShmRingHeader *hdr;
    atomic_uint_fast64_t *slot_seq; /* one seqlock word per slot, after the header */
    stream_event_t *slots;
    size_t map_size;
    int fd;
    int event_fd;        // [ADR-0001] eventfd for O(1) wakeup
    char name[256];
} ShmRing;

typedef ShmRing shm_ring_t;
typedef PipeMsg pipe_msg_t;

int shmring_create(shm_ring_t *ring, const char *name, uint32_t slots);
int shmring_init_from_fd(shm_ring_t *ring, int fd, size_t size);
int shmring_get_fd(shm_ring_t *ring);
int shmring_get_event_fd(shm_ring_t *ring); // [ADR-0001] eventfd for O(1) wakeup
int shmring_open(shm_ring_t *ring, const char *name);
void shmring_close(shm_ring_t *ring);
int shmring_destroy(shm_ring_t *ring);
void shm_ring_write(shm_ring_t *ring, const stream_event_t *event);
int shm_ring_read(shm_ring_t *ring, uint64_t *last_seq, stream_event_t *out);

// 💡 [Iceoryx Pattern] 物理首地址无关相对指针 (Relative Pointer Translation)
static inline ptrdiff_t shmring_abs_to_rel(const void *base, const void *abs_ptr) {
    if (!abs_ptr || !base) return 0;
    return (const char *)abs_ptr - (const char *)base;
}

static inline void *shmring_rel_to_abs(const void *base, ptrdiff_t rel_offset) {
    if (rel_offset == 0 || !base) return NULL;
    return (void *)((const char *)base + rel_offset);
}

int edge_fd_send(int sock_fd, int fd_to_send);
int edge_fd_recv(int sock_fd);


#endif
