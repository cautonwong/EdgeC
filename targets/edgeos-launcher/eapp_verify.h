#ifndef EDGEOS_LAUNCHER_EAPP_VERIFY_H
#define EDGEOS_LAUNCHER_EAPP_VERIFY_H

#include <stddef.h>
#include <stdint.h>

#include "edgeos/app_manifest.h"

/** Canonical manifest v2 fields parsed from a signed .eapp package. */
typedef struct {
    char execution_profile[APP_SPEC_PROFILE_SIZE];
    char entry_sha256[APP_SPEC_ENTRY_HASH_SIZE];
    int has_entry_sha256;
    uint32_t storage_kb;
    int has_storage_kb;
    char egress_hosts[APP_SPEC_MAX_EGRESS_HOSTS][APP_SPEC_EGRESS_HOST_SIZE];
    size_t egress_host_count;
} eapp_manifest_info_t;

/**
 * Parse and validate the canonical manifest subset used by edgeos-launcher
 * using structured JSON parsing. Rejects ambiguous legacy layouts (for
 * example top-level "egress" arrays), native profiles on ABI 1, native
 * profiles without entry_sha256, and ABI 2 manifests without limits.storage_kb.
 */
int launcher_parse_eapp_manifest(const uint8_t *manifest, size_t len, const char *app_id,
                                 eapp_manifest_info_t *out, char *reason, size_t reason_size);

/**
 * Verify `<apps_root>/<app_id>/package.eapp` against an external Ed25519
 * public key file and return the signed payload, parsed manifest info, and
 * execution profile. The public key file holds either 32 raw bytes or 64 hex
 * characters (an optional trailing newline is accepted). For the native
 * profile the signed payload must be an ELF binary whose SHA-256 matches the
 * manifest entry_sha256; scripts and mismatches fail closed.
 *
 * On success *payload is a malloc'd copy owned by the caller. Returns 0, or -1
 * with a reason.
 */
int launcher_read_eapp(const char *apps_root, const char *app_id, const char *pubkey_path,
                       eapp_manifest_info_t *info_out, uint8_t **payload,
                       size_t *payload_len, char *reason, size_t reason_size);

/**
 * Materialize a verified native ELF payload into a sealed memfd, verify its
 * SHA-256 against the signed manifest entry_sha256 with CRYPTO_memcmp(), apply
 * F_SEAL_WRITE|F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL, and return the sealed fd
 * for fexecve(). No on-disk payload path exists. Rejects non-ELF payloads
 * (including #! scripts) with EDGEC_LAUNCH_ERR_SIGNATURE.
 */
int launcher_materialize_native(const char *apps_root, const char *app_id,
                                const uint8_t *payload, size_t payload_len,
                                const char *entry_sha256, char *out, size_t out_size,
                                int *out_fd, char *reason, size_t reason_size);

/**
 * Extract a sidecar payload to the root-owned `<apps_root>/<app_id>/app.payload`
 * with a unique random-suffixed O_EXCL|O_NOFOLLOW temp creation (no
 * pre-unlink) and an fd-anchored reopen, verify its SHA-256 against the signed
 * payload bytes, and open the executable image for fexecve(). app_id must be a
 * single valid path component and the app directory must already exist and
 * resolve inside apps_root. Returns 0 with out/out_fd, or a negative
 * edge_launch_error_t.
 */
int launcher_materialize_sidecar(const char *apps_root, const char *app_id,
                                 const uint8_t *payload, size_t payload_len, char *out,
                                 size_t out_size, int *out_fd, char *reason,
                                 size_t reason_size);

#endif
