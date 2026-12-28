#ifndef DCU_CONFIG_LOAD_H
#define DCU_CONFIG_LOAD_H

/**
 * @file config_load.h
 * @brief The DCU target's single runtime configuration loader.
 *
 * Every environment read of this target happens inside dcu_config_load();
 * the rest of the target and all injected infra ask dcu_config_get().
 * The --config file mechanics live in targets/common/product_skeleton;
 * the environment snapshot policy stays product-owned.
 */

#include <stddef.h>

#include "edge_product_boot.h"
#include "edge_product_config.h"

typedef edge_product_target_config_t dcu_config_t;

extern dcu_config_t g_dcu_config;

/* argc == 0 loads the environment snapshot only (host tests). */
int dcu_config_load(int argc, char **argv, char *reason, size_t reason_size);

const char *dcu_config_get(const char *name);

#endif /* DCU_CONFIG_LOAD_H */
