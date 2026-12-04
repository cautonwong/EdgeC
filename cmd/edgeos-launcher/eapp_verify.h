#ifndef EDGEOS_LAUNCHER_EAPP_VERIFY_H
#define EDGEOS_LAUNCHER_EAPP_VERIFY_H

#include <stddef.h>

/**
 * Verify `<apps_root>/<app_id>/package.eapp` against an external Ed25519
 * public key file before app-host may run.
 *
 * The public key file holds either 32 raw bytes or 64 hex characters (an
 * optional trailing newline is accepted). Returns 0 when the trailing
 * signature covers every preceding byte, or -1 with a reason.
 */
int launcher_verify_eapp(const char *apps_root, const char *app_id, const char *pubkey_path,
                         char *reason, size_t reason_size);

#endif
