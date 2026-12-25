/**
 * @file iems_app_profile.h
 * @brief Map an app manifest to the shared execution-profile enum.
 */
#ifndef IEMS_APP_PROFILE_H
#define IEMS_APP_PROFILE_H

#include "edge_app_platform_common.h"
#include "app_host_runtime.h"
#include "edgeos/edge_app_mgr.h"

static inline app_execution_profile_t iems_app_profile_of(const app_manifest_t *m) {
    return edge_app_platform_execution_profile(m);
}

#endif /* IEMS_APP_PROFILE_H */
