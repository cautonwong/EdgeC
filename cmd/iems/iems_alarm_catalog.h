/**
 * @file iems_alarm_catalog.h
 * @brief P5-04a-1: process-lifetime alarm definition catalog loaded at boot.
 *
 * The catalog owns fixed BSS storage for the registry and its string arena.
 * One IEMS app per process is already guaranteed by iems_app_owner_claim, and
 * the alarm definitions are immutable after boot, so there is no second owner.
 * P5-04b consumes the catalog; tag mapping and the alarm runtime are not part
 * of this slice.
 */

#ifndef IEMS_ALARM_CATALOG_H
#define IEMS_ALARM_CATALOG_H

#include <stddef.h>

#include "iems_alarm_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Load alarminfo/<lang>/alarm_def.json from the site config root.
 *
 * @p lang NULL or empty selects zh_CN. Only zh_CN and en_US are accepted.
 * The file source carries IEMS_ALARM_MAX_FILE_BYTES; larger files are errors,
 * never truncated. Any failure leaves the catalog empty and returns -1 with
 * "KIND path: detail" in err, so the caller can abort boot.
 */
int iems_alarm_catalog_load(const char *config_dir, const char *lang, char *err, size_t err_size);

/** @brief Process-lifetime catalog; empty until a successful load. */
const iems_alarm_registry_t *iems_alarm_catalog_get(void);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_ALARM_CATALOG_H */
