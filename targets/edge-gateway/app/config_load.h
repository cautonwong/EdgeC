#ifndef EDGE_GATEWAY_CONFIG_LOAD_H
#define EDGE_GATEWAY_CONFIG_LOAD_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Runtime configuration resolved once by the composition root. */
typedef struct {
    bool selftest; /**< host/CI self-test mode (EDGEC_GATEWAY_SELFTEST) */
} edge_gateway_config_t;

/** The target's single environment reader; 0 on success, -1 on invalid input. */
int gateway_config_load(edge_gateway_config_t *out);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_GATEWAY_CONFIG_LOAD_H */
