#ifndef EDGE_LOG_ZLOG_H
#define EDGE_LOG_ZLOG_H

#include <stdbool.h>

#include "edge_log.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Bind the zlog sink to a logger at the composition root.
 *
 * Mirrors the retired edge_log_create(conf_path, console_only) backend: no-op
 * (rc 0, built-in fallback stays) when logger is NULL, console_only is true, or
 * conf_path is NULL/empty; rc -1 when zlog rejects the config.
 */
int edge_log_zlog_bind(edge_log_t *logger, const char *conf_path, bool console_only);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_LOG_ZLOG_H */
