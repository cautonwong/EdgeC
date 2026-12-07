/**
 * @file dcu_management.h
 * @brief DCU composition-side adapter for the local UDS management plane.
 */
#ifndef DCU_MANAGEMENT_H
#define DCU_MANAGEMENT_H

#include <uv.h>

#include "edge_service.h"

typedef struct dcu_node_s dcu_node_t;
typedef struct dcu_app_platform_s dcu_app_platform_t;

/** Wire the control port and start the UDS management listener. 0 on success. */
int dcu_management_boot(uv_loop_t *loop, service_t *svc, dcu_node_t *node,
                        dcu_app_platform_t *platform);

/** Stop the listener and remove the socket path. Safe before boot. */
void dcu_management_stop(void);

#endif /* DCU_MANAGEMENT_H */
