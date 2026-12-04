#define _GNU_SOURCE

#include "iems_app_package_store.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "edge_atomic_write.h"
#include "edge_log.h"
#include "config_load.h"

/* The launcher re-verifies the signed package at spawn time; keep the exact
 * bytes that passed validation next to the fixed app-host path. */
void iems_app_persist_verified_package(const char *app_id, const void *data, size_t len) {
    if (!app_id || !app_id[0] || !data || len == 0) return;
    const char *root = iems_config_get("EDGEC_APPS_ROOT");
    if (!root || !root[0]) root = iems_config_get("EDGE_APPS_DIR");
    if (!root || !root[0]) root = "/var/edgeos/apps";
    char dir[512];
    int n = snprintf(dir, sizeof(dir), "%s/%s", root, app_id);
    if (n < 0 || (size_t)n >= sizeof(dir)) return;
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: cannot create package dir for %s: %s", app_id,
                 strerror(errno));
        return;
    }
    size_t dir_len = strlen(dir);
    char *path = malloc(dir_len + 16);
    if (!path) return;
    n = snprintf(path, dir_len + 16, "%s/package.eapp", dir);
    if (n < 0 || (size_t)n >= dir_len + 16) {
        free(path);
        return;
    }
    if (edge_atomic_write_file(path, data, len, 0644) != 0) {
        LOG_WARN(LOG_CAT_CORE, "AppMgr: cannot persist signed package for %s: %s", app_id,
                 strerror(errno));
    }
    free(path);
}

