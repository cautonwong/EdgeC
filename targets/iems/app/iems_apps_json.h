/**
 * @file iems_apps_json.h
 * @brief Serialize the app registry rows for the management API.
 */
#ifndef IEMS_APPS_JSON_H
#define IEMS_APPS_JSON_H

#include "edgeos/edge_app_mgr.h"

char *iems_apps_json(const app_manifest_t *apps, int count);

#endif /* IEMS_APPS_JSON_H */
