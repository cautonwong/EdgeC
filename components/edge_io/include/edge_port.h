/**
 * @file edge_port.h
 * @brief EdgeOS Consumer-Defined Ports (Ports & Adapters / Hexagonal Architecture - AEP-751 / Issue #336)
 *
 * Defines explicit consumer-owned abstract port interfaces for decoupling business logic,
 * control loops, and high-performance algorithms from concrete physical buses, HAL, and RTOS.
 */

#ifndef EDGE_PORT_H
#define EDGE_PORT_H

#include <stdalign.h>
#include <stddef.h>

#include "edge_port_types.h"
#include "edge_latest_value_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declarations */
typedef struct datahub_s datahub_t;

/* Caller-allocated context for the DataHub glue adapter. */
typedef struct {
    alignas(max_align_t) uint8_t raw[128];
} edge_datahub_port_storage_t;

/* -------------------------------------------------------------------------- */
/* Standard Glue Adapters (Wire Provider implementations to Consumer Ports)   */
/* -------------------------------------------------------------------------- */

/**
 * @brief Wire DataHub shadow memory bus to Consumer Reader/Writer Ports
 */
int edge_port_adapter_from_datahub(edge_reader_port_t *out_reader,
                                  edge_writer_port_t *out_writer,
                                  datahub_t *hub,
                                  edge_latest_value_port_t latest_value,
                                  edge_datahub_port_storage_t *storage);

/**
 * @brief Wire POSIX/Host monotonic system clock to Consumer Clock Port
 */
int edge_port_adapter_from_system_clock(edge_clock_port_t *out_clock);

/**
 * @brief Wire standard stdout/stderr console logger to Consumer Logger Port
 */
int edge_port_adapter_from_console_logger(edge_logger_port_t *out_logger);

/**
 * @brief Create pure mock/fake ports for 100% isolated host unit tests
 *
 * Each storage owns an independent tag table and simulated clock, so two tests
 * (or two devices) never share mock state.
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[8192];
} edge_mock_ports_storage_t;

int edge_port_create_mock_ports_in(edge_mock_ports_storage_t *storage,
                                   edge_consumer_ports_t *out_ports,
                                   double initial_tag_val);

/**
 * @brief Release the mock instance created by edge_port_create_mock_ports_in
 */
void edge_port_destroy_mock_ports(edge_mock_ports_storage_t *storage);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_PORT_H */
