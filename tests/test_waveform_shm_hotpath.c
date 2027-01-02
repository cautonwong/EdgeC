/* waveform-pq shared-memory hot path test (cmocka).
 *
 * Exercises the framing/pump in catalog/seeds/waveform-pq/waveform_shm.{h,c}
 * against the real shmring (components/edge_core/src/shmring.c):
 *   - end-to-end THD through the real ring (4096 slots),
 *   - cross-process producer (fork + shmring_init_from_fd) -> parent consumer,
 *   - 64-slot backpressure overwrite (oldest slots dropped, sequence ordered),
 *   - tampered slot mixed into normal frames (CRC reject + seq gap -> invalid
 *     window, no fake features),
 *   - a 128000-frame (10 s @ 12.8 kSPS) hot-path bench with a regression bound,
 *   - empty-ring pump.
 *
 * Bench numbers are x86 CI (this host) measurements; RK3588 is left for
 * Batch L.  The frame codec/pump itself is transport-agnostic and lives in the
 * seed, which the catalog gcc-run verify checks standalone.
 */
#include <cmocka.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "shmring.h"
#include "waveform_pq.h"
#include "waveform_shm.h"

#define TEST_PI 3.14159265358979323846
#define TEST_SQRT2 1.41421356237309504880
#define TEST_NS_PER_FRAME ((uint64_t)78125u) /* 1e9 / 12800 */

/* ---------------------------------------------------------------------- */
/* signal generation (same convention as waveform_pq_test.c)              */
/* ---------------------------------------------------------------------- */

static void gen_frame_at(uint64_t n, float out[WPQ_CHANNELS]) {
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

static int ring_read_adapter(void *ctx, uint64_t *cursor, stream_event_t *out) {
    return shm_ring_read((shm_ring_t *)ctx, cursor, out);
}

typedef struct {
    wpq_features_t last;
    wpq_event_t last_event;
    int window_calls;
    int valid_windows;
    int invalid_windows;
    int event_calls;
} capture_t;

static void on_window_cb(void *user, const wpq_features_t *f) {
    capture_t *cap = (capture_t *)user;
    cap->last = *f;
    cap->window_calls++;
    if (f->valid) {
        cap->valid_windows++;
    } else {
        cap->invalid_windows++;
    }
}

static void on_event_cb(void *user, const wpq_event_t *ev) {
    capture_t *cap = (capture_t *)user;
    cap->last_event = *ev;
    cap->event_calls++;
}

typedef struct {
    shm_ring_t ring;
    wpq_state_t state;
    wpq_shm_consumer_t consumer;
    capture_t cap;
} fixture_t;

static fixture_t g_fx;

static void fixture_start(uint32_t slots, const char *name) {
    memset(&g_fx.cap, 0, sizeof(g_fx.cap));
    assert_int_equal(shmring_create(&g_fx.ring, name, slots), 0);
    assert_int_equal(wpq_init(&g_fx.state, NULL), 0);
    wpq_shm_consumer_init(&g_fx.consumer, &g_fx.state, on_window_cb,
                          on_event_cb, &g_fx.cap);
}

static void fixture_stop(void) {
    assert_int_equal(shmring_destroy(&g_fx.ring), 0);
}

static void write_encoded(shm_ring_t *ring, uint64_t seq, uint64_t sample_index,
                          uint32_t device_id) {
    float samples[WPQ_CHANNELS];
    gen_frame_at(sample_index, samples);
    stream_event_t ev;
    assert_int_equal(
        wpq_shm_encode(&ev, seq, sample_index * TEST_NS_PER_FRAME,
                       device_id, 0u, samples),
        0);
    shm_ring_write(ring, &ev);
}

/* Read wrapper that checks every returned slot decodes and that sequence
 * numbers arrive strictly increasing. */
typedef struct {
    shm_ring_t *ring;
    uint64_t last_seq;
    int have_last;
    int ordered;
} order_probe_t;

static int ordered_ring_read(void *ctx, uint64_t *cursor,
                             stream_event_t *out) {
    order_probe_t *probe = (order_probe_t *)ctx;
    int rc = shm_ring_read(probe->ring, cursor, out);
    if (rc >= 0) {
        uint64_t seq = 0;
        float samples[WPQ_CHANNELS];
        assert_int_equal(wpq_shm_decode(out, &seq, NULL, NULL, samples),
                         WPQ_SHM_OK);
        if (probe->have_last && seq <= probe->last_seq) probe->ordered = 0;
        probe->have_last = 1;
        probe->last_seq = seq;
    }
    return rc;
}

/* ---------------------------------------------------------------------- */
/* tests                                                                   */
/* ---------------------------------------------------------------------- */

static void test_shm_end_to_end_thd(void **state) {
    (void)state;
    fixture_start(4096, "waveform_thd");
    for (uint64_t n = 0; n < WPQ_N; n++) {
        write_encoded(&g_fx.ring, n + 1, n, 3u);
    }
    int fed = wpq_shm_pump(&g_fx.consumer, ring_read_adapter, &g_fx.ring,
                           4096);
    assert_int_equal(fed, 1024);
    assert_int_equal(g_fx.consumer.frames_ok, 1024);
    assert_int_equal(g_fx.consumer.ring_dropped, 0);
    assert_int_equal(g_fx.consumer.rejected_magic, 0);
    assert_int_equal(g_fx.consumer.rejected_version, 0);
    assert_int_equal(g_fx.consumer.rejected_crc, 0);
    assert_int_equal(g_fx.consumer.rejected_quality, 0);
    assert_int_equal(g_fx.consumer.rejected_nonfinite, 0);
    assert_int_equal(g_fx.consumer.windows, 1);
    assert_int_equal(g_fx.consumer.windows_invalid, 0);
    assert_int_equal(g_fx.cap.window_calls, 1);
    assert_true(g_fx.cap.last.valid);
    assert_int_equal(g_fx.cap.last.quality_flags, WPQ_QUALITY_OK);
    assert_true(g_fx.cap.last.f1_valid);
    assert_true(fabs(g_fx.cap.last.f1_hz - 50.0) <= 0.05);
    assert_true(fabs((double)g_fx.cap.last.ch[WPQ_CH_VA].thd_pct - 10.0) <=
                0.2);
    assert_true(fabs((double)g_fx.cap.last.ch[WPQ_CH_VA].fund_mag_rms - 220.0) <=
                2.2);
    printf("evidence shm e2e: fed=%d frames_ok=%llu windows=%llu invalid=%llu "
           "f1=%.4fHz thd_va=%.4f%% fund=%.3fV\n",
           fed, (unsigned long long)g_fx.consumer.frames_ok,
           (unsigned long long)g_fx.consumer.windows,
           (unsigned long long)g_fx.consumer.windows_invalid,
           g_fx.cap.last.f1_hz, (double)g_fx.cap.last.ch[WPQ_CH_VA].thd_pct,
           (double)g_fx.cap.last.ch[WPQ_CH_VA].fund_mag_rms);
    fixture_stop();
}

static void test_shm_cross_process(void **state) {
    (void)state;
    fixture_start(4096, "waveform_xproc");
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        /* Child: attach to the inherited memfd, produce 1024 frames, exit
         * without touching cmocka teardown or the parent's mapping. */
        shm_ring_t child;
        memset(&child, 0, sizeof(child));
        if (shmring_init_from_fd(&child, shmring_get_fd(&g_fx.ring),
                                 g_fx.ring.map_size) != 0) {
            _exit(2);
        }
        for (uint64_t n = 0; n < WPQ_N; n++) {
            float samples[WPQ_CHANNELS];
            gen_frame_at(n, samples);
            stream_event_t ev;
            if (wpq_shm_encode(&ev, n + 1, n * TEST_NS_PER_FRAME, 5u, 0u,
                               samples) != 0) {
                _exit(3);
            }
            shm_ring_write(&child, &ev);
        }
        _exit(0);
    }
    int status = 0;
    pid_t reaped = waitpid(pid, &status, 0);
    assert_int_equal(reaped, pid);
    assert_true(WIFEXITED(status));
    assert_int_equal(WEXITSTATUS(status), 0);

    int fed = wpq_shm_pump(&g_fx.consumer, ring_read_adapter, &g_fx.ring,
                           4096);
    assert_int_equal(fed, 1024);
    assert_int_equal(g_fx.consumer.frames_ok, 1024);
    assert_int_equal(g_fx.consumer.rejected_crc, 0);
    assert_int_equal(g_fx.consumer.windows, 1);
    assert_int_equal(g_fx.consumer.windows_invalid, 0);
    assert_true(g_fx.cap.last.valid);
    assert_true(fabs(g_fx.cap.last.f1_hz - 50.0) <= 0.05);
    assert_true(fabs((double)g_fx.cap.last.ch[WPQ_CH_VA].thd_pct - 10.0) <=
                0.2);
    printf("evidence shm cross-process: child frames=1024 fed=%d windows=%llu "
           "f1=%.4fHz thd_va=%.4f%%\n",
           fed, (unsigned long long)g_fx.consumer.windows,
           g_fx.cap.last.f1_hz, (double)g_fx.cap.last.ch[WPQ_CH_VA].thd_pct);
    fixture_stop();
}

static void test_shm_backpressure(void **state) {
    (void)state;
    fixture_start(64, "waveform_bp");
    for (uint64_t n = 0; n < 500; n++) {
        write_encoded(&g_fx.ring, n + 1, n, 1u);
    }
    order_probe_t probe = {&g_fx.ring, 0, 0, 1};
    int fed = wpq_shm_pump(&g_fx.consumer, ordered_ring_read, &probe, 4096);
    assert_true(fed > 0);
    assert_true(fed <= 64);
    assert_int_equal(g_fx.consumer.frames_ok, (uint64_t)fed);
    assert_true(g_fx.consumer.ring_dropped >= 400);
    assert_int_equal(g_fx.consumer.ring_dropped, 448);
    assert_int_equal(g_fx.consumer.rejected_crc, 0);
    assert_int_equal(g_fx.consumer.rejected_magic, 0);
    assert_int_equal(g_fx.consumer.rejected_version, 0);
    assert_int_equal(g_fx.consumer.rejected_quality, 0);
    assert_int_equal(g_fx.consumer.rejected_nonfinite, 0);
    assert_int_equal(g_fx.consumer.windows, 0);
    assert_true(probe.ordered);
    assert_int_equal(g_fx.state.last_seq, 500);
    assert_int_equal(g_fx.state.frame_count, (uint64_t)fed);
    assert_int_equal(g_fx.consumer.cursor, 500);
    unsigned drop_count =
        atomic_load_explicit(&g_fx.ring.hdr->drop_count, memory_order_relaxed);
    uint64_t total_writes =
        atomic_load_explicit(&g_fx.ring.hdr->total_writes, memory_order_relaxed);
    assert_true(drop_count > 0);
    assert_int_equal(drop_count, 448u);
    assert_int_equal(total_writes, 500u);
    printf("evidence shm backpressure: ring=64 written=500 fed=%d "
           "ring_dropped=%llu hdr_drop_count=%u hdr_total_writes=%llu "
           "last_seq=%llu rejected_crc=%llu\n",
           fed, (unsigned long long)g_fx.consumer.ring_dropped, drop_count,
           (unsigned long long)total_writes,
           (unsigned long long)g_fx.state.last_seq,
           (unsigned long long)g_fx.consumer.rejected_crc);
    fixture_stop();
}

static void test_shm_tamper_through_ring(void **state) {
    (void)state;
    fixture_start(4096, "waveform_tamper");
    for (uint64_t n = 0; n < 1025; n++) {
        float samples[WPQ_CHANNELS];
        gen_frame_at(n, samples);
        stream_event_t ev;
        assert_int_equal(
            wpq_shm_encode(&ev, n + 1, n * TEST_NS_PER_FRAME, 2u, 0u,
                           samples),
            0);
        if (n + 1 == 600) {
            ((uint8_t *)&ev)[WPQ_SHM_SAMPLES_OFFSET] ^= 0x01u;
        }
        shm_ring_write(&g_fx.ring, &ev);
    }
    int fed = wpq_shm_pump(&g_fx.consumer, ring_read_adapter, &g_fx.ring,
                           4096);
    assert_int_equal(fed, 1024);
    assert_int_equal(g_fx.consumer.frames_ok, 1024);
    assert_int_equal(g_fx.consumer.rejected_crc, 1);
    assert_int_equal(g_fx.consumer.rejected_magic, 0);
    assert_int_equal(g_fx.consumer.rejected_version, 0);
    assert_int_equal(g_fx.consumer.rejected_quality, 0);
    assert_int_equal(g_fx.consumer.rejected_nonfinite, 0);
    assert_int_equal(g_fx.consumer.windows, 1);
    assert_int_equal(g_fx.consumer.windows_invalid, 1);
    assert_int_equal(g_fx.cap.window_calls, 1);
    assert_false(g_fx.cap.last.valid);
    assert_true((g_fx.cap.last.quality_flags & WPQ_QUALITY_WINDOW_GAP) != 0);
    assert_false(g_fx.cap.last.f1_valid);
    assert_true(g_fx.cap.last.ch[WPQ_CH_VA].fund_mag_rms == 0.0f);
    assert_true(g_fx.cap.last.ch[WPQ_CH_VA].thd_pct == 0.0f);
    assert_int_equal(g_fx.state.frame_count, 1024);
    assert_int_equal(wpq_drop_frames(&g_fx.state), 1);
    printf("evidence shm tamper: fed=%d rejected_crc=%llu windows=%llu "
           "invalid=%llu flags=%u drop_frames=%llu fund_va=%.3f\n",
           fed, (unsigned long long)g_fx.consumer.rejected_crc,
           (unsigned long long)g_fx.consumer.windows,
           (unsigned long long)g_fx.consumer.windows_invalid,
           (unsigned)g_fx.cap.last.quality_flags,
           (unsigned long long)wpq_drop_frames(&g_fx.state),
           (double)g_fx.cap.last.ch[WPQ_CH_VA].fund_mag_rms);
    fixture_stop();
}

static void test_shm_bench(void **state) {
    (void)state;
    enum { TOTAL_FRAMES = 128000, BLOCK = 1024, EXPECT_WINDOWS = 125 };
    float(*frames)[WPQ_CHANNELS] =
        (float(*)[WPQ_CHANNELS])malloc(sizeof(*frames) * TOTAL_FRAMES);
    assert_non_null(frames);
    for (int n = 0; n < TOTAL_FRAMES; n++) {
        gen_frame_at((uint64_t)n, frames[n]);
    }

    fixture_start(16384, "waveform_bench");
    struct timespec t0;
    struct timespec t1;
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &t0), 0);
    for (int base = 0; base < TOTAL_FRAMES; base += BLOCK) {
        for (int i = 0; i < BLOCK; i++) {
            int n = base + i;
            stream_event_t ev;
            assert_int_equal(
                wpq_shm_encode(&ev, (uint64_t)n + 1,
                               (uint64_t)n * TEST_NS_PER_FRAME, 1u, 0u,
                               frames[n]),
                0);
            shm_ring_write(&g_fx.ring, &ev);
        }
        int fed = wpq_shm_pump(&g_fx.consumer, ring_read_adapter, &g_fx.ring,
                               BLOCK + 64);
        assert_int_equal(fed, BLOCK);
    }
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &t1), 0);

    double elapsed_s = (double)(t1.tv_sec - t0.tv_sec) +
                       (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    assert_true(elapsed_s > 0.0);
    double elapsed_ms = elapsed_s * 1000.0;
    double fps = (double)TOTAL_FRAMES / elapsed_s;
    double us_per_frame = elapsed_s * 1e6 / (double)TOTAL_FRAMES;
    double us_per_window =
        elapsed_s * 1e6 / (double)g_fx.consumer.windows;
    double cpu_pct = us_per_frame * 12800.0 / 1e4;

    assert_int_equal(g_fx.consumer.frames_ok, TOTAL_FRAMES);
    assert_int_equal(g_fx.consumer.windows, EXPECT_WINDOWS);
    assert_int_equal(g_fx.consumer.windows_invalid, 0);
    assert_int_equal(g_fx.cap.valid_windows, EXPECT_WINDOWS);
    assert_int_equal(g_fx.consumer.ring_dropped, 0);
    assert_int_equal(g_fx.consumer.rejected_crc, 0);
    assert_int_equal(g_fx.consumer.rejected_magic, 0);
    assert_int_equal(g_fx.consumer.rejected_version, 0);
    assert_int_equal(g_fx.consumer.rejected_quality, 0);
    assert_int_equal(g_fx.consumer.rejected_nonfinite, 0);
    assert_true(fabs((double)g_fx.cap.last.ch[WPQ_CH_VA].thd_pct - 10.0) <=
                0.2);

    printf("evidence bench shm hotpath (x86 CI host, RK3588 deferred to "
           "Batch L): frames=%d windows=%llu wall=%.2fms rate=%.0fframes/s "
           "us/frame=%.3f us/window=%.1f single_core_cpu=%.2f%%\n",
           TOTAL_FRAMES, (unsigned long long)g_fx.consumer.windows, elapsed_ms,
           fps, us_per_frame, us_per_window, cpu_pct);

    /* Regression bound only (10x real-time margin, x86 CI Release host): not a
     * performance claim.  RK3588 numbers are deferred to Batch L.  Unoptimized
     * (-O0) and instrumented ASAN/TSAN/UBSAN builds slow the analysis core and
     * are sensitive to host noise, so they keep a 1x real-time floor instead
     * of the Release bound. */
#if defined(EDGE_SANITIZER_BUILD) || !defined(__OPTIMIZE__)
    assert_true(fps > 12800.0);
#else
    assert_true(fps > 128000.0);
#endif

    free(frames);
    fixture_stop();
}

static void test_shm_empty_pump(void **state) {
    (void)state;
    fixture_start(64, "waveform_empty");
    int fed = wpq_shm_pump(&g_fx.consumer, ring_read_adapter, &g_fx.ring, 64);
    assert_int_equal(fed, 0);
    assert_int_equal(g_fx.consumer.frames_ok, 0);
    assert_int_equal(g_fx.consumer.cursor, 0);
    assert_int_equal(g_fx.consumer.windows, 0);
    assert_int_equal(g_fx.cap.window_calls, 0);
    printf("evidence shm empty: pump=0 cursor=%llu frames_ok=%llu\n",
           (unsigned long long)g_fx.consumer.cursor,
           (unsigned long long)g_fx.consumer.frames_ok);
    fixture_stop();
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_shm_end_to_end_thd),
        cmocka_unit_test(test_shm_cross_process),
        cmocka_unit_test(test_shm_backpressure),
        cmocka_unit_test(test_shm_tamper_through_ring),
        cmocka_unit_test(test_shm_bench),
        cmocka_unit_test(test_shm_empty_pump),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
