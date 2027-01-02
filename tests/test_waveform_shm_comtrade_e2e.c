/* waveform-pq SHM -> COMTRADE end-to-end test (gcc-run, standalone main,
 * zero heap in production code; large test state is static).
 *
 * Independent expectations (hand-derived, not read back from the
 * implementation):
 *   - device_id chosen as 424242;
 *   - epoch base 2027-01-02T03:04:05.123456Z = 1798859045123456 us;
 *   - frame seq starts at 1 and ts_ns(seq) = epoch_us*1000 + (seq-1)*78125;
 *   - signal: 8 normal cycles + 6 sag cycles (Va 0.5 pu) + 4 recovery cycles
 *     = 18*256 = 4608 frames @ 12800 SPS;
 *   - trigger seq: the half-cycle RMS refresh runs when frame_count is a
 *     multiple of 128.  The 256-sample window ending at frame_count=2112 holds
 *     64 sag samples => pu = sqrt((192 + 64*0.25)/256) = 0.9014 >= 0.9 (no
 *     sag yet); at frame_count=2176 it holds 128 sag samples =>
 *     pu = sqrt((128+32)/256) = 0.7906 < 0.9 => trigger at seq 2176
 *     (capture_trigger_index = 2175), trigger_epoch_us =
 *     epoch_us + floor(2175*78125/1000) = epoch_us + 169921;
 *   - capture becomes ready after 2048 post-trigger frames (2175+2048=4223,
 *     frame_count 4224 <= 4608);
 *   - CFG line 1 must be exactly "EDGEC,424242,1999";
 *   - trigger-start = 1024 frames @12800 = 80000 us; DAT = 3073*20 = 61460 B.
 *
 * Negative cases: CRC tamper on sag frames, device mismatch on sag frames,
 * ts rollback/equality on sag frames, relative (non-epoch) ts, and tampered
 * consumer capture_trigger meta; each must fail closed with no published
 * file and no false capture.
 */
#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "waveform_comtrade.h"
#include "waveform_pq.h"
#include "waveform_shm.h"
#include "waveform_shm_comtrade.h"

#define TEST_PI 3.14159265358979323846
#define TEST_SQRT2 1.41421356237309504880
#define TEST_EPOCH_US 1798859045123456LL /* 2027-01-02T03:04:05.123456Z */
#define TEST_EPOCH_NS ((uint64_t)TEST_EPOCH_US * 1000ULL)
#define TEST_DEVICE 424242u
#define TEST_NS_PER_FRAME 78125ULL /* 1e9 / 12800 */
#define TEST_NORMAL_FRAMES (8 * 256)
#define TEST_SAG_FRAMES (6 * 256)
#define TEST_RECOVER_FRAMES (4 * 256)
#define TEST_TOTAL_FRAMES (TEST_NORMAL_FRAMES + TEST_SAG_FRAMES + TEST_RECOVER_FRAMES)
#define TEST_TRIGGER_SEQ 2176ULL
#define TEST_TRIGGER_INDEX 2175ULL
#define TEST_TRIGGER_OFFSET_US \
    ((int64_t)((TEST_TRIGGER_SEQ - 1ULL) * TEST_NS_PER_FRAME / 1000ULL))
#define TEST_BLOCK 512
#define TEST_RING_SLOTS 8192u
#define TEST_FRAME_BYTES 20u
#define TEST_DAT_BYTES (3073u * TEST_FRAME_BYTES)

static int g_failures;

static void expect_true(const char *name, int ok) {
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        g_failures++;
    }
}

static void expect_u64(const char *name, uint64_t got, uint64_t want) {
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %llu want %llu\n", name,
                (unsigned long long)got, (unsigned long long)want);
        g_failures++;
    }
}

static void expect_int(const char *name, int got, int want) {
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %d want %d\n", name, got, want);
        g_failures++;
    }
}

static void expect_str(const char *name, const char *got, const char *want) {
    if (!got || !want || strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL %s: got '%s' want '%s'\n", name,
                got ? got : "(null)", want ? want : "(null)");
        g_failures++;
    }
}

static uint64_t ts_for_seq(uint64_t seq) {
    return TEST_EPOCH_NS + (seq - 1ULL) * TEST_NS_PER_FRAME;
}

static int in_sag(int n) {
    return n >= TEST_NORMAL_FRAMES &&
           n < TEST_NORMAL_FRAMES + TEST_SAG_FRAMES;
}

/* ---------------------------------------------------------------------- */
/* fake ring mirroring shm_ring_read: overwrite oldest, >=0 dropped / -1   */
/* ---------------------------------------------------------------------- */

static stream_event_t g_ring_slots[TEST_RING_SLOTS];
static uint64_t g_ring_written;

static void ring_reset(void) {
    memset(g_ring_slots, 0, sizeof(g_ring_slots));
    g_ring_written = 0;
}

static void ring_write(const stream_event_t *ev) {
    g_ring_slots[g_ring_written % TEST_RING_SLOTS] = *ev;
    g_ring_written++;
}

static int fake_ring_read(void *ctx, uint64_t *cursor, stream_event_t *out) {
    (void)ctx;
    if (!cursor || !out) return -1;
    if (*cursor >= g_ring_written) return -1;
    uint64_t unread = g_ring_written - *cursor;
    int dropped = 0;
    if (unread > TEST_RING_SLOTS) {
        uint64_t skip = unread - TEST_RING_SLOTS;
        if (skip > 0x7FFFFFFFu) skip = 0x7FFFFFFFu;
        dropped = (int)skip;
        *cursor += skip;
    }
    *out = g_ring_slots[*cursor % TEST_RING_SLOTS];
    (*cursor)++;
    return dropped;
}

/* ---------------------------------------------------------------------- */
/* signal + consumer trace                                                 */
/* ---------------------------------------------------------------------- */

static void gen_signal(int n, float out[WPQ_CHANNELS]) {
    double va = in_sag(n) ? 0.5 : 1.0;
    double t = (double)n / 12800.0;
    double w = 2.0 * TEST_PI * 50.0 * t;
    out[WPQ_CH_VA] = (float)(va * 220.0 * TEST_SQRT2 * cos(w));
    out[WPQ_CH_VB] =
        (float)(220.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_VC] =
        (float)(220.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IA] = (float)(5.0 * TEST_SQRT2 * cos(w));
    out[WPQ_CH_IB] =
        (float)(5.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IC] =
        (float)(5.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
}

#define TEST_MAX_CALLBACKS 16

typedef struct {
    int window_calls;
    int event_calls;
    int window_meta_calls;
    int event_meta_calls;
    int order_ok;
    wpq_features_t last_window;
    wpq_event_t last_event;
    wpq_shm_frame_meta_t last_window_meta;
    wpq_shm_frame_meta_t last_event_meta;
    uint64_t window_end_seq[TEST_MAX_CALLBACKS];
    wpq_shm_frame_meta_t window_meta[TEST_MAX_CALLBACKS];
    uint64_t event_end_seq[TEST_MAX_CALLBACKS];
    wpq_shm_frame_meta_t event_meta[TEST_MAX_CALLBACKS];
} trace_t;

static wpq_state_t g_state;
static wpq_shm_consumer_t g_consumer;
static trace_t g_trace;

static void on_window(void *user, const wpq_features_t *f) {
    trace_t *t = (trace_t *)user;
    t->last_window = *f;
    if (t->window_calls < TEST_MAX_CALLBACKS) {
        t->window_end_seq[t->window_calls] = f->end_seq;
    }
    t->window_calls++;
}

static void on_event(void *user, const wpq_event_t *ev) {
    trace_t *t = (trace_t *)user;
    t->last_event = *ev;
    if (t->event_calls < TEST_MAX_CALLBACKS) {
        t->event_end_seq[t->event_calls] = ev->end_frame_seq;
    }
    t->event_calls++;
}

static void on_window_meta(void *user, const wpq_features_t *f,
                           const wpq_shm_frame_meta_t *meta) {
    (void)f;
    trace_t *t = (trace_t *)user;
    if (t->window_calls != t->window_meta_calls + 1) t->order_ok = 0;
    t->last_window_meta = *meta;
    if (t->window_meta_calls < TEST_MAX_CALLBACKS) {
        t->window_meta[t->window_meta_calls] = *meta;
    }
    t->window_meta_calls++;
}

static void on_event_meta(void *user, const wpq_event_t *ev,
                          const wpq_shm_frame_meta_t *meta) {
    (void)ev;
    trace_t *t = (trace_t *)user;
    if (t->event_calls != t->event_meta_calls + 1) t->order_ok = 0;
    t->last_event_meta = *meta;
    if (t->event_meta_calls < TEST_MAX_CALLBACKS) {
        t->event_meta[t->event_meta_calls] = *meta;
    }
    t->event_meta_calls++;
}

typedef enum {
    SCEN_POSITIVE = 0,
    SCEN_CRC_TAMPER = 1,
    SCEN_DEVICE_MISMATCH = 2,
    SCEN_TS_ROLLBACK = 3,
    SCEN_RELATIVE_TS = 4
} scenario_t;

static int feed_scenario(scenario_t scen) {
    ring_reset();
    wpq_init(&g_state, NULL);
    memset(&g_trace, 0, sizeof(g_trace));
    g_trace.order_ok = 1;
    wpq_shm_consumer_init(&g_consumer, &g_state, on_window, on_event,
                          &g_trace);
    wpq_shm_consumer_set_meta_callbacks(&g_consumer, on_window_meta,
                                        on_event_meta);
    int fed_total = 0;
    for (int base = 0; base < TEST_TOTAL_FRAMES; base += TEST_BLOCK) {
        int count = TEST_TOTAL_FRAMES - base;
        if (count > TEST_BLOCK) count = TEST_BLOCK;
        for (int i = 0; i < count; i++) {
            int n = base + i;
            uint64_t seq = (uint64_t)n + (uint64_t)1;
            float samples[WPQ_CHANNELS];
            gen_signal(n, samples);
            uint64_t ts_ns = ts_for_seq(seq);
            uint32_t device_id = TEST_DEVICE;
            if (scen == SCEN_DEVICE_MISMATCH && in_sag(n)) device_id = 999999u;
            if (scen == SCEN_TS_ROLLBACK && in_sag(n)) {
                /* Equal to the last accepted frame's ts (seq 2048). */
                ts_ns = ts_for_seq((uint64_t)TEST_NORMAL_FRAMES);
            }
            if (scen == SCEN_RELATIVE_TS) {
                ts_ns = (seq - 1ULL) * TEST_NS_PER_FRAME;
            }
            stream_event_t ev;
            if (wpq_shm_encode(&ev, seq, ts_ns, device_id, 0u, samples) != 0) {
                fprintf(stderr, "FAIL encode seq=%llu\n",
                        (unsigned long long)seq);
                g_failures++;
                return -1;
            }
            if (scen == SCEN_CRC_TAMPER && in_sag(n)) {
                ((uint8_t *)&ev)[WPQ_SHM_SAMPLES_OFFSET] ^= 0x01u;
            }
            ring_write(&ev);
        }
        int fed = wpq_shm_pump(&g_consumer, fake_ring_read, NULL, (uint32_t)count);
        if (fed < 0) {
            fprintf(stderr, "FAIL pump returned %d\n", fed);
            g_failures++;
            return -1;
        }
        fed_total += fed;
    }
    return fed_total;
}

/* ---------------------------------------------------------------------- */
/* file / CFG / DAT readback helpers                                       */
/* ---------------------------------------------------------------------- */

static int make_temp_dir(char *out, size_t cap, const char *tag) {
    int n = snprintf(out, cap, "/tmp/wpqsct_%s_XXXXXX", tag);
    if (n > 0 && (size_t)n < cap && mkdtemp(out) != NULL) return 0;
    return -1;
}

static int join_path(char *out, size_t cap, const char *dir, const char *name) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= cap) return -1;
    return 0;
}

static int read_file_all(const char *path, unsigned char *buf, size_t cap,
                         size_t *len_out) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    size_t off = 0;
    for (;;) {
        if (off >= cap) {
            unsigned char extra = 0;
            ssize_t n = read(fd, &extra, 1);
            if (n < 0 && errno == EINTR) continue;
            (void)close(fd);
            if (n == 0) {
                *len_out = off;
                return 0;
            }
            return -1;
        }
        ssize_t n = read(fd, buf + off, cap - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            (void)close(fd);
            return -1;
        }
        if (n == 0) break;
        off += (size_t)n;
    }
    (void)close(fd);
    *len_out = off;
    return 0;
}

static int count_dir_entries(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        count++;
    }
    (void)closedir(d);
    return count;
}

static int path_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static void unlink_joined(const char *dir, const char *name) {
    char p[512];
    if (join_path(p, sizeof(p), dir, name) == 0) (void)unlink(p);
}

static int digits_at(const char *s, int pos, int n, int *out) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        char c = s[pos + i];
        if (c < '0' || c > '9') return -1;
        v = v * 10 + (c - '0');
    }
    *out = v;
    return 0;
}

static int64_t days_from_civil(int year, unsigned month, unsigned day) {
    int y = year - (month <= 2u ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    int mp = (int)month + ((int)month > 2 ? -3 : 9);
    unsigned doy = (153u * (unsigned)mp + 2u) / 5u + day - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

static int is_leap_year(int y) {
    return (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
}

static int parse_datetime_us(const char *s, int64_t *out) {
    if (!s || !out || strlen(s) != 26u) return -1;
    if (s[2] != '/' || s[5] != '/' || s[10] != ',' || s[13] != ':' ||
        s[16] != ':' || s[19] != '.') {
        return -1;
    }
    int day = 0, month = 0, year = 0, hh = 0, mm = 0, ss = 0, us = 0;
    if (digits_at(s, 0, 2, &day) || digits_at(s, 3, 2, &month) ||
        digits_at(s, 6, 4, &year) || digits_at(s, 11, 2, &hh) ||
        digits_at(s, 14, 2, &mm) || digits_at(s, 17, 2, &ss) ||
        digits_at(s, 20, 6, &us)) {
        return -1;
    }
    static const int kDays[12] = {31, 28, 31, 30, 31, 30,
                                  31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12 || day < 1) return -1;
    int dim = kDays[month - 1];
    if (month == 2 && is_leap_year(year)) dim = 29;
    if (day > dim || hh > 23 || mm > 59 || ss > 59 || us > 999999) return -1;
    int64_t days = days_from_civil(year, (unsigned)month, (unsigned)day);
    int64_t secs = days * 86400LL + (int64_t)hh * 3600LL + (int64_t)mm * 60LL +
                   (int64_t)ss;
    *out = secs * 1000000LL + (int64_t)us;
    return 0;
}

typedef struct {
    char line1[256];
    int64_t start_epoch_us;
    int64_t trigger_epoch_us;
    char line11[256];
    int line_count;
} parsed_cfg_t;

static int parse_cfg_text(const unsigned char *buf, size_t len,
                          parsed_cfg_t *out) {
    if (!buf || !out || len == 0u) return -1;
    memset(out, 0, sizeof(*out));
    size_t pos = 0;
    int line_no = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && buf[end] != '\n') end++;
        if (end == len) return -1;
        size_t llen = end - pos;
        if (llen == 0u || buf[pos + llen - 1u] != '\r') return -1;
        llen--;
        if (llen == 0u || llen >= 255u) return -1;
        char line[256];
        memcpy(line, buf + pos, llen);
        line[llen] = '\0';
        if (memchr(line, '\r', llen) != NULL) return -1;
        line_no++;
        if (line_no == 1) {
            memcpy(out->line1, line, llen + 1u);
        } else if (line_no == 11) {
            memcpy(out->line11, line, llen + 1u);
        } else if (line_no == 12) {
            if (parse_datetime_us(line, &out->start_epoch_us) != 0) return -1;
        } else if (line_no == 13) {
            if (parse_datetime_us(line, &out->trigger_epoch_us) != 0) {
                return -1;
            }
        }
        pos = end + 1u;
    }
    out->line_count = line_no;
    return line_no == 15 ? 0 : -1;
}

static uint32_t get_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static unsigned char g_cfg_buf[8192];
static unsigned char g_dat_buf[70000];

/* ---------------------------------------------------------------------- */
/* positive end-to-end                                                     */
/* ---------------------------------------------------------------------- */

static void test_positive_e2e(void) {
    printf("-- positive SHM -> COMTRADE end-to-end --\n");
    int fed = feed_scenario(SCEN_POSITIVE);
    expect_int("e2e fed 4608", fed, TEST_TOTAL_FRAMES);
    expect_u64("e2e frames_ok", g_consumer.frames_ok, TEST_TOTAL_FRAMES);
    expect_u64("e2e rejected_crc", g_consumer.rejected_crc, 0);
    expect_u64("e2e rejected_device_mismatch",
               g_consumer.rejected_device_mismatch, 0);
    expect_u64("e2e rejected_ts_rollback", g_consumer.rejected_ts_rollback,
               0);
    expect_u64("e2e ring_dropped", g_consumer.ring_dropped, 0);
    expect_true("e2e core capture_armed", wpq_capture_armed(&g_state));
    expect_true("e2e core capture_ready", wpq_capture_ready(&g_state));
    expect_u64("e2e core trigger seq", wpq_capture_trigger_seq(&g_state),
               TEST_TRIGGER_SEQ);
    expect_u64("e2e core trigger index", g_state.capture_trigger_index,
               TEST_TRIGGER_INDEX);
    expect_true("e2e have_capture_trigger",
                g_consumer.have_capture_trigger == 1 &&
                    g_consumer.have_bound_device == 1 &&
                    g_consumer.bound_device_id == TEST_DEVICE);

    wpq_shm_frame_meta_t trig;
    memset(&trig, 0, sizeof(trig));
    expect_int("e2e trigger getter ok",
               wpq_shm_consumer_capture_trigger(&g_consumer, &trig), 0);
    expect_u64("e2e trigger meta seq", trig.seq, TEST_TRIGGER_SEQ);
    expect_u64("e2e trigger meta ts", trig.ts_ns,
               ts_for_seq(TEST_TRIGGER_SEQ));
    expect_u64("e2e trigger meta device", trig.device_id, TEST_DEVICE);

    wpq_shm_frame_meta_t last;
    expect_int("e2e last getter ok",
               wpq_shm_consumer_last_frame(&g_consumer, &last), 0);
    expect_u64("e2e last seq", last.seq, TEST_TOTAL_FRAMES);
    expect_u64("e2e last ts", last.ts_ns, ts_for_seq(TEST_TOTAL_FRAMES));
    expect_u64("e2e last device", last.device_id, TEST_DEVICE);

    expect_int("e2e windows", (int)g_consumer.windows, 4);
    expect_int("e2e events", (int)g_consumer.events, 1);
    expect_int("e2e window old calls", g_trace.window_calls, 4);
    expect_int("e2e window meta calls", g_trace.window_meta_calls, 4);
    expect_int("e2e event old calls", g_trace.event_calls, 1);
    expect_int("e2e event meta calls", g_trace.event_meta_calls, 1);
    expect_true("e2e callback order old then meta", g_trace.order_ok);
    expect_int("e2e event type sag", (int)g_trace.last_event.type,
               (int)WPQ_EVENT_SAG);
    for (int i = 0; i < g_trace.window_meta_calls; i++) {
        expect_u64("e2e window meta seq = end_seq",
                   g_trace.window_meta[i].seq, g_trace.window_end_seq[i]);
        expect_u64("e2e window meta ts formula",
                   g_trace.window_meta[i].ts_ns,
                   ts_for_seq(g_trace.window_meta[i].seq));
        expect_u64("e2e window meta device", g_trace.window_meta[i].device_id,
                   TEST_DEVICE);
    }
    expect_u64("e2e event meta seq = end_frame_seq",
               g_trace.event_meta[0].seq,
               g_trace.event_end_seq[0]);
    expect_u64("e2e event meta ts formula", g_trace.event_meta[0].ts_ns,
               ts_for_seq(g_trace.event_meta[0].seq));
    expect_u64("e2e event meta device", g_trace.event_meta[0].device_id,
               TEST_DEVICE);

    char dir[256];
    expect_int("e2e mkdtemp", make_temp_dir(dir, sizeof(dir), "pos"), 0);
    char p_cfg[512];
    char p_dat[512];
    char p_tmp[512];
    expect_int("e2e join cfg", join_path(p_cfg, sizeof(p_cfg), dir, "cap.cfg"),
               0);
    expect_int("e2e join dat", join_path(p_dat, sizeof(p_dat), dir, "cap.dat"),
               0);

    wct_result_t res;
    int rc = wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", "EDGEC",
                                             &res);
    expect_int("e2e export rc", rc, WCT_OK);
    expect_u64("e2e export frames", res.frames, 3073u);
    expect_u64("e2e export dat_bytes", res.dat_bytes, TEST_DAT_BYTES);

    size_t cfg_len = 0;
    size_t dat_len = 0;
    expect_int("e2e read cfg",
               read_file_all(p_cfg, g_cfg_buf, sizeof(g_cfg_buf), &cfg_len),
               0);
    expect_int("e2e read dat",
               read_file_all(p_dat, g_dat_buf, sizeof(g_dat_buf), &dat_len),
               0);
    expect_u64("e2e dat size 61460", dat_len, TEST_DAT_BYTES);
    expect_u64("e2e cfg_bytes match", res.cfg_bytes, cfg_len);

    parsed_cfg_t pc;
    expect_int("e2e cfg parse", parse_cfg_text(g_cfg_buf, cfg_len, &pc), 0);
    expect_str("e2e cfg line1", pc.line1, "EDGEC,424242,1999");
    expect_str("e2e cfg line11", pc.line11, "12800,3073");
    int64_t want_trigger_us = (int64_t)(trig.ts_ns / 1000ULL);
    expect_u64("e2e cfg trigger epoch",
               (uint64_t)pc.trigger_epoch_us, (uint64_t)want_trigger_us);
    expect_u64("e2e cfg trigger epoch formula",
               (uint64_t)pc.trigger_epoch_us,
               (uint64_t)(TEST_EPOCH_US + TEST_TRIGGER_OFFSET_US));
    expect_u64("e2e cfg start epoch", (uint64_t)pc.start_epoch_us,
               (uint64_t)(want_trigger_us - 80000LL));
    expect_u64("e2e cfg trigger-start 80000",
               (uint64_t)(pc.trigger_epoch_us - pc.start_epoch_us), 80000u);
    uint32_t first_no = get_le32(g_dat_buf);
    uint32_t last_no = get_le32(g_dat_buf + (size_t)3072u * TEST_FRAME_BYTES);
    expect_u64("e2e dat first sample no", first_no, 1u);
    expect_u64("e2e dat last sample no", last_no, 3073u);

    expect_int("e2e dir entries 2", count_dir_entries(dir), 2);
    expect_int("e2e join dat.tmp",
               join_path(p_tmp, sizeof(p_tmp), dir, "cap.dat.tmp"), 0);
    expect_true("e2e no dat.tmp", !path_exists(p_tmp));
    expect_int("e2e join cfg.tmp",
               join_path(p_tmp, sizeof(p_tmp), dir, "cap.cfg.tmp"), 0);
    expect_true("e2e no cfg.tmp", !path_exists(p_tmp));

    /* Duplicate base must not overwrite or alter the existing CFG/DAT. */
    static unsigned char cfg_before[8192];
    static unsigned char dat_before[70000];
    memcpy(cfg_before, g_cfg_buf, cfg_len);
    memcpy(dat_before, g_dat_buf, dat_len);
    rc = wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", "EDGEC",
                                         &res);
    expect_int("e2e duplicate rc", rc, WCT_ERR_EXISTS);
    size_t again_cfg_len = 0;
    size_t again_dat_len = 0;
    expect_int("e2e reread cfg",
               read_file_all(p_cfg, g_cfg_buf, sizeof(g_cfg_buf),
                             &again_cfg_len),
               0);
    expect_int("e2e reread dat",
               read_file_all(p_dat, g_dat_buf, sizeof(g_dat_buf),
                             &again_dat_len),
               0);
    expect_true("e2e duplicate cfg unchanged",
                again_cfg_len == cfg_len &&
                    memcmp(g_cfg_buf, cfg_before, cfg_len) == 0);
    expect_true("e2e duplicate dat unchanged",
                again_dat_len == dat_len &&
                    memcmp(g_dat_buf, dat_before, dat_len) == 0);

    printf("evidence e2e positive: frames_ok=%llu trigger=(seq=%llu ts=%llu "
           "dev=%u) last=(seq=%llu) windows=%d events=%d meta=(win=%d ev=%d "
           "order=%d) line1='%s' trigger_us=%lld start_us=%lld delta=%lld "
           "dat=%zu first_no=%u last_no=%u entries=%d dup=ERR_EXISTS\n",
           (unsigned long long)g_consumer.frames_ok,
           (unsigned long long)trig.seq, (unsigned long long)trig.ts_ns,
           trig.device_id, (unsigned long long)last.seq,
           g_trace.window_calls, g_trace.event_calls,
           g_trace.window_meta_calls, g_trace.event_meta_calls,
           g_trace.order_ok, pc.line1, (long long)pc.trigger_epoch_us,
           (long long)pc.start_epoch_us,
           (long long)(pc.trigger_epoch_us - pc.start_epoch_us), dat_len,
           first_no, last_no, count_dir_entries(dir));

    unlink_joined(dir, "cap.cfg");
    unlink_joined(dir, "cap.dat");
    (void)rmdir(dir);
}

/* ---------------------------------------------------------------------- */
/* negative scenarios                                                      */
/* ---------------------------------------------------------------------- */

static void test_negative_tamper(void) {
    printf("-- negative CRC tamper on sag segment --\n");
    int fed = feed_scenario(SCEN_CRC_TAMPER);
    expect_int("crc fed", fed, TEST_TOTAL_FRAMES - TEST_SAG_FRAMES);
    expect_u64("crc rejected_crc == sag frames", g_consumer.rejected_crc,
               TEST_SAG_FRAMES);
    expect_u64("crc rejected_device_mismatch",
               g_consumer.rejected_device_mismatch, 0);
    expect_u64("crc rejected_ts_rollback", g_consumer.rejected_ts_rollback,
               0);
    expect_true("crc no capture",
                !wpq_capture_armed(&g_state) && !wpq_capture_ready(&g_state) &&
                    g_consumer.have_capture_trigger == 0);
    wpq_shm_frame_meta_t m;
    expect_int("crc no trigger getter",
               wpq_shm_consumer_capture_trigger(&g_consumer, &m), -1);

    char dir[256];
    expect_int("crc mkdtemp", make_temp_dir(dir, sizeof(dir), "crc"), 0);
    wct_result_t res;
    int rc = wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", "EDGEC",
                                             &res);
    expect_int("crc export rc", rc, WCT_ERR_SOURCE);
    expect_int("crc dir empty", count_dir_entries(dir), 0);
    printf("evidence e2e crc-tamper: fed=%d rejected_crc=%llu armed=%d "
           "ready=%d have_trigger=%d export_rc=%d entries=%d\n",
           fed, (unsigned long long)g_consumer.rejected_crc,
           wpq_capture_armed(&g_state) ? 1 : 0,
           wpq_capture_ready(&g_state) ? 1 : 0,
           g_consumer.have_capture_trigger, rc, count_dir_entries(dir));
    (void)rmdir(dir);
}

static void test_negative_device_mismatch(void) {
    printf("-- negative device mismatch on sag segment --\n");
    int fed = feed_scenario(SCEN_DEVICE_MISMATCH);
    expect_int("dev fed", fed, TEST_TOTAL_FRAMES - TEST_SAG_FRAMES);
    expect_u64("dev rejected_device_mismatch == sag frames",
               g_consumer.rejected_device_mismatch, TEST_SAG_FRAMES);
    expect_u64("dev rejected_crc", g_consumer.rejected_crc, 0);
    expect_u64("dev rejected_ts_rollback", g_consumer.rejected_ts_rollback,
               0);
    expect_true("dev no capture",
                !wpq_capture_armed(&g_state) && !wpq_capture_ready(&g_state) &&
                    g_consumer.have_capture_trigger == 0);
    expect_true("dev last_frame bound device",
                g_consumer.have_last_frame == 1 &&
                    g_consumer.last_frame.device_id == TEST_DEVICE &&
                    g_consumer.last_frame.seq == TEST_TOTAL_FRAMES &&
                    g_consumer.last_frame.ts_ns ==
                        ts_for_seq(TEST_TOTAL_FRAMES));
    expect_u64("dev bound device", g_consumer.bound_device_id, TEST_DEVICE);

    char dir[256];
    expect_int("dev mkdtemp", make_temp_dir(dir, sizeof(dir), "dev"), 0);
    wct_result_t res;
    int rc = wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", "EDGEC",
                                             &res);
    expect_int("dev export rc", rc, WCT_ERR_SOURCE);
    expect_int("dev dir empty", count_dir_entries(dir), 0);
    printf("evidence e2e device-mismatch: fed=%d rejected_dev=%llu "
           "last=(seq=%llu dev=%u) armed=%d ready=%d export_rc=%d "
           "entries=%d\n",
           fed, (unsigned long long)g_consumer.rejected_device_mismatch,
           (unsigned long long)g_consumer.last_frame.seq,
           g_consumer.last_frame.device_id,
           wpq_capture_armed(&g_state) ? 1 : 0,
           wpq_capture_ready(&g_state) ? 1 : 0, rc, count_dir_entries(dir));
    (void)rmdir(dir);
}

static void test_negative_ts_rollback(void) {
    printf("-- negative ts rollback on sag segment --\n");
    int fed = feed_scenario(SCEN_TS_ROLLBACK);
    expect_int("ts fed", fed, TEST_TOTAL_FRAMES - TEST_SAG_FRAMES);
    expect_u64("ts rejected_ts_rollback == sag frames",
               g_consumer.rejected_ts_rollback, TEST_SAG_FRAMES);
    expect_u64("ts rejected_crc", g_consumer.rejected_crc, 0);
    expect_u64("ts rejected_device_mismatch",
               g_consumer.rejected_device_mismatch, 0);
    expect_true("ts no capture",
                !wpq_capture_armed(&g_state) && !wpq_capture_ready(&g_state) &&
                    g_consumer.have_capture_trigger == 0);
    expect_true("ts last_frame correct",
                g_consumer.have_last_frame == 1 &&
                    g_consumer.last_frame.seq == TEST_TOTAL_FRAMES &&
                    g_consumer.last_frame.device_id == TEST_DEVICE);

    char dir[256];
    expect_int("ts mkdtemp", make_temp_dir(dir, sizeof(dir), "ts"), 0);
    wct_result_t res;
    int rc = wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", "EDGEC",
                                             &res);
    expect_int("ts export rc", rc, WCT_ERR_SOURCE);
    expect_int("ts dir empty", count_dir_entries(dir), 0);
    printf("evidence e2e ts-rollback: fed=%d rejected_ts=%llu armed=%d "
           "ready=%d export_rc=%d entries=%d\n",
           fed, (unsigned long long)g_consumer.rejected_ts_rollback,
           wpq_capture_armed(&g_state) ? 1 : 0,
           wpq_capture_ready(&g_state) ? 1 : 0, rc, count_dir_entries(dir));
    (void)rmdir(dir);
}

static void test_negative_relative_ts(void) {
    printf("-- negative relative (non-epoch) timestamps --\n");
    int fed = feed_scenario(SCEN_RELATIVE_TS);
    expect_int("rel fed", fed, TEST_TOTAL_FRAMES);
    expect_true("rel capture ready",
                wpq_capture_ready(&g_state) &&
                    g_consumer.have_capture_trigger == 1);
    wpq_shm_frame_meta_t trig;
    expect_int("rel trigger getter",
               wpq_shm_consumer_capture_trigger(&g_consumer, &trig), 0);
    expect_u64("rel trigger seq", trig.seq, TEST_TRIGGER_SEQ);
    expect_u64("rel trigger ts", trig.ts_ns,
               (TEST_TRIGGER_SEQ - 1ULL) * TEST_NS_PER_FRAME);

    char dir[256];
    expect_int("rel mkdtemp", make_temp_dir(dir, sizeof(dir), "rel"), 0);
    wct_result_t res;
    int rc = wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", "EDGEC",
                                             &res);
    expect_int("rel export rc ERR_ARG", rc, WCT_ERR_ARG);
    expect_int("rel dir empty", count_dir_entries(dir), 0);
    printf("evidence e2e relative-ts: trigger=(seq=%llu ts=%llu) export_rc=%d "
           "entries=%d\n",
           (unsigned long long)trig.seq, (unsigned long long)trig.ts_ns, rc,
           count_dir_entries(dir));
    (void)rmdir(dir);
}

static void test_negative_meta_tamper_and_args(void) {
    printf("-- negative tampered capture_trigger meta + arg validation --\n");
    (void)feed_scenario(SCEN_POSITIVE);
    expect_true("meta tamper baseline ready",
                wpq_capture_ready(&g_state) &&
                    g_consumer.have_capture_trigger == 1);

    char dir[256];
    expect_int("meta mkdtemp", make_temp_dir(dir, sizeof(dir), "meta"), 0);
    wct_result_t res;
    uint64_t saved_seq = g_consumer.capture_trigger.seq;
    g_consumer.capture_trigger.seq = saved_seq + 1ULL;
    int seq_tamper_rc = wpq_shm_export_capture_comtrade(
        &g_consumer, dir, "cap", "EDGEC", &res);
    expect_int("meta tamper seq rc", seq_tamper_rc, WCT_ERR_SOURCE);
    expect_int("meta tamper seq dir empty", count_dir_entries(dir), 0);
    g_consumer.capture_trigger.seq = saved_seq;
    uint32_t saved_dev = g_consumer.capture_trigger.device_id;
    g_consumer.capture_trigger.device_id = saved_dev + 1u;
    int dev_tamper_rc = wpq_shm_export_capture_comtrade(
        &g_consumer, dir, "cap", "EDGEC", &res);
    expect_int("meta tamper dev rc", dev_tamper_rc, WCT_ERR_SOURCE);
    expect_int("meta tamper dev dir empty", count_dir_entries(dir), 0);
    g_consumer.capture_trigger.device_id = saved_dev;
    uint64_t saved_ts = g_consumer.capture_trigger.ts_ns;
    g_consumer.capture_trigger.ts_ns = UINT64_MAX;
    int ts_tamper_rc = wpq_shm_export_capture_comtrade(
        &g_consumer, dir, "cap", "EDGEC", &res);
    expect_int("meta tamper ts overflow rc", ts_tamper_rc, WCT_ERR_ARG);
    expect_int("meta tamper ts overflow dir empty", count_dir_entries(dir),
               0);
    g_consumer.capture_trigger.ts_ns = saved_ts;

    /* Argument and NULL-source fail-closed checks; all must leave dir empty. */
    expect_int("arg dir NULL",
               wpq_shm_export_capture_comtrade(&g_consumer, NULL, "cap",
                                               "EDGEC", &res),
               WCT_ERR_ARG);
    expect_int("arg dir empty",
               wpq_shm_export_capture_comtrade(&g_consumer, "", "cap",
                                               "EDGEC", &res),
               WCT_ERR_ARG);
    expect_int("arg base NULL",
               wpq_shm_export_capture_comtrade(&g_consumer, dir, NULL,
                                               "EDGEC", &res),
               WCT_ERR_ARG);
    expect_int("arg base empty",
               wpq_shm_export_capture_comtrade(&g_consumer, dir, "", "EDGEC",
                                               &res),
               WCT_ERR_ARG);
    expect_int("arg station NULL",
               wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", NULL,
                                               &res),
               WCT_ERR_ARG);
    expect_int("arg station empty",
               wpq_shm_export_capture_comtrade(&g_consumer, dir, "cap", "",
                                               &res),
               WCT_ERR_ARG);
    expect_int("arg consumer NULL",
               wpq_shm_export_capture_comtrade(NULL, dir, "cap", "EDGEC",
                                               &res),
               WCT_ERR_SOURCE);
    wpq_shm_consumer_t no_core = g_consumer;
    no_core.core = NULL;
    expect_int("arg core NULL",
               wpq_shm_export_capture_comtrade(&no_core, dir, "cap", "EDGEC",
                                               &res),
               WCT_ERR_SOURCE);
    expect_int("arg dir still empty", count_dir_entries(dir), 0);

    /* Not-ready consumer fails closed as SOURCE. */
    static wpq_state_t fresh;
    wpq_init(&fresh, NULL);
    wpq_shm_consumer_t not_ready;
    wpq_shm_consumer_init(&not_ready, &fresh, NULL, NULL, NULL);
    expect_int("arg not ready",
               wpq_shm_export_capture_comtrade(&not_ready, dir, "cap",
                                               "EDGEC", &res),
               WCT_ERR_SOURCE);
    expect_int("arg dir empty after not ready", count_dir_entries(dir), 0);

    printf("evidence e2e meta-tamper: seq_tamper_rc=%d dev_tamper_rc=%d "
           "arg_errors=ERR_ARG source_errors=ERR_SOURCE entries=%d\n",
           seq_tamper_rc, dev_tamper_rc, count_dir_entries(dir));
    (void)rmdir(dir);
}

int main(void) {
    test_positive_e2e();
    test_negative_tamper();
    test_negative_device_mismatch();
    test_negative_ts_rollback();
    test_negative_relative_ts();
    test_negative_meta_tamper_and_args();
    if (g_failures) {
        fprintf(stderr, "waveform-pq shm->comtrade e2e test FAIL (%d failures)\n",
                g_failures);
        return 1;
    }
    printf("waveform-pq shm->comtrade e2e test PASS\n");
    return 0;
}
