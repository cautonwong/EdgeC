/**
 * @file process_state.c
 * @brief Composition-root-owned process state for components and foundation
 * singletons.
 *
 * The writable-global wall says long-lived state is allocated by the
 * composition root (targets/), not hidden inside a library. This file is that
 * allocation site: each definition below replaces a library-local static and
 * is declared extern by its owner. Behaviour is unchanged; ownership moved.
 */

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "arbiter.h"
#include "bus_orchestrator.h"
#include "protocol_bridge.h"
#include "edge_io_guard_port.h"

#include "components/edge_api/src/edge_api_priv.h"
#include "components/edge_io/src/engines/engine_priv_internal.h"

/* components/edge_api */
bus_orchestrator_t *g_orch = NULL;
edge_api_meta_entry_t g_meta[EDGE_API_META_MAX];
uint32_t g_meta_count;
uint64_t g_edge_api_last_no_orch;
uint64_t g_edge_api_last_no_req;
uint64_t g_edge_api_last_submit_err;

/* components/edge_io */
bus_orchestrator_t *g_active_orch = NULL;
bus_orchestrator_storage_t g_default_orch_storage;
master_priv_t *g_engine_by_bus[ARBITER_MAX_BUSES];
const edge_io_guard_port_t *g_guard;
protocol_bridge_storage_t g_default_bridge_storage;

/* Audit, parameter, service and stream-engine state are instance-owned now
 * (caller storage and the per-engine stage arena); nothing to define here. */
