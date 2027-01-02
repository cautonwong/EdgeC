/* waveform-pq shared-memory hot-path framing and consumer pump.
 * See waveform_shm.h for the frame layout and trust-boundary contract. */
#include "waveform_shm.h"

#include <math.h>
#include <string.h>

/* IEEE 802.3 CRC32 (reflected, poly 0xEDB88320), static const table. */
static const uint32_t kWpqShmCrcTable[256] = {
    0x00000000u, 0x77073096u, 0xee0e612cu, 0x990951bau, 0x076dc419u, 0x706af48fu, 0xe963a535u, 0x9e6495a3u,
    0x0edb8832u, 0x79dcb8a4u, 0xe0d5e91eu, 0x97d2d988u, 0x09b64c2bu, 0x7eb17cbdu, 0xe7b82d07u, 0x90bf1d91u,
    0x1db71064u, 0x6ab020f2u, 0xf3b97148u, 0x84be41deu, 0x1adad47du, 0x6ddde4ebu, 0xf4d4b551u, 0x83d385c7u,
    0x136c9856u, 0x646ba8c0u, 0xfd62f97au, 0x8a65c9ecu, 0x14015c4fu, 0x63066cd9u, 0xfa0f3d63u, 0x8d080df5u,
    0x3b6e20c8u, 0x4c69105eu, 0xd56041e4u, 0xa2677172u, 0x3c03e4d1u, 0x4b04d447u, 0xd20d85fdu, 0xa50ab56bu,
    0x35b5a8fau, 0x42b2986cu, 0xdbbbc9d6u, 0xacbcf940u, 0x32d86ce3u, 0x45df5c75u, 0xdcd60dcfu, 0xabd13d59u,
    0x26d930acu, 0x51de003au, 0xc8d75180u, 0xbfd06116u, 0x21b4f4b5u, 0x56b3c423u, 0xcfba9599u, 0xb8bda50fu,
    0x2802b89eu, 0x5f058808u, 0xc60cd9b2u, 0xb10be924u, 0x2f6f7c87u, 0x58684c11u, 0xc1611dabu, 0xb6662d3du,
    0x76dc4190u, 0x01db7106u, 0x98d220bcu, 0xefd5102au, 0x71b18589u, 0x06b6b51fu, 0x9fbfe4a5u, 0xe8b8d433u,
    0x7807c9a2u, 0x0f00f934u, 0x9609a88eu, 0xe10e9818u, 0x7f6a0dbbu, 0x086d3d2du, 0x91646c97u, 0xe6635c01u,
    0x6b6b51f4u, 0x1c6c6162u, 0x856530d8u, 0xf262004eu, 0x6c0695edu, 0x1b01a57bu, 0x8208f4c1u, 0xf50fc457u,
    0x65b0d9c6u, 0x12b7e950u, 0x8bbeb8eau, 0xfcb9887cu, 0x62dd1ddfu, 0x15da2d49u, 0x8cd37cf3u, 0xfbd44c65u,
    0x4db26158u, 0x3ab551ceu, 0xa3bc0074u, 0xd4bb30e2u, 0x4adfa541u, 0x3dd895d7u, 0xa4d1c46du, 0xd3d6f4fbu,
    0x4369e96au, 0x346ed9fcu, 0xad678846u, 0xda60b8d0u, 0x44042d73u, 0x33031de5u, 0xaa0a4c5fu, 0xdd0d7cc9u,
    0x5005713cu, 0x270241aau, 0xbe0b1010u, 0xc90c2086u, 0x5768b525u, 0x206f85b3u, 0xb966d409u, 0xce61e49fu,
    0x5edef90eu, 0x29d9c998u, 0xb0d09822u, 0xc7d7a8b4u, 0x59b33d17u, 0x2eb40d81u, 0xb7bd5c3bu, 0xc0ba6cadu,
    0xedb88320u, 0x9abfb3b6u, 0x03b6e20cu, 0x74b1d29au, 0xead54739u, 0x9dd277afu, 0x04db2615u, 0x73dc1683u,
    0xe3630b12u, 0x94643b84u, 0x0d6d6a3eu, 0x7a6a5aa8u, 0xe40ecf0bu, 0x9309ff9du, 0x0a00ae27u, 0x7d079eb1u,
    0xf00f9344u, 0x8708a3d2u, 0x1e01f268u, 0x6906c2feu, 0xf762575du, 0x806567cbu, 0x196c3671u, 0x6e6b06e7u,
    0xfed41b76u, 0x89d32be0u, 0x10da7a5au, 0x67dd4accu, 0xf9b9df6fu, 0x8ebeeff9u, 0x17b7be43u, 0x60b08ed5u,
    0xd6d6a3e8u, 0xa1d1937eu, 0x38d8c2c4u, 0x4fdff252u, 0xd1bb67f1u, 0xa6bc5767u, 0x3fb506ddu, 0x48b2364bu,
    0xd80d2bdau, 0xaf0a1b4cu, 0x36034af6u, 0x41047a60u, 0xdf60efc3u, 0xa867df55u, 0x316e8eefu, 0x4669be79u,
    0xcb61b38cu, 0xbc66831au, 0x256fd2a0u, 0x5268e236u, 0xcc0c7795u, 0xbb0b4703u, 0x220216b9u, 0x5505262fu,
    0xc5ba3bbeu, 0xb2bd0b28u, 0x2bb45a92u, 0x5cb36a04u, 0xc2d7ffa7u, 0xb5d0cf31u, 0x2cd99e8bu, 0x5bdeae1du,
    0x9b64c2b0u, 0xec63f226u, 0x756aa39cu, 0x026d930au, 0x9c0906a9u, 0xeb0e363fu, 0x72076785u, 0x05005713u,
    0x95bf4a82u, 0xe2b87a14u, 0x7bb12baeu, 0x0cb61b38u, 0x92d28e9bu, 0xe5d5be0du, 0x7cdcefb7u, 0x0bdbdf21u,
    0x86d3d2d4u, 0xf1d4e242u, 0x68ddb3f8u, 0x1fda836eu, 0x81be16cdu, 0xf6b9265bu, 0x6fb077e1u, 0x18b74777u,
    0x88085ae6u, 0xff0f6a70u, 0x66063bcau, 0x11010b5cu, 0x8f659effu, 0xf862ae69u, 0x616bffd3u, 0x166ccf45u,
    0xa00ae278u, 0xd70dd2eeu, 0x4e048354u, 0x3903b3c2u, 0xa7672661u, 0xd06016f7u, 0x4969474du, 0x3e6e77dbu,
    0xaed16a4au, 0xd9d65adcu, 0x40df0b66u, 0x37d83bf0u, 0xa9bcae53u, 0xdebb9ec5u, 0x47b2cf7fu, 0x30b5ffe9u,
    0xbdbdf21cu, 0xcabac28au, 0x53b39330u, 0x24b4a3a6u, 0xbad03605u, 0xcdd70693u, 0x54de5729u, 0x23d967bfu,
    0xb3667a2eu, 0xc4614ab8u, 0x5d681b02u, 0x2a6f2b94u, 0xb40bbe37u, 0xc30c8ea1u, 0x5a05df1bu, 0x2d02ef8du,
};

static uint32_t crc_feed(uint32_t crc, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc = kWpqShmCrcTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

/* Integer fields are serialised little-endian field by field.  The layout is
 * same-host shared memory (native little-endian); cross-machine is out of
 * scope for layout v1. */
static uint32_t crc_feed_u16le(uint32_t crc, uint16_t v) {
    uint8_t b[2] = {(uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu)};
    return crc_feed(crc, b, sizeof(b));
}

static uint32_t crc_feed_u32le(uint32_t crc, uint32_t v) {
    uint8_t b[4] = {(uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu),
                    (uint8_t)((v >> 16) & 0xFFu), (uint8_t)((v >> 24) & 0xFFu)};
    return crc_feed(crc, b, sizeof(b));
}

static uint32_t crc_feed_u64le(uint32_t crc, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) {
        b[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
    }
    return crc_feed(crc, b, sizeof(b));
}

uint32_t wpq_shm_frame_crc(const stream_event_t *ev) {
    if (!ev) return 0;
    const uint8_t *raw = (const uint8_t *)ev;
    uint64_t seq = 0;
    memcpy(&seq, raw + WPQ_SHM_SEQ_OFFSET, sizeof(seq));
    uint32_t crc = 0xFFFFFFFFu;
    crc = crc_feed_u32le(crc, ev->tag_id);
    crc = crc_feed_u16le(crc, ev->type);
    crc = crc_feed_u16le(crc, ev->state);
    crc = crc_feed_u64le(crc, ev->ts);
    crc = crc_feed_u32le(crc, ev->device_id);
    crc = crc_feed(crc, &ev->quality, 1u);
    crc = crc_feed_u64le(crc, seq);
    crc = crc_feed(crc, raw + WPQ_SHM_SAMPLES_OFFSET, WPQ_SHM_SAMPLES_BYTES);
    return crc ^ 0xFFFFFFFFu;
}

int wpq_shm_encode(stream_event_t *out, uint64_t seq, uint64_t ts_ns,
                   uint32_t device_id, uint8_t quality,
                   const float samples[WPQ_CHANNELS]) {
    if (!out || !samples) return -1;
    if (quality > WPQ_SHM_QUALITY_UNCERTAIN) return -1;
    for (int ch = 0; ch < WPQ_CHANNELS; ch++) {
        if (!isfinite((double)samples[ch])) return -1;
    }
    memset(out, 0, sizeof(*out));
    uint8_t *raw = (uint8_t *)out;
    out->ts = ts_ns;
    out->tag_id = WPQ_SHM_TAG_ID;
    out->device_id = device_id;
    out->type = PIPEMSG_TYPE_BATCH;
    out->state = WPQ_SHM_LAYOUT_VERSION;
    out->quality = quality;
    memcpy(raw + WPQ_SHM_SEQ_OFFSET, &seq, sizeof(seq));
    memcpy(raw + WPQ_SHM_SAMPLES_OFFSET, samples, WPQ_SHM_SAMPLES_BYTES);
    out->drop_reason = wpq_shm_frame_crc(out);
    return 0;
}

int wpq_shm_decode(const stream_event_t *ev, uint64_t *seq, uint64_t *ts_ns,
                   uint32_t *device_id, float samples[WPQ_CHANNELS]) {
    if (!ev || ev->tag_id != WPQ_SHM_TAG_ID) return WPQ_SHM_ERR_MAGIC;
    if (ev->type != PIPEMSG_TYPE_BATCH ||
        ev->state != WPQ_SHM_LAYOUT_VERSION) {
        return WPQ_SHM_ERR_VERSION;
    }
    if (ev->drop_reason != wpq_shm_frame_crc(ev)) return WPQ_SHM_ERR_CRC;
    if (ev->quality != WPQ_SHM_QUALITY_GOOD) return WPQ_SHM_ERR_QUALITY;

    const uint8_t *raw = (const uint8_t *)ev;
    uint64_t local_seq = 0;
    float local_samples[WPQ_CHANNELS];
    memcpy(&local_seq, raw + WPQ_SHM_SEQ_OFFSET, sizeof(local_seq));
    memcpy(local_samples, raw + WPQ_SHM_SAMPLES_OFFSET,
           WPQ_SHM_SAMPLES_BYTES);
    for (int ch = 0; ch < WPQ_CHANNELS; ch++) {
        if (!isfinite((double)local_samples[ch])) {
            return WPQ_SHM_ERR_NONFINITE;
        }
    }
    if (seq) *seq = local_seq;
    if (ts_ns) *ts_ns = ev->ts;
    if (device_id) *device_id = ev->device_id;
    if (samples) memcpy(samples, local_samples, sizeof(local_samples));
    return WPQ_SHM_OK;
}

void wpq_shm_consumer_init(wpq_shm_consumer_t *consumer, wpq_state_t *core,
                           wpq_shm_window_fn on_window,
                           wpq_shm_event_fn on_event, void *user) {
    if (!consumer) return;
    memset(consumer, 0, sizeof(*consumer));
    consumer->core = core;
    consumer->on_window = on_window;
    consumer->on_event = on_event;
    consumer->user = user;
    consumer->on_window_meta = NULL;
    consumer->on_event_meta = NULL;
}

void wpq_shm_consumer_set_meta_callbacks(
    wpq_shm_consumer_t *consumer, wpq_shm_window_meta_fn on_window_meta,
    wpq_shm_event_meta_fn on_event_meta) {
    if (!consumer) return;
    consumer->on_window_meta = on_window_meta;
    consumer->on_event_meta = on_event_meta;
}

int wpq_shm_consumer_last_frame(const wpq_shm_consumer_t *consumer,
                                wpq_shm_frame_meta_t *out) {
    if (!consumer || !out || !consumer->have_last_frame) return -1;
    *out = consumer->last_frame;
    return 0;
}

int wpq_shm_consumer_capture_trigger(const wpq_shm_consumer_t *consumer,
                                     wpq_shm_frame_meta_t *out) {
    if (!consumer || !out || !consumer->have_capture_trigger) return -1;
    *out = consumer->capture_trigger;
    return 0;
}

int wpq_shm_pump(wpq_shm_consumer_t *consumer, wpq_shm_read_fn read_fn,
                 void *ctx, uint32_t max_frames) {
    if (!consumer || !consumer->core || !read_fn) return -1;
    if (max_frames == 0) return 0;
    int fed = 0;
    for (uint32_t i = 0; i < max_frames; i++) {
        stream_event_t ev;
        int rc = read_fn(ctx, &consumer->cursor, &ev);
        if (rc < 0) break;
        consumer->ring_dropped += (uint64_t)rc;

        uint64_t seq = 0;
        uint64_t ts_ns = 0;
        uint32_t device_id = 0;
        float samples[WPQ_CHANNELS];
        int err = wpq_shm_decode(&ev, &seq, &ts_ns, &device_id, samples);
        if (err != WPQ_SHM_OK) {
            switch (err) {
            case WPQ_SHM_ERR_MAGIC: consumer->rejected_magic++; break;
            case WPQ_SHM_ERR_VERSION: consumer->rejected_version++; break;
            case WPQ_SHM_ERR_CRC: consumer->rejected_crc++; break;
            case WPQ_SHM_ERR_QUALITY: consumer->rejected_quality++; break;
            case WPQ_SHM_ERR_NONFINITE: consumer->rejected_nonfinite++; break;
            default: break;
            }
            continue;
        }
        /* Consistency gates after decode, before the core: device binding
         * first, then strict ts monotonicity.  Rejected frames never enter
         * the core and never touch meta state or callbacks. */
        if (consumer->have_bound_device &&
            device_id != consumer->bound_device_id) {
            consumer->rejected_device_mismatch++;
            continue;
        }
        if (consumer->have_last_frame &&
            ts_ns <= consumer->last_frame.ts_ns) {
            consumer->rejected_ts_rollback++;
            continue;
        }

        /* wpq_push() fills features only on WPQ_PUSH_WINDOW (analyze_window
         * zeroes it) and event only on WPQ_PUSH_EVENT; zeroing the ~4 KiB
         * features struct on every frame would dominate the hot path. */
        wpq_features_t features;
        wpq_event_t event;
        uint64_t pre_frame_count = consumer->core->frame_count;
        int flags = wpq_push(consumer->core, seq, samples, &features, &event);
        if (flags == WPQ_PUSH_REJECTED) {
            /* Defensive: decode already rejects non-finite samples. */
            consumer->rejected_nonfinite++;
            continue;
        }
        fed++;
        consumer->frames_ok++;
        if (!consumer->have_bound_device) {
            consumer->bound_device_id = device_id;
            consumer->have_bound_device = 1;
        }
        wpq_shm_frame_meta_t meta;
        meta.seq = seq;
        meta.ts_ns = ts_ns;
        meta.device_id = device_id;
        consumer->last_frame = meta;
        consumer->have_last_frame = 1;
        /* Capture trigger is committed only when the core accepted the frame
         * and armed a capture at this exact accepted-frame index/seq.  The
         * index check prevents a duplicate-seq later frame from overwriting
         * the recorded trigger meta. */
        if (consumer->core->capture_armed &&
            consumer->core->capture_trigger_seq == seq &&
            consumer->core->capture_trigger_index == pre_frame_count) {
            consumer->capture_trigger = meta;
            consumer->have_capture_trigger = 1;
        }
        if (flags & WPQ_PUSH_WINDOW) {
            consumer->windows++;
            if (!features.valid) consumer->windows_invalid++;
            if (consumer->on_window) {
                consumer->on_window(consumer->user, &features);
            }
            if (consumer->on_window_meta) {
                consumer->on_window_meta(consumer->user, &features, &meta);
            }
        }
        if (flags & WPQ_PUSH_EVENT) {
            consumer->events++;
            if (consumer->on_event) {
                consumer->on_event(consumer->user, &event);
            }
            if (consumer->on_event_meta) {
                consumer->on_event_meta(consumer->user, &event, &meta);
            }
        }
    }
    return fed;
}

uint32_t wpq_shm_slots_for_ms(uint32_t ms) {
    /* ceil(ms * 12800 / 1000) frames, rounded up to a power of two. */
    uint64_t frames = ((uint64_t)ms * 12800u + 999u) / 1000u;
    if (frames <= 64u) return 64u;
    if (frames >= 65536u) return 65536u;
    uint32_t slots = 64u;
    while ((uint64_t)slots < frames) slots <<= 1;
    return slots;
}
