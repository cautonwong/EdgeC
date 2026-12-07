#ifndef DATAHUB_WRITE_ADAPTER_H
#define DATAHUB_WRITE_ADAPTER_H

#include "edge_datahub_write_port.h"
#include "edge_latest_value_port.h"

/* Latest-value writes go through the injected point_store port. */
edge_datahub_write_port_t edge_datahub_write_port(const edge_latest_value_port_t *latest_value);

#endif /* DATAHUB_WRITE_ADAPTER_H */
