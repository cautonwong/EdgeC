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
 * @brief Per-server REST state: legacy upload gate, uptime base and the last
 * raw-I/O response. One instance belongs to each rest_uds_server_t; the
 * identity-based dispatch entry points pass NULL and get closed defaults.
 */
typedef struct rest_server_state_s {
    uint64_t process_start_ms;
    bool legacy_upload;
    size_t last_raw_rx_len;
    uint8_t last_raw_rx[1024];
    /* Completion bridge for an in-flight raw I/O request; rest_server.c owns it. */
    void *raw_bridge;
} rest_server_state_t;

char *rest_dispatch(service_t *svc, const char *method, const char *path, const char *body);

/**
 * @brief Dispatch against an explicit per-server state.
 *
 * @param state Out-of-line state owned by the calling server; NULL means the
 *              closed defaults above.
 */
char *rest_dispatch_with_state(service_t *svc, rest_server_state_t *state, const char *method,
                               const char *path, const char *body, int *status);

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
