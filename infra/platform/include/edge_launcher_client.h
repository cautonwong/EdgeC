#ifndef EDGE_LAUNCHER_CLIENT_H
#define EDGE_LAUNCHER_CLIENT_H

/**
 * @file edge_launcher_client.h
 * @brief Concrete launcher-client implementation of the consumer-owned port.
 *
 * The contract (launch_spec_t, ops table) is owned by components/edge_app_host;
 * this header only names the implementation the composition root injects.
 */

#include "edge_launcher_port.h"

extern const edge_launcher_client_ops_t edge_launcher_client_ops;

#endif /* EDGE_LAUNCHER_CLIENT_H */
