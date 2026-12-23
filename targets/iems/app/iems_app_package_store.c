#include "iems_app_package_store.h"

#include "config_load.h"
#include "edge_app_package_store.h"

/* The launcher re-verifies the signed package at spawn time; keep the exact
 * bytes that passed validation next to the fixed app-host path. */
static const char *iems_apps_root(void) {
    const char *root = iems_config_get("EDGEC_APPS_ROOT");
    if (!root || !root[0]) root = iems_config_get("EDGE_APPS_DIR");
    if (!root || !root[0]) root = "/var/edgeos/apps";
    return root;
}

int iems_app_package_stage(const char *app_id, const void *data, size_t len, int backup_manifest) {
    return edge_app_package_store_stage(iems_apps_root(), app_id, data, len, backup_manifest);
}

int iems_app_package_commit(const char *app_id, int keep_previous) {
    return edge_app_package_store_commit(iems_apps_root(), app_id, keep_previous);
}

int iems_app_package_abort(const char *app_id) {
    return edge_app_package_store_abort(iems_apps_root(), app_id);
}

int iems_app_package_restore(const char *app_id) {
    return edge_app_package_store_restore(iems_apps_root(), app_id);
}

int iems_app_package_purge(const char *app_id) {
    return edge_app_package_store_purge(iems_apps_root(), app_id);
}
