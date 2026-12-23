/**
 * @file iems_apps_json.h
 * @brief Serialize the app registry rows for the management API.
 */
#ifndef IEMS_APPS_JSON_H
#define IEMS_APPS_JSON_H

#include "edgeos/edge_app_mgr.h"
#include "iems_app_runtime.h"

char *iems_apps_json(const app_manifest_t *apps, int count, const char *apps_root,
                     const char *data_root, const iems_app_runtime_t *runtime);

#endif /* IEMS_APPS_JSON_H */
