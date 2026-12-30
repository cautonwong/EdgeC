#ifndef EDGE_FS_SYNC_H
#define EDGE_FS_SYNC_H

#include <stddef.h>

/**
 * @file edge_fs_sync.h
 * @brief Consumer-owned durability port for edge_mgmt's package files.
 *
 * edge_mgmt owns the contract; infra/storage implements the POSIX file IO
 * (write+fsync and parent-directory fsync) so components never open() files.
 */

/** Write bytes to path and fsync the file. Returns 0 on success, -1 otherwise. */
int edge_fs_write_file_sync(const char *path, const void *data, size_t len);

/** fsync the parent directory of path (best effort; path is not modified). */
void edge_fs_fsync_parent(const char *path);

/** Recursively create path directories (0755). Returns 0 on success, -1 otherwise. */
int edge_fs_mkdir_p(const char *path);

/**
 * Reopen an existing descriptor as an independent O_RDONLY | O_CLOEXEC
 * description of the same file (via /proc/self/fd/N). Returns the new fd or
 * -1 on error. Components call this instead of opening /proc directly.
 */
int edge_fs_reopen_readonly(int fd);

#endif /* EDGE_FS_SYNC_H */
