/* waveform-pq COMTRADE export test (gcc-run, standalone main, no heap).
 *
 * Independent parser readback checks (test-side CFG/DAT parsing does not call
 * encoder internals): hand-computed scaling/rounding/saturation, timestamps,
 * civil date conversion, 15-line CFG fields, capture export RMS/point compare,
 * atomic file publish / no-overwrite / invalid base / read-only dir, negative
 * sink/source/config/truncation cases, and bounded sizeof evidence.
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
#include <sys/wait.h>
#include <unistd.h>

#include "waveform_comtrade.h"
#include "waveform_pq.h"

#define TEST_PI 3.14159265358979323846
#define TEST_SQRT2 1.41421356237309504880
/* 2027-01-02T03:04:05.123456Z */
#define TEST_EPOCH_US 1798859045123456LL
#define TEST_FS 12800.0
#define TEST_FRAME_BYTES 20u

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

static void expect_double(const char *name, double got, double want,
                          double tol) {
    if (!(fabs(got - want) <= tol)) {
        fprintf(stderr, "FAIL %s: got %.9f want %.9f tol %.9f\n", name, got,
                want, tol);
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

static void set_str(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void fill_cfg(wct_config_t *cfg, const char *station,
                     const char *device, double fs, double f_nom,
                     int64_t start_us, uint32_t trigger_off,
                     uint32_t frames) {
    memset(cfg, 0, sizeof(*cfg));
    set_str(cfg->station, sizeof(cfg->station), station);
    set_str(cfg->device_id, sizeof(cfg->device_id), device);
    cfg->fs_hz = fs;
    cfg->f_nominal_hz = f_nom;
    cfg->start_epoch_us = start_us;
    cfg->trigger_offset_frames = trigger_off;
    cfg->frame_count = frames;
}

/* ---------------------------------------------------------------------- */
/* independent in-memory sink                                              */
/* ---------------------------------------------------------------------- */

typedef struct {
    unsigned char *buf;
    size_t cap;
    size_t len;
    int fail_short;
    size_t fail_after;
} mem_sink_t;

static int mem_write(void *ctx, const void *buf, size_t len) {
    mem_sink_t *s = (mem_sink_t *)ctx;
    if (s->fail_short) {
        if (s->len >= s->fail_after) return -1;
        size_t room = s->fail_after - s->len;
        if (len > room) {
            if (room > 0u) {
                if (s->len > s->cap || room > s->cap - s->len) return -1;
                memcpy(s->buf + s->len, buf, room);
                s->len += room;
            }
            return -1;
        }
    }
    if (s->len > s->cap || len > s->cap - s->len) return -1;
    if (len > 0u) memcpy(s->buf + s->len, buf, len);
    s->len += len;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* independent CFG/DAT parser                                              */
/* ---------------------------------------------------------------------- */

typedef struct {
    char station[64];
    char device_id[64];
    int revision;
    int analog_count;
    int digital_count;
    char ch_name[6][8];
    char ch_phase[6][8];
    char ch_unit[6][8];
    char ch_a_str[6][16];
    double ch_a[6];
    double f_nominal;
    int nrates;
    double fs;
    uint32_t frame_count;
    char start_str[40];
    char trigger_str[40];
    int64_t start_epoch_us;
    int64_t trigger_epoch_us;
    char file_type[16];
    double timemult;
} parsed_cfg_t;

static const char *const kNames[6] = {"Va", "Vb", "Vc", "Ia", "Ib", "Ic"};
static const char *const kPhases[6] = {"A", "B", "C", "A", "B", "C"};
static const char *const kUnits[6] = {"V", "V", "V", "A", "A", "A"};
static const char *const kAStrs[6] = {"0.02", "0.02", "0.02",
                                      "0.001", "0.001", "0.001"};
static const double kAValues[6] = {0.02, 0.02, 0.02, 0.001, 0.001, 0.001};
static const char *const kPrimary[6] = {"220", "220", "220", "5", "5", "5"};
static const char *const kSecondary[6] = {"220", "220", "220", "5", "5", "5"};

static int copy_exact(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) return -1;
    memcpy(dst, src, n + 1u);
    return 0;
}

static int parse_double_full(const char *s, double *out) {
    if (!s || !*s || !out) return -1;
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || *end != '\0' || errno == ERANGE || !isfinite(v)) return -1;
    *out = v;
    return 0;
}

static int parse_uint_full(const char *s, uint32_t *out) {
    if (!s || !*s || !out) return -1;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
    }
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '\0' || errno == ERANGE || v > 0xffffffffUL) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static int split_csv(char *line, char *fields[], int max_fields, int *count) {
    if (!line || !fields || max_fields <= 0 || !count) return -1;
    int n = 0;
    fields[n++] = line;
    for (char *p = line; *p; p++) {
        if (*p == ',') {
            *p = '\0';
            if (n >= max_fields) return -1;
            fields[n++] = p + 1;
        }
    }
    *count = n;
    return 0;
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
    unsigned doy =
        (153u * (unsigned)mp + 2u) / 5u + day - 1u;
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

static int parse_cfg(const char *text, size_t len, parsed_cfg_t *out) {
    if (!text || !out || len == 0u) return -1;
    memset(out, 0, sizeof(*out));
    size_t pos = 0;
    int line_no = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') end++;
        if (end == len) return -1; /* require newline-terminated lines */
        size_t llen = end - pos;
        if (llen == 0u) return -1;
        if (text[pos + llen - 1u] == '\r') llen--;
        if (llen == 0u || llen >= 512u) return -1;
        char line[512];
        memcpy(line, text + pos, llen);
        line[llen] = '\0';
        for (size_t k = 0; k < llen; k++) {
            if (line[k] == '\r') return -1;
        }
        line_no++;
        if (line_no > 15) return -1;
        if (line_no == 1) {
            char *fields[8];
            int nf = 0;
            if (split_csv(line, fields, 8, &nf) != 0 || nf != 3) return -1;
            if (copy_exact(out->station, sizeof(out->station), fields[0]) != 0 ||
                copy_exact(out->device_id, sizeof(out->device_id),
                           fields[1]) != 0) {
                return -1;
            }
            uint32_t rev = 0;
            if (parse_uint_full(fields[2], &rev) != 0 || rev != 1999u) {
                return -1;
            }
            out->revision = (int)rev;
        } else if (line_no == 2) {
            char *fields[8];
            int nf = 0;
            if (split_csv(line, fields, 8, &nf) != 0 || nf != 3) return -1;
            if (strcmp(fields[0], "6") != 0 || strcmp(fields[1], "6A") != 0 ||
                strcmp(fields[2], "0D") != 0) {
                return -1;
            }
            out->analog_count = 6;
            out->digital_count = 0;
        } else if (line_no >= 3 && line_no <= 8) {
            int ch = line_no - 3;
            char *fields[16];
            int nf = 0;
            if (split_csv(line, fields, 16, &nf) != 0 || nf != 13) return -1;
            uint32_t idx = 0;
            if (parse_uint_full(fields[0], &idx) != 0 ||
                idx != (uint32_t)(ch + 1)) {
                return -1;
            }
            if (strcmp(fields[1], kNames[ch]) != 0 ||
                strcmp(fields[2], kPhases[ch]) != 0 || fields[3][0] != '\0' ||
                strcmp(fields[4], kUnits[ch]) != 0 ||
                strcmp(fields[6], "0") != 0 || strcmp(fields[7], "0") != 0 ||
                strcmp(fields[8], "-32767") != 0 ||
                strcmp(fields[9], "32767") != 0 ||
                strcmp(fields[10], kPrimary[ch]) != 0 ||
                strcmp(fields[11], kSecondary[ch]) != 0 ||
                strcmp(fields[12], "S") != 0) {
                return -1;
            }
            if (strcmp(fields[5], kAStrs[ch]) != 0 ||
                strchr(fields[5], 'e') != NULL || strchr(fields[5], 'E') != NULL) {
                return -1;
            }
            double a = 0.0;
            if (parse_double_full(fields[5], &a) != 0 ||
                fabs(a - kAValues[ch]) > 1e-12) {
                return -1;
            }
            if (copy_exact(out->ch_name[ch], sizeof(out->ch_name[ch]),
                           fields[1]) != 0 ||
                copy_exact(out->ch_phase[ch], sizeof(out->ch_phase[ch]),
                           fields[2]) != 0 ||
                copy_exact(out->ch_unit[ch], sizeof(out->ch_unit[ch]),
                           fields[4]) != 0 ||
                copy_exact(out->ch_a_str[ch], sizeof(out->ch_a_str[ch]),
                           fields[5]) != 0) {
                return -1;
            }
            out->ch_a[ch] = a;
        } else if (line_no == 9) {
            char *fields[4];
            int nf = 0;
            if (split_csv(line, fields, 4, &nf) != 0 || nf != 1) return -1;
            if (parse_double_full(fields[0], &out->f_nominal) != 0) return -1;
        } else if (line_no == 10) {
            char *fields[4];
            int nf = 0;
            if (split_csv(line, fields, 4, &nf) != 0 || nf != 1) return -1;
            uint32_t nr = 0;
            if (parse_uint_full(fields[0], &nr) != 0 || nr != 1u) return -1;
            out->nrates = (int)nr;
        } else if (line_no == 11) {
            char *fields[4];
            int nf = 0;
            if (split_csv(line, fields, 4, &nf) != 0 || nf != 2) return -1;
            if (parse_double_full(fields[0], &out->fs) != 0) return -1;
            if (parse_uint_full(fields[1], &out->frame_count) != 0) return -1;
        } else if (line_no == 12) {
            if (copy_exact(out->start_str, sizeof(out->start_str), line) != 0) {
                return -1;
            }
            if (parse_datetime_us(line, &out->start_epoch_us) != 0) return -1;
        } else if (line_no == 13) {
            if (copy_exact(out->trigger_str, sizeof(out->trigger_str), line) !=
                0) {
                return -1;
            }
            if (parse_datetime_us(line, &out->trigger_epoch_us) != 0) return -1;
        } else if (line_no == 14) {
            if (copy_exact(out->file_type, sizeof(out->file_type), line) != 0) {
                return -1;
            }
            if (strcmp(line, "BINARY") != 0) return -1;
        } else if (line_no == 15) {
            if (parse_double_full(line, &out->timemult) != 0) return -1;
            if (out->timemult != 1.0) return -1;
        }
        pos = end + 1u;
    }
    if (line_no != 15) return -1;
    if (out->analog_count != 6 || out->digital_count != 0) return -1;
    return 0;
}

static uint32_t get_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int16_t get_le16_signed(const unsigned char *p) {
    uint16_t u = (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
    return (int16_t)u;
}

static void parse_frame_at(const unsigned char *dat, uint32_t idx,
                           uint32_t *sample_no, uint32_t *ts_us,
                           int16_t counts[6]) {
    const unsigned char *p = dat + (size_t)idx * TEST_FRAME_BYTES;
    if (sample_no) *sample_no = get_le32(p);
    if (ts_us) *ts_us = get_le32(p + 4);
    if (counts) {
        for (int ch = 0; ch < 6; ch++) {
            counts[ch] = get_le16_signed(p + 8 + 2 * ch);
        }
    }
}

/* Independent structural validation: exact byte count, sequential sample
 * numbers, non-decreasing timestamps.  Any truncation must fail. */
static int parse_dat_validate(const unsigned char *dat, size_t len,
                              uint32_t expected_frames) {
    if (!dat || expected_frames == 0u) return -1;
    if (len != (size_t)expected_frames * TEST_FRAME_BYTES) return -1;
    uint32_t prev_ts = 0;
    for (uint32_t idx = 0; idx < expected_frames; idx++) {
        uint32_t sample_no = 0;
        uint32_t ts = 0;
        parse_frame_at(dat, idx, &sample_no, &ts, NULL);
        if (sample_no != idx + 1u) return -1;
        if (idx > 0u && ts < prev_ts) return -1;
        prev_ts = ts;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* hand scaling / CFG / timestamps                                         */
/* ---------------------------------------------------------------------- */

typedef struct {
    int fail_at;
    int nonfinite_at;
    int nonfinite_ch;
} hand_src_t;

static int hand_frame_fn(void *ctx, uint32_t idx, float out[6]) {
    const hand_src_t *s = (const hand_src_t *)ctx;
    if (s && s->fail_at >= 0 && (int)idx == s->fail_at) return -1;
    for (int ch = 0; ch < 6; ch++) out[ch] = 0.0f;
    if (s && s->nonfinite_at >= 0 && (int)idx == s->nonfinite_at) {
        int ch = s->nonfinite_ch;
        if (ch < 0 || ch > 5) ch = 0;
        out[ch] = NAN;
        return 0;
    }
    if (idx == 0u) {
        out[WPQ_CH_VA] = 100.0f;
        out[WPQ_CH_VB] = -0.03f;
        out[WPQ_CH_VC] = 0.03f;
        out[WPQ_CH_IA] = 1.25f;
        out[WPQ_CH_IB] = -1.25f;
        out[WPQ_CH_IC] = 0.0f;
    } else if (idx == 1u) {
        out[WPQ_CH_VA] = 1000.0f;
    } else if (idx == 2u) {
        out[WPQ_CH_VA] = -1000.0f;
    }
    return 0;
}

static void test_hand_scaling_and_cfg(void) {
    printf("-- hand-computed scaling / CFG / timestamps --\n");
    wct_config_t cfg;
    fill_cfg(&cfg, "TESTSTN", "WCT-DEV", TEST_FS, 50.0, TEST_EPOCH_US, 1u, 3u);
    expect_int("hand config valid", wct_validate_config(&cfg), WCT_OK);

    static unsigned char cfg_buf[2048];
    unsigned char dat_buf[256];
    memset(cfg_buf, 0, sizeof(cfg_buf));
    memset(dat_buf, 0, sizeof(dat_buf));
    mem_sink_t cfg_sink = {cfg_buf, sizeof(cfg_buf), 0, 0, 0};
    mem_sink_t dat_sink = {dat_buf, sizeof(dat_buf), 0, 0, 0};
    hand_src_t src = {-1, -1, 0};
    wct_result_t res;
    int rc = wct_export(&cfg, hand_frame_fn, &src, mem_write, &cfg_sink,
                        mem_write, &dat_sink, &res);
    expect_int("hand export rc", rc, WCT_OK);
    expect_u64("hand cfg_bytes", res.cfg_bytes, (uint64_t)cfg_sink.len);
    expect_u64("hand dat_bytes", res.dat_bytes, 3u * TEST_FRAME_BYTES);
    expect_u64("hand frames", res.frames, 3u);
    expect_u64("hand saturated_samples", res.saturated_samples, 2u);
    expect_u64("hand sink dat len", dat_sink.len, 3u * TEST_FRAME_BYTES);

    uint32_t sample_no = 0;
    uint32_t ts = 0;
    int16_t counts[6];
    int16_t f0_counts[6];
    parse_frame_at(dat_buf, 0, &sample_no, &ts, counts);
    memcpy(f0_counts, counts, sizeof(f0_counts));
    expect_u64("hand f0 sample_no", sample_no, 1u);
    expect_u64("hand f0 ts_us", ts, 0u);
    expect_int("hand Va 100.0", counts[0], 5000);
    expect_int("hand Vb -0.03 half away", counts[1], -2);
    expect_int("hand Vc +0.03 half away", counts[2], 2);
    expect_int("hand Ia 1.25", counts[3], 1250);
    expect_int("hand Ib -1.25", counts[4], -1250);
    expect_int("hand Ic 0.0", counts[5], 0);
    parse_frame_at(dat_buf, 1, &sample_no, &ts, counts);
    expect_u64("hand f1 sample_no", sample_no, 2u);
    expect_u64("hand f1 ts_us", ts, 78u);
    expect_int("hand Va 1000 clamp", counts[0], 32767);
    parse_frame_at(dat_buf, 2, &sample_no, &ts, counts);
    expect_u64("hand f2 sample_no", sample_no, 3u);
    expect_u64("hand f2 ts_us", ts, 156u);
    expect_int("hand Va -1000 clamp", counts[0], -32767);

    expect_true("hand dat parses", parse_dat_validate(dat_buf, dat_sink.len,
                                                     3u) == 0);
    expect_true("truncated dat -1 byte rejected",
                parse_dat_validate(dat_buf, dat_sink.len - 1u, 3u) != 0);
    expect_true("truncated dat -1 frame rejected",
                parse_dat_validate(dat_buf, dat_sink.len - TEST_FRAME_BYTES,
                                   3u) != 0);

    cfg_buf[cfg_sink.len] = '\0';
    expect_true("cfg CRLF terminated",
                cfg_sink.len >= 2u && cfg_buf[cfg_sink.len - 2u] == '\r' &&
                    cfg_buf[cfg_sink.len - 1u] == '\n');
    int crlf_ok = 1;
    for (size_t k = 0; k < cfg_sink.len; k++) {
        if (cfg_buf[k] == '\n' && (k == 0u || cfg_buf[k - 1u] != '\r')) {
            crlf_ok = 0;
        }
    }
    expect_true("cfg has only CRLF line endings", crlf_ok);

    parsed_cfg_t pc;
    expect_int("hand cfg parses", parse_cfg((const char *)cfg_buf,
                                            cfg_sink.len, &pc), 0);
    expect_str("cfg station", pc.station, "TESTSTN");
    expect_str("cfg device", pc.device_id, "WCT-DEV");
    expect_int("cfg revision 1999", pc.revision, 1999);
    expect_int("cfg analog_count", pc.analog_count, 6);
    expect_int("cfg digital_count", pc.digital_count, 0);
    for (int ch = 0; ch < 6; ch++) {
        expect_str("cfg ch name", pc.ch_name[ch], kNames[ch]);
        expect_str("cfg ch a str", pc.ch_a_str[ch], kAStrs[ch]);
        expect_double("cfg ch a value", pc.ch_a[ch], kAValues[ch], 1e-12);
    }
    expect_double("cfg f_nominal", pc.f_nominal, 50.0, 1e-12);
    expect_int("cfg nrates", pc.nrates, 1);
    expect_double("cfg fs", pc.fs, TEST_FS, 1e-12);
    expect_u64("cfg endsamp/frame_count", pc.frame_count, 3u);
    expect_str("cfg file_type", pc.file_type, "BINARY");
    expect_double("cfg timemult", pc.timemult, 1.0, 0.0);
    expect_u64("cfg start epoch", (uint64_t)pc.start_epoch_us,
               (uint64_t)TEST_EPOCH_US);
    expect_u64("cfg trigger epoch", (uint64_t)pc.trigger_epoch_us,
               (uint64_t)(TEST_EPOCH_US + 78LL));
    expect_u64("cfg trigger-start us",
               (uint64_t)(pc.trigger_epoch_us - pc.start_epoch_us), 78u);
    expect_str("cfg start datetime", pc.start_str,
               "02/01/2027,03:04:05.123456");
    expect_str("cfg trigger datetime", pc.trigger_str,
               "02/01/2027,03:04:05.123534");
    expect_true("cfg line 11 is 12800,3",
                strstr((char *)cfg_buf, "\r\n12800,3\r\n") != NULL);

    printf("evidence hand: f0_counts=[%d,%d,%d,%d,%d,%d] sat=%llu "
           "ts=[%u,%u,%u] dat_bytes=%llu cfg_bytes=%llu\n",
           f0_counts[0], f0_counts[1], f0_counts[2], f0_counts[3],
           f0_counts[4], f0_counts[5],
           (unsigned long long)res.saturated_samples, 0u, 78u, 156u,
           (unsigned long long)res.dat_bytes,
           (unsigned long long)res.cfg_bytes);
    printf("evidence cfg-parse: station=%s device=%s rev=%d A=%dD=%d "
           "a=[%s,%s,%s,%s,%s,%s] endsamp=%u file=%s timemult=%.0f "
           "start='%s' trigger='%s' delta_us=%lld\n",
           pc.station, pc.device_id, pc.revision, pc.analog_count,
           pc.digital_count, pc.ch_a_str[0], pc.ch_a_str[1], pc.ch_a_str[2],
           pc.ch_a_str[3], pc.ch_a_str[4], pc.ch_a_str[5], pc.frame_count,
           pc.file_type, pc.timemult, pc.start_str, pc.trigger_str,
           (long long)(pc.trigger_epoch_us - pc.start_epoch_us));
    printf("evidence truncation: full_ok=%d minus1=%d minus_frame=%d\n",
           parse_dat_validate(dat_buf, dat_sink.len, 3u) == 0 ? 1 : 0,
           parse_dat_validate(dat_buf, dat_sink.len - 1u, 3u) != 0 ? 1 : 0,
           parse_dat_validate(dat_buf, dat_sink.len - TEST_FRAME_BYTES, 3u) !=
                   0
               ? 1
               : 0);
}

static void check_date_string(int64_t epoch_us, const char *want) {
    wct_config_t cfg;
    fill_cfg(&cfg, "S", "D", TEST_FS, 50.0, epoch_us, 0u, 1u);
    static unsigned char buf[1024];
    memset(buf, 0, sizeof(buf));
    mem_sink_t sink = {buf, sizeof(buf), 0, 0, 0};
    uint64_t bytes = 0;
    int rc = wct_write_cfg(&cfg, mem_write, &sink, &bytes);
    expect_int("date cfg rc", rc, WCT_OK);
    expect_u64("date cfg bytes", bytes, (uint64_t)sink.len);
    buf[sink.len] = '\0';
    parsed_cfg_t pc;
    expect_int("date cfg parse", parse_cfg((const char *)buf, sink.len, &pc),
               0);
    expect_str("date string", pc.start_str, want);
}

static void test_date_conversion(void) {
    printf("-- civil date conversion --\n");
    check_date_string(TEST_EPOCH_US, "02/01/2027,03:04:05.123456");
    check_date_string(0, "01/01/1970,00:00:00.000000");
    printf("evidence dates: epoch_us=%lld -> '%s'; epoch_us=0 -> "
           "'01/01/1970,00:00:00.000000'\n",
           (long long)TEST_EPOCH_US, "02/01/2027,03:04:05.123456");
}

/* ---------------------------------------------------------------------- */
/* fail-closed config validation                                           */
/* ---------------------------------------------------------------------- */

static void expect_cfg_rejected(const char *name, const wct_config_t *cfg) {
    unsigned char buf[512];
    memset(buf, 0, sizeof(buf));
    mem_sink_t sink = {buf, sizeof(buf), 0, 0, 0};
    uint64_t bytes = 12345u;
    int rc = wct_write_cfg(cfg, mem_write, &sink, &bytes);
    expect_true(name, rc == WCT_ERR_ARG && sink.len == 0u && bytes == 0u);
}

static void test_cfg_validation(void) {
    printf("-- fail-closed config validation --\n");
    wct_config_t cfg;
    fill_cfg(&cfg, "STN", "DEV", TEST_FS, 50.0, TEST_EPOCH_US, 1u, 10u);
    int cases = 0;

    wct_config_t bad = cfg;
    set_str(bad.station, sizeof(bad.station), "SUB,STN");
    expect_cfg_rejected("station comma rejected", &bad);
    cases++;
    bad = cfg;
    set_str(bad.station, sizeof(bad.station), "");
    expect_cfg_rejected("station empty rejected", &bad);
    cases++;
    bad = cfg;
    set_str(bad.station, sizeof(bad.station), "A\nB");
    expect_cfg_rejected("station CR/LF rejected", &bad);
    cases++;
    bad = cfg;
    set_str(bad.station, sizeof(bad.station), "A\tB");
    expect_cfg_rejected("station nonprintable rejected", &bad);
    cases++;
    bad = cfg;
    bad.station[0] = 'A';
    bad.station[1] = (char)0x7f;
    bad.station[2] = '\0';
    expect_cfg_rejected("station DEL rejected", &bad);
    cases++;
    bad = cfg;
    set_str(bad.device_id, sizeof(bad.device_id), "");
    expect_cfg_rejected("device empty rejected", &bad);
    cases++;
    bad = cfg;
    set_str(bad.device_id, sizeof(bad.device_id), "D,EV");
    expect_cfg_rejected("device comma rejected", &bad);
    cases++;
    bad = cfg;
    bad.frame_count = 0u;
    bad.trigger_offset_frames = 0u;
    expect_cfg_rejected("frame_count=0 rejected", &bad);
    cases++;
    bad = cfg;
    bad.frame_count = 1048577u;
    expect_cfg_rejected("frame_count>1048576 rejected", &bad);
    cases++;
    bad = cfg;
    bad.trigger_offset_frames = bad.frame_count;
    expect_cfg_rejected("trigger_offset>=frame_count rejected", &bad);
    cases++;
    bad = cfg;
    bad.fs_hz = 0.0;
    expect_cfg_rejected("fs=0 rejected", &bad);
    cases++;
    bad = cfg;
    bad.fs_hz = -1.0;
    expect_cfg_rejected("fs<0 rejected", &bad);
    cases++;
    bad = cfg;
    bad.fs_hz = NAN;
    expect_cfg_rejected("fs=NaN rejected", &bad);
    cases++;
    bad = cfg;
    bad.fs_hz = INFINITY;
    expect_cfg_rejected("fs=Inf rejected", &bad);
    cases++;
    bad = cfg;
    bad.f_nominal_hz = 0.0;
    expect_cfg_rejected("f_nominal=0 rejected", &bad);
    cases++;
    bad = cfg;
    bad.f_nominal_hz = NAN;
    expect_cfg_rejected("f_nominal=NaN rejected", &bad);
    cases++;
    bad = cfg;
    bad.start_epoch_us = -1;
    expect_cfg_rejected("epoch<1970 rejected", &bad);
    cases++;
    bad = cfg;
    bad.start_epoch_us = 4102444800000000LL;
    expect_cfg_rejected("epoch>=2100 rejected", &bad);
    cases++;
    bad = cfg;
    bad.fs_hz = 0.1;
    bad.frame_count = 1000u;
    bad.trigger_offset_frames = 0u;
    expect_cfg_rejected("timestamp overflow uint32 rejected", &bad);
    cases++;
    bad = cfg;
    expect_true("NULL cfg rejected", wct_validate_config(NULL) == WCT_ERR_ARG);
    expect_true("NULL cfg write rejected",
                wct_write_cfg(NULL, mem_write, &bad, NULL) == WCT_ERR_ARG);
    expect_true("NULL sink rejected",
                wct_write_cfg(&cfg, NULL, &bad, NULL) == WCT_ERR_ARG);
    printf("evidence cfg-validation: %d malformed configs rejected with "
           "ERR_ARG and 0 sink bytes; fs=NaN, comma, frame_count=0, epoch "
           "bounds checked\n",
           cases);
}

/* ---------------------------------------------------------------------- */
/* negative sink / source                                                  */
/* ---------------------------------------------------------------------- */

static void test_sink_failure(void) {
    printf("-- sink failure (full-disk short write simulation) --\n");
    wct_config_t cfg;
    fill_cfg(&cfg, "STN", "DEV", TEST_FS, 50.0, TEST_EPOCH_US, 0u, 3u);
    unsigned char dat_buf[256];
    memset(dat_buf, 0, sizeof(dat_buf));
    mem_sink_t dat_sink = {dat_buf, sizeof(dat_buf), 0, 1, 30u};
    hand_src_t src = {-1, -1, 0};
    wct_result_t res;
    memset(&res, 0x5a, sizeof(res));
    int rc = wct_write_dat(&cfg, hand_frame_fn, &src, mem_write, &dat_sink,
                           &res);
    expect_int("sink short write rc", rc, WCT_ERR_SINK);
    expect_u64("sink partial bytes", dat_sink.len, 30u);
    expect_u64("sink failure result frames zero", res.frames, 0u);
    expect_u64("sink failure result dat_bytes zero", res.dat_bytes, 0u);

    static unsigned char cfg_buf[1024];
    memset(cfg_buf, 0, sizeof(cfg_buf));
    mem_sink_t cfg_sink = {cfg_buf, sizeof(cfg_buf), 0, 1, 5u};
    uint64_t cfg_bytes = 777u;
    rc = wct_write_cfg(&cfg, mem_write, &cfg_sink, &cfg_bytes);
    expect_int("cfg sink failure rc", rc, WCT_ERR_SINK);
    expect_u64("cfg sink partial bytes", cfg_sink.len, 5u);
    expect_u64("cfg sink failure bytes_out zero", cfg_bytes, 0u);
    printf("evidence sink-failure: dat K=30 -> rc=%d partial=%zu; "
           "cfg K=5 -> rc=%d partial=%zu\n",
           WCT_ERR_SINK, dat_sink.len, WCT_ERR_SINK, cfg_sink.len);
}

static void test_source_failure(void) {
    printf("-- frame source failure / non-finite sample --\n");
    wct_config_t cfg;
    fill_cfg(&cfg, "STN", "DEV", TEST_FS, 50.0, TEST_EPOCH_US, 0u, 3u);

    static unsigned char cfg_buf[2048];
    unsigned char dat_buf[256];
    memset(cfg_buf, 0, sizeof(cfg_buf));
    memset(dat_buf, 0, sizeof(dat_buf));
    mem_sink_t cfg_sink = {cfg_buf, sizeof(cfg_buf), 0, 0, 0};
    mem_sink_t dat_sink = {dat_buf, sizeof(dat_buf), 0, 0, 0};
    hand_src_t src = {1, -1, 0};
    wct_result_t res;
    int rc = wct_export(&cfg, hand_frame_fn, &src, mem_write, &cfg_sink,
                        mem_write, &dat_sink, &res);
    expect_int("frame source fail rc", rc, WCT_ERR_SOURCE);
    expect_u64("frame source fail partial dat", dat_sink.len, 20u);
    expect_u64("frame source fail no cfg", cfg_sink.len, 0u);
    expect_u64("frame source fail result zero", res.frames, 0u);

    memset(dat_buf, 0, sizeof(dat_buf));
    dat_sink.len = 0;
    src.fail_at = -1;
    src.nonfinite_at = 1;
    src.nonfinite_ch = 4;
    rc = wct_write_dat(&cfg, hand_frame_fn, &src, mem_write, &dat_sink, &res);
    expect_int("non-finite sample rc", rc, WCT_ERR_SOURCE);
    expect_u64("non-finite sample partial dat", dat_sink.len, 20u);
    printf("evidence source-failure: frame1 fail -> rc=%d dat_bytes=%zu "
           "cfg_bytes=0; NaN ch4 at frame1 -> rc=%d dat_bytes=%zu\n",
           WCT_ERR_SOURCE, (size_t)20u, WCT_ERR_SOURCE, dat_sink.len);
}

/* ---------------------------------------------------------------------- */
/* capture integration                                                     */
/* ---------------------------------------------------------------------- */

static wpq_state_t g_cap;
static char g_cap_cfg[8192];
static unsigned char g_cap_dat[70000];
static size_t g_cap_cfg_len;
static size_t g_cap_dat_len;
static parsed_cfg_t g_cap_parsed;

typedef struct {
    int seg_count;
    struct {
        int frames;
        double va;
        double vb;
        double vc;
    } seg[4];
} cap_event_sig_t;

static void gen_cap_signal(void *ctx, int n, const wpq_config_t *cfg,
                           float out[6]) {
    const cap_event_sig_t *e = (const cap_event_sig_t *)ctx;
    double va = 1.0;
    double vb = 1.0;
    double vc = 1.0;
    int rem = n;
    for (int i = 0; i < e->seg_count; i++) {
        if (rem < e->seg[i].frames) {
            va = e->seg[i].va;
            vb = e->seg[i].vb;
            vc = e->seg[i].vc;
            break;
        }
        rem -= e->seg[i].frames;
    }
    double t = (double)n / cfg->fs;
    double w = 2.0 * TEST_PI * 50.0 * t;
    out[WPQ_CH_VA] = (float)(va * 220.0 * TEST_SQRT2 * cos(w));
    out[WPQ_CH_VB] =
        (float)(vb * 220.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_VC] =
        (float)(vc * 220.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IA] = (float)(5.0 * TEST_SQRT2 * cos(w));
    out[WPQ_CH_IB] =
        (float)(5.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IC] =
        (float)(5.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
}

static void feed_capture_sag(wpq_state_t *st) {
    /* 8 normal + 6 sag (Va 0.5 pu) + 4 recovery cycles = 18*256 frames. */
    cap_event_sig_t esig;
    memset(&esig, 0, sizeof(esig));
    esig.seg_count = 3;
    esig.seg[0].frames = 8 * 256;
    esig.seg[0].va = 1.0;
    esig.seg[0].vb = 1.0;
    esig.seg[0].vc = 1.0;
    esig.seg[1].frames = 6 * 256;
    esig.seg[1].va = 0.5;
    esig.seg[1].vb = 1.0;
    esig.seg[1].vc = 1.0;
    esig.seg[2].frames = 4 * 256;
    esig.seg[2].va = 1.0;
    esig.seg[2].vb = 1.0;
    esig.seg[2].vc = 1.0;
    int total = (8 + 6 + 4) * 256;
    wpq_features_t feat;
    wpq_event_t ev;
    for (int n = 0; n < total; n++) {
        float samples[6];
        gen_cap_signal(&esig, n, &st->cfg, samples);
        memset(&ev, 0, sizeof(ev));
        (void)wpq_push(st, (uint64_t)(n + 1), samples, &feat, &ev);
    }
}

static void test_capture_export(void) {
    printf("-- capture integration (sag -> COMTRADE -> parse readback) --\n");
    wpq_init(&g_cap, NULL);
    /* Not ready before any trigger: fail closed. */
    wct_config_t not_ready_cfg;
    expect_int("capture not ready rejected",
               wct_build_capture_config(&g_cap, "SUBSTN", "WPPQ-CAP",
                                        TEST_EPOCH_US, &not_ready_cfg),
               WCT_ERR_SOURCE);
    unsigned char nr_cfg[256];
    unsigned char nr_dat[256];
    memset(nr_cfg, 0, sizeof(nr_cfg));
    memset(nr_dat, 0, sizeof(nr_dat));
    mem_sink_t nr_cfg_sink = {nr_cfg, sizeof(nr_cfg), 0, 0, 0};
    mem_sink_t nr_dat_sink = {nr_dat, sizeof(nr_dat), 0, 0, 0};
    wct_result_t nr_res;
    expect_int("export capture not ready rc",
               wct_export_capture(&g_cap, "SUBSTN", "WPPQ-CAP", TEST_EPOCH_US,
                                  mem_write, &nr_cfg_sink, mem_write,
                                  &nr_dat_sink, &nr_res),
               WCT_ERR_SOURCE);
    expect_u64("not ready cfg bytes", nr_cfg_sink.len, 0u);
    expect_u64("not ready dat bytes", nr_dat_sink.len, 0u);

    feed_capture_sag(&g_cap);
    expect_true("capture ready after sag", wpq_capture_ready(&g_cap));
    expect_true("capture trigger seq > 0", wpq_capture_trigger_seq(&g_cap) > 0u);

    wct_config_t cap_cfg;
    int rc = wct_build_capture_config(&g_cap, "SUBSTN", "WPPQ-CAP",
                                      TEST_EPOCH_US, &cap_cfg);
    expect_int("capture config rc", rc, WCT_OK);
    expect_u64("capture config frame_count", cap_cfg.frame_count, 3073u);
    expect_u64("capture config trigger_offset",
               cap_cfg.trigger_offset_frames, 1024u);
    expect_double("capture config fs", cap_cfg.fs_hz, TEST_FS, 0.0);
    expect_double("capture config f_nominal", cap_cfg.f_nominal_hz, 50.0, 0.0);
    expect_u64("capture config start epoch",
               (uint64_t)cap_cfg.start_epoch_us,
               (uint64_t)(TEST_EPOCH_US - 80000LL));

    memset(g_cap_cfg, 0, sizeof(g_cap_cfg));
    memset(g_cap_dat, 0, sizeof(g_cap_dat));
    mem_sink_t cfg_sink = {(unsigned char *)g_cap_cfg, sizeof(g_cap_cfg) - 1u,
                           0, 0, 0};
    mem_sink_t dat_sink = {g_cap_dat, sizeof(g_cap_dat), 0, 0, 0};
    wct_result_t res;
    rc = wct_export_capture(&g_cap, "SUBSTN", "WPPQ-CAP", TEST_EPOCH_US,
                            mem_write, &cfg_sink, mem_write, &dat_sink, &res);
    expect_int("capture export rc", rc, WCT_OK);
    expect_u64("capture export frames", res.frames, 3073u);
    expect_u64("capture export dat_bytes", res.dat_bytes, 61460u);
    expect_u64("capture export dat sink", dat_sink.len, 61460u);
    expect_u64("capture export cfg_bytes", res.cfg_bytes,
               (uint64_t)cfg_sink.len);
    expect_u64("capture export saturated", res.saturated_samples, 0u);
    g_cap_cfg_len = cfg_sink.len;
    g_cap_dat_len = dat_sink.len;
    g_cap_cfg[g_cap_cfg_len] = '\0';

    parsed_cfg_t *pc = &g_cap_parsed;
    expect_int("capture cfg parses",
               parse_cfg(g_cap_cfg, g_cap_cfg_len, pc), 0);
    expect_u64("capture cfg frame_count", pc->frame_count, 3073u);
    expect_double("capture cfg fs", pc->fs, TEST_FS, 0.0);
    expect_double("capture cfg f_nominal", pc->f_nominal, 50.0, 0.0);
    expect_str("capture cfg start", pc->start_str,
               "02/01/2027,03:04:05.043456");
    expect_str("capture cfg trigger", pc->trigger_str,
               "02/01/2027,03:04:05.123456");
    expect_u64("capture cfg start epoch", (uint64_t)pc->start_epoch_us,
               (uint64_t)(TEST_EPOCH_US - 80000LL));
    expect_u64("capture cfg trigger epoch", (uint64_t)pc->trigger_epoch_us,
               (uint64_t)TEST_EPOCH_US);
    expect_u64("capture cfg trigger-start us",
               (uint64_t)(pc->trigger_epoch_us - pc->start_epoch_us), 80000u);
    expect_true("capture dat parses",
                parse_dat_validate(g_cap_dat, g_cap_dat_len, 3073u) == 0);

    const uint32_t probe_idx[5] = {0u, 1u, 8u, 1024u, 3072u};
    const uint32_t probe_ts[5] = {0u, 78u, 625u, 80000u, 240000u};
    for (int i = 0; i < 5; i++) {
        uint32_t sample_no = 0;
        uint32_t ts = 0;
        parse_frame_at(g_cap_dat, probe_idx[i], &sample_no, &ts, NULL);
        expect_u64("capture probe sample_no", sample_no,
                   (uint64_t)probe_idx[i] + 1u);
        expect_u64("capture probe timestamp", ts, (uint64_t)probe_ts[i]);
    }

    size_t mismatch = 0;
    double pre_sq = 0.0;
    double post_sq = 0.0;
    size_t pre_n = 0;
    size_t post_n = 0;
    for (uint32_t idx = 0; idx < 3073u; idx++) {
        int16_t counts[6];
        parse_frame_at(g_cap_dat, idx, NULL, NULL, counts);
        int offset = (int)idx - 1024;
        for (int ch = 0; ch < 6; ch++) {
            float raw = 0.0f;
            if (wpq_capture_get(&g_cap, ch, (int64_t)offset, &raw) != 0) {
                mismatch++;
                continue;
            }
            double rec = (double)counts[ch] * pc->ch_a[ch];
            double tol = pc->ch_a[ch] * 0.5 + 1e-6;
            if (!(fabs(rec - (double)raw) <= tol)) mismatch++;
            if (ch == 0) {
                if (offset >= -900 && offset <= -645) {
                    pre_sq += rec * rec;
                    pre_n++;
                } else if (offset >= 256 && offset <= 511) {
                    post_sq += rec * rec;
                    post_n++;
                }
            }
        }
    }
    expect_u64("capture point mismatches", mismatch, 0u);
    expect_u64("pre RMS sample count", pre_n, 256u);
    expect_u64("post RMS sample count", post_n, 256u);
    double pre_rms = sqrt(pre_sq / 256.0);
    double post_rms = sqrt(post_sq / 256.0);
    expect_double("capture pre_rms Va", pre_rms, 220.0, 4.4);
    expect_double("capture post_rms Va", post_rms, 110.0, 2.2);

    printf("evidence capture: ready=%d trigger_seq=%llu frames=%u "
           "dat_bytes=%llu cfg_bytes=%llu sat=%llu\n",
           wpq_capture_ready(&g_cap) ? 1 : 0,
           (unsigned long long)wpq_capture_trigger_seq(&g_cap), res.frames,
           (unsigned long long)res.dat_bytes,
           (unsigned long long)res.cfg_bytes,
           (unsigned long long)res.saturated_samples);
    printf("evidence capture-readback: 3073 frames, probes idx=0/1/8/1024/"
           "3072 ts=0/78/625/80000/240000, point_mismatches=%zu (tol a/2+1e-6), "
           "pre_rms=%.2fV (220+-4.4), post_rms=%.2fV (110+-2.2), "
           "start='%s' trigger='%s'\n",
           mismatch, pre_rms, post_rms, pc->start_str, pc->trigger_str);
    printf("evidence capture-not-ready: rc=%d dat_bytes=%zu cfg_bytes=%zu\n",
           WCT_ERR_SOURCE, nr_dat_sink.len, nr_cfg_sink.len);
}

/* ---------------------------------------------------------------------- */
/* file output                                                             */
/* ---------------------------------------------------------------------- */

static int join_test_path(char *out, size_t cap, const char *a,
                          const char *b) {
    int n = snprintf(out, cap, "%s/%s", a, b);
    if (n < 0 || (size_t)n >= cap) return -1;
    return 0;
}

static int make_temp_dir(char *out, size_t cap, const char *tag) {
    int n = snprintf(out, cap, "/tmp/wct_%s_XXXXXX", tag);
    if (n > 0 && (size_t)n < cap && mkdtemp(out) != NULL) return 0;
    n = snprintf(out, cap, "wct_%s_XXXXXX", tag);
    if (n > 0 && (size_t)n < cap && mkdtemp(out) != NULL) return 0;
    return -1;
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
            if (n < 0) {
                if (errno == EINTR) continue;
                (void)close(fd);
                return -1;
            }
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

static int write_file_all(const char *path, const unsigned char *buf,
                          size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, (mode_t)0644);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            (void)close(fd);
            return -1;
        }
        if (n == 0) {
            (void)close(fd);
            return -1;
        }
        off += (size_t)n;
    }
    return close(fd) == 0 ? 0 : -1;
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
    if (join_test_path(p, sizeof(p), dir, name) == 0) (void)unlink(p);
}

static void test_file_export(void) {
    printf("-- file export / atomic publish / no-overwrite --\n");
    char dir[256];
    expect_int("mkdtemp file dir", make_temp_dir(dir, sizeof(dir), "file"), 0);
    char p_dat[512];
    char p_cfg[512];
    expect_int("join dat", join_test_path(p_dat, sizeof(p_dat), dir,
                                          "cap0.dat"), 0);
    expect_int("join cfg", join_test_path(p_cfg, sizeof(p_cfg), dir,
                                          "cap0.cfg"), 0);

    wct_result_t res;
    int rc = wct_export_capture_file(&g_cap, dir, "cap0", "SUBSTN",
                                     "WPPQ-CAP", TEST_EPOCH_US, &res);
    expect_int("file export rc", rc, WCT_OK);
    expect_u64("file export frames", res.frames, 3073u);
    expect_u64("file export dat_bytes", res.dat_bytes, 61460u);
    uint64_t file_cfg_bytes = res.cfg_bytes;

    struct stat st;
    expect_true("file dat stat", stat(p_dat, &st) == 0 &&
                                     (uint64_t)st.st_size == 61460u);
    expect_true("file cfg stat",
                stat(p_cfg, &st) == 0 &&
                    (uint64_t)st.st_size == file_cfg_bytes &&
                    st.st_size > 0);
    char p_tmp[512];
    expect_int("join dat tmp",
               join_test_path(p_tmp, sizeof(p_tmp), dir, "cap0.dat.tmp"), 0);
    expect_true("dat tmp removed", !path_exists(p_tmp));
    expect_int("join cfg tmp",
               join_test_path(p_tmp, sizeof(p_tmp), dir, "cap0.cfg.tmp"), 0);
    expect_true("cfg tmp removed", !path_exists(p_tmp));
    expect_int("file dir has 2 entries", count_dir_entries(dir), 2);

    static unsigned char file_cfg[8192];
    static unsigned char file_dat[70000];
    size_t file_cfg_len = 0;
    size_t file_dat_len = 0;
    expect_int("read file cfg",
               read_file_all(p_cfg, file_cfg, sizeof(file_cfg), &file_cfg_len),
               0);
    expect_int("read file dat",
               read_file_all(p_dat, file_dat, sizeof(file_dat), &file_dat_len),
               0);
    expect_u64("file cfg matches memory", file_cfg_len,
               (uint64_t)g_cap_cfg_len);
    expect_true("file cfg bytes match",
                file_cfg_len == g_cap_cfg_len &&
                    memcmp(file_cfg, g_cap_cfg, file_cfg_len) == 0);
    expect_true("file dat bytes match",
                file_dat_len == g_cap_dat_len &&
                    memcmp(file_dat, g_cap_dat, file_dat_len) == 0);
    parsed_cfg_t fpc;
    expect_int("file cfg parses",
               parse_cfg((const char *)file_cfg, file_cfg_len, &fpc), 0);
    expect_u64("file cfg frame_count", fpc.frame_count, 3073u);
    expect_true("file dat parses",
                parse_dat_validate(file_dat, file_dat_len, 3073u) == 0);

    /* Re-exporting the same base must fail without touching existing files. */
    rc = wct_export_capture_file(&g_cap, dir, "cap0", "SUBSTN", "WPPQ-CAP",
                                 TEST_EPOCH_US, &res);
    expect_int("duplicate export rc", rc, WCT_ERR_EXISTS);
    size_t again_cfg_len = 0;
    size_t again_dat_len = 0;
    expect_int("reread cfg",
               read_file_all(p_cfg, file_cfg, sizeof(file_cfg), &again_cfg_len),
               0);
    expect_int("reread dat",
               read_file_all(p_dat, file_dat, sizeof(file_dat), &again_dat_len),
               0);
    expect_true("duplicate leaves existing unchanged",
                again_cfg_len == g_cap_cfg_len &&
                    memcmp(file_cfg, g_cap_cfg, again_cfg_len) == 0 &&
                    again_dat_len == g_cap_dat_len &&
                    memcmp(file_dat, g_cap_dat, again_dat_len) == 0);

    /* Sentinel files: export must never overwrite pre-existing final names. */
    char p_sdat[512];
    char p_scfg[512];
    expect_int("join sentinel dat",
               join_test_path(p_sdat, sizeof(p_sdat), dir, "sentinel.dat"), 0);
    expect_int("join sentinel cfg",
               join_test_path(p_scfg, sizeof(p_scfg), dir, "sentinel.cfg"), 0);
    const char *sent_dat = "SENTINEL-DAT\n";
    const char *sent_cfg = "SENTINEL-CFG\n";
    expect_int("write sentinel dat",
               write_file_all(p_sdat, (const unsigned char *)sent_dat,
                              strlen(sent_dat)),
               0);
    expect_int("write sentinel cfg",
               write_file_all(p_scfg, (const unsigned char *)sent_cfg,
                              strlen(sent_cfg)),
               0);
    rc = wct_export_capture_file(&g_cap, dir, "sentinel", "SUBSTN", "WPPQ-CAP",
                                 TEST_EPOCH_US, &res);
    expect_int("sentinel export rc", rc, WCT_ERR_EXISTS);
    unsigned char s_buf[64];
    size_t s_len = 0;
    expect_int("read sentinel dat",
               read_file_all(p_sdat, s_buf, sizeof(s_buf), &s_len), 0);
    expect_u64("sentinel dat length", s_len, (uint64_t)strlen(sent_dat));
    expect_true("sentinel dat unchanged",
                s_len == strlen(sent_dat) &&
                    memcmp(s_buf, sent_dat, s_len) == 0);
    expect_int("read sentinel cfg",
               read_file_all(p_scfg, s_buf, sizeof(s_buf), &s_len), 0);
    expect_true("sentinel cfg unchanged",
                s_len == strlen(sent_cfg) &&
                    memcmp(s_buf, sent_cfg, s_len) == 0);
    char p_stmp[512];
    expect_int("join sentinel tmp",
               join_test_path(p_stmp, sizeof(p_stmp), dir,
                              "sentinel.dat.tmp"),
               0);
    expect_true("sentinel dat tmp absent", !path_exists(p_stmp));
    expect_true("sentinel no tmp residue", count_dir_entries(dir) == 4);

    /* Only CFG exists: export must fail and leave no new .dat. */
    char p_cdat[512];
    char p_ccfg[512];
    expect_int("join cfgonly dat",
               join_test_path(p_cdat, sizeof(p_cdat), dir, "cfgonly.dat"), 0);
    expect_int("join cfgonly cfg",
               join_test_path(p_ccfg, sizeof(p_ccfg), dir, "cfgonly.cfg"), 0);
    const char *cfg_only = "CFG-ONLY-SENTINEL\n";
    expect_int("write cfgonly cfg",
               write_file_all(p_ccfg, (const unsigned char *)cfg_only,
                              strlen(cfg_only)),
               0);
    rc = wct_export_capture_file(&g_cap, dir, "cfgonly", "SUBSTN", "WPPQ-CAP",
                                 TEST_EPOCH_US, &res);
    expect_int("cfgonly export rc", rc, WCT_ERR_EXISTS);
    expect_true("cfgonly dat not created", !path_exists(p_cdat));
    expect_int("read cfgonly cfg",
               read_file_all(p_ccfg, s_buf, sizeof(s_buf), &s_len), 0);
    expect_true("cfgonly cfg unchanged",
                s_len == strlen(cfg_only) &&
                    memcmp(s_buf, cfg_only, s_len) == 0);
    expect_int("file dir final entry count", count_dir_entries(dir), 5);

    printf("evidence file: dir=%s dat_size=%lld cfg_size=%lld entries=%d "
           "duplicate=ERR_EXISTS sentinel_unchanged=1 cfgonly_no_dat=1\n",
           dir, (long long)61460, (long long)file_cfg_bytes,
           count_dir_entries(dir));

    unlink_joined(dir, "cap0.dat");
    unlink_joined(dir, "cap0.cfg");
    unlink_joined(dir, "sentinel.dat");
    unlink_joined(dir, "sentinel.cfg");
    unlink_joined(dir, "cfgonly.cfg");
    (void)rmdir(dir);
}

static void test_tmp_collision(void) {
    printf("-- pre-existing tmp collision fail-closed --\n");
    static char tdir[256];
    static char p_tmp[512];
    static char p_other_tmp[512];
    static char p_dat[512];
    static char p_cfg[512];
    static unsigned char buf[64];
    const char *sent_dat = "TMP-DAT-SENTINEL\n";
    const char *sent_cfg = "TMP-CFG-SENTINEL\n";
    size_t len = 0;

    /* Case 1: pre-existing <base>.dat.tmp must survive ERR_EXISTS. */
    expect_int("tmp1 mkdtemp", make_temp_dir(tdir, sizeof(tdir), "tmp1"), 0);
    expect_int("tmp1 join dat.tmp",
               join_test_path(p_tmp, sizeof(p_tmp), tdir,
                              "collide.dat.tmp"),
               0);
    expect_int("tmp1 join cfg.tmp",
               join_test_path(p_other_tmp, sizeof(p_other_tmp), tdir,
                              "collide.cfg.tmp"),
               0);
    expect_int("tmp1 join dat", join_test_path(p_dat, sizeof(p_dat), tdir,
                                               "collide.dat"),
               0);
    expect_int("tmp1 join cfg", join_test_path(p_cfg, sizeof(p_cfg), tdir,
                                               "collide.cfg"),
               0);
    expect_int("tmp1 write dat.tmp",
               write_file_all(p_tmp, (const unsigned char *)sent_dat,
                              strlen(sent_dat)),
               0);
    wct_result_t res;
    int rc = wct_export_capture_file(&g_cap, tdir, "collide", "SUBSTN",
                                     "WPPQ-CAP", TEST_EPOCH_US, &res);
    expect_int("tmp1 export rc", rc, WCT_ERR_EXISTS);
    expect_true("tmp1 pre-existing dat.tmp exists", path_exists(p_tmp));
    expect_int("tmp1 read dat.tmp",
               read_file_all(p_tmp, buf, sizeof(buf), &len), 0);
    expect_u64("tmp1 dat.tmp length", len, (uint64_t)strlen(sent_dat));
    expect_true("tmp1 dat.tmp unchanged",
                len == strlen(sent_dat) &&
                    memcmp(buf, sent_dat, len) == 0);
    expect_true("tmp1 no final dat", !path_exists(p_dat));
    expect_true("tmp1 no final cfg", !path_exists(p_cfg));
    expect_true("tmp1 no cfg.tmp created", !path_exists(p_other_tmp));

    unlink_joined(tdir, "collide.dat.tmp");
    (void)rmdir(tdir);

    /* Case 2: pre-existing <base>.cfg.tmp must survive ERR_EXISTS while our
     * own newly created <base>.dat.tmp is cleaned up. */
    expect_int("tmp2 mkdtemp", make_temp_dir(tdir, sizeof(tdir), "tmp2"), 0);
    expect_int("tmp2 join dat.tmp",
               join_test_path(p_tmp, sizeof(p_tmp), tdir,
                              "collide2.dat.tmp"),
               0);
    expect_int("tmp2 join cfg.tmp",
               join_test_path(p_other_tmp, sizeof(p_other_tmp), tdir,
                              "collide2.cfg.tmp"),
               0);
    expect_int("tmp2 join dat", join_test_path(p_dat, sizeof(p_dat), tdir,
                                               "collide2.dat"),
               0);
    expect_int("tmp2 join cfg", join_test_path(p_cfg, sizeof(p_cfg), tdir,
                                               "collide2.cfg"),
               0);
    expect_int("tmp2 write cfg.tmp",
               write_file_all(p_other_tmp, (const unsigned char *)sent_cfg,
                              strlen(sent_cfg)),
               0);
    rc = wct_export_capture_file(&g_cap, tdir, "collide2", "SUBSTN",
                                 "WPPQ-CAP", TEST_EPOCH_US, &res);
    expect_int("tmp2 export rc", rc, WCT_ERR_EXISTS);
    expect_true("tmp2 pre-existing cfg.tmp exists", path_exists(p_other_tmp));
    expect_int("tmp2 read cfg.tmp",
               read_file_all(p_other_tmp, buf, sizeof(buf), &len), 0);
    expect_u64("tmp2 cfg.tmp length", len, (uint64_t)strlen(sent_cfg));
    expect_true("tmp2 cfg.tmp unchanged",
                len == strlen(sent_cfg) &&
                    memcmp(buf, sent_cfg, len) == 0);
    expect_true("tmp2 own dat.tmp removed", !path_exists(p_tmp));
    expect_true("tmp2 no final dat", !path_exists(p_dat));
    expect_true("tmp2 no final cfg", !path_exists(p_cfg));

    unlink_joined(tdir, "collide2.cfg.tmp");
    (void)rmdir(tdir);
    printf("evidence tmp-collision: dat.tmp preexisting -> ERR_EXISTS "
           "sentinel_unchanged=1 no_cfg_tmp=1; cfg.tmp preexisting -> "
           "ERR_EXISTS sentinel_unchanged=1 own_dat_tmp_removed=1\n");
}

static void test_invalid_base(void) {
    printf("-- invalid base validation --\n");
    char dir[256];
    expect_int("mkdtemp base dir", make_temp_dir(dir, sizeof(dir), "base"), 0);
    static const char *const bad_bases[] = {
        "../evil", "a/b", ".hidden", "a..b", "", "bad name", "..."
    };
    int n_bad = (int)(sizeof(bad_bases) / sizeof(bad_bases[0]));
    int all_rejected = 1;
    for (int i = 0; i < n_bad; i++) {
        wct_result_t res;
        int rc = wct_export_capture_file(&g_cap, dir, bad_bases[i], "SUBSTN",
                                         "WPPQ-CAP", TEST_EPOCH_US, &res);
        if (rc != WCT_ERR_ARG) {
            fprintf(stderr, "FAIL base '%s' rc=%d want ERR_ARG\n",
                    bad_bases[i], rc);
            g_failures++;
            all_rejected = 0;
        }
    }
    expect_true("all bad bases rejected", all_rejected);
    expect_int("invalid base dir empty", count_dir_entries(dir), 0);
    printf("evidence base-validation: %d invalid bases rejected ERR_ARG, "
           "dir entries=0\n",
           n_bad);
    (void)rmdir(dir);
}

static void test_readonly_dir(void) {
    printf("-- read-only directory fail-closed --\n");
    char parent[256];
    expect_int("mkdtemp ro dir", make_temp_dir(parent, sizeof(parent), "ro"),
               0);
    char ro[512];
    expect_int("join ro sub", join_test_path(ro, sizeof(ro), parent, "sub"), 0);
    expect_true("mkdir ro sub", mkdir(ro, (mode_t)0700) == 0);
    expect_true("chmod ro sub 0500", chmod(ro, (mode_t)0500) == 0);
    (void)chmod(parent, (mode_t)0755);

    if (geteuid() != 0) {
        wct_result_t res;
        int rc = wct_export_capture_file(&g_cap, ro, "ro-test", "SUBSTN",
                                         "WPPQ-CAP", TEST_EPOCH_US, &res);
        expect_true("readonly export fails", rc != WCT_OK);
        expect_int("readonly dir no residue", count_dir_entries(ro), 0);
        printf("evidence readonly-dir: rc=%d entries=0\n", rc);
    } else {
#if defined(__SANITIZE_THREAD__)
        printf("evidence readonly-dir: skipped under TSan (uid=0)\n");
#else
        pid_t pid = fork();
        if (pid < 0) {
            printf("evidence readonly-dir: skipped (fork failed)\n");
        } else if (pid == 0) {
            if (setgid((gid_t)65534) != 0 || setuid((uid_t)65534) != 0) {
                _exit(3);
            }
            wct_result_t res;
            int rc = wct_export_capture_file(&g_cap, ro, "ro-test", "SUBSTN",
                                             "WPPQ-CAP", TEST_EPOCH_US, &res);
            _exit(rc == WCT_OK ? 1 : 0);
        } else {
            int status = 0;
            expect_true("waitpid ro child", waitpid(pid, &status, 0) == pid);
            int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            if (code == 3) {
                printf("evidence readonly-dir: skipped (setuid unavailable)\n");
            } else {
                expect_int("readonly export failed as non-root child", code, 0);
                expect_int("readonly dir no residue", count_dir_entries(ro),
                           0);
                printf("evidence readonly-dir: chmod 0500 export failed "
                       "(uid=0 child dropped to 65534), entries=0\n");
            }
        }
#endif
    }
    (void)chmod(ro, (mode_t)0700);
    (void)rmdir(ro);
    (void)rmdir(parent);
}

/* ---------------------------------------------------------------------- */
/* capture overwritten fail-closed                                         */
/* ---------------------------------------------------------------------- */

static void test_capture_overwritten(void) {
    printf("-- capture ring overwrite fail-closed --\n");
    /* Push normal frames after the export until the -1024 pre-trigger ring
     * slot is overwritten; export must fail with ERR_SOURCE and no CFG. */
    cap_event_sig_t normal;
    memset(&normal, 0, sizeof(normal));
    normal.seg_count = 1;
    normal.seg[0].frames = 100000;
    normal.seg[0].va = 1.0;
    normal.seg[0].vb = 1.0;
    normal.seg[0].vc = 1.0;
    uint64_t seq = 4608u;
    wpq_features_t feat;
    wpq_event_t ev;
    for (int n = 0; n < 1600; n++) {
        float samples[6];
        gen_cap_signal(&normal, n, &g_cap.cfg, samples);
        seq++;
        memset(&ev, 0, sizeof(ev));
        (void)wpq_push(&g_cap, seq, samples, &feat, &ev);
    }
    unsigned char cfg_buf[256];
    unsigned char dat_buf[256];
    memset(cfg_buf, 0, sizeof(cfg_buf));
    memset(dat_buf, 0, sizeof(dat_buf));
    mem_sink_t cfg_sink = {cfg_buf, sizeof(cfg_buf), 0, 0, 0};
    mem_sink_t dat_sink = {dat_buf, sizeof(dat_buf), 0, 0, 0};
    wct_result_t res;
    int rc = wct_export_capture(&g_cap, "SUBSTN", "WPPQ-CAP", TEST_EPOCH_US,
                                mem_write, &cfg_sink, mem_write, &dat_sink,
                                &res);
    expect_int("overwritten capture rc", rc, WCT_ERR_SOURCE);
    expect_u64("overwritten capture no cfg", cfg_sink.len, 0u);
    printf("evidence capture-overwritten: ready=%d rc=%d cfg_bytes=%zu "
           "dat_bytes=%zu\n",
           wpq_capture_ready(&g_cap) ? 1 : 0, WCT_ERR_SOURCE, cfg_sink.len,
           dat_sink.len);
}

int main(void) {
    test_hand_scaling_and_cfg();
    test_date_conversion();
    test_cfg_validation();
    test_sink_failure();
    test_source_failure();
    test_capture_export();
    test_file_export();
    test_tmp_collision();
    test_invalid_base();
    test_readonly_dir();
    test_capture_overwritten();
    printf("evidence sizeof: sizeof(wct_config_t)=%zu sizeof(wct_result_t)=%zu "
           "sizeof(parsed_cfg_t)=%zu WCT_CFG_LINE_MAX=%d WCT_PATH_MAX=%d "
           "sizeof(wpq_state_t)=%zu\n",
           sizeof(wct_config_t), sizeof(wct_result_t), sizeof(parsed_cfg_t),
           WCT_CFG_LINE_MAX, WCT_PATH_MAX, sizeof(wpq_state_t));
    if (g_failures) {
        fprintf(stderr, "waveform-comtrade test FAIL (%d failures)\n",
                g_failures);
        return 1;
    }
    printf("waveform-comtrade test PASS\n");
    return 0;
}
