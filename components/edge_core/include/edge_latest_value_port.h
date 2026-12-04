/**
 * @file edge_latest_value_port.h
 * @brief Consumer-defined latest-value port.
 *
 * The product point store is the latest-value truth. Consumers receive this
 * port from the composition root; a failed tag map is an explicit error and
 * never falls back to a slot guess.
 */
#ifndef EDGE_LATEST_VALUE_PORT_H
#define EDGE_LATEST_VALUE_PORT_H

#include <stdint.h>

#include "pipe_msg.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint32_t tag_id, PipeMsg *out);
    int (*read_device)(void *ctx, uint32_t tag_id, uint32_t device_id, PipeMsg *out);
    int (*read_idx)(void *ctx, uint32_t idx, PipeMsg *out);
    int (*write)(void *ctx, const PipeMsg *msg);
    int (*write_idx)(void *ctx, int idx, const PipeMsg *msg);
} edge_latest_value_port_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_LATEST_VALUE_PORT_H */
