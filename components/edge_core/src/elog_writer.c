#include "elog_writer.h"

#include <string.h>

const uint8_t elog_sync_magic[ELOG_SYNC_SIZE] = {0x2F, 0x73, 0x13, 0x20,
                                                 0x25, 0x0C, 0xBB, 0x12};

#define ELOG_DROP_REASON_OVERSIZE 1u
#define ELOG_DROP_REASON_SINK 2u
#define ELOG_DROP_REASON_QUOTA 3u

struct elog_writer_s {
    elog_writer_config_t cfg;
    elog_rate_t rate;
    uint32_t active; /**< 0 = buf_a, 1 = buf_b */
    size_t len[2];
    size_t sealed_len;
    uint32_t sealed_idx;
    bool pending; /**< sealed snapshot waiting for quota */
    uint64_t buffer_start_ns;
    uint64_t records_in_active;
    uint64_t swap_count;
    uint64_t dropped_records;
    uint32_t drop_pending_ms;
    uint8_t drop_pending_reason;
    bool drop_pending;
};

static uint8_t *buf_of(elog_writer_t *w, uint32_t idx) {
    return idx == 0u ? w->cfg.buf_a : w->cfg.buf_b;
}

static void put_u16le(uint8_t *dst, uint16_t value) {
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void put_u64le(uint8_t *dst, uint64_t value) {
    for (int i = 0; i < 8; i++) {
        dst[i] = (uint8_t)((value >> (8 * i)) & 0xFFu);
    }
}

static uint16_t get_u16le(const uint8_t *src) {
    return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

static uint64_t get_u64le(const uint8_t *src) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; i--) {
        value = (value << 8) | (uint64_t)src[i];
    }
    return value;
}

/* Append raw record bytes to the active buffer; caller checked the fit. */
static void append_raw(elog_writer_t *w, uint8_t type, const void *payload, uint16_t len) {
    uint8_t *dst = buf_of(w, w->active) + w->len[w->active];
    put_u16le(dst, len);
    dst[2] = type;
    if (len > 0u) {
        memcpy(dst + ELOG_RECORD_HEADER_SIZE, payload, len);
    }
    w->len[w->active] += ELOG_RECORD_HEADER_SIZE + (size_t)len;
    w->records_in_active++;
}

static void start_buffer(elog_writer_t *w, uint64_t now_ns, bool with_header) {
    w->len[w->active] = 0;
    w->records_in_active = 0;
    w->buffer_start_ns = now_ns;
    if (with_header) {
        uint8_t *dst = buf_of(w, w->active);
        memcpy(dst, ELOG_MAGIC, 7u);
        dst[7] = (uint8_t)ELOG_VERSION;
        put_u64le(dst + 8, w->cfg.start_ts_ns);
        w->len[w->active] = ELOG_HEADER_SIZE;
    }
    append_raw(w, (uint8_t)ELOG_REC_SYNC, elog_sync_magic, (uint16_t)ELOG_SYNC_SIZE);
}

size_t elog_writer_storage_size(void) {
    return sizeof(elog_writer_t);
}

elog_writer_t *elog_writer_init_in(void *storage, size_t storage_size,
                                   const elog_writer_config_t *cfg) {
    if (!storage || storage_size < sizeof(elog_writer_t) || !cfg || !cfg->buf_a || !cfg->buf_b ||
        cfg->buf_a == cfg->buf_b) {
        return NULL;
    }
    /* A buffer must hold header + sync + at least one 'D' record. */
    if (cfg->buf_cap < ELOG_HEADER_SIZE + 2u * (ELOG_RECORD_HEADER_SIZE + ELOG_SYNC_SIZE) +
                           sizeof(stream_event_t)) {
        return NULL;
    }
    elog_writer_t *w = (elog_writer_t *)storage;
    memset(w, 0, sizeof(*w));
    w->cfg = *cfg;
    elog_rate_init(&w->rate, cfg->link_rate_bps);
    w->active = 0;
    start_buffer(w, cfg->start_ts_ns, true);
    return w;
}

void elog_rate_init(elog_rate_t *rate, uint64_t link_rate_bps) {
    if (!rate) {
        return;
    }
    memset(rate, 0, sizeof(*rate));
    rate->quota_bps = link_rate_bps * ELOG_LINK_QUOTA_PERCENT / 100u;
    rate->tokens = (int64_t)rate->quota_bps; /* one second of burst */
}

bool elog_rate_allow(elog_rate_t *rate, uint64_t bytes, uint64_t now_ns) {
    if (!rate || rate->quota_bps == 0u) {
        return true;
    }
    if (!rate->started) {
        rate->started = true;
        rate->last_ns = now_ns;
    } else if (now_ns > rate->last_ns) {
        /* Split elapsed into sec/rem and saturate: elapsed_ns * quota_bps
         * overflows uint64 after ~263 s idle at a 70 MB/s quota, which
         * would wrap the refill to a small (or zero) value. The bucket
         * caps at one second of quota, so any refill past the deficit
         * is clamped away. */
        uint64_t elapsed_ns = now_ns - rate->last_ns;
        uint64_t sec = elapsed_ns / 1000000000ULL;
        uint64_t rem = elapsed_ns % 1000000000ULL;
        uint64_t refill =
            sec > UINT64_MAX / rate->quota_bps ? UINT64_MAX : sec * rate->quota_bps;
        /* rem < 1e9: rem * (quota / 1e9) + rem * (quota % 1e9) / 1e9
         * cannot overflow (each term < 2^64), unlike rem * quota. */
        uint64_t rem_refill = rem * (rate->quota_bps / 1000000000ULL) +
                              rem * (rate->quota_bps % 1000000000ULL) / 1000000000ULL;
        refill = refill > UINT64_MAX - rem_refill ? UINT64_MAX : refill + rem_refill;
        if (rate->tokens < (int64_t)rate->quota_bps) {
            uint64_t deficit =
                rate->tokens >= 0
                    ? rate->quota_bps - (uint64_t)rate->tokens
                    : rate->quota_bps + (uint64_t)(-(rate->tokens + 1)) + 1u;
            if (refill >= deficit) {
                rate->tokens = (int64_t)rate->quota_bps;
            } else if (rate->tokens >= 0) {
                rate->tokens += (int64_t)refill;
            } else {
                uint64_t debt = (uint64_t)(-(rate->tokens + 1)) + 1u;
                rate->tokens = refill >= debt ? (int64_t)(refill - debt)
                                              : -(int64_t)(debt - refill);
            }
        }
        rate->last_ns = now_ns;
    }
    if (bytes <= rate->quota_bps) {
        if (rate->tokens < (int64_t)bytes) {
            return false;
        }
    } else if (rate->tokens < 0) {
        /* A single chunk larger than one second of quota may go into debt
         * once; further chunks wait until the debt is repaid. */
        return false;
    }
    rate->tokens -= (int64_t)bytes;
    return true;
}

/* 0 sent/none, 1 quota-deferred (snapshot stays pending), -2 sink
 * failure (snapshot dropped and accounted). Callers must not conflate
 * 1 and -2: only 1 leaves a pending snapshot behind. */
static int flush_sealed(elog_writer_t *w, uint64_t now_ns) {
    if (!w->pending) {
        return 0;
    }
    if (!elog_rate_allow(&w->rate, (uint64_t)w->sealed_len, now_ns)) {
        return 1;
    }
    if (w->cfg.sink.write &&
        w->cfg.sink.write(w->cfg.sink.ctx, buf_of(w, w->sealed_idx), w->sealed_len) != 0) {
        w->pending = false;
        w->dropped_records++;
        elog_note_drop(w, 0u, (uint8_t)ELOG_DROP_REASON_SINK);
        return -2;
    }
    w->pending = false;
    return 0;
}

int elog_flush_pending(elog_writer_t *w, uint64_t now_ns) {
    if (!w) {
        return -1;
    }
    /* Public contract: -2 covers both still-over-quota and sink failure. */
    return flush_sealed(w, now_ns) == 0 ? 0 : -2;
}

/* Seal the active buffer as a snapshot and switch to the other buffer.
 * 0 = sealed and sent; 1 = sealed but quota-deferred (the other buffer
 * is active and writable); -2 = failure: either the sink rejected the
 * sealed snapshot, or a previous snapshot is still pending and sealing
 * another would overwrite it (active buffer unchanged, not writable
 * past its bound). -2 must be reported, never swallowed. */
static int swap_buffers(elog_writer_t *w, uint64_t now_ns) {
    if (w->pending) {
        int flush_rc = flush_sealed(w, now_ns);
        if (flush_rc != 0) {
            if (flush_rc == 1) {
                elog_note_drop(w, 0u, (uint8_t)ELOG_DROP_REASON_QUOTA);
            }
            return -2;
        }
    }
    w->sealed_idx = w->active;
    w->sealed_len = w->len[w->active];
    w->pending = true;
    w->active = 1u - w->active;
    w->swap_count++;
    start_buffer(w, now_ns, false);
    return flush_sealed(w, now_ns);
}

int elog_snapshot(elog_writer_t *w, uint64_t now_ns) {
    if (!w) {
        return -1;
    }
    int rc = swap_buffers(w, now_ns);
    return rc == 1 ? 0 : rc; /* sealed-pending is a successful snapshot */
}

void elog_note_drop(elog_writer_t *w, uint16_t dropped_ms, uint8_t drop_reason) {
    if (!w) {
        return;
    }
    w->drop_pending = true;
    w->drop_pending_ms += dropped_ms;
    if (w->drop_pending_ms > 0xFFFFu) {
        w->drop_pending_ms = 0xFFFFu;
    }
    w->drop_pending_reason = drop_reason;
}

int elog_write_record(elog_writer_t *w, uint8_t type, const void *payload, uint16_t len,
                      uint64_t now_ns) {
    if (!w || (len > 0u && !payload)) {
        return -1;
    }
    size_t rec_size = ELOG_RECORD_HEADER_SIZE + (size_t)len;
    size_t empty_len = ELOG_RECORD_HEADER_SIZE + ELOG_SYNC_SIZE;
    if (rec_size + empty_len > w->cfg.buf_cap) {
        w->dropped_records++;
        elog_note_drop(w, 0u, (uint8_t)ELOG_DROP_REASON_OVERSIZE);
        return -1;
    }
    bool age_expired = w->cfg.max_age_ns > 0u && w->records_in_active > 1u &&
                       now_ns > w->buffer_start_ns &&
                       now_ns - w->buffer_start_ns > w->cfg.max_age_ns;
    if (age_expired || w->len[w->active] + rec_size > w->cfg.buf_cap) {
        /* 1 = sealed snapshot quota-deferred: the new buffer is writable,
         * so this record is stored normally. -2 = sink failure (or the
         * previous snapshot still blocks sealing): report it as-is and
         * count this record as dropped instead of pretending success. */
        if (swap_buffers(w, now_ns) == -2) {
            w->dropped_records++;
            return -2;
        }
    }
    if (w->drop_pending) {
        uint8_t drop_payload[3];
        put_u16le(drop_payload, (uint16_t)w->drop_pending_ms);
        drop_payload[2] = w->drop_pending_reason;
        if (w->len[w->active] + sizeof(drop_payload) + ELOG_RECORD_HEADER_SIZE + rec_size <=
            w->cfg.buf_cap) {
            append_raw(w, (uint8_t)ELOG_REC_DROPOUT, drop_payload,
                       (uint16_t)sizeof(drop_payload));
            w->drop_pending = false;
            w->drop_pending_ms = 0;
        }
    }
    append_raw(w, type, payload, len);
    return 0;
}

int elog_write_event(elog_writer_t *w, const stream_event_t *event, uint64_t now_ns) {
    if (!event) {
        return -1;
    }
    return elog_write_record(w, (uint8_t)ELOG_REC_DATA, event,
                             (uint16_t)sizeof(stream_event_t), now_ns);
}

uint64_t elog_writer_swap_count(const elog_writer_t *w) {
    return w ? w->swap_count : 0u;
}

uint64_t elog_writer_dropped_records(const elog_writer_t *w) {
    return w ? w->dropped_records : 0u;
}

bool elog_writer_has_pending(const elog_writer_t *w) {
    return w && w->pending;
}

/* --- Replay reader --- */

int elog_replay_init(elog_replay_t *replay, const uint8_t *buf, size_t len) {
    if (!replay || !buf || len < ELOG_HEADER_SIZE) {
        return -1;
    }
    memset(replay, 0, sizeof(*replay));
    if (memcmp(buf, ELOG_MAGIC, 7u) != 0 || buf[7] != (uint8_t)ELOG_VERSION) {
        return -1;
    }
    replay->buf = buf;
    replay->len = len;
    replay->pos = ELOG_HEADER_SIZE;
    replay->start_ts_ns = get_u64le(buf + 8);
    replay->header_ok = true;
    return 0;
}

static bool is_sync_at(const elog_replay_t *replay, size_t pos) {
    if (pos + ELOG_RECORD_HEADER_SIZE + ELOG_SYNC_SIZE > replay->len) {
        return false;
    }
    return get_u16le(replay->buf + pos) == (uint16_t)ELOG_SYNC_SIZE &&
           replay->buf[pos + 2] == (uint8_t)ELOG_REC_SYNC &&
           memcmp(replay->buf + pos + ELOG_RECORD_HEADER_SIZE, elog_sync_magic,
                  ELOG_SYNC_SIZE) == 0;
}

static bool known_type(uint8_t type) {
    return type == (uint8_t)ELOG_REC_FORMAT || type == (uint8_t)ELOG_REC_PARAMS ||
           type == (uint8_t)ELOG_REC_DATA || type == (uint8_t)ELOG_REC_DROPOUT ||
           type == (uint8_t)ELOG_REC_SYNC;
}

int elog_replay_next(elog_replay_t *replay, elog_record_t *out) {
    if (!replay || !out || !replay->header_ok) {
        return -1;
    }
    while (replay->pos < replay->len) {
        size_t pos = replay->pos;
        if (pos + ELOG_RECORD_HEADER_SIZE > replay->len) {
            break; /* truncated record header at the tail */
        }
        uint16_t len = get_u16le(replay->buf + pos);
        uint8_t type = replay->buf[pos + 2];
        bool plausible = known_type(type) &&
                         pos + ELOG_RECORD_HEADER_SIZE + (size_t)len <= replay->len &&
                         (type != (uint8_t)ELOG_REC_SYNC || is_sync_at(replay, pos)) &&
                         (type != (uint8_t)ELOG_REC_DATA ||
                          len == (uint16_t)sizeof(stream_event_t)) &&
                         (type != (uint8_t)ELOG_REC_DROPOUT || len == 3u);
        if (!plausible) {
            /* Truncation/corruption: resynchronise at the next complete
             * 'S' record and resume after it. */
            size_t scan = pos + 1u;
            while (scan < replay->len && !is_sync_at(replay, scan)) {
                scan++;
            }
            if (scan >= replay->len) {
                replay->recovered_bytes += (uint64_t)(replay->len - pos);
                replay->pos = replay->len;
                return -1;
            }
            replay->recovered_bytes +=
                (uint64_t)(scan + ELOG_RECORD_HEADER_SIZE + ELOG_SYNC_SIZE - pos);
            replay->pos = scan + ELOG_RECORD_HEADER_SIZE + ELOG_SYNC_SIZE;
            continue;
        }
        out->type = type;
        out->payload = replay->buf + pos + ELOG_RECORD_HEADER_SIZE;
        out->len = len;
        out->offset = pos;
        replay->pos = pos + ELOG_RECORD_HEADER_SIZE + (size_t)len;
        replay->records_read++;
        return 1;
    }
    return replay->pos >= replay->len ? 0 : -1;
}

static uint64_t virtual_mono_ns(void *ctx) {
    return ((elog_virtual_clock_t *)ctx)->now_ns;
}

static uint64_t virtual_wall_ms(void *ctx) {
    return ((elog_virtual_clock_t *)ctx)->now_ns / 1000000ULL;
}

edge_clock_port_t elog_virtual_clock_port(elog_virtual_clock_t *clock) {
    edge_clock_port_t port = {.ctx = clock, .mono_ns = virtual_mono_ns,
                              .wall_ms = virtual_wall_ms};
    return port;
}
