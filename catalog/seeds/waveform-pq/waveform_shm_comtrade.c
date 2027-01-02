/* waveform-pq shared-memory consumer -> COMTRADE export glue.
 * See waveform_shm_comtrade.h for the fail-closed contract. */
#include "waveform_shm_comtrade.h"

#include <stdio.h>
#include <string.h>

int wpq_shm_export_capture_comtrade(const wpq_shm_consumer_t *consumer,
                                    const char *dir, const char *base,
                                    const char *station, wct_result_t *result) {
    if (result) memset(result, 0, sizeof(*result));
    if (!dir || !base || !station || dir[0] == '\0' || base[0] == '\0' ||
        station[0] == '\0') {
        return WCT_ERR_ARG;
    }
    if (!consumer || !consumer->core) return WCT_ERR_SOURCE;
    const wpq_state_t *st = consumer->core;
    if (!wpq_capture_ready(st)) return WCT_ERR_SOURCE;
    if (!consumer->have_capture_trigger || !consumer->have_bound_device) {
        return WCT_ERR_SOURCE;
    }
    if (consumer->capture_trigger.seq != wpq_capture_trigger_seq(st) ||
        consumer->capture_trigger.device_id != consumer->bound_device_id) {
        return WCT_ERR_SOURCE;
    }

    uint64_t trigger_us_u64 = consumer->capture_trigger.ts_ns / 1000u;
    if (trigger_us_u64 > (uint64_t)INT64_MAX ||
        trigger_us_u64 < (uint64_t)WPQ_SHM_COMTRADE_EPOCH_MIN_US ||
        trigger_us_u64 >= (uint64_t)WPQ_SHM_COMTRADE_EPOCH_MAX_US) {
        return WCT_ERR_ARG;
    }
    int64_t trigger_epoch_us = (int64_t)trigger_us_u64;

    char device_id[WCT_DEVICE_MAX];
    int n = snprintf(device_id, sizeof(device_id), "%u",
                     (unsigned)consumer->capture_trigger.device_id);
    if (n < 0 || (size_t)n >= sizeof(device_id)) return WCT_ERR_ARG;

    return wct_export_capture_file(st, dir, base, station, device_id,
                                   trigger_epoch_us, result);
}
