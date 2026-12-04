#ifndef IEMS_APP_PACKAGE_STORE_H
#define IEMS_APP_PACKAGE_STORE_H

#include <stddef.h>

/**
 * Persist the exact `.eapp` bytes that passed signature validation under
 * <apps_root>/<app_id>/package.eapp. The launcher re-verifies them at spawn.
 * Best effort: a failure is logged by the implementation, not returned.
 */
void iems_app_persist_verified_package(const char *app_id, const void *data, size_t len);

#endif
