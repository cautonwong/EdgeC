/**
 * @file process_state.c
 * @brief Composition-root-owned process state for components, infra and
 * foundation singletons.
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
#include "dlt698_codec.h"
#include "contract_data_types.h"
#include "arbiter.h"
#include "edge_license.h"
#include "edge_guard.h"
#include "edge_agent.h"
#include "snf_manager.h"
#include "stream_engine.h"
#include "bus_orchestrator.h"
#include "protocol_bridge.h"
#include "edge_io_guard_port.h"
#include "edge_slave_plane.h"
#include "north_driver_adapter.h"

#include "components/edge_api/src/edge_api_priv.h"
#include "components/edge_io/src/engines/engine_priv_internal.h"
#include "components/edge_core/src/edge_metrics_priv.h"
#include "components/edge_core/src/wasm_host_bridge_priv.h"
#include "components/data_plane/stream_ring/src/pipeline_loader_priv.h"
#include "infra/crypto/src/edge_guard_dpi_priv.h"
#include "infra/platform/src/io_executor_linux_priv.h"
#include "infra/edge_ports/src/edge_port_adapters_priv.h"
#include "components/edge_mgmt/src/app_upgrade_grants.h"

/* foundation */
edge_log_t *g_default_logger = NULL;
edge_thread_port_t g_thread_port;
const crypto_ops_t *s_active_crypto_ops = NULL;
dsp_fir_storage_t g_default_fir_storage;
dsp_iir_storage_t g_default_iir_storage;
_Thread_local dlt698_data_t g_dlt698_item_pool[64];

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
wasm_host_table_entry_t g_wasm_datahub_table[32];
uint32_t g_table_cnt;

/* components/edge_io */
bus_orchestrator_t *g_active_orch = NULL;
bus_orchestrator_storage_t g_default_orch_storage;
master_priv_t *g_engine_by_bus[ARBITER_MAX_BUSES];
const edge_io_guard_port_t *g_guard;
protocol_bridge_storage_t g_default_bridge_storage;

/* components/edge_mgmt */
char snapshot_text[GRANT_SNAPSHOT_MAX];
size_t s_audit_count;
char s_audit_file[256];
bool s_audit_initialized;
pthread_mutex_t s_audit_lock = PTHREAD_MUTEX_INITIALIZER;
uint64_t s_next_id = 1;

/* components/edge_north */
snf_manager_storage_t g_default_snf_storage;

/* components/data_plane/stream_ring */
int g_dsp_stage_current_fd = -1;
void *g_dsp_stage_map_ptr = NULL;
uint64_t g_stage_rms_counter;
custom_stage_factory_t g_custom_stage_factories[MAX_CUSTOM_STAGE_FACTORIES];
size_t g_custom_stage_factory_count;
stream_engine_storage_t g_default_engine_storage;
uint32_t g_stage_pool_idx;

/* infra/crypto */
edge_guard_dpi_storage_t g_default_dpi_storage;
dpi_engine_ctx_t *g_dpi = NULL;
bool g_license_active = false;
edgec_tier_t g_runtime_tier = TIER_BASIC;

/* infra/platform */
curl_multi_ctx_t *g_curl_ctx = NULL;

/* infra/drivers/io_drivers */
_Thread_local uint8_t s_axdr_buf[EDGE_SLAVE_AXDR_MAX];
uint8_t s_piid;
uint16_t s_tid;
_Thread_local uint8_t t_frame[NORTH_DRIVER_FRAME_BYTES];

/* infra/drivers/mqtt_transport */
edge_agent_storage_t g_default_agent_storage;

/* infra/edge_ports */
mock_ports_state_t s_mock_state;
bool s_mock_init = false;

/* infra/uds_rpc */
uint8_t g_last_raw_rx[1024]; // stack-ok: composition-root-owned rx frame buffer
size_t g_last_raw_rx_len;
bool g_rest_legacy_upload;
uint64_t g_rest_process_start_ms;

/* infra/storage/sqlite_adapters */
int g_force_copy;
uint32_t g_usage_percent;
