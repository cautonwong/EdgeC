#ifndef APP_SECRET_PORT_H
#define APP_SECRET_PORT_H

/**
 * @file app_secret_port.h
 * @brief Consumer-owned app package secret/signature port (domain/app_governance).
 */

#include <stddef.h>
#include <stdint.h>

typedef struct app_secret_port {
    void *ctx;
    int (*verify)(void *ctx, const uint8_t *data, size_t len, const uint8_t *signature,
                  size_t signature_len);
    int (*sign)(void *ctx, const uint8_t *data, size_t len, uint8_t *signature,
                size_t *signature_len);
} app_secret_port_t;

#endif /* APP_SECRET_PORT_H */
