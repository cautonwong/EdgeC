#ifndef EDGE_BUS_DATAHUB_PORT_H
#define EDGE_BUS_DATAHUB_PORT_H

#include "edge_loop.h"
#include "pipe_msg.h"

/** Consumer-defined DataHub access for the bus orchestrator. */
typedef struct {
    void *ctx;
    edge_loop_t *(*get_loop)(void *ctx);
    int (*publish)(void *ctx, const PipeMsg *msg);
} edge_bus_datahub_port_t;

#endif /* EDGE_BUS_DATAHUB_PORT_H */
