#ifndef APP_AUTHZ_PORT_H
#define APP_AUTHZ_PORT_H

/**
 * @file app_authz_port.h
 * @brief Consumer-owned authorization port (domain/app_governance).
 */

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    APP_CAP_READ = 0,
    APP_CAP_WRITE = 1,
    APP_CAP_CONTROL = 2,
} app_capability_t;

typedef enum {
    APP_SCOPE_POINT = 0,
    APP_SCOPE_DEVICE = 1,
    APP_SCOPE_PRODUCT = 2,
} app_scope_t;

typedef struct app_authz_port {
    void *ctx;
    bool (*check)(void *ctx, const char *app_id, app_capability_t capability, app_scope_t scope,
                  uint64_t grant_generation);
} app_authz_port_t;

#endif /* APP_AUTHZ_PORT_H */
