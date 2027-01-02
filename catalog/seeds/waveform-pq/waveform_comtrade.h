/* waveform-pq seed: COMTRADE (IEEE C37.111-1999) export of a captured
 * waveform record.
 *
 * Design constraints: zero heap (all state is caller-owned or stack), bounded
 * stack (one line buffer <= 256 B for CFG, one 20 B frame buffer for DAT, one
 * path buffer <= 1024 B), streaming frame-by-frame encoding.  This module does
 * not touch waveform_pq.c capture semantics; it is a read-only adapter over
 * wpq_capture_get plus a POSIX file publisher.
 *
 * Binary DAT layout (20 bytes per frame, little-endian):
 *   uint32 sample number (1-based)
 *   uint32 timestamp in microseconds relative to start
 *          (round(idx * 1e6 / fs), nearest integer; fs=12800 => idx=8 -> 625)
 *   int16  channel counts x6 in order Va, Vb, Vc, Ia, Ib, Ic
 *   count = round_half_away_from_zero(value / a), clamped to +-32767; every
 *   clamped channel sample increments saturated_samples.  Values coming from
 *   float samples are snapped within 1e-6 count of an exact half-integer so
 *   decimal points like -0.03 / 0.02 round away from zero as intended
 *   (reconstruction error stays <= a/2 + 1e-6*a).  A non-finite sample is
 *   ERR_SOURCE and that frame and all following frames are not written.
 *
 * Sink contract and error semantics:
 *   wct_write_fn must write all `len` bytes and return 0; any short write or
 *   failure returns non-zero and the encoder reports ERR_SINK.  On any error
 *   mid-stream, bytes already handed to the sink must be discarded by the
 *   caller; wct_export_file/wct_export_capture_file never publish a partial
 *   record (temp files and, if already linked, this call's .dat are removed).
 *   ERR_IO is reserved for the built-in file API's filesystem syscall
 *   failures (open/write/fsync/close/link/unlink); a full disk / short write
 *   inside the file API surfaces as ERR_IO, while a caller-supplied sink's
 *   non-zero return surfaces as ERR_SINK.  ERR_EXISTS means a final or temp
 *   name already exists; existing files are never overwritten.
 *
 * Channel scaling (a multiplier) rationale:
 *   Voltage a = 0.02 V/count => full scale +-32767*0.02 = +-655.34 V peak,
 *   about 2.1x the 220 Vrms peak (311.13 V) for swell/harmonic headroom, with
 *   20 mV resolution.
 *   Current a = 0.001 A/count => full scale +-32767*0.001 = +-32.767 A peak,
 *   about 4.6x the 5 Arms peak (7.07 A), with 1 mA resolution.
 */
#ifndef WAVEFORM_COMTRADE_H
#define WAVEFORM_COMTRADE_H

#include <stddef.h>
#include <stdint.h>

#include "waveform_pq.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WCT_CHANNELS 6
#define WCT_STATION_MAX 64
#define WCT_DEVICE_MAX 64
#define WCT_CFG_LINE_MAX 256
#define WCT_PATH_MAX 1024
#define WCT_CAPTURE_FRAMES \
    ((uint32_t)WPQ_CAPTURE_PRE_FRAMES + (uint32_t)WPQ_CAPTURE_POST_FRAMES + 1u)
#define WCT_CAPTURE_TRIGGER_OFFSET ((uint32_t)WPQ_CAPTURE_PRE_FRAMES)

_Static_assert(WCT_CAPTURE_FRAMES == 3073u,
               "capture record must cover -1024..+2048 frames");
_Static_assert(WCT_CFG_LINE_MAX <= 1024u, "line buffer must stay bounded");
_Static_assert(WCT_PATH_MAX <= 1024u, "path buffer must stay bounded");

typedef enum {
    WCT_OK = 0,
    WCT_ERR_ARG = -1,
    WCT_ERR_SOURCE = -2,
    WCT_ERR_SINK = -3,
    WCT_ERR_EXISTS = -4,
    WCT_ERR_IO = -5
} wct_status_t;

typedef struct {
    char station[WCT_STATION_MAX];   /* non-empty, printable, no comma/CR/LF */
    char device_id[WCT_DEVICE_MAX];  /* non-empty, printable, no comma/CR/LF */
    double fs_hz;                    /* finite, > 0 */
    double f_nominal_hz;             /* finite, > 0 */
    int64_t start_epoch_us;          /* UTC microseconds since Unix epoch */
    uint32_t trigger_offset_frames;  /* trigger frame index in the record */
    uint32_t frame_count;            /* 1..1048576 */
} wct_config_t;

typedef struct {
    uint64_t cfg_bytes;
    uint64_t dat_bytes;
    uint32_t frames;
    uint64_t saturated_samples;
} wct_result_t;

/* Frame source: fills six channels in Va,Vb,Vc,Ia,Ib,Ic order for 0-based
 * frame idx.  Non-zero return is a source failure (ERR_SOURCE). */
typedef int (*wct_frame_fn)(void *ctx, uint32_t idx, float out[WCT_CHANNELS]);

/* Sink: must write all len bytes and return 0; short write/failure returns
 * non-zero and surfaces as ERR_SINK. */
typedef int (*wct_write_fn)(void *ctx, const void *buf, size_t len);

/* Validate config fail-closed: returns WCT_OK or WCT_ERR_ARG.
 * Rules: fs_hz/f_nominal_hz finite and > 0; frame_count 1..1048576;
 * trigger_offset_frames < frame_count; station/device non-empty printable
 * ASCII without comma (no CR/LF/non-printable); start_epoch_us in
 * 1970-01-01..2100-01-01 UTC; relative DAT timestamps fit uint32 us. */
int wct_validate_config(const wct_config_t *cfg);

/* Write only the COMTRADE 1999 CFG text (CRLF line endings, 15 lines).
 * *cfg_bytes_out (when non-NULL) receives the byte count on WCT_OK. */
int wct_write_cfg(const wct_config_t *cfg, wct_write_fn write_fn, void *ctx,
                  uint64_t *cfg_bytes_out);

/* Write only the binary DAT frames (frame_count * 20 bytes, little-endian). */
int wct_write_dat(const wct_config_t *cfg, wct_frame_fn frame_fn,
                  void *frame_ctx, wct_write_fn write_fn, void *sink_ctx,
                  wct_result_t *result);

/* Combined streaming export: DAT is written before CFG (CFG is the commit
 * marker in the file API).  Result fields are zero on failure. */
int wct_export(const wct_config_t *cfg, wct_frame_fn frame_fn, void *frame_ctx,
               wct_write_fn cfg_write, void *cfg_ctx, wct_write_fn dat_write,
               void *dat_ctx, wct_result_t *result);

/* Build the standard capture config from a ready capture:
 *   frame_count = 3073 (-1024..+2048), trigger_offset_frames = 1024,
 *   start_epoch_us = trigger_epoch_us - round(1024 * 1e6 / fs).
 * Returns WCT_ERR_SOURCE when wpq_capture_ready(st) is false (fail-closed),
 * WCT_ERR_ARG for bad arguments or out-of-range epoch/fields. */
int wct_build_capture_config(const wpq_state_t *st, const char *station,
                             const char *device_id, int64_t trigger_epoch_us,
                             wct_config_t *out);

/* Export a captured record to caller-provided CFG and DAT sinks.  Every frame
 * is read through wpq_capture_get; any missing/overwritten sample is
 * ERR_SOURCE fail-closed (partial sink bytes must be discarded). */
int wct_export_capture(const wpq_state_t *st, const char *station,
                       const char *device_id, int64_t trigger_epoch_us,
                       wct_write_fn cfg_write, void *cfg_ctx,
                       wct_write_fn dat_write, void *dat_ctx,
                       wct_result_t *result);

/* Generic file export into dir, naming <dir>/<base>.dat and <dir>/<base>.cfg.
 * base must be non-empty, start with [A-Za-z0-9_-] (not '.'), contain only
 * [A-Za-z0-9._-] and no ".."; dir+base+suffix must fit WCT_PATH_MAX.
 * Atomically publishes .dat then .cfg via O_CREAT|O_EXCL temp files + fsync +
 * link(tmp, final) + unlink(tmp) + directory fsync.  Never overwrites an
 * existing final; returns ERR_EXISTS when one exists.  On any failure all
 * temp files and this call's already-linked .dat are removed (no half
 * record), and previous files are untouched. */
int wct_export_file(const wct_config_t *cfg, wct_frame_fn frame_fn,
                    void *frame_ctx, const char *dir, const char *base,
                    wct_result_t *result);

/* Convenience wrapper: build capture config (requires capture_ready) and
 * publish it to <dir>/<base>.dat/.cfg with the same atomicity rules. */
int wct_export_capture_file(const wpq_state_t *st, const char *dir,
                            const char *base, const char *station,
                            const char *device_id, int64_t trigger_epoch_us,
                            wct_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* WAVEFORM_COMTRADE_H */
