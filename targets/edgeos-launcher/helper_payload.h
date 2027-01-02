#ifndef EDGEOS_LAUNCHER_HELPER_PAYLOAD_H
#define EDGEOS_LAUNCHER_HELPER_PAYLOAD_H

#include <stddef.h>
#include <stdint.h>

/* fd type whitelist for inherited app fds: socket/char/pipe/memfd/anon inode. */
int helper_inherited_fd_allowed(int fd);

/* Sealed memfd target: full seal set + ELF header + SHA-256 match. */
int helper_validate_sealed_memfd(int fd, const uint8_t sha256[32]);

/* Sealed script payload memfd: full seal set + SHA-256 match (no ELF check). */
int helper_validate_sealed_script_memfd(int fd, const uint8_t sha256[32]);

/* Materialize a verified sidecar payload into root-owned app.payload. */
int helper_materialize_sidecar(const char *apps_root, const char *app_id, int payload_fd,
                               const uint8_t sha256[32], char *out, size_t out_size, int *out_fd);

#endif
