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

#include "datahub.h"
#include "edge_log.h"
#include "edge_thread_port.h"
#include "hal_crypto.h"
#include "edge_dsp.h"
#include "contract_data_types.h"
#include "arbiter.h"
#include "stream_engine.h"
#include "bus_orchestrator.h"
#include "protocol_bridge.h"
#include "edge_io_guard_port.h"

#include "components/edge_api/src/edge_api_priv.h"
#include "components/edge_io/src/engines/engine_priv_internal.h"
#include "components/edge_core/src/edge_metrics_priv.h"
#include "components/data_plane/stream_ring/src/pipeline_loader_priv.h"

/* foundation */

/* components/edge_api */
bus_orchestrator_t *g_orch = NULL;
edge_api_meta_entry_t g_meta[EDGE_API_META_MAX];
uint32_t g_meta_count;
uint64_t g_edge_api_last_no_orch;
uint64_t g_edge_api_last_no_req;
uint64_t g_edge_api_last_submit_err;

/* components/edge_core */
const datahub_ops_t *s_backend_registry[8];
metric_entry_t g_metrics[MAX_METRICS];
uint32_t g_metric_count;
edge_param_value_t *g_compact_cache = NULL;
int g_compact_count;
uint64_t g_edge_service_last_seq;

/* components/edge_io */
bus_orchestrator_t *g_active_orch = NULL;
bus_orchestrator_storage_t g_default_orch_storage;
master_priv_t *g_engine_by_bus[ARBITER_MAX_BUSES];
const edge_io_guard_port_t *g_guard;
protocol_bridge_storage_t g_default_bridge_storage;

/* components/edge_mgmt */
size_t s_audit_count;
char s_audit_file[256];
bool s_audit_initialized;
pthread_mutex_t s_audit_lock = PTHREAD_MUTEX_INITIALIZER;
uint64_t s_next_id = 1;

/* components/edge_north has no process-wide state (storage is manager-owned). */

/* components/data_plane/stream_ring */
int g_dsp_stage_current_fd = -1;
void *g_dsp_stage_map_ptr = NULL;
uint64_t g_stage_rms_counter;
custom_stage_factory_t g_custom_stage_factories[MAX_CUSTOM_STAGE_FACTORIES];
size_t g_custom_stage_factory_count;
stream_engine_storage_t g_default_engine_storage;
uint32_t g_stage_pool_idx;
