/**
 * @file dcu_app_platform.h
 * @brief DCU composition root for the shared app platform (IEMS + DCU).
 *
 * Wires the app manager, one-transaction registry/points/grants mutations,
 * the shared per-app app-host runtime and the REST control-port callbacks.
 */
#ifndef DCU_APP_PLATFORM_H
#define DCU_APP_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#include "rest_control_port.h"

typedef struct uv_loop_s uv_loop_t;
struct dcu_node_s;
typedef struct dcu_node_s dcu_node_t;
typedef struct dcu_app_platform_s dcu_app_platform_t;

dcu_app_platform_t *dcu_app_platform_create(uv_loop_t *loop, const char *db_path, dcu_node_t *node,
                                            char *reason, size_t reason_size);
void dcu_app_platform_destroy(dcu_app_platform_t *platform);

/** Fill the management-plane callbacks this product implements. */
void dcu_app_platform_fill_port(dcu_app_platform_t *platform, rest_control_port_t *port);

/** Start every desired_state=running app (boot restore). */
int dcu_app_platform_restore(dcu_app_platform_t *platform);

#endif /* DCU_APP_PLATFORM_H */
