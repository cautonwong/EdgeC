/**
 * @file iems_control_loop.h
 * @brief W2-03: closed strategy -> BESS aggregate -> PCS command loop.
 *
 * The strategy host decides a site power target; the BESS aggregate validates
 * the SOC window and splits it per cabinet; its PCS submit port is this
 * module's adapter, which resolves the cabinet's slave route from
 * poll_tasks/inventory and issues iems_node_apply_pcs_command (the one 8005
 * sink). After the P allocation, the host's station-level pcs_q_kvar is sent
 * through the same sink as a Q-only command, so it updates the PCS controller
 * without a second 8005 writer; there is no Q tag/register egress yet. The
 * execution port's completion callback is the only source of a "verified"
 * result.
 *
 * Gate: the write path is open only when the schema-validated site config set
 * pcs_write_enable AND the loop watchdog is not degraded AND the fire
 * interlock is not tripped AND the fire inputs are not unavailable beyond
 * IEMS_FIRE_UNAVAILABLE_MAX_TICKS. Default is closed.
 */

#ifndef IEMS_CONTROL_LOOP_H
#define IEMS_CONTROL_LOOP_H

#include <stdbool.h>
#include <stdint.h>

#include "iems_bess_aggregate.h"
#include "iems_node.h"
#include "iems_site_config.h"
#include "iems_strategy_host.h"
#include "iems_task_loader.h"
#include "sqlite_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_node_t *node;
    sqlite_svc_t *db;
    uint64_t next_request_id;
    uint8_t cabinet_count;
    double cabinet_rating_kw;
    bool route_cached;
    iems_device_route_t route;
    uint64_t last_clock_ns; /* last now_ns the aggregate asked for */
    double last_q_kvar;     /* last Q accepted by the sink */
    bool q_applied;         /* last_q_kvar is valid */
    uint32_t healthy_beats; /* consecutive healthy beats for recovery reset */
    uint64_t last_probe_ms; /* last zero-power PCS probe attempt (monotonic ms) */
    bool last_probe_failed; /* last probe was rejected synchronously */
} iems_control_loop_ctx_t;

/* Consecutive healthy observe beats required before an automatic fault reset
 * is attempted. */
#define IEMS_CONTROL_LOOP_HEALTHY_RESET_BEATS 3u

/* Result of iems_control_loop_apply when the PCS has no verified, fresh status:
 * this beat established (or throttled) a zero-power probe and deliberately sent
 * no non-zero command. */
#define IEMS_CONTROL_LOOP_NOT_READY (-90)

/* Retry cadence for a failed/timed-out PCS probe; matches the aggregate's
 * command_timeout_ms so a probe is not re-spammed faster than a command timeout. */
#define IEMS_CONTROL_LOOP_PROBE_RETRY_MS 2000u

void iems_control_loop_init(iems_control_loop_ctx_t *ctx, iems_node_t *node, sqlite_svc_t *db,
                            uint8_t cabinet_count, double site_rating_kw);

/* true only when site_write_enable, watchdog healthy and fire not tripped. */
bool iems_control_loop_gate_open(const iems_node_t *node, bool site_write_enable);

/* Resolve the one PCS control route and store it as the mandatory safety route.
 * Returns 0 on success; -1 means no unique route (safety stop will refuse). */
int iems_control_loop_bind_safety_route(iems_control_loop_ctx_t *ctx);

/* Build the BESS aggregate with the site policy window and this module's ports.
 * Returns NULL on invalid config/ports, and for bess_cabinet_count > 1 until
 * per-cabinet PCS routing exists (startup refusal; parser keeps 1..20). */
iems_bess_t *iems_control_loop_bess_create(iems_control_loop_ctx_t *ctx,
                                           iems_bess_storage_t *storage,
                                           const iems_site_config_t *site);

/* Apply one strategy beat. Returns 0 when the aggregate accepted and its PCS
 * ports submitted; <0 when the gate is closed, the PCS is not yet verified/
 * fresh (IEMS_CONTROL_LOOP_NOT_READY), or the request was rejected. */
int iems_control_loop_apply(iems_control_loop_ctx_t *ctx, iems_bess_t *bess,
                            const iems_strategy_host_output_t *out);

/* Feed a fire/site fault bit mask into the aggregate (latches its trip). */
void iems_control_loop_site_fault(iems_bess_t *bess, uint32_t fault_bits);

/* Read the aggregate PCS status port directly (diagnostics and tests). */
int iems_control_loop_read_pcs_status(iems_control_loop_ctx_t *ctx, uint8_t cabinet_id,
                                      iems_bess_pcs_status_t *out);

/* Product-level fault reset entry. Requires healthy fire/watchdog inputs and a
 * fresh BMS sample; refuses and keeps the latch while any cabinet fault is
 * still active. Logs the reset attempt. */
int iems_control_loop_reset_faults(iems_control_loop_ctx_t *ctx, iems_bess_t *bess);

/* Lifecycle recovery hook: count healthy beats and attempt an automatic
 * reset after IEMS_CONTROL_LOOP_HEALTHY_RESET_BEATS. sample_ok is false when
 * the observe beat had no fresh strategy sample. */
int iems_control_loop_recovery_tick(iems_control_loop_ctx_t *ctx, iems_bess_t *bess,
                                    bool sample_ok);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_CONTROL_LOOP_H */
