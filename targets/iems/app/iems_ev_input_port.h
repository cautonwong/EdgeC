/**
 * @file iems_ev_input_port.h
 * @brief P5-03e-C1: consumer-defined, read-only EV/PCS input port.
 *
 * The strategy consumer needs the EV total power and the per-PCS active power
 * and online state. Producers implement the two read callbacks; this header
 * fixes only the immutable snapshot shapes and the consumer-side read
 * boundary. No producer is linked or wired here: C3/C4 add the real EV/PCS
 * producers and C2a is the first consumer.
 *
 * Missing is not zero. A snapshot carries valid and ts_ms: a producer with no
 * value sets valid to false, or leaves ts_ms at 0 for a never-written slot,
 * and the read returns MISSING. A stale snapshot (future ts, or older than
 * max_age_ms) returns STALE. Either way *out is left untouched, so the caller
 * keeps its previous reading or treats the beat as invalid; a fabricated 0 kW
 * is never accepted as a measurement.
 *
 * Freshness is the consumer's policy and is applied once here. A timestamp is
 * fresh when ts_ms != 0, ts_ms <= now_ms and now_ms - ts_ms <= max_age_ms,
 * the same rule iems_strategy_samples uses. Finiteness and EV non-negativity
 * stay at the downstream iems_samples_build boundary and are not repeated
 * here. Producers own unit conversion; the port carries kW, with p_ev_kw
 * positive for EV consumption and p_kw positive for PCS discharge, negative
 * for charge. p_max_kw is the per-PCS active rating in kW (v3 divides a
 * cabinet's discharge_max_cfg by its PCS count); the reactive availability is
 * derived from p_kw and p_max_kw by the consumer, never read from a device Q
 * register. weight is the cabinet allocation scale (v3 cab_cfg.scale).
 *
 * Read-only. The port has an opaque ctx and two read callbacks, no write,
 * command, dispatch or publish member. Snapshots are copied into caller
 * storage, so a reading cannot change after the producer returns.
 *
 * The per-PCS roster is fail-closed: an empty roster, a row with valid false
 * or ts_ms 0, and any row outside the age window make the whole read
 * non-OK. all_online means every row is online and any_pcs_online means at
 * least one row is; an offline row is still valid data, not a missing row.
 *
 * No instance state: the port is a value the caller fills with its ctx and
 * callbacks. A producer that needs state owns it in caller storage; the test
 * fake lives in tests/test_iems_runtime_port.c.
 */

#ifndef IEMS_EV_INPUT_PORT_H
#define IEMS_EV_INPUT_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Rows the consumer can hold; matches IEMS_MAX_PCS_UNITS. */
#define IEMS_EV_INPUT_MAX_PCS 8

typedef struct {
    double p_ev_kw; /* EV total power, kW; positive consumption; read only when valid */
    uint64_t ts_ms; /* producer monotonic milliseconds; 0 = never written */
    bool valid;     /* false = no measurement; p_ev_kw and ts_ms are not data */
} iems_ev_power_snapshot_t;

typedef struct {
    uint8_t pcs_id;    /* producer unit id */
    double p_kw;       /* signed kW; positive discharge, negative charge */
    double p_max_kw;   /* per-PCS active rating, kW, non-negative; 0 = unknown */
    double weight;     /* cabinet allocation scale; <= 0 or non-finite -> 1.0 */
    bool online;
    uint64_t ts_ms; /* 0 = never written */
    bool valid;     /* false = no measurement for this unit */
} iems_pcs_snapshot_t;

typedef struct {
    void *ctx; /* opaque producer state; the port never dereferences it */
    /* Returns 0 and fills *out with one immutable snapshot; any other rc
     * means no value. */
    int (*read_ev_power)(void *ctx, iems_ev_power_snapshot_t *out);
    /* Returns 0, fills at most cap rows and sets *out_count to the rows
     * written. A roster larger than cap is not a snapshot: return non-zero. */
    int (*read_pcs)(void *ctx, iems_pcs_snapshot_t *out, size_t cap, size_t *out_count);
} iems_ev_input_port_t;

typedef enum {
    IEMS_EV_INPUT_OK = 0,
    IEMS_EV_INPUT_MISSING,  /* rc, valid false, ts_ms 0, or an empty PCS roster */
    IEMS_EV_INPUT_STALE,    /* ts_ms > now_ms or now_ms - ts_ms > max_age_ms */
    IEMS_EV_INPUT_BAD_INPUT /* NULL argument, zero now/max_age, count > cap */
} iems_ev_input_status_t;

typedef struct {
    iems_pcs_snapshot_t pcs[IEMS_EV_INPUT_MAX_PCS];
    size_t count;
    bool all_online;     /* every row online; never true for an empty roster */
    bool any_pcs_online; /* at least one row online */
} iems_pcs_reading_t;

/* Both reads validate the producer snapshot against now_ms and max_age_ms and
 * apply the rules above. A non-OK status leaves *out untouched. */
iems_ev_input_status_t iems_ev_input_read_ev_power(const iems_ev_input_port_t *port,
                                                   uint64_t now_ms, uint64_t max_age_ms,
                                                   iems_ev_power_snapshot_t *out);

/* The producer callback is invoked with cap IEMS_EV_INPUT_MAX_PCS. A producer
 * that reports count > IEMS_EV_INPUT_MAX_PCS is a contract violation and
 * returns BAD_INPUT before any copy. */
iems_ev_input_status_t iems_ev_input_read_pcs(const iems_ev_input_port_t *port, uint64_t now_ms,
                                              uint64_t max_age_ms, iems_pcs_reading_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_INPUT_PORT_H */
