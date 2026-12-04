#ifndef EDGE_PRODUCT_CONFIG_H
#define EDGE_PRODUCT_CONFIG_H

#include <stddef.h>

/**
 * @file edge_product_config.h
 * @brief `--config <path>` loader for product composition roots (D-09).
 *
 * The file is one JSON object. Every key this binary understands is optional
 * and must be a string; an unknown key or a wrong type fails closed so an
 * operator typo cannot silently start the product with defaults. Environment
 * variables remain the fallback for keys the file omits.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_PRODUCT_CONFIG_PATH_MAX 512
#define EDGE_PRODUCT_CONFIG_REASON_MAX 200

typedef struct {
    char db_path[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char data_dir[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char shm_name[128];
    char wal_path[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char snap_path[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char mqtt_broker[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char north_sock[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char ui_sock[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char config_dir[EDGE_PRODUCT_CONFIG_PATH_MAX];
    char alarm_lang[32];
    char log_conf[EDGE_PRODUCT_CONFIG_PATH_MAX];
} edge_product_config_t;

/**
 * Find the last --config PATH / --config=PATH argument.
 * Returns 0 and sets *out_path, 0 and NULL when absent, -1 on a missing value.
 */
int edge_product_config_parse_cli(int argc, char *const argv[], const char **out_path,
                                  char *reason, size_t reason_size);

/** Parse and validate the JSON config file. Returns 0 or -1 with a reason. */
int edge_product_config_load(const char *path, edge_product_config_t *out, char *reason,
                             size_t reason_size);

/** File value when non-empty, otherwise getenv(env_name) (may be NULL). */
const char *edge_product_config_or_env(const char *value, const char *env_name);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_PRODUCT_CONFIG_H */
