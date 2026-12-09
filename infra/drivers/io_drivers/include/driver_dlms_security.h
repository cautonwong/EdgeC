#ifndef DRIVER_DLMS_SECURITY_H
#define DRIVER_DLMS_SECURITY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "edge_driver.h"

/* Per-session DLMS security material. The composition root injects it after
 * driver_instance_create(); the driver never hardcodes keys. */
typedef struct {
    uint8_t ek[32];             /* encryption key (16 = Suite 0, 32 = Suite 1) */
    size_t key_len;
    uint8_t local_sys_title[8]; /* our system title (TX IV) */
    uint8_t peer_sys_title[8];  /* peer system title (RX IV) */
    bool provisioned;
} dlms_security_cfg_t;

/* Copy cfg into the driver session and reset its replay window. */
int dlms_driver_set_security(edge_driver_ctx_t *ctx, const dlms_security_cfg_t *cfg);

#endif /* DRIVER_DLMS_SECURITY_H */
