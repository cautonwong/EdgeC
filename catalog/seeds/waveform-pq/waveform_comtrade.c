/* waveform-pq seed: COMTRADE (IEEE C37.111-1999) CFG/DAT exporter.
 * See waveform_comtrade.h for the format, scale, and error contracts.
 * Zero heap, bounded stack, streaming frame encoding.
 */
#define _POSIX_C_SOURCE 200809L

#include "waveform_comtrade.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define WCT_LINE_BUFSZ ((size_t)WCT_CFG_LINE_MAX)
#define WCT_MAX_FRAMES 1048576u
#define WCT_EPOCH_MAX_US (4102444800LL * 1000000LL) /* 2100-01-01T00:00:00Z */
#define WCT_UINT32_MAX_DBL 4294967295.0

typedef struct {
    int index;
    const char *name;
    const char *phase;
    const char *unit;
    const char *a_str;
    const char *primary;
    const char *secondary;
} wct_chan_desc_t;

static const wct_chan_desc_t kChannels[WCT_CHANNELS] = {
    {1, "Va", "A", "V", "0.02", "220", "220"},
    {2, "Vb", "B", "V", "0.02", "220", "220"},
    {3, "Vc", "C", "V", "0.02", "220", "220"},
    {4, "Ia", "A", "A", "0.001", "5", "5"},
    {5, "Ib", "B", "A", "0.001", "5", "5"},
    {6, "Ic", "C", "A", "0.001", "5", "5"}
};

static const double kScale[WCT_CHANNELS] = {
    0.02, 0.02, 0.02, 0.001, 0.001, 0.001
};

/* Samples arrive as float; a decimal half-way point such as -0.03f divided
 * by 0.02 is -1.499999966... in binary.  Snap within 1e-6 count of an exact
 * half-integer so round-half-away-from-zero matches the decimal intent; the
 * reconstruction error remains <= a/2 + 1e-6*a. */
#define WCT_HALF_SNAP 1e-6

static int text_field_valid(const char *s, size_t cap) {
    if (!s) return 0;
    for (size_t i = 0; i < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\0') return i > 0u;
        if (c < 0x20u || c > 0x7eu || c == ',') return 0;
    }
    return 0; /* no NUL terminator inside cap */
}

int wct_validate_config(const wct_config_t *cfg) {
    if (!cfg) return WCT_ERR_ARG;
    if (!text_field_valid(cfg->station, WCT_STATION_MAX)) return WCT_ERR_ARG;
    if (!text_field_valid(cfg->device_id, WCT_DEVICE_MAX)) return WCT_ERR_ARG;
    if (!isfinite(cfg->fs_hz) || !(cfg->fs_hz > 0.0)) return WCT_ERR_ARG;
    if (!isfinite(cfg->f_nominal_hz) || !(cfg->f_nominal_hz > 0.0)) {
        return WCT_ERR_ARG;
    }
    if (cfg->frame_count == 0u || cfg->frame_count > WCT_MAX_FRAMES) {
        return WCT_ERR_ARG;
    }
    if (cfg->trigger_offset_frames >= cfg->frame_count) return WCT_ERR_ARG;
    if (cfg->start_epoch_us < 0 ||
        cfg->start_epoch_us >= WCT_EPOCH_MAX_US) {
        return WCT_ERR_ARG;
    }
    double span_us =
        (double)(cfg->frame_count - 1u) * 1000000.0 / cfg->fs_hz;
    if (!(span_us <= WCT_UINT32_MAX_DBL)) return WCT_ERR_ARG;
    return WCT_OK;
}

static uint64_t round_us(double us) {
    return (uint64_t)floor(us + 0.5);
}

static int emit_raw_line(wct_write_fn write_fn, void *ctx, uint64_t *bytes,
                         const char *text, size_t len) {
    char line[WCT_LINE_BUFSZ];
    if (len > sizeof(line) - 2u) return WCT_ERR_ARG;
    if (len > 0u) memcpy(line, text, len);
    line[len] = '\r';
    line[len + 1u] = '\n';
    if (write_fn(ctx, line, len + 2u) != 0) return WCT_ERR_SINK;
    *bytes += (uint64_t)(len + 2u);
    return WCT_OK;
}

#define WCT_EMIT_LINE(write_fn, ctx, bytes_ptr, ...)                           \
    do {                                                                       \
        char wct_line_[WCT_LINE_BUFSZ];                                        \
        int wct_n_ = snprintf(wct_line_, sizeof(wct_line_), __VA_ARGS__);      \
        if (wct_n_ < 0 || (size_t)wct_n_ >= sizeof(wct_line_)) {               \
            return WCT_ERR_ARG;                                                \
        }                                                                      \
        int wct_rc_ = emit_raw_line((write_fn), (ctx), (bytes_ptr), wct_line_, \
                                    (size_t)wct_n_);                           \
        if (wct_rc_ != WCT_OK) return wct_rc_;                                 \
    } while (0)

static int format_real(char *buf, size_t cap, double v) {
    double r = floor(v);
    if (r == v && fabs(v) < 1e15) return snprintf(buf, cap, "%.0f", v);
    return snprintf(buf, cap, "%.10g", v);
}

/* Civil date from days since 1970-01-01 without localtime. */
static void civil_from_days(int64_t z, int *year, unsigned *month,
                            unsigned *day) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe =
        (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int y = (int)yoe + (int)(era * 400);
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned m = mp < 10u ? mp + 3u : mp - 9u;
    if (m <= 2u) y++;
    *year = y;
    *month = m;
    *day = d;
}

static int format_epoch_us(int64_t epoch_us, char *buf, size_t cap) {
    if (!buf || cap == 0u || epoch_us < 0) return -1;
    int64_t secs = epoch_us / 1000000LL;
    int64_t micros = epoch_us % 1000000LL;
    int64_t days = secs / 86400LL;
    int64_t sod = secs % 86400LL;
    int year = 0;
    unsigned month = 0;
    unsigned day = 0;
    civil_from_days(days, &year, &month, &day);
    int hh = (int)(sod / 3600LL);
    int mm = (int)((sod % 3600LL) / 60LL);
    int ss = (int)(sod % 60LL);
    int n = snprintf(buf, cap, "%02d/%02u/%04d,%02d:%02d:%02d.%06lld",
                     (int)day, month, year, hh, mm, ss, (long long)micros);
    if (n < 0 || (size_t)n >= cap) return -1;
    return 0;
}

static int write_cfg_impl(const wct_config_t *cfg, wct_write_fn write_fn,
                          void *ctx, uint64_t *cfg_bytes_out) {
    uint64_t bytes = 0;
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "%s,%s,1999", cfg->station,
                  cfg->device_id);
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "6,6A,0D");
    for (int i = 0; i < WCT_CHANNELS; i++) {
        const wct_chan_desc_t *c = &kChannels[i];
        WCT_EMIT_LINE(write_fn, ctx, &bytes,
                      "%d,%s,%s,,%s,%s,0,0,-32767,32767,%s,%s,S", c->index,
                      c->name, c->phase, c->unit, c->a_str, c->primary,
                      c->secondary);
    }
    char num[64];
    int n = format_real(num, sizeof(num), cfg->f_nominal_hz);
    if (n < 0 || (size_t)n >= sizeof(num)) return WCT_ERR_ARG;
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "%s", num);
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "1");
    n = format_real(num, sizeof(num), cfg->fs_hz);
    if (n < 0 || (size_t)n >= sizeof(num)) return WCT_ERR_ARG;
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "%s,%u", num,
                  (unsigned)cfg->frame_count);

    char dt[64];
    if (format_epoch_us(cfg->start_epoch_us, dt, sizeof(dt)) != 0) {
        return WCT_ERR_ARG;
    }
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "%s", dt);

    double off_us = (double)cfg->trigger_offset_frames * 1000000.0 /
                    cfg->fs_hz;
    uint64_t off_us_r = round_us(off_us);
    int64_t trigger_us = cfg->start_epoch_us + (int64_t)off_us_r;
    if (format_epoch_us(trigger_us, dt, sizeof(dt)) != 0) {
        return WCT_ERR_ARG;
    }
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "%s", dt);
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "%s", "BINARY");
    WCT_EMIT_LINE(write_fn, ctx, &bytes, "1");
    if (cfg_bytes_out) *cfg_bytes_out = bytes;
    return WCT_OK;
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

/* Round half away from zero; clamp to +-32767 (CFG min/max). */
static int16_t scale_and_clamp(double value, double scale, int *saturated) {
    double q = value / scale;
    double half = floor(q) + 0.5;
    if (fabs(q - half) <= WCT_HALF_SNAP) q = half;
    if (q >= 32767.5) {
        *saturated = 1;
        return 32767;
    }
    if (q <= -32767.5) {
        *saturated = 1;
        return -32767;
    }
    *saturated = 0;
    double r = q >= 0.0 ? floor(q + 0.5) : -floor(-q + 0.5);
    return (int16_t)r;
}

static int write_dat_impl(const wct_config_t *cfg, wct_frame_fn frame_fn,
                          void *frame_ctx, wct_write_fn write_fn,
                          void *sink_ctx, wct_result_t *result) {
    uint64_t dat_bytes = 0;
    uint64_t saturated = 0;
    uint8_t frame[20];
    for (uint32_t idx = 0; idx < cfg->frame_count; idx++) {
        float samples[WCT_CHANNELS];
        if (frame_fn(frame_ctx, idx, samples) != 0) return WCT_ERR_SOURCE;
        int16_t counts[WCT_CHANNELS];
        for (int ch = 0; ch < WCT_CHANNELS; ch++) {
            double value = (double)samples[ch];
            if (!isfinite(value)) return WCT_ERR_SOURCE;
            int sat = 0;
            counts[ch] = scale_and_clamp(value, kScale[ch], &sat);
            if (sat) saturated++;
        }
        put_le32(&frame[0], idx + 1u);
        double ts_us = (double)idx * 1000000.0 / cfg->fs_hz;
        put_le32(&frame[4], (uint32_t)round_us(ts_us));
        for (int ch = 0; ch < WCT_CHANNELS; ch++) {
            put_le16(&frame[8 + 2 * ch], (uint16_t)counts[ch]);
        }
        if (write_fn(sink_ctx, frame, sizeof(frame)) != 0) {
            return WCT_ERR_SINK;
        }
        dat_bytes += (uint64_t)sizeof(frame);
    }
    result->dat_bytes = dat_bytes;
    result->frames = cfg->frame_count;
    result->saturated_samples = saturated;
    return WCT_OK;
}

int wct_write_cfg(const wct_config_t *cfg, wct_write_fn write_fn, void *ctx,
                  uint64_t *cfg_bytes_out) {
    if (!cfg || !write_fn) return WCT_ERR_ARG;
    if (cfg_bytes_out) *cfg_bytes_out = 0;
    int rc = wct_validate_config(cfg);
    if (rc != WCT_OK) return rc;
    uint64_t bytes = 0;
    rc = write_cfg_impl(cfg, write_fn, ctx, &bytes);
    if (rc != WCT_OK) return rc;
    if (cfg_bytes_out) *cfg_bytes_out = bytes;
    return WCT_OK;
}

int wct_write_dat(const wct_config_t *cfg, wct_frame_fn frame_fn,
                  void *frame_ctx, wct_write_fn write_fn, void *sink_ctx,
                  wct_result_t *result) {
    if (!cfg || !frame_fn || !write_fn) return WCT_ERR_ARG;
    if (result) memset(result, 0, sizeof(*result));
    int rc = wct_validate_config(cfg);
    if (rc != WCT_OK) return rc;
    wct_result_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    rc = write_dat_impl(cfg, frame_fn, frame_ctx, write_fn, sink_ctx, &tmp);
    if (rc != WCT_OK) return rc;
    if (result) *result = tmp;
    return WCT_OK;
}

int wct_export(const wct_config_t *cfg, wct_frame_fn frame_fn, void *frame_ctx,
               wct_write_fn cfg_write, void *cfg_ctx, wct_write_fn dat_write,
               void *dat_ctx, wct_result_t *result) {
    if (!cfg || !frame_fn || !cfg_write || !dat_write) return WCT_ERR_ARG;
    if (result) memset(result, 0, sizeof(*result));
    int rc = wct_validate_config(cfg);
    if (rc != WCT_OK) return rc;
    wct_result_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    rc = write_dat_impl(cfg, frame_fn, frame_ctx, dat_write, dat_ctx, &tmp);
    if (rc != WCT_OK) return rc;
    uint64_t cfg_bytes = 0;
    rc = write_cfg_impl(cfg, cfg_write, cfg_ctx, &cfg_bytes);
    if (rc != WCT_OK) return rc;
    tmp.cfg_bytes = cfg_bytes;
    if (result) *result = tmp;
    return WCT_OK;
}

static int copy_text(char *dst, size_t cap, const char *src) {
    if (!dst || !src) return -1;
    size_t len = strnlen(src, cap);
    if (len == 0u || len >= cap) return -1;
    memcpy(dst, src, len);
    dst[len] = '\0';
    return 0;
}

int wct_build_capture_config(const wpq_state_t *st, const char *station,
                             const char *device_id, int64_t trigger_epoch_us,
                             wct_config_t *out) {
    if (!st || !station || !device_id || !out) return WCT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (!wpq_capture_ready(st)) return WCT_ERR_SOURCE;
    if (!isfinite(st->cfg.fs) || !(st->cfg.fs > 0.0) ||
        !isfinite(st->cfg.f_nominal) || !(st->cfg.f_nominal > 0.0)) {
        return WCT_ERR_ARG;
    }
    if (copy_text(out->station, sizeof(out->station), station) != 0 ||
        copy_text(out->device_id, sizeof(out->device_id), device_id) != 0) {
        return WCT_ERR_ARG;
    }
    out->fs_hz = st->cfg.fs;
    out->f_nominal_hz = st->cfg.f_nominal;
    out->frame_count = WCT_CAPTURE_FRAMES;
    out->trigger_offset_frames = WCT_CAPTURE_TRIGGER_OFFSET;
    double pre_us = (double)WPQ_CAPTURE_PRE_FRAMES * 1000000.0 / out->fs_hz;
    if (!(pre_us >= 0.0 && pre_us <= WCT_UINT32_MAX_DBL)) {
        return WCT_ERR_ARG;
    }
    int64_t pre = (int64_t)round_us(pre_us);
    if (trigger_epoch_us < pre) return WCT_ERR_ARG;
    out->start_epoch_us = trigger_epoch_us - pre;
    return wct_validate_config(out);
}

typedef struct {
    const wpq_state_t *st;
} wct_capture_ctx_t;

static int capture_frame_fn(void *ctx, uint32_t idx,
                            float out[WCT_CHANNELS]) {
    const wct_capture_ctx_t *c = (const wct_capture_ctx_t *)ctx;
    int64_t offset = (int64_t)idx - (int64_t)WPQ_CAPTURE_PRE_FRAMES;
    for (int ch = 0; ch < WCT_CHANNELS; ch++) {
        float v = 0.0f;
        if (wpq_capture_get(c->st, ch, offset, &v) != 0) return -1;
        out[ch] = v;
    }
    return 0;
}

int wct_export_capture(const wpq_state_t *st, const char *station,
                       const char *device_id, int64_t trigger_epoch_us,
                       wct_write_fn cfg_write, void *cfg_ctx,
                       wct_write_fn dat_write, void *dat_ctx,
                       wct_result_t *result) {
    if (result) memset(result, 0, sizeof(*result));
    if (!st || !cfg_write || !dat_write) return WCT_ERR_ARG;
    wct_config_t cfg;
    int rc = wct_build_capture_config(st, station, device_id, trigger_epoch_us,
                                      &cfg);
    if (rc != WCT_OK) return rc;
    wct_capture_ctx_t cap = {st};
    return wct_export(&cfg, capture_frame_fn, &cap, cfg_write, cfg_ctx,
                      dat_write, dat_ctx, result);
}

typedef struct {
    int fd;
} wct_fd_sink_t;

static int fd_write_cb(void *ctx, const void *buf, size_t len) {
    wct_fd_sink_t *s = (wct_fd_sink_t *)ctx;
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(s->fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int create_tmp_file(const char *path, int *fd_out) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, (mode_t)0644);
    if (fd < 0) return errno == EEXIST ? WCT_ERR_EXISTS : WCT_ERR_IO;
    *fd_out = fd;
    return WCT_OK;
}

static int validate_base(const char *base) {
    if (!base) return 0;
    size_t len = strnlen(base, 129u);
    if (len == 0u || len > 128u) return 0;
    if (base[0] == '.') return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)base[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return 0;
    }
    for (size_t i = 0; i + 1u < len; i++) {
        if (base[i] == '.' && base[i + 1u] == '.') return 0;
    }
    return 1;
}

static int join_path(char *out, size_t cap, const char *dir, const char *base,
                     const char *suffix) {
    int n = snprintf(out, cap, "%s/%s%s", dir, base, suffix);
    if (n < 0 || (size_t)n >= cap) return -1;
    return 0;
}

static int fsync_dir(const char *dir) {
    int fd = open(dir, O_RDONLY);
    if (fd < 0) return -1;
    int rc = fsync(fd);
    int crc = close(fd);
    if (crc != 0 && rc == 0) rc = -1;
    return rc;
}

int wct_export_file(const wct_config_t *cfg, wct_frame_fn frame_fn,
                    void *frame_ctx, const char *dir, const char *base,
                    wct_result_t *result) {
    if (result) memset(result, 0, sizeof(*result));
    if (!cfg || !frame_fn || !dir || !base) return WCT_ERR_ARG;
    int rc = wct_validate_config(cfg);
    if (rc != WCT_OK) return rc;
    if (!validate_base(base)) return WCT_ERR_ARG;
    size_t dir_len = strnlen(dir, (size_t)WCT_PATH_MAX);
    if (dir_len == 0u || dir_len >= WCT_PATH_MAX) return WCT_ERR_ARG;

    char tmp_dat[WCT_PATH_MAX];
    char tmp_cfg[WCT_PATH_MAX];
    char final_dat[WCT_PATH_MAX];
    char final_cfg[WCT_PATH_MAX];
    if (join_path(tmp_dat, sizeof(tmp_dat), dir, base, ".dat.tmp") != 0 ||
        join_path(tmp_cfg, sizeof(tmp_cfg), dir, base, ".cfg.tmp") != 0 ||
        join_path(final_dat, sizeof(final_dat), dir, base, ".dat") != 0 ||
        join_path(final_cfg, sizeof(final_cfg), dir, base, ".cfg") != 0) {
        return WCT_ERR_ARG;
    }

    struct stat stbuf;
    if (lstat(final_dat, &stbuf) == 0 || lstat(final_cfg, &stbuf) == 0) {
        return WCT_ERR_EXISTS;
    }

    int fd_dat = -1;
    int fd_cfg = -1;
    int tmp_dat_created = 0;
    int tmp_cfg_created = 0;
    int dat_published = 0;
    int cfg_published = 0;
    int close_rc = 0;
    wct_fd_sink_t sink_dat = {-1};
    wct_fd_sink_t sink_cfg = {-1};
    uint64_t cfg_bytes = 0;
    wct_result_t tmp_res;
    memset(&tmp_res, 0, sizeof(tmp_res));

    rc = create_tmp_file(tmp_dat, &fd_dat);
    if (rc != WCT_OK) goto cleanup;
    tmp_dat_created = 1;
    sink_dat.fd = fd_dat;
    rc = write_dat_impl(cfg, frame_fn, frame_ctx, fd_write_cb, &sink_dat,
                        &tmp_res);
    if (rc != WCT_OK) {
        if (rc == WCT_ERR_SINK) rc = WCT_ERR_IO;
        goto cleanup;
    }
    if (fsync(fd_dat) != 0) {
        rc = WCT_ERR_IO;
        goto cleanup;
    }
    close_rc = close(fd_dat);
    fd_dat = -1;
    if (close_rc != 0) {
        rc = WCT_ERR_IO;
        goto cleanup;
    }

    rc = create_tmp_file(tmp_cfg, &fd_cfg);
    if (rc != WCT_OK) goto cleanup;
    tmp_cfg_created = 1;
    sink_cfg.fd = fd_cfg;
    rc = write_cfg_impl(cfg, fd_write_cb, &sink_cfg, &cfg_bytes);
    if (rc != WCT_OK) {
        if (rc == WCT_ERR_SINK) rc = WCT_ERR_IO;
        goto cleanup;
    }
    if (fsync(fd_cfg) != 0) {
        rc = WCT_ERR_IO;
        goto cleanup;
    }
    close_rc = close(fd_cfg);
    fd_cfg = -1;
    if (close_rc != 0) {
        rc = WCT_ERR_IO;
        goto cleanup;
    }

    if (link(tmp_dat, final_dat) != 0) {
        rc = errno == EEXIST ? WCT_ERR_EXISTS : WCT_ERR_IO;
        goto cleanup;
    }
    dat_published = 1;
    if (link(tmp_cfg, final_cfg) != 0) {
        rc = errno == EEXIST ? WCT_ERR_EXISTS : WCT_ERR_IO;
        goto cleanup;
    }
    cfg_published = 1;
    if (unlink(tmp_dat) != 0 && errno != ENOENT) {
        rc = WCT_ERR_IO;
        goto cleanup;
    }
    if (unlink(tmp_cfg) != 0 && errno != ENOENT) {
        rc = WCT_ERR_IO;
        goto cleanup;
    }
    if (fsync_dir(dir) != 0) {
        rc = WCT_ERR_IO;
        goto cleanup;
    }
    tmp_res.cfg_bytes = cfg_bytes;
    if (result) *result = tmp_res;
    return WCT_OK;

cleanup:
    if (fd_dat >= 0) (void)close(fd_dat);
    if (fd_cfg >= 0) (void)close(fd_cfg);
    if (tmp_dat_created) (void)unlink(tmp_dat);
    if (tmp_cfg_created) (void)unlink(tmp_cfg);
    if (cfg_published) (void)unlink(final_cfg);
    if (dat_published) (void)unlink(final_dat);
    if (dat_published || cfg_published) (void)fsync_dir(dir);
    return rc;
}

int wct_export_capture_file(const wpq_state_t *st, const char *dir,
                            const char *base, const char *station,
                            const char *device_id, int64_t trigger_epoch_us,
                            wct_result_t *result) {
    if (result) memset(result, 0, sizeof(*result));
    if (!st) return WCT_ERR_ARG;
    wct_config_t cfg;
    int rc = wct_build_capture_config(st, station, device_id, trigger_epoch_us,
                                      &cfg);
    if (rc != WCT_OK) return rc;
    wct_capture_ctx_t cap = {st};
    return wct_export_file(&cfg, capture_frame_fn, &cap, dir, base, result);
}
