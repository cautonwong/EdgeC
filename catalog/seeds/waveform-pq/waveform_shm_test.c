/* waveform-pq shared-memory hot-path standalone test (gcc-run, no cmocka).
 *
 * Exercises the framing codec, CRC tamper checks, consumer pump semantics and
 * backpressure against a fake ring that mirrors shm_ring_read(): oldest slots
 * are overwritten, read returns >= 0 skipped count or -1 when empty.  The real
 * shmring + cross-process path lives in tests/test_waveform_shm_hotpath.c.
 *
 * Conventions match waveform_pq_test.c: balanced 50 Hz 220 V / 5 A, Va carries
 * a 5th harmonic at 10%, THD% = 100 * sqrt(sum mag_h^2) / mag_1.
 */
#define _POSIX_C_SOURCE 199309L

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "waveform_shm.h"

#define TEST_PI 3.14159265358979323846
#define TEST_SQRT2 1.41421356237309504880
#define FAKE_MAX_SLOTS 4096

static int g_failures;

static void expect_true(const char *name, int ok) {
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        g_failures++;
    }
}

static void expect_near(const char *name, double got, double want, double tol) {
    if (!(fabs(got - want) <= tol)) {
        fprintf(stderr, "FAIL %s: got %.6f want %.6f tol %.6f\n", name, got,
                want, tol);
        g_failures++;
    }
}

static void expect_rel(const char *name, double got, double want, double rel) {
    double tol = fabs(want) * rel;
    if (tol < 1e-9) tol = 1e-9;
    if (!(fabs(got - want) <= tol)) {
        fprintf(stderr, "FAIL %s: got %.6f want %.6f (%.3f%% tol)\n", name,
                got, want, rel * 100.0);
        g_failures++;
    }
}

/* ---------------------------------------------------------------------- */
/* fake ring: mirrors shm_ring_read semantics (overwrite oldest, drop)     */
/* ---------------------------------------------------------------------- */

typedef struct {
    stream_event_t slots[FAKE_MAX_SLOTS];
    uint32_t capacity;
    uint64_t written;
} fake_ring_t;

static fake_ring_t g_ring;
static wpq_state_t g_state;

static void fake_ring_init(fake_ring_t *ring, uint32_t capacity) {
    memset(ring, 0, sizeof(*ring));
    ring->capacity = capacity;
}

static void fake_ring_write(fake_ring_t *ring, const stream_event_t *ev) {
    ring->slots[ring->written % ring->capacity] = *ev;
    ring->written++;
}

static int fake_ring_read(void *ctx, uint64_t *cursor, stream_event_t *out) {
    fake_ring_t *ring = (fake_ring_t *)ctx;
    if (!ring || !cursor || !out) return -1;
    if (*cursor >= ring->written) return -1;
    uint64_t unread = ring->written - *cursor;
    int dropped = 0;
    if (unread > ring->capacity) {
        uint64_t skip = unread - ring->capacity;
        if (skip > 0x7FFFFFFFu) skip = 0x7FFFFFFFu;
        dropped = (int)skip;
        *cursor += skip;
    }
    *out = ring->slots[*cursor % ring->capacity];
    (*cursor)++;
    return dropped;
}

/* Read wrapper that also verifies every returned slot decodes and that the
 * sequence numbers arrive strictly increasing. */
typedef struct {
    fake_ring_t *ring;
    uint64_t last_seq;
    int have_last;
    int ordered;
    int decoded_ok;
} probe_ctx_t;

static int probe_read(void *ctx, uint64_t *cursor, stream_event_t *out) {
    probe_ctx_t *probe = (probe_ctx_t *)ctx;
    int rc = fake_ring_read(probe->ring, cursor, out);
    if (rc >= 0) {
        uint64_t seq = 0;
        float samples[WPQ_CHANNELS];
        if (wpq_shm_decode(out, &seq, NULL, NULL, samples) == WPQ_SHM_OK) {
            if (probe->have_last && seq <= probe->last_seq) {
                probe->ordered = 0;
            }
            probe->have_last = 1;
            probe->last_seq = seq;
        } else {
            probe->decoded_ok = 0;
        }
    }
    return rc;
}

/* ---------------------------------------------------------------------- */
/* signal generation and callbacks                                         */
/* ---------------------------------------------------------------------- */

static void gen_frame(uint64_t n, float out[WPQ_CHANNELS]) {
    double t = (double)n / 12800.0;
    double w = 2.0 * TEST_PI * 50.0 * t;
    double va = 220.0 * TEST_SQRT2 * cos(w) +
                22.0 * TEST_SQRT2 * cos(5.0 * w + 20.0 * TEST_PI / 180.0);
    out[WPQ_CH_VA] = (float)va;
    out[WPQ_CH_VB] = (float)(220.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_VC] = (float)(220.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IA] = (float)(5.0 * TEST_SQRT2 * cos(w));
    out[WPQ_CH_IB] =
        (float)(5.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IC] =
        (float)(5.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
}

static wpq_features_t g_last_window;
static wpq_event_t g_last_event;
static int g_window_calls;
static int g_event_calls;

static void on_window(void *user, const wpq_features_t *f) {
    (void)user;
    g_last_window = *f;
    g_window_calls++;
}

static void on_event(void *user, const wpq_event_t *ev) {
    (void)user;
    g_last_event = *ev;
    g_event_calls++;
}

/* Extended meta callbacks: verify old-before-meta ordering and capture meta. */
static wpq_shm_frame_meta_t g_last_window_meta;
static wpq_shm_frame_meta_t g_last_event_meta;
static int g_window_meta_calls;
static int g_event_meta_calls;
static int g_callback_order_ok;

static void on_window_meta(void *user, const wpq_features_t *f,
                           const wpq_shm_frame_meta_t *meta) {
    (void)user;
    (void)f;
    if (g_window_calls != g_window_meta_calls + 1) g_callback_order_ok = 0;
    g_last_window_meta = *meta;
    g_window_meta_calls++;
}

static void on_event_meta(void *user, const wpq_event_t *ev,
                          const wpq_shm_frame_meta_t *meta) {
    (void)user;
    (void)ev;
    if (g_event_calls != g_event_meta_calls + 1) g_callback_order_ok = 0;
    g_last_event_meta = *meta;
    g_event_meta_calls++;
}

static void reset_meta_state(void) {
    memset(&g_last_window_meta, 0, sizeof(g_last_window_meta));
    memset(&g_last_event_meta, 0, sizeof(g_last_event_meta));
    g_window_meta_calls = 0;
    g_event_meta_calls = 0;
    g_callback_order_ok = 1;
}

static void begin_test(void) {
    wpq_init(&g_state, NULL);
    memset(&g_last_window, 0, sizeof(g_last_window));
    memset(&g_last_event, 0, sizeof(g_last_event));
    g_window_calls = 0;
    g_event_calls = 0;
}

static int write_frame(fake_ring_t *ring, uint64_t seq, uint64_t sample_index,
                       uint8_t quality) {
    float samples[WPQ_CHANNELS];
    gen_frame(sample_index, samples);
    stream_event_t ev;
    if (wpq_shm_encode(&ev, seq, sample_index * 78125ULL, 7u, quality,
                       samples) != 0) {
        fprintf(stderr, "FAIL encode frame seq=%llu\n",
                (unsigned long long)seq);
        g_failures++;
        return -1;
    }
    fake_ring_write(ring, &ev);
    return 0;
}

static int write_frame_meta(fake_ring_t *ring, uint64_t seq, uint64_t ts_ns,
                            uint32_t device_id, uint64_t sample_index,
                            uint8_t quality) {
    float samples[WPQ_CHANNELS];
    gen_frame(sample_index, samples);
    stream_event_t ev;
    if (wpq_shm_encode(&ev, seq, ts_ns, device_id, quality, samples) != 0) {
        fprintf(stderr, "FAIL encode meta frame seq=%llu\n",
                (unsigned long long)seq);
        g_failures++;
        return -1;
    }
    fake_ring_write(ring, &ev);
    return 0;
}

/* ---------------------------------------------------------------------- */
/* individual checks                                                       */
/* ---------------------------------------------------------------------- */

static void test_codec_roundtrip(void) {
    printf("-- codec roundtrip --\n");
    stream_event_t ev;
    memset(&ev, 0xFF, sizeof(ev));
    float in[WPQ_CHANNELS] = {-0.0f, 1e-30f, -311.0f, 220.0f, 5.0f, 123.456f};
    const uint64_t seq_in = 0x1122334455667788ULL;
    const uint64_t ts_in = 0x0102030405060708ULL;
    const uint32_t dev_in = 0xDEADBEEFu;
    expect_true("encode ok",
                wpq_shm_encode(&ev, seq_in, ts_in, dev_in, 0u, in) == 0);
    expect_true("tag id", ev.tag_id == WPQ_SHM_TAG_ID);
    expect_true("type batch", ev.type == PIPEMSG_TYPE_BATCH);
    expect_true("state version", ev.state == WPQ_SHM_LAYOUT_VERSION);
    expect_true("quality good", ev.quality == WPQ_SHM_QUALITY_GOOD);
    expect_true("ts passthrough", ev.ts == ts_in);
    expect_true("device passthrough", ev.device_id == dev_in);
    int attr_zero = 1;
    const uint8_t *raw = (const uint8_t *)&ev;
    for (size_t i = 25; i < 32; i++) {
        if (raw[i] != 0) attr_zero = 0;
    }
    expect_true("attr zeroed", attr_zero);

    uint64_t seq_out = 0;
    uint64_t ts_out = 0;
    uint32_t dev_out = 0;
    float out[WPQ_CHANNELS];
    expect_true("decode ok",
                wpq_shm_decode(&ev, &seq_out, &ts_out, &dev_out, out) ==
                    WPQ_SHM_OK);
    expect_true("seq roundtrip", seq_out == seq_in);
    expect_true("ts roundtrip", ts_out == ts_in);
    expect_true("device roundtrip", dev_out == dev_in);
    expect_true("samples bit-exact", memcmp(in, out, sizeof(in)) == 0);
    expect_true("-0.0 sign preserved", signbit(out[0]) != 0);
    expect_true("decode NULL outputs allowed",
                wpq_shm_decode(&ev, NULL, NULL, NULL, NULL) == WPQ_SHM_OK);

    /* encode rejections */
    expect_true("encode rejects NULL out",
                wpq_shm_encode(NULL, 1, 2, 3, 0, in) == -1);
    expect_true("encode rejects NULL samples",
                wpq_shm_encode(&ev, 1, 2, 3, 0, NULL) == -1);
    float bad[WPQ_CHANNELS];
    memcpy(bad, in, sizeof(bad));
    bad[2] = NAN;
    expect_true("encode rejects NaN",
                wpq_shm_encode(&ev, 1, 2, 3, 0, bad) == -1);
    memcpy(bad, in, sizeof(bad));
    bad[0] = INFINITY;
    expect_true("encode rejects +Inf",
                wpq_shm_encode(&ev, 1, 2, 3, 0, bad) == -1);
    memcpy(bad, in, sizeof(bad));
    bad[5] = -INFINITY;
    expect_true("encode rejects -Inf",
                wpq_shm_encode(&ev, 1, 2, 3, 0, bad) == -1);
    expect_true("encode rejects quality=3",
                wpq_shm_encode(&ev, 1, 2, 3, 3u, in) == -1);

    /* quality 1 / 2 encode but decode only accepts good (0) */
    stream_event_t q1;
    expect_true("encode quality=1 ok",
                wpq_shm_encode(&q1, 9, 10, 11, 1u, in) == 0);
    expect_true("decode rejects quality=1",
                wpq_shm_decode(&q1, NULL, NULL, NULL, out) ==
                    WPQ_SHM_ERR_QUALITY);
    expect_true("encode quality=2 ok",
                wpq_shm_encode(&q1, 9, 10, 11, 2u, in) == 0);
    expect_true("decode rejects quality=2",
                wpq_shm_decode(&q1, NULL, NULL, NULL, out) ==
                    WPQ_SHM_ERR_QUALITY);

    /* error ordering: magic -> version -> crc -> quality */
    stream_event_t bad_ev = ev;
    bad_ev.tag_id ^= 1u;
    bad_ev.drop_reason = 0;
    expect_true("decode magic before crc/version",
                wpq_shm_decode(&bad_ev, NULL, NULL, NULL, out) ==
                    WPQ_SHM_ERR_MAGIC);
    bad_ev = ev;
    bad_ev.state = WPQ_SHM_LAYOUT_VERSION + 1u;
    bad_ev.drop_reason = 0;
    expect_true("decode version before crc",
                wpq_shm_decode(&bad_ev, NULL, NULL, NULL, out) ==
                    WPQ_SHM_ERR_VERSION);
    bad_ev = ev;
    bad_ev.type = PIPEMSG_TYPE_SCALAR;
    bad_ev.drop_reason = 0;
    expect_true("decode type mismatch is version error",
                wpq_shm_decode(&bad_ev, NULL, NULL, NULL, out) ==
                    WPQ_SHM_ERR_VERSION);
    expect_true("decode NULL event rejected",
                wpq_shm_decode(NULL, NULL, NULL, NULL, out) < 0);

    printf("evidence codec: sizeof(stream_event_t)=%zu seq=%llu ts=%llu "
           "dev=0x%08x samples bit-exact incl -0.0/1e-30/-311.0, "
           "encode rejections + decode error order ok\n",
           sizeof(stream_event_t), (unsigned long long)seq_out,
           (unsigned long long)ts_out, dev_out);
}

static void test_e2e_thd(void) {
    printf("-- end-to-end THD via fake ring --\n");
    fake_ring_init(&g_ring, 2048);
    begin_test();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    for (uint64_t n = 0; n < WPQ_N; n++) {
        if (write_frame(&g_ring, n + 1, n, 0u) != 0) return;
    }
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 2048);
    expect_true("e2e fed 1024", fed == 1024);
    expect_true("e2e frames_ok", consumer.frames_ok == 1024);
    expect_true("e2e no rejects",
                consumer.rejected_magic == 0 && consumer.rejected_version == 0 &&
                    consumer.rejected_crc == 0 &&
                    consumer.rejected_quality == 0 &&
                    consumer.rejected_nonfinite == 0);
    expect_true("e2e ring_dropped 0", consumer.ring_dropped == 0);
    expect_true("e2e one window",
                consumer.windows == 1 && consumer.windows_invalid == 0);
    expect_true("e2e callback once", g_window_calls == 1);
    wpq_features_t f = g_last_window;
    expect_true("e2e window valid", f.valid);
    expect_true("e2e quality ok", f.quality_flags == WPQ_QUALITY_OK);
    expect_true("e2e f1 valid", f.f1_valid);
    expect_near("e2e f1 50Hz", f.f1_hz, 50.0, 0.05);
    expect_near("e2e THD Va 10%", f.ch[WPQ_CH_VA].thd_pct, 10.0, 0.2);
    expect_rel("e2e Va fundamental 220V", f.ch[WPQ_CH_VA].fund_mag_rms, 220.0,
               0.01);
    printf("evidence e2e: fed=%d frames_ok=%llu windows=%llu invalid=%llu "
           "f1=%.4fHz thd_va=%.4f%% (expect 10.0%% +-0.2) fund=%.3fV\n",
           fed, (unsigned long long)consumer.frames_ok,
           (unsigned long long)consumer.windows,
           (unsigned long long)consumer.windows_invalid, f.f1_hz,
           (double)f.ch[WPQ_CH_VA].thd_pct,
           (double)f.ch[WPQ_CH_VA].fund_mag_rms);
}

static void test_seq_gap(void) {
    printf("-- seq gap invalid window then recovery --\n");
    fake_ring_init(&g_ring, 2048);
    begin_test();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    uint64_t sample_index = 0;
    uint64_t seq = 0;
    for (int n = 0; n < 512; n++) {
        if (write_frame(&g_ring, ++seq, sample_index++, 0u) != 0) return;
    }
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 2048);
    expect_true("gap first half fed 512", fed == 512);
    expect_true("gap no window yet", consumer.windows == 0);

    /* Skip 10 sequence numbers: next seq = 512 + 1 + 10 = 523. */
    seq += 10;
    for (int n = 0; n < 512; n++) {
        if (write_frame(&g_ring, ++seq, sample_index++, 0u) != 0) return;
    }
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 2048);
    expect_true("gap second half fed 512", fed == 512);
    expect_true("gap window invalid",
                consumer.windows == 1 && consumer.windows_invalid == 1);
    expect_true("gap callback once", g_window_calls == 1);
    expect_true("gap valid false", !g_last_window.valid);
    expect_true("gap flag",
                (g_last_window.quality_flags & WPQ_QUALITY_WINDOW_GAP) != 0);
    expect_true("gap f1 invalid", !g_last_window.f1_valid);
    expect_true("gap no fake features",
                g_last_window.ch[WPQ_CH_VA].fund_mag_rms == 0.0f &&
                    g_last_window.ch[WPQ_CH_VA].thd_pct == 0.0f);
    expect_true("gap core drop_frames 10", wpq_drop_frames(&g_state) == 10);
    expect_true("gap core frame_count 1024", g_state.frame_count == 1024);
    uint32_t gap_flags = g_last_window.quality_flags;
    int gap_valid = g_last_window.valid ? 1 : 0;
    int gap_f1_valid = g_last_window.f1_valid ? 1 : 0;
    double gap_thd = (double)g_last_window.ch[WPQ_CH_VA].thd_pct;
    uint64_t gap_drops = wpq_drop_frames(&g_state);
    uint64_t gap_invalid_windows = consumer.windows_invalid;

    /* Next full window after the gap is clean again. */
    for (int n = 0; n < WPQ_N; n++) {
        if (write_frame(&g_ring, ++seq, sample_index++, 0u) != 0) return;
    }
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 2048);
    expect_true("recover fed 1024", fed == 1024);
    expect_true("recover window valid",
                consumer.windows == 2 && consumer.windows_invalid == 1);
    expect_true("recover callback twice", g_window_calls == 2);
    expect_true("recover valid", g_last_window.valid);
    expect_true("recover quality ok",
                g_last_window.quality_flags == WPQ_QUALITY_OK);
    expect_near("recover THD Va", g_last_window.ch[WPQ_CH_VA].thd_pct, 10.0,
                0.2);
    expect_near("recover f1", g_last_window.f1_hz, 50.0, 0.05);
    printf("evidence seq gap: skip=10 drop_frames=%llu invalid_windows=%llu "
           "invalid_valid=%d flags=%u f1_valid=%d thd_va=%.4f%% "
           "next_valid=%d next_thd=%.4f%%\n",
           (unsigned long long)gap_drops,
           (unsigned long long)gap_invalid_windows, gap_valid,
           (unsigned)gap_flags, gap_f1_valid, gap_thd,
           g_last_window.valid ? 1 : 0,
           (double)g_last_window.ch[WPQ_CH_VA].thd_pct);
}

static void test_backpressure(void) {
    printf("-- backpressure overwrite ring --\n");
    fake_ring_init(&g_ring, 64);
    begin_test();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    if (write_frame(&g_ring, 1, 0, 0u) != 0) return;
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("bp prime fed 1", fed == 1);

    for (uint64_t n = 0; n < 200; n++) {
        if (write_frame(&g_ring, n + 2, n + 1, 0u) != 0) return;
    }
    probe_ctx_t probe = {&g_ring, 0, 0, 1, 1};
    fed = wpq_shm_pump(&consumer, probe_read, &probe, 1024);
    expect_true("bp fed > 0", fed > 0);
    expect_true("bp ring_dropped > 0", consumer.ring_dropped > 0);
    expect_true("bp ring_dropped == 136", consumer.ring_dropped == 136);
    expect_true("bp frames_ok", consumer.frames_ok == (uint64_t)fed + 1);
    expect_true("bp ordered", probe.ordered);
    expect_true("bp decoded clean", probe.decoded_ok);
    expect_true("bp no crc rejects", consumer.rejected_crc == 0);
    expect_true("bp no other rejects",
                consumer.rejected_magic == 0 && consumer.rejected_version == 0 &&
                    consumer.rejected_quality == 0 &&
                    consumer.rejected_nonfinite == 0);
    expect_true("bp core gap counted", wpq_drop_frames(&g_state) == 136);
    expect_true("bp core frame_count", g_state.frame_count == 65);
    expect_true("bp core last seq 201", g_state.last_seq == 201);
    expect_true("bp no fake window", consumer.windows == 0);
    printf("evidence backpressure: ring=64 written=200 ring_dropped=%llu "
           "fed=%d frames_ok=%llu core_drop=%llu last_seq=%llu "
           "rejected_crc=%llu windows=%llu\n",
           (unsigned long long)consumer.ring_dropped, fed,
           (unsigned long long)consumer.frames_ok,
           (unsigned long long)wpq_drop_frames(&g_state),
           (unsigned long long)g_state.last_seq,
           (unsigned long long)consumer.rejected_crc,
           (unsigned long long)consumer.windows);
}

static void check_single_reject(const char *name, const stream_event_t *ev,
                                int want_err, wpq_shm_consumer_t *out) {
    fake_ring_init(&g_ring, 64);
    fake_ring_write(&g_ring, ev);
    begin_test();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    if (fed != 0) {
        fprintf(stderr, "FAIL %s: rejected frame was fed\n", name);
        g_failures++;
    }
    if (g_state.frame_count != 0) {
        fprintf(stderr, "FAIL %s: core frame_count changed (%llu)\n", name,
                (unsigned long long)g_state.frame_count);
        g_failures++;
    }
    if (consumer.frames_ok != 0 || consumer.windows != 0 ||
        consumer.events != 0) {
        fprintf(stderr, "FAIL %s: consumer accepted rejected frame\n", name);
        g_failures++;
    }
    uint64_t seq = 0;
    float samples[WPQ_CHANNELS];
    int err = wpq_shm_decode(ev, &seq, NULL, NULL, samples);
    if (err != want_err) {
        fprintf(stderr, "FAIL %s: decode err=%d want=%d\n", name, err,
                want_err);
        g_failures++;
    }
    if (out) *out = consumer;
}

static void test_tamper_negatives(void) {
    printf("-- tamper negatives --\n");
    float samples[WPQ_CHANNELS] = {220.0f, -110.0f, -110.0f, 5.0f, -2.5f, -2.5f};
    stream_event_t good;
    expect_true("tamper base encode",
                wpq_shm_encode(&good, 42, 123456789ULL, 9u, 0u, samples) == 0);
    wpq_shm_consumer_t c;

    /* 1. Flip one sample bit -> CRC reject. */
    stream_event_t flipped = good;
    ((uint8_t *)&flipped)[WPQ_SHM_SAMPLES_OFFSET] ^= 0x01u;
    check_single_reject("flip sample", &flipped, WPQ_SHM_ERR_CRC, &c);
    expect_true("flip sample rejected_crc==1", c.rejected_crc == 1);
    expect_true("flip sample others 0",
                c.rejected_magic == 0 && c.rejected_version == 0 &&
                    c.rejected_quality == 0 && c.rejected_nonfinite == 0);
    printf("evidence tamper flip-sample: err=CRC rejected_crc=%llu "
           "core_frame_count=0\n",
           (unsigned long long)c.rejected_crc);

    /* 2. Change tag_id -> magic reject. */
    stream_event_t bad_tag = good;
    bad_tag.tag_id = 0x12345678u;
    check_single_reject("bad tag", &bad_tag, WPQ_SHM_ERR_MAGIC, &c);
    expect_true("bad tag rejected_magic==1", c.rejected_magic == 1);
    expect_true("bad tag others 0",
                c.rejected_crc == 0 && c.rejected_version == 0 &&
                    c.rejected_quality == 0 && c.rejected_nonfinite == 0);
    printf("evidence tamper tag: err=MAGIC rejected_magic=%llu "
           "core_frame_count=0\n",
           (unsigned long long)c.rejected_magic);

    /* 3. Change state -> version reject. */
    stream_event_t bad_ver = good;
    bad_ver.state = WPQ_SHM_LAYOUT_VERSION + 1u;
    check_single_reject("bad state", &bad_ver, WPQ_SHM_ERR_VERSION, &c);
    expect_true("bad state rejected_version==1", c.rejected_version == 1);
    expect_true("bad state others 0",
                c.rejected_magic == 0 && c.rejected_crc == 0 &&
                    c.rejected_quality == 0 && c.rejected_nonfinite == 0);
    printf("evidence tamper state: err=VERSION rejected_version=%llu "
           "core_frame_count=0\n",
           (unsigned long long)c.rejected_version);

    /* 4. quality=1 with a valid (recomputed) CRC -> quality reject. */
    stream_event_t bad_q;
    expect_true("quality=1 encode ok",
                wpq_shm_encode(&bad_q, 42, 123456789ULL, 9u, 1u, samples) == 0);
    check_single_reject("bad quality", &bad_q, WPQ_SHM_ERR_QUALITY, &c);
    expect_true("bad quality rejected_quality==1", c.rejected_quality == 1);
    expect_true("bad quality others 0",
                c.rejected_magic == 0 && c.rejected_version == 0 &&
                    c.rejected_crc == 0 && c.rejected_nonfinite == 0);
    printf("evidence tamper quality=1: err=QUALITY rejected_quality=%llu "
           "core_frame_count=0\n",
           (unsigned long long)c.rejected_quality);

    /* 5. NaN sample hand-built with a valid CRC -> non-finite reject. */
    stream_event_t bad_nan;
    memset(&bad_nan, 0, sizeof(bad_nan));
    uint64_t seq = 77;
    float nan_samples[WPQ_CHANNELS] = {220.0f, 0.0f, NAN, 0.0f, 0.0f, 0.0f};
    bad_nan.ts = 987654321ULL;
    bad_nan.tag_id = WPQ_SHM_TAG_ID;
    bad_nan.device_id = 3u;
    bad_nan.type = PIPEMSG_TYPE_BATCH;
    bad_nan.state = WPQ_SHM_LAYOUT_VERSION;
    bad_nan.quality = WPQ_SHM_QUALITY_GOOD;
    memcpy((uint8_t *)&bad_nan + WPQ_SHM_SEQ_OFFSET, &seq, sizeof(seq));
    memcpy((uint8_t *)&bad_nan + WPQ_SHM_SAMPLES_OFFSET, nan_samples,
           sizeof(nan_samples));
    bad_nan.drop_reason = wpq_shm_frame_crc(&bad_nan);
    expect_true("nan manual crc nonzero", bad_nan.drop_reason != 0);
    check_single_reject("nan sample", &bad_nan, WPQ_SHM_ERR_NONFINITE, &c);
    expect_true("nan rejected_nonfinite==1", c.rejected_nonfinite == 1);
    expect_true("nan others 0",
                c.rejected_magic == 0 && c.rejected_version == 0 &&
                    c.rejected_crc == 0 && c.rejected_quality == 0);
    printf("evidence tamper NaN+validCRC: err=NONFINITE rejected_nonfinite=%llu "
           "core_frame_count=0\n",
           (unsigned long long)c.rejected_nonfinite);
}

static void test_max_frames(void) {
    printf("-- max_frames bound + empty ring --\n");
    fake_ring_init(&g_ring, 256);
    begin_test();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    for (uint64_t n = 0; n < 100; n++) {
        if (write_frame(&g_ring, n + 1, n, 0u) != 0) return;
    }
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 10);
    expect_true("max10 fed 10", fed == 10);
    expect_true("max10 frames_ok 10", consumer.frames_ok == 10);
    expect_true("max10 cursor 10", consumer.cursor == 10);
    expect_true("max10 core 10", g_state.frame_count == 10);
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 10);
    expect_true("max10 second fed 10", fed == 10);
    expect_true("max10 second frames_ok 20", consumer.frames_ok == 20);
    expect_true("max10 second cursor 20", consumer.cursor == 20);
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 0);
    expect_true("max0 returns 0", fed == 0);
    expect_true("max0 unchanged",
                consumer.frames_ok == 20 && consumer.cursor == 20);
    expect_true("pump NULL read_fn rejected",
                wpq_shm_pump(&consumer, NULL, &g_ring, 1) == -1);

    fake_ring_init(&g_ring, 64);
    begin_test();
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 64);
    expect_true("empty ring pump 0", fed == 0);
    expect_true("empty ring state unchanged",
                consumer.frames_ok == 0 && consumer.cursor == 0 &&
                    g_state.frame_count == 0);
    printf("evidence max_frames: pump(max=10)=10 twice, pump(max=0)=0 no read, "
           "empty ring=0, NULL read_fn=-1\n");
}

static void test_slots_for_ms(void) {
    printf("-- slots_for_ms capacity helper --\n");
    expect_true("slots 320ms -> 4096", wpq_shm_slots_for_ms(320) == 4096);
    expect_true("slots 1000ms -> 16384", wpq_shm_slots_for_ms(1000) == 16384);
    expect_true("slots 0ms -> 64", wpq_shm_slots_for_ms(0) == 64);
    expect_true("slots huge -> 65536",
                wpq_shm_slots_for_ms(UINT32_MAX) == 65536);
    expect_true("slots 5120ms -> 65536", wpq_shm_slots_for_ms(5120) == 65536);
    expect_true("slots 6ms -> 128", wpq_shm_slots_for_ms(6) == 128);
    printf("evidence slots: 320ms=%u 1000ms=%u 0ms=%u huge=%u (4096 slots = "
           "%u B incl header, 16384 slots = %u B)\n",
           wpq_shm_slots_for_ms(320), wpq_shm_slots_for_ms(1000),
           wpq_shm_slots_for_ms(0), wpq_shm_slots_for_ms(UINT32_MAX),
           4096u * 88u + 64u, 16384u * 88u + 64u);
}

static void test_meta_passthrough_and_binding(void) {
    printf("-- meta passthrough / first-frame binding / callback order --\n");
    fake_ring_init(&g_ring, 2048);
    begin_test();
    reset_meta_state();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    wpq_shm_consumer_set_meta_callbacks(&consumer, on_window_meta,
                                        on_event_meta);
    expect_true("meta init cleared have_last",
                consumer.have_last_frame == 0 &&
                    consumer.have_bound_device == 0 &&
                    consumer.have_capture_trigger == 0);
    wpq_shm_frame_meta_t before;
    memset(&before, 0xA5, sizeof(before));
    expect_true("meta getter last before frames -1",
                wpq_shm_consumer_last_frame(&consumer, &before) == -1);
    expect_true("meta getter trigger before frames -1",
                wpq_shm_consumer_capture_trigger(&consumer, &before) == -1);
    int sentinel_ok = 1;
    const uint8_t *raw = (const uint8_t *)&before;
    for (size_t i = 0; i < sizeof(before); i++) {
        if (raw[i] != 0xA5u) sentinel_ok = 0;
    }
    expect_true("meta getters do not write out on -1", sentinel_ok);
    expect_true("meta getter NULL out -1",
                wpq_shm_consumer_last_frame(&consumer, NULL) == -1 &&
                    wpq_shm_consumer_capture_trigger(&consumer, NULL) == -1);
    expect_true("meta getter NULL consumer -1",
                wpq_shm_consumer_last_frame(NULL, &before) == -1 &&
                    wpq_shm_consumer_capture_trigger(NULL, &before) == -1);

    const uint64_t base = 1798859045123456ULL * 1000ULL;
    const uint32_t dev = 424242u;
    for (uint64_t n = 0; n < WPQ_N; n++) {
        uint64_t seq = n + 1u;
        if (write_frame_meta(&g_ring, seq, base + n * 78125ULL, dev, n, 0u) !=
            0) {
            return;
        }
    }
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 2048);
    expect_true("meta fed 1024", fed == 1024);
    expect_true("meta first frame bound device",
                consumer.have_bound_device == 1 &&
                    consumer.bound_device_id == dev);
    expect_true("meta no rejects",
                consumer.rejected_device_mismatch == 0 &&
                    consumer.rejected_ts_rollback == 0);
    wpq_shm_frame_meta_t last;
    memset(&last, 0, sizeof(last));
    expect_true("meta last getter ok",
                wpq_shm_consumer_last_frame(&consumer, &last) == 0);
    expect_true("meta last seq 1024", last.seq == 1024u);
    expect_true("meta last ts formula",
                last.ts_ns == base + 1023ULL * 78125ULL);
    expect_true("meta last device", last.device_id == dev);
    expect_true("meta window old+meta once",
                g_window_calls == 1 && g_window_meta_calls == 1);
    expect_true("meta callback old before meta", g_callback_order_ok);
    expect_true("meta window seq = end_frame_seq",
                g_last_window_meta.seq == g_last_window.end_seq &&
                    g_last_window_meta.seq == 1024u);
    expect_true("meta window ts formula",
                g_last_window_meta.ts_ns == base + 1023ULL * 78125ULL);
    expect_true("meta window device", g_last_window_meta.device_id == dev);
    wpq_shm_frame_meta_t trig;
    expect_true("meta trigger getter -1 without capture",
                wpq_shm_consumer_capture_trigger(&consumer, &trig) == -1);
    printf("evidence shm meta: last=(seq=%llu ts=%llu dev=%u) "
           "window_meta=(seq=%llu ts=%llu dev=%u) cursor=%llu "
           "old_then_meta=%d bound_dev=%u\n",
           (unsigned long long)last.seq, (unsigned long long)last.ts_ns,
           last.device_id, (unsigned long long)g_last_window_meta.seq,
           (unsigned long long)g_last_window_meta.ts_ns,
           g_last_window_meta.device_id, (unsigned long long)consumer.cursor,
           g_callback_order_ok, consumer.bound_device_id);
}

static void test_first_frame_rejected_does_not_bind(void) {
    printf("-- rejected first frame does not bind device --\n");
    fake_ring_init(&g_ring, 64);
    float samples[WPQ_CHANNELS] = {220.0f, -110.0f, -110.0f, 5.0f, -2.5f, -2.5f};
    stream_event_t ev;
    expect_true("bind reject base encode",
                wpq_shm_encode(&ev, 1, 1000ULL, 9u, 0u, samples) == 0);
    ((uint8_t *)&ev)[WPQ_SHM_SAMPLES_OFFSET] ^= 0x01u;
    fake_ring_write(&g_ring, &ev);
    begin_test();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("bind reject fed 0", fed == 0);
    expect_true("bind reject crc 1", consumer.rejected_crc == 1);
    expect_true("bind reject no binding",
                consumer.have_bound_device == 0 &&
                    consumer.have_last_frame == 0);
    expect_true("bind reject no core frame", g_state.frame_count == 0);

    if (write_frame_meta(&g_ring, 2, 2000ULL, 11u, 1, 0u) != 0) return;
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("bind second fed 1", fed == 1);
    expect_true("bind second binds 11",
                consumer.have_bound_device == 1 &&
                    consumer.bound_device_id == 11u);
    expect_true("bind second last seq 2",
                consumer.have_last_frame == 1 &&
                    consumer.last_frame.seq == 2u &&
                    consumer.last_frame.ts_ns == 2000ULL &&
                    consumer.last_frame.device_id == 11u);
    printf("evidence shm bind: rejected_crc=%llu bound_dev=%u "
           "last=(seq=%llu ts=%llu)\n",
           (unsigned long long)consumer.rejected_crc,
           consumer.bound_device_id,
           (unsigned long long)consumer.last_frame.seq,
           (unsigned long long)consumer.last_frame.ts_ns);
}

static void test_device_mismatch_single_frame(void) {
    printf("-- device mismatch single frame reject then same device ok --\n");
    fake_ring_init(&g_ring, 128);
    begin_test();
    reset_meta_state();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    wpq_shm_consumer_set_meta_callbacks(&consumer, on_window_meta,
                                        on_event_meta);
    if (write_frame_meta(&g_ring, 1, 1000ULL, 5u, 0, 0u) != 0) return;
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("dev prime fed 1", fed == 1);
    wpq_shm_frame_meta_t base_last = consumer.last_frame;
    uint64_t base_frames_ok = consumer.frames_ok;
    uint64_t base_core_count = g_state.frame_count;
    uint64_t base_core_last_seq = g_state.last_seq;

    if (write_frame_meta(&g_ring, 2, 2000ULL, 6u, 1, 0u) != 0) return;
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("dev mismatch fed 0", fed == 0);
    expect_true("dev mismatch count 1",
                consumer.rejected_device_mismatch == 1 &&
                    consumer.rejected_ts_rollback == 0);
    expect_true("dev mismatch state unchanged",
                consumer.frames_ok == base_frames_ok &&
                    g_state.frame_count == base_core_count &&
                    g_state.last_seq == base_core_last_seq &&
                    memcmp(&consumer.last_frame, &base_last,
                           sizeof(base_last)) == 0 &&
                    consumer.bound_device_id == 5u);
    expect_true("dev mismatch no callback",
                g_window_calls == 0 && g_window_meta_calls == 0);

    if (write_frame_meta(&g_ring, 3, 3000ULL, 5u, 2, 0u) != 0) return;
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("dev same fed 1", fed == 1);
    expect_true("dev same last seq 3",
                consumer.last_frame.seq == 3u &&
                    consumer.last_frame.ts_ns == 3000ULL &&
                    consumer.last_frame.device_id == 5u);
    expect_true("dev same core count 2", g_state.frame_count == 2);
    printf("evidence shm device-mismatch: rejected=%llu "
           "core_unchanged=%llu last=(seq=%llu ts=%llu dev=%u)\n",
           (unsigned long long)consumer.rejected_device_mismatch,
           (unsigned long long)base_core_count,
           (unsigned long long)consumer.last_frame.seq,
           (unsigned long long)consumer.last_frame.ts_ns,
           consumer.last_frame.device_id);
}

static void test_ts_rollback_single_frame(void) {
    printf("-- ts equal/rollback reject then increasing ts ok --\n");
    fake_ring_init(&g_ring, 128);
    begin_test();
    reset_meta_state();
    wpq_shm_consumer_t consumer;
    wpq_shm_consumer_init(&consumer, &g_state, on_window, on_event, NULL);
    wpq_shm_consumer_set_meta_callbacks(&consumer, on_window_meta,
                                        on_event_meta);
    if (write_frame_meta(&g_ring, 1, 1000ULL, 5u, 0, 0u) != 0) return;
    int fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("ts prime fed 1", fed == 1);

    if (write_frame_meta(&g_ring, 2, 1000ULL, 5u, 1, 0u) != 0) return;
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("ts equal fed 0", fed == 0);
    expect_true("ts equal reject count 1",
                consumer.rejected_ts_rollback == 1 &&
                    consumer.rejected_device_mismatch == 0);
    expect_true("ts equal core unchanged",
                g_state.frame_count == 1 &&
                    consumer.last_frame.seq == 1u &&
                    consumer.last_frame.ts_ns == 1000ULL);

    if (write_frame_meta(&g_ring, 3, 999ULL, 5u, 2, 0u) != 0) return;
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("ts rollback fed 0", fed == 0);
    expect_true("ts rollback reject count 2",
                consumer.rejected_ts_rollback == 2);
    expect_true("ts rollback core unchanged",
                g_state.frame_count == 1 &&
                    consumer.last_frame.seq == 1u);

    if (write_frame_meta(&g_ring, 4, 2000ULL, 5u, 3, 0u) != 0) return;
    fed = wpq_shm_pump(&consumer, fake_ring_read, &g_ring, 16);
    expect_true("ts increasing fed 1", fed == 1);
    expect_true("ts increasing last seq 4",
                consumer.last_frame.seq == 4u &&
                    consumer.last_frame.ts_ns == 2000ULL &&
                    g_state.frame_count == 2);
    printf("evidence shm ts-monotonic: rejected_equal=1 rejected_rollback=2 "
           "last=(seq=%llu ts=%llu) core_frames=%llu\n",
           (unsigned long long)consumer.last_frame.seq,
           (unsigned long long)consumer.last_frame.ts_ns,
           (unsigned long long)g_state.frame_count);
}

int main(void) {
    test_codec_roundtrip();
    test_e2e_thd();
    test_seq_gap();
    test_backpressure();
    test_tamper_negatives();
    test_max_frames();
    test_slots_for_ms();
    test_meta_passthrough_and_binding();
    test_first_frame_rejected_does_not_bind();
    test_device_mismatch_single_frame();
    test_ts_rollback_single_frame();
    if (g_failures) {
        fprintf(stderr, "waveform-pq shm test FAIL (%d failures)\n",
                g_failures);
        return 1;
    }
    printf("waveform-pq shm test PASS\n");
    return 0;
}
