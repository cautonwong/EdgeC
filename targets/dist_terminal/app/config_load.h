#ifndef DIST_TERMINAL_CONFIG_LOAD_H
#define DIST_TERMINAL_CONFIG_LOAD_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Runtime configuration resolved once by the composition root. */
typedef struct {
    bool selftest; /**< host/CI self-test mode (EDGEC_DIST_SELFTEST) */
    char role[8];  /**< "ftu" or "dtu" (EDGEC_DIST_ROLE, else build default) */
} dist_target_config_t;

/** The target's single environment reader. */
int config_load(dist_target_config_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DIST_TERMINAL_CONFIG_LOAD_H */
