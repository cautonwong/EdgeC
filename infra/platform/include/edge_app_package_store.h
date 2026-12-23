/**
 * @file edge_app_package_store.h
 * @brief Keep signed `.eapp` bytes and manifest backups beside an app package.
 *
 * The launcher verifies `<apps_root>/<app_id>/package.eapp` at spawn time. An
 * upgrade stages the new package while preserving the previous package and
 * manifest so rollback can restore the exact previous version.
 */
#ifndef EDGE_APP_PACKAGE_STORE_H
#define EDGE_APP_PACKAGE_STORE_H

#include <stddef.h>

/**
 * Stage a package and/or manifest backup under <apps_root>/<app_id>.
 * package_data may be NULL when only the manifest backup is needed. An existing
 * package.eapp/manifest.json is preserved as `.prev`; an absent one is marked
 * `.noprev` so rollback can restore the absent state. On failure staged state is
 * rolled back.
 */
int edge_app_package_store_stage(const char *apps_root, const char *app_id,
                                 const void *package_data, size_t package_len,
                                 int backup_manifest);

/** Commit a staged change. keep_previous=1 retains `.prev` backups for rollback. */
int edge_app_package_store_commit(const char *apps_root, const char *app_id, int keep_previous);

/** Undo a staged install/upgrade and restore the pre-stage package/manifest. */
int edge_app_package_store_abort(const char *apps_root, const char *app_id);

/** Restore the package and manifest saved by the last upgrade. */
int edge_app_package_store_restore(const char *apps_root, const char *app_id);

/** Remove package and manifest artifacts without following symlinks (idempotent). */
int edge_app_package_store_purge(const char *apps_root, const char *app_id);

#endif /* EDGE_APP_PACKAGE_STORE_H */
