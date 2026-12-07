#ifndef IEMS_CONFIG_LOAD_H
#define IEMS_CONFIG_LOAD_H

/**
 * @file config_load.h
 * @brief The IEMS target's single runtime configuration loader.
 *
 * Every environment read of this target happens inside iems_target_config_load();
 * the rest of the target and all injected infra ask iems_config_get().
 */

#include <stddef.h>

#include "edge_product_config.h"

typedef struct {
    edge_product_config_t file;
    char config_path[512];
} iems_config_t;

extern iems_config_t g_iems_config;

/* argc == 0 loads the environment snapshot only (host tests). */
int iems_target_config_load(int argc, char **argv, char *reason, size_t reason_size);

const char *iems_config_get(const char *name);

#endif /* IEMS_CONFIG_LOAD_H */
