/**
 * @file iems_template_catalog.h
 * @brief Template-backed point catalog: template/<name>.json -> per-device points.
 *
 * The caller owns one instance per config load. Its fixed name arena keeps
 * every iems_config_point_t.name valid for as long as the loaded model lives;
 * there is no heap allocation and no writable module state.
 */

#ifndef IEMS_TEMPLATE_CATALOG_H
#define IEMS_TEMPLATE_CATALOG_H

#include <stddef.h>
#include <stdint.h>

#include "iems_config_loader.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_TEMPLATE_NAME_MAX 48u
#define IEMS_TEMPLATE_MAX_READ_ENTRIES 1024u
/* Template picks own a dense DataHub slot, so they stay inside the fixed
 * 16-per-device dense space even though the device poll list can be longer. */
#define IEMS_TEMPLATE_MAX_POINTS_PER_DEVICE 16u

/* Reserved tag range, disjoint from the static 1001..9005 table. */
#define IEMS_TEMPLATE_TAG_ID(device_id, dense) \
    (0x00010000u + ((uint32_t)(device_id)*IEMS_TEMPLATE_MAX_POINTS_PER_DEVICE) + (uint32_t)(dense))

typedef struct {
    iems_config_source_t source;
    char names[IEMS_CONFIG_MAX_DEVICES][IEMS_TEMPLATE_MAX_POINTS_PER_DEVICE][IEMS_TEMPLATE_NAME_MAX];
    iems_config_point_catalog_t port;
} iems_template_catalog_t;

void iems_template_catalog_init(iems_template_catalog_t *catalog,
                                const iems_config_source_t *source);
const iems_config_point_catalog_t *iems_template_catalog_port(iems_template_catalog_t *catalog);

/* Template-scoped selection for the runtime load: the static protocol points
 * as before, with the wire-only DIDO block selected only when the device's
 * template read_reg names a DIDO_REG0..9 point. A missing, unreadable or
 * malformed template selects no DIDO (real templates are DEC-05-blocked). */
typedef struct {
    iems_config_source_t source;
    iems_config_point_catalog_t port;
} iems_template_scope_t;

void iems_template_scope_init(iems_template_scope_t *scope,
                              const iems_config_source_t *source);
const iems_config_point_catalog_t *iems_template_scope_port(iems_template_scope_t *scope);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_TEMPLATE_CATALOG_H */
