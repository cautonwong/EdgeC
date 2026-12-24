/**
 * @file iems_app_profile.h
 * @brief Map an app manifest to the shared execution-profile enum.
 */
#ifndef IEMS_APP_PROFILE_H
#define IEMS_APP_PROFILE_H

#include <string.h>

#include "app_host_runtime.h"
#include "edgeos/edge_app_mgr.h"

static inline app_execution_profile_t iems_app_profile_of(const app_manifest_t *m) {
    if (m && (strcmp(m->execution_profile, "sidecar") == 0 ||
              strcmp(m->execution_profile, "native") == 0)) {
        return APP_EXECUTION_PROFILE_SIDECAR;
    }
    return APP_EXECUTION_PROFILE_WASM;
}

#endif /* IEMS_APP_PROFILE_H */
