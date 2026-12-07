/**
 * @file mms_server_port.h
 * @brief Commercial IEC 61850 MMS stack consumer port (DEC-15).
 *
 * The vendor SDK binds strictly inside infra/drivers/iec61850/ behind this
 * port; zero vendor headers may leak into domain/. The build flag
 * EDGEC_ENABLE_IEC61850_COMMERCIAL defaults OFF in open CI.
 */
#ifndef EDGE_MMS_SERVER_PORT_H
#define EDGE_MMS_SERVER_PORT_H

#include <stddef.h>
#include <stdint.h>

#include "rt_terminal_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int (*start)(void *ctx, const char *endpoint);
    int (*publish_soe)(void *ctx, const rt_soe_record_t *record);
    int (*publish_measurement)(void *ctx, uint32_t point_id, double value, uint64_t hw_ts_ns);
    int (*stop)(void *ctx);
} mms_server_port_ops_t;

typedef struct {
    const mms_server_port_ops_t *ops;
    void *ctx;
} mms_server_port_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_MMS_SERVER_PORT_H */
