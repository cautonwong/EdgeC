#ifndef EDGE_APP_SDK_V2_H
#define EDGE_APP_SDK_V2_H

/*
 * Additive edgeos:app@2.0.0 SDK surface. Frozen v1 types and wrappers stay in
 * edge_app_sdk.h (generated from sdk/wit/app.v1.wit). v2 host-v2 calls use
 * edge_app_sdk_call() with the EDGE_APP_V2_FN_* names and JSON args produced
 * from the host-v2 WIT contract in sdk/wit/app.v2.wit.
 */

#include "edge_app_sdk.h"
#include "generated/edge_app_abi_functions_v2.h"

#define EDGE_APP_ABI_VERSION_V2 EDGE_APP_V2_ABI_VERSION
#define EDGE_APP_KV_VALUE_MAX 2047u /* aligned with APP_HOST_KV_VALUE_MAX */

/* Host-v2 KV wrappers. kv_get copies the raw stored value (not JSON text)
 * into value; returns NULL on success or a host error code. */
const char *edge_app_kv_get(edge_app_sdk_t *sdk, const char *key, char *value,
                            size_t cap);
const char *edge_app_kv_set(edge_app_sdk_t *sdk, const char *key,
                            const char *value);
const char *edge_app_kv_delete(edge_app_sdk_t *sdk, const char *key);

/*
 * Shared-memory point hot path (ext ABI, #627). When the host inherits the
 * segment fds named by EDGEC_POINT_SHM_READ_FD / EDGEC_POINT_SHM_PUBLISH_FD /
 * EDGEC_POINT_SHM_WAKE_FD, edge_app_sdk_create() attaches automatically;
 * any validation failure leaves the JSON/UDS path in charge (fail-closed).
 * point_read then serves host-authorized slots locally within the layout
 * TTL, and point_publish queues onto the host-validated ring after one
 * successful synchronous publish. Every other case uses JSON unchanged.
 *
 * Explicit attach for embedders/tests: takes ownership of the three fds on
 * success only. Returns 0 when attached, -1 when rejected (fds untouched).
 */
int edge_app_sdk_attach_point_shm(edge_app_sdk_t *sdk, int read_fd, int publish_fd, int wake_fd);
int edge_app_sdk_point_shm_active(const edge_app_sdk_t *sdk);

/* Non-blocking reactor surface over the inherited ABI fd. */
typedef struct uv_loop_s uv_loop_t;

int edge_app_sdk_fd(const edge_app_sdk_t *sdk);
int edge_app_sdk_poll_step(edge_app_sdk_t *sdk, int timeout_ms);

typedef struct edge_app_uv_adapter edge_app_uv_adapter_t;
typedef void (*edge_app_uv_error_fn)(void *ctx, int err);

edge_app_uv_adapter_t *edge_app_uv_attach(edge_app_sdk_t *sdk, uv_loop_t *loop,
                                          edge_app_uv_error_fn on_error, void *ctx);
void edge_app_uv_detach(edge_app_uv_adapter_t *adapter);

#endif
