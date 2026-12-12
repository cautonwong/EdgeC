/**
 * @file iems_app_observe.h
 * @brief P5-03b c10-observe: observe-only strategy beat wired into iems_app.
 *
 * The app runs one 100 ms timer that re-reads the six c18 samples, builds
 * one strategy tick and steps the c10 strategy host. It is observe-only: the
 * module has no DataHub write handle, no execution port and calls no write,
 * publish, node-write or dispatch API. The only inputs are the injected sample
 * read port, the read-only EV/PCS producer port and the borrowed host, so
 * crossing the read boundary needs an explicit interface change, not one
 * added call.
 *
 * Data shape. One tick reads GRID_POWER, SOLAR_POWER, BATTERY_POWER,
 * BATTERY_SOC, GRID_REACTIVE_POWER and GRID_APPARENT_POWER in that fixed order
 * (iems_strategy_samples.h owns the order and validation), converts them
 * through the sample cfg and hands the tick to iems_strategy_host_step.
 * Anything invalid becomes a counter, never a control write and never a
 * fabricated sample: a sample failure leaves the tick and output zero, a host
 * rejection leaves the output zero.
 *
 * Ownership. ctx borrows the host; the app creates it before init and keeps it
 * alive until after the last tick. Teardown order is timer close, then
 * iems_strategy_host_destroy, then iems_node_destroy (the host borrows the
 * node's coordinator). The read port is copied by value at init; its ctx stays
 * the caller's. init copies the sample cfg, so the caller's cfg can be reused.
 *
 * Tick contract. A non-zero now_ms strictly greater than the last accepted
 * tick is the only accepted input; BAD_INPUT leaves out and the counters
 * untouched. A valid tick always increments ticks and last_tick_ms, even when
 * the samples or the host reject it, so counters stay self-consistent
 * (ticks == sample_ok + sample_invalid). log_now is true on the first tick and
 * whenever now_ms - last_log_ms >= 1000; a true log_now advances last_log_ms
 * and logs++, so the caller logs at most once per second.
 *
 * EV/PCS input port (P5-03e-C2a). ctx copies an iems_ev_input_port_t at init
 * and reads it in every tick before iems_samples_build. A zero port (both
 * callbacks NULL) is the empty producer: p_ev_kw 0.0 and all_online/any
 * true, the legacy placeholder, so a default boot is unchanged. With a wired
 * producer, any non-OK EV or PCS read (missing, stale, bad input) takes the
 * existing sample_invalid path: no host step and no fabricated 0. A fresh EV
 * snapshot supplies p_ev_kw; any_pcs_online follows the roster, while
 * all_online stays true because C2a wires only any_pcs_online. Missing is
 * never offline and never a value.
 *
 * The same fresh roster feeds iems_samples_add_reactive() after the six-sample
 * build: q_avail_kvar and the PF unit arrays come from p_kw/p_max_kw/weight
 * (v3 strategy_pf_ctrl.c:252-348), so a wired producer makes the reactive
 * availability real. With the empty producer the tick keeps build()'s zeros.
 *
 * Read port. iems_observe_read_latest is the DataHub adapter: it only reads
 * the shadow and converts msg.ts from monotonic nanoseconds to milliseconds.
 * A slot that was never written reads back with ts == 0; the adapter reports
 * that as -1 so a missing sample is never passed on as a value.
 */

#ifndef IEMS_APP_OBSERVE_H
#define IEMS_APP_OBSERVE_H

#include <stdbool.h>
#include <stdint.h>

#include "datahub.h"
#include "iems_ev_input_port.h"
#include "iems_strategy_host.h"
#include "iems_strategy_samples.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t ticks;          /* valid-input ticks, including failed samples */
    uint64_t sample_ok;      /* six samples read and built */
    uint64_t sample_invalid; /* read or build failed */
    uint64_t host_rejected;  /* iems_strategy_host_step returned -1 */
    uint64_t logs;           /* log_now beats actually signalled */
} iems_observe_counters_t;

typedef struct {
    iems_strategy_host_t *host; /* borrowed; the app owns create and destroy */
    iems_sample_cfg_t samples;  /* copied at init */
    iems_sample_read_port_t port; /* copied at init; port.ctx stays the caller's */
    iems_ev_input_port_t ev_port; /* copied at init; zero callbacks = no producer */
    /* Caller-owned PF allocation units derived from the PCS roster each tick. */
    iems_pf_alloc_unit_t pf_units[IEMS_EV_INPUT_MAX_PCS];
    iems_pf_alloc_out_t pf_out_units[IEMS_EV_INPUT_MAX_PCS];
    uint64_t last_tick_ms;
    uint64_t last_log_ms;
    iems_observe_counters_t counters;
} iems_observe_ctx_t;

typedef struct {
    bool log_now;                        /* the 1 s log beat fired */
    iems_samples_status_t sample_status; /* OK / INVALID for this tick */
    int host_rc;                         /* 0 or -1 */
    iems_strategy_host_tick_t tick;      /* this tick, all zero when samples fail */
    iems_strategy_host_output_t output;  /* this tick's host result, zero on failure */
} iems_observe_result_t;

typedef enum {
    IEMS_OBSERVE_OK = 0,
    IEMS_OBSERVE_BAD_INPUT,
    IEMS_OBSERVE_SAMPLE_INVALID,
    IEMS_OBSERVE_HOST_REJECTED
} iems_observe_status_t;

/**
 * @brief The six samples the observe beat reads.
 *
 * 1003 GRID_POWER and 8001 SOLAR_POWER use scale 0.001 (W -> kW); 4003
 * BATTERY_POWER and 4001 BATTERY_SOC use scale 1.0. 1005 GRID_REACTIVE_POWER
 * and 1006 GRID_APPARENT_POWER also use 1.0: the point table's 0.1 wire
 * coefficient is applied before the shadow, so the sample boundary sees
 * kvar/kVA. None inverts: the GRID and q direction conventions are still unverified on
 * site, recorded as residual. max_age_ms 3000 is three 1 s poll cycles. Units
 * and sign are the caller's contract; iems_strategy_samples.h documents the
 * conversion.
 */
iems_sample_cfg_t iems_observe_sample_cfg_default(void);

/**
 * @brief Copy the sample cfg and read port and reset the counters.
 *
 * @param ctx     Target; unchanged on BAD_INPUT.
 * @param host    Borrowed strategy host; must already be created.
 * @param port    read must be non-NULL; the struct is copied.
 * @param ev_port EV/PCS producer ops, copied by value; a zero port is the
 *                empty producer (placeholder p_ev 0, online true).
 * @param samples Non-NULL copy; max_age_ms must be > 0 and all six tag_ids
 *                non-zero.
 * @return IEMS_OBSERVE_OK, or IEMS_OBSERVE_BAD_INPUT (NULL pointers, NULL
 *         read, zero max_age_ms, zero tag_id) with ctx untouched.
 */
iems_observe_status_t iems_observe_init(iems_observe_ctx_t *ctx, iems_strategy_host_t *host,
                                        iems_sample_read_port_t port,
                                        iems_ev_input_port_t ev_port,
                                        const iems_sample_cfg_t *samples);

/**
 * @brief Run one observe beat: read six samples, build one tick, step host.
 *
 * Returns IEMS_OBSERVE_BAD_INPUT for NULL ctx/out, now_ms == 0 or now_ms <=
 * ctx->last_tick_ms; out and the counters stay untouched. Otherwise *out is
 * zeroed first, then:
 *  - read/build failure: sample_invalid++, ticks++, sample_status INVALID,
 *    host not called, IEMS_OBSERVE_SAMPLE_INVALID;
 *  - host step -1: sample_ok++, host_rejected++, ticks++, host_rc -1, output
 *    zero, IEMS_OBSERVE_HOST_REJECTED;
 *  - host step 0: sample_ok++, ticks++, host_rc 0, sample_status OK,
 *    IEMS_OBSERVE_OK.
 * The log beat is computed before returning; last_tick_ms = now_ms on every
 * accepted call.
 */
iems_observe_status_t iems_observe_tick(iems_observe_ctx_t *ctx, uint64_t now_ms,
                                        uint16_t minute_of_day, iems_observe_result_t *out);

/**
 * @brief iems_sample_read_port_t adapter over the injected latest-value port.
 *
 * @param user   const edge_latest_value_port_t *.
 * @param tag_id Point to read.
 * @param out    Filled on success: rc 0, type, tag_id, quality, ts_ms (ns ->
 *               ms) and value. On failure only out->rc is written and the
 *               read rc is returned; a never-written slot (ts 0) counts as a
 *               failure so it never claims a value.
 * @return 0 or the nonzero failure code.
 */
int iems_observe_read_latest(void *user, uint32_t tag_id, iems_sample_raw_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_APP_OBSERVE_H */
