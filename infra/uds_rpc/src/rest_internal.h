/**
 * @file rest_internal.h
 * @brief Helpers shared by the REST route translation units.
 *
 * Not installed; not part of the public adapter contract.
 */
#ifndef REST_INTERNAL_H
#define REST_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include <cjson/cJSON.h>

#include "edge_service.h"
#include "rest_server.h"

/** Decode an even-length hex payload; caller frees. NULL when invalid. */
uint8_t *rest_hex_decode(const char *hex, size_t *out_len);

/**
 * Reject request-supplied trust-anchor selection: the install/upgrade routes
 * verify only against the process built-in keyring. Returns a non-NULL reason
 * when the body carries pubkey_hex or a non-empty key_id.
 */
const char *rest_rejected_key_selection(cJSON *root);

/** Allocate the per-server raw-I/O completion bridge (NULL on OOM). */
void rest_server_state_init(rest_server_state_t *state);

/** Detach the bridge; a completion already in flight keeps its own reference. */
void rest_server_state_close(rest_server_state_t *state);

/** Record the instant this REST server started; health reports uptime from it. */
void rest_system_mark_start(rest_server_state_t *state, uv_loop_t *loop);

/** Health route: process uptime, SDK version, and pool stats. */
char *rest_system_health(service_t *svc, const rest_server_state_t *state);

/** Product identity route: product id, display name, version and uptime. */
char *rest_system_info(service_t *svc, const char *product, const rest_server_state_t *state);

/** Dispatch the UDS route surface for one product (no envelope). */
char *rest_dispatch_product(service_t *svc, const char *product, rest_server_state_t *state,
                            const char *method, const char *path, const char *body,
                            const char *actor, const char *idempotency_key, int *status);

/** Stats route: uptime proof plus DataHub, bus, and pipeline state. */
char *rest_system_stats(service_t *svc, const rest_server_state_t *state);

/** Install route: verifies and installs a signed `.eapp` package. */
char *rest_apps_package(service_t *svc, const char *body, int *status);

/** Upgrade route: verifies a signed `.eapp` and swaps the app package. */
char *rest_apps_upgrade_package(service_t *svc, const char *body, int *status);

/** Settings admin route: validates one value against the manifest schema. */
char *rest_apps_settings_set(service_t *svc, const char *body);

#endif /* REST_INTERNAL_H */
