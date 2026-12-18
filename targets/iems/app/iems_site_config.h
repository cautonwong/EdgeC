/**
 * @file iems_site_config.h
 * @brief W2-03: schema-validated site configuration for IEMS-R1.
 *
 * One file, `system_cfg.json` (the existing `system` family in
 * config/schema/file_families.json), carries the two site decisions that were
 * previously hardcoded or absent:
 *
 *   pcs_write_enable     execution write gate. Default false (safe boot). The
 *                        product opens it only when this file is valid AND the
 *                        watchdog is healthy AND the fire interlock is not
 *                        tripped.
 *   bess_cabinet_count   BESS aggregate cabinet count (1..20, default 1).
 *   fire_input_tags      20 fire input tag ids (LC1..LC10 smoke/temp pairs in
 *                        iems_fire_inputs_t bit order). Required and all valid
 *                        when pcs_write_enable=true; absent keeps the safe-boot
 *                        all-zero map (fire tick fails closed).
 *   soc_policy           the one iems_soc_policy_t; absent keys keep the
 *                        defaults from iems_soc_policy.h.
 *
 * The loader revalidates the schema subset it consumes with the same strict
 * JSON boundary as the other IEMS config loaders and aborts boot on a bad
 * file. A missing file is ABSENT, not an error: defaults apply and writes stay
 * disabled.
 */

#ifndef IEMS_SITE_CONFIG_H
#define IEMS_SITE_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_fire_safety_interlock.h"
#include "iems_soc_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_SITE_CONFIG_FILE "system_cfg.json"
#define IEMS_SITE_MAX_BESS_CABINETS 20

typedef struct {
    bool pcs_write_enable;
    uint8_t bess_cabinet_count;
    uint32_t fire_input_tags[IEMS_FIRE_INPUT_COUNT];
    iems_soc_policy_t soc_policy;
} iems_site_config_t;

/* Safe-boot defaults: writes disabled, one cabinet, default SOC policy. */
void iems_site_config_default(iems_site_config_t *out);

/**
 * @brief Load and validate <config_dir>/system_cfg.json.
 *
 * @return 0 with *out written (defaults when the file is absent);
 *         -1 on any read/parse/schema failure, with *out left untouched.
 */
int iems_site_config_load_dir(const char *config_dir, iems_site_config_t *out, char *err,
                              size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_SITE_CONFIG_H */
