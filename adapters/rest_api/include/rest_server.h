#ifndef REST_SERVER_H
#define REST_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "edge_service.h"
#include "edge_latest_value_port.h"

/**
 * @file rest_server.h
 * @brief Route dispatch for the local management plane.
 *
 * The C product has no network HTTP listener. These entry points only hand a
 * method/path/body to the route handlers; rest_uds_server.c owns the wire.
 */

/**
 * @brief Legacy /api/v1/apps/upload (raw wasm) gate. Defaults to closed; closed returns 410.
 */
void rest_server_set_legacy_upload(bool enable);

char *rest_dispatch(service_t *svc, const char *method, const char *path, const char *body);

/**
 * @brief Dispatch with the HTTP status the handler wants to return.
 *
 * @param status Out-param, 200 when the route succeeded.
 */
char *rest_dispatch_ex(service_t *svc, const char *method, const char *path, const char *body,
                       int *status);

/**
 * @brief Dispatch with an explicit latest-value port.
 */
char *rest_dispatch_with_port(service_t *svc, const edge_latest_value_port_t *latest_value,
                              const char *method, const char *path, const char *body,
                              int *status);

#endif
