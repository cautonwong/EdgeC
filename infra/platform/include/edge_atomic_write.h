#ifndef EDGE_ATOMIC_WRITE_H
#define EDGE_ATOMIC_WRITE_H

#include <stddef.h>

/**
 * @file edge_atomic_write.h
 * @brief Crash-safe file replacement for runtime configuration.
 *
 * Sequence: write a sibling temp file, fsync it, rename over the target, then
 * fsync the parent directory. A power cut leaves either the old file or the
 * complete new file, never a truncated one.
 *
 * Returns 0, or -1 with errno set. The temp file is removed on failure.
 */

#ifdef __cplusplus
extern "C" {
#endif

int edge_atomic_write_file(const char *path, const void *data, size_t len, unsigned mode);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_ATOMIC_WRITE_H */
