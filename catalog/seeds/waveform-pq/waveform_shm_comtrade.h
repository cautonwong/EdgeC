/* waveform-pq seed: glue between the shared-memory consumer and COMTRADE
 * export.  Kept out of waveform_shm.h so the hot-path framing header does not
 * pull in the file/COMTRADE dependencies.
 *
 * Contract:
 *   - zero heap, no mutable globals; delegates the atomic file publish to
 *     wct_export_capture_file().
 *   - fail-closed: consumer/core NULL, capture not ready, no capture trigger
 *     meta, capture_trigger.seq != wpq_capture_trigger_seq(core), or a bound
 *     device different from the trigger frame's device_id all return
 *     WCT_ERR_SOURCE and create no files.
 *   - arguments: dir/base/station NULL or empty (or otherwise invalid base/
 *     station) return WCT_ERR_ARG and create no files.
 *   - CFG device_id is the decimal `%u` form of the trigger frame's device_id.
 *   - trigger_epoch_us = capture_trigger.ts_ns / 1000 (sub-microsecond
 *     truncated).  capture_trigger.ts_ns MUST be a Unix epoch nanosecond
 *     timestamp; timestamps outside the plausibility window
 *     2000-01-01T00:00:00Z .. 2100-01-01T00:00:00Z (the same epoch floor as
 *     the DCU 698 codec) are rejected fail-closed with WCT_ERR_ARG and no
 *     files.  This catches relative (sample-index) timestamps that would
 *     otherwise masquerade as 1970-01-01 + a few ms; overflow past int64 is
 *     impossible after /1000 but is still checked before the cast.
 */
#ifndef WAVEFORM_SHM_COMTRADE_H
#define WAVEFORM_SHM_COMTRADE_H

#include <stdint.h>

#include "waveform_comtrade.h"
#include "waveform_shm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WPQ_SHM_COMTRADE_EPOCH_MIN_US (946684800LL * 1000000LL)  /* 2000-01-01Z */
#define WPQ_SHM_COMTRADE_EPOCH_MAX_US (4102444800LL * 1000000LL) /* 2100-01-01Z */

/* Export the consumer's ready capture to <dir>/<base>.dat and .cfg.
 * Returns a WCT_* status code; result (when non-NULL) is zeroed on entry and
 * filled by wct_export_capture_file on WCT_OK. */
int wpq_shm_export_capture_comtrade(const wpq_shm_consumer_t *consumer,
                                    const char *dir, const char *base,
                                    const char *station, wct_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* WAVEFORM_SHM_COMTRADE_H */
