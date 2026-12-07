#ifndef APP_REPO_PORT_H
#define APP_REPO_PORT_H

/**
 * @file app_repo_port.h
 * @brief Consumer-owned app registry persistence port (domain/app_governance).
 *
 * The domain owns registry state transitions; an infra storage adapter
 * implements this port. No SQLite, JSON or filesystem type crosses it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "domain_app_governance.h"

typedef struct {
    char app_id[64];
    uint32_t contract_version;
    uint32_t installed_version;
    uint32_t enabled;
    uint64_t grant_generation;
} app_registry_record_t;

typedef struct app_repo_port {
    void *ctx;
    int (*load)(void *ctx, const char *app_id, app_registry_record_t *out);
    int (*save)(void *ctx, const app_registry_record_t *record);
    int (*remove)(void *ctx, const char *app_id);
} app_repo_port_t;

#endif /* APP_REPO_PORT_H */
