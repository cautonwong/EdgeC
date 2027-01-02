/**
 * @file edge_calibration.h
 * @brief Per-point calibration pipeline: polynomial scaling, clamp, deadband,
 *        hysteresis alarm state machine with debounce.
 *
 * Caller-allocated opaque state, no heap, no globals. One instance per
 * measurement point; push is not thread-safe and must be serialized by the
 * caller. Distinct instances are fully isolated.
 */
#ifndef EDGE_CALIBRATION_H
#define EDGE_CALIBRATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double a, b, c, d; /**< y = a*x^3 + b*x^2 + c*x + d (Horner evaluated) */
    double deadband_abs;   /**< >= 0 */
    double deadband_ratio; /**< [0, 1], relative to |last published| */
    double high_alarm_val;
    double low_alarm_val;
    double hysteresis_band; /**< >= 0; band == 0 keeps the alarm latched at the exact threshold */
    double min_clamp, max_clamp;
    uint32_t debounce_ms;
    bool enable_high, enable_low;
} edge_calib_cfg_t;

typedef enum {
    EDGE_CALIB_ALARM_NONE = 0,
    EDGE_CALIB_ALARM_HIGH,
    EDGE_CALIB_ALARM_LOW
} edge_calib_alarm_t;

typedef enum {
    EDGE_CALIB_EVENT_NONE = 0,
    EDGE_CALIB_EVENT_HIGH_RAISED,
    EDGE_CALIB_EVENT_HIGH_CLEARED,
    EDGE_CALIB_EVENT_LOW_RAISED,
    EDGE_CALIB_EVENT_LOW_CLEARED
} edge_calib_event_t;

typedef struct {
    double value;             /**< calibrated and clamped */
    bool published;           /**< deadband decision */
    bool clamped;
    edge_calib_alarm_t alarm; /**< alarm state after this sample */
    edge_calib_event_t event; /**< transition produced by this sample */
} edge_calib_result_t;

typedef struct edge_calib_s edge_calib_t;

/** @brief Validate configuration; 0 when valid, -1 when invalid (fail-closed). */
int edge_calib_validate_cfg(const edge_calib_cfg_t *cfg);

/** @brief Bytes required for one instance's caller-allocated storage. */
size_t edge_calib_storage_size(void);

/** @brief Required alignment (power of two) of caller-allocated storage. */
size_t edge_calib_storage_alignment(void);

/** @brief Placement-init in caller storage; NULL when storage (size or alignment) or cfg is invalid. */
edge_calib_t *edge_calib_init_in(void *storage, size_t storage_size, const edge_calib_cfg_t *cfg);

/** @brief Pure calibration for one raw sample; -1 on invalid cfg/raw/out. */
int edge_calib_calibrate(const edge_calib_cfg_t *cfg, double raw_x, double *out_y,
                         bool *out_clamped);

/**
 * @brief Process one sample at monotonic now_ms.
 *
 * @return 0 on success; -1 on NULL st/out, non-finite raw_x, or now_ms < last
 *         accepted time, leaving state and *out untouched.
 */
int edge_calib_push(edge_calib_t *st, double raw_x, uint64_t now_ms, edge_calib_result_t *out);

/** @brief Clear runtime state (last published, alarm, pending, time), keep cfg. */
void edge_calib_reset(edge_calib_t *st);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_CALIBRATION_H */
