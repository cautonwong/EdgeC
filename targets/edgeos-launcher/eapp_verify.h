#ifndef EDGEOS_LAUNCHER_EAPP_VERIFY_H
#define EDGEOS_LAUNCHER_EAPP_VERIFY_H

#include <stddef.h>
#include <stdint.h>

/**
 * Verify `<apps_root>/<app_id>/package.eapp` against an external Ed25519
 * public key file and return the signed payload plus the manifest execution
 * profile. The public key file holds either 32 raw bytes or 64 hex characters
 * (an optional trailing newline is accepted). A package without an
 * execution_profile is treated as `wasm` (v1 compatibility).
 *
 * On success *payload is a malloc'd copy owned by the caller. Returns 0, or -1
 * with a reason.
 */
int launcher_read_eapp(const char *apps_root, const char *app_id, const char *pubkey_path,
                       char *profile, size_t profile_size, uint8_t **payload,
                       size_t *payload_len, char *reason, size_t reason_size);

/**
 * Extract a sidecar payload to the root-owned `<apps_root>/<app_id>/app.payload`,
 * verify its SHA-256 against the signed payload bytes, and open the executable
 * image for fexecve(). The app directory must already exist and resolve inside
 * apps_root. Returns 0 with out/out_fd, or a negative edge_launch_error_t.
 */
int launcher_materialize_sidecar(const char *apps_root, const char *app_id,
                                 const uint8_t *payload, size_t payload_len, char *out,
                                 size_t out_size, int *out_fd, char *reason,
                                 size_t reason_size);

#endif
