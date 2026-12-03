#ifndef LATEST_VALUE_BRIDGE_H
#define LATEST_VALUE_BRIDGE_H

#include "datahub.h"
#include "edge_latest_value_port.h"

/** Bind a latest-value port to the legacy DataHub shadow carrier. */
edge_latest_value_port_t edge_latest_value_port(datahub_t *hub);

#endif /* LATEST_VALUE_BRIDGE_H */
