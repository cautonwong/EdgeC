#ifndef IEMS_APP_PACKAGE_STORE_H
#define IEMS_APP_PACKAGE_STORE_H

#include <stddef.h>

/**
 * Persist the exact `.eapp` bytes that passed signature validation under
 * <apps_root>/<app_id>/package.eapp, preserving the previous package and
 * manifest for rollback.
 */
int iems_app_package_stage(const char *app_id, const void *data, size_t len, int backup_manifest);
int iems_app_package_commit(const char *app_id, int keep_previous);
int iems_app_package_abort(const char *app_id);
int iems_app_package_restore(const char *app_id);
int iems_app_package_purge(const char *app_id);

#endif
