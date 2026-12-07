/**
 * @file edge_time_sync.h
 * @brief Time-sync quality state machine (PTP/IRIG-B > SNTP > IEC104 > holdover).
 *
 * The state machine never reads a clock; callers report each sync verdict with
 * the monotonic time it happened. Quality flags are explicit:
 * TIME_Q_SYNCED, TIME_Q_HOLDOVER, TIME_Q_INVALID.
 */
#ifndef EDGE_TIME_SYNC_H
#define EDGE_TIME_SYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TIME_Q_SYNCED 0x01u
#define TIME_Q_HOLDOVER 0x02u
#define TIME_Q_INVALID 0x04u

typedef enum {
    EDGE_TIME_SRC_PTP = 4,
    EDGE_TIME_SRC_IRIG_B = 3,
    EDGE_TIME_SRC_SNTP = 2,
    EDGE_TIME_SRC_IEC104 = 1,
    EDGE_TIME_SRC_NONE = 0
} edge_time_source_t;

typedef struct {
    uint32_t holdover_ms; /**< quality degrades to holdover after this; 0 = forever synced */
} edge_time_sync_config_t;

typedef struct edge_time_sync_s edge_time_sync_t;

size_t edge_time_sync_storage_size(void);
edge_time_sync_t *edge_time_sync_init_in(void *storage, size_t storage_size,
                                         const edge_time_sync_config_t *cfg);

/**
 * @brief Record one sync verdict from a source at monotonic time now_ms.
 *
 * A valid verdict from a higher-priority source replaces a lower one; a valid
 * verdict from a lower-priority source never overrides a fresher higher one.
 * An invalid verdict marks the state invalid.
 */
int edge_time_sync_report(edge_time_sync_t *ts, edge_time_source_t source, bool valid,
                          uint64_t now_ms);

/** @brief Quality flags at monotonic time now_ms. */
uint32_t edge_time_sync_quality(edge_time_sync_t *ts, uint64_t now_ms);

/** @brief Last source that reported valid sync. */
edge_time_source_t edge_time_sync_source(const edge_time_sync_t *ts);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_TIME_SYNC_H */
