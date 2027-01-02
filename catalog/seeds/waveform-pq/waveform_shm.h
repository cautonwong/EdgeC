/* waveform-pq shared-memory hot-path framing (transport-agnostic).
 *
 * The JSON stream_pull surface in waveform_pq_app.c is a control-plane demo
 * (limit <= 64 records/batch).  Full-rate 12.8 kSPS x 6 ch = 76.8 k record/s
 * belongs on a dedicated shared-memory ring whose slot type is the fixed
 * 64-byte stream_event_t (components/edge_core/include/pipe_msg.h).  This
 * header owns the waveform-pq frame layout carried by those slots, the CRC
 * tamper check and a transport-independent consumer pump.
 *
 * Dependencies: pipe_msg.h, waveform_pq.h, libc/libm only.  No shmring.h / uv
 * / SDK dependency, no heap allocation, no mutable globals.
 *
 * Frame layout v1 (one frame per slot, one dedicated waveform ring; these
 * frames never enter the datahub scalar ring):
 *
 *   offset  size  field         value
 *   0..7      8   ts            sample time, nanoseconds (producer supplied)
 *   8..11     4   tag_id        WPQ_SHM_TAG_ID 0x57505131 ('WPQ1')
 *   12..15    4   device_id     passed through from the producer
 *   16..17    2   type          PIPEMSG_TYPE_BATCH: stream_event_from_msg()
 *                               rejects REF/BATCH, so a misrouted slot can
 *                               never be accepted as a scalar control-plane
 *                               event
 *   18..19    2   state         WPQ_SHM_LAYOUT_VERSION (1)
 *   20..23    4   drop_reason   CRC32 over tag_id, type, state, ts, device_id,
 *                               quality, seq and the raw sample bytes
 *   24        1   quality       0=good, 1=bad, 2=uncertain (same encoding as
 *                               the app-host slice); the consumer only feeds
 *                               good frames into the analysis core
 *   25..31    7   attr          unused, zero, not covered by the CRC
 *   32..39    8   seq           u64 frame sequence number (native little
 *                               endian; same-host shared memory only)
 *   40..63   24   samples       float[6] Va,Vb,Vc,Ia,Ib,Ic in wpq_push order
 *
 * Byte order / trust boundary: the payload fields are written and read with
 * memcpy in the machine's native (little-endian) representation.  This ring
 * is same-host shared memory, not a cross-machine wire format; a big-endian
 * or heterogeneous host is explicitly out of scope for layout v1.
 *
 * The CRC32 is IEEE 802.3 (reflected, poly 0xEDB88320, init/final xor
 * 0xFFFFFFFF) fed field-by-field.  It detects accidental corruption and
 * casual tampering inside a trusted same-host shared-memory trust boundary;
 * it is NOT authentication (any writer that can map the ring can recompute
 * it) and MUST NOT be used to validate data from an untrusted host or
 * network.
 */
#ifndef WAVEFORM_SHM_H
#define WAVEFORM_SHM_H

#include <stddef.h>
#include <stdint.h>

#include "pipe_msg.h"
#include "waveform_pq.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WPQ_SHM_TAG_ID 0x57505131u /* 'WPQ1' */
#define WPQ_SHM_LAYOUT_VERSION 1u

#define WPQ_SHM_QUALITY_GOOD 0u
#define WPQ_SHM_QUALITY_BAD 1u
#define WPQ_SHM_QUALITY_UNCERTAIN 2u

/* Byte offsets inside the 64-byte stream_event_t slot.  seq and samples share
 * the payload union (bytes 32..47) and the trailing _res bytes (48..63) so
 * the whole frame still fits one 64-byte slot. */
#define WPQ_SHM_SEQ_OFFSET 32u
#define WPQ_SHM_SAMPLES_OFFSET 40u
#define WPQ_SHM_SAMPLES_BYTES ((size_t)WPQ_CHANNELS * sizeof(float))

_Static_assert(offsetof(stream_event_t, payload) == WPQ_SHM_SEQ_OFFSET,
               "stream_event_t payload must start at offset 32");
_Static_assert(offsetof(stream_event_t, _res) == 48u,
               "stream_event_t _res must start at offset 48");
_Static_assert(WPQ_SHM_SEQ_OFFSET + sizeof(uint64_t) == WPQ_SHM_SAMPLES_OFFSET,
               "seq must be immediately followed by samples");
_Static_assert(WPQ_SHM_SAMPLES_OFFSET + WPQ_SHM_SAMPLES_BYTES ==
                   sizeof(stream_event_t),
               "samples must fill the rest of the 64-byte slot");
_Static_assert(sizeof(stream_event_t) == 64u, "slot must be 64 bytes");

typedef enum {
    WPQ_SHM_OK = 0,
    WPQ_SHM_ERR_MAGIC = -1,     /* tag_id mismatch (or NULL event) */
    WPQ_SHM_ERR_VERSION = -2,   /* type or state mismatch */
    WPQ_SHM_ERR_CRC = -3,       /* drop_reason CRC mismatch */
    WPQ_SHM_ERR_QUALITY = -4,   /* quality != good (0) */
    WPQ_SHM_ERR_NONFINITE = -5  /* a sample is NaN or Inf */
} wpq_shm_err_t;

/* CRC32 (IEEE, reflected, poly 0xEDB88320) over tag_id, type, state, ts,
 * device_id, quality, seq and raw sample bytes, in that order.  attr and
 * drop_reason itself are excluded.  Exposed so tests can hand-build frames
 * (e.g. NaN payloads that the encoder itself rejects) with a valid CRC. */
uint32_t wpq_shm_frame_crc(const stream_event_t *ev);

/* Encode one 6-channel frame into a 64-byte slot.
 * Returns 0 on success, -1 when out or samples is NULL, quality > 2 or any
 * sample is non-finite.  The output slot is memset to zero first, so attr,
 * ts/device/seq fields not supplied and the tail stay deterministic. */
int wpq_shm_encode(stream_event_t *out, uint64_t seq, uint64_t ts_ns,
                   uint32_t device_id, uint8_t quality,
                   const float samples[WPQ_CHANNELS]);

/* Decode and validate one slot.  Validation order is fixed:
 * magic (tag_id) -> version (type + state) -> crc -> quality (must be 0) ->
 * finite samples.  Returns WPQ_SHM_OK (0) or a negative wpq_shm_err_t.
 * Any output pointer may be NULL (validation-only call); outputs are only
 * written after every check passes. */
int wpq_shm_decode(const stream_event_t *ev, uint64_t *seq, uint64_t *ts_ns,
                   uint32_t *device_id, float samples[WPQ_CHANNELS]);

/* Ring read callback matching shm_ring_read(): returns >= 0 dropped count
 * (frames skipped because the ring overwrote the oldest slots) with one
 * decoded slot in out, or -1 when the ring has no unread data. */
typedef int (*wpq_shm_read_fn)(void *ctx, uint64_t *cursor,
                               stream_event_t *out);
typedef void (*wpq_shm_window_fn)(void *user, const wpq_features_t *f);
typedef void (*wpq_shm_event_fn)(void *user, const wpq_event_t *ev);

typedef struct {
    wpq_state_t *core;          /* caller-owned analysis core */
    uint64_t cursor;            /* ring read cursor handed to read_fn */
    uint64_t frames_ok;         /* frames decoded and accepted by wpq_push */
    uint64_t rejected_magic;
    uint64_t rejected_version;
    uint64_t rejected_crc;
    uint64_t rejected_quality;
    uint64_t rejected_nonfinite;
    uint64_t ring_dropped;      /* sum of dropped counts from read_fn */
    uint64_t windows;           /* completed WPQ_PUSH_WINDOW results */
    uint64_t windows_invalid;   /* subset with features.valid == false */
    uint64_t events;            /* completed WPQ_PUSH_EVENT results */
    wpq_shm_window_fn on_window;
    wpq_shm_event_fn on_event;
    void *user;
} wpq_shm_consumer_t;

/* Initialise a consumer: cursor/frames_ok/counters zeroed, callbacks attached
 * (either callback may be NULL). */
void wpq_shm_consumer_init(wpq_shm_consumer_t *consumer, wpq_state_t *core,
                           wpq_shm_window_fn on_window,
                           wpq_shm_event_fn on_event, void *user);

/* Pump up to max_frames slots from the ring into the analysis core.
 * max_frames == 0 performs no read and returns 0 (bounded backpressure).
 * Returns the number of frames successfully fed to the core this call, or -1
 * on invalid arguments (NULL consumer/core/read_fn).  A rejected frame is
 * counted by reason and the pump continues with the next slot without
 * blocking; frames skipped by ring overwrite are added to ring_dropped.
 * wpq_push() results are dispatched: WINDOW increments windows (and
 * windows_invalid when features.valid is false) then calls on_window; EVENT
 * increments events then calls on_event.  features/event live on the stack. */
int wpq_shm_pump(wpq_shm_consumer_t *consumer, wpq_shm_read_fn read_fn,
                 void *ctx, uint32_t max_frames);

/* Smallest power-of-two slot count covering `ms` milliseconds at 12800 SPS,
 * clamped to [64, 65536].  Capacity accounting (shmring layout v4: 64-byte
 * header + 64-byte slot + 8-byte seqlock + 2 x 8-byte skip range = 88 B/slot):
 *   4096 slots  = 320 ms  = 360,512 B (~352 KiB, ~360 KB decimal)
 *   16384 slots = 1280 ms = 1,441,856 B (~1.38 MiB)
 *   sizeof(ShmRingHeader) 64 + 88 * slots, before 4 KiB page rounding. */
uint32_t wpq_shm_slots_for_ms(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* WAVEFORM_SHM_H */
