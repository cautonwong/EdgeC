#ifndef EDGE_APP_DATA_H
#define EDGE_APP_DATA_H

#include <stdint.h>

/**
 * Remove `<data_root>/<app_id>` without following symlinks anywhere in the
 * path or tree. The data root must be an absolute normalized path with no
 * "." or ".." segments, empty segments ("//"), or trailing slash. Missing
 * root or app directory succeeds (idempotent). Symlinks inside the tree are
 * unlinked themselves and never followed; a symlink at the root or app
 * directory path, nesting beyond the fixed depth cap, or any open/stat/
 * removal failure fails closed with -1. Entries outside the app directory are
 * never touched.
 */
int edge_app_data_purge(const char *data_root, const char *app_id);

/**
 * Ensure `<data_root>/<app_id>` exists as a real directory (no symlink) owned
 * by uid/gid with mode 0700, creating the data root when absent. Returns 0 on
 * success, -1 for invalid arguments or any filesystem/chown failure.
 */
int edge_app_data_prepare(const char *data_root, const char *app_id, uint32_t uid,
                          uint32_t gid);

/**
 * Sum allocated disk usage under `<data_root>/<app_id>` without following
 * symlinks (max(st_size, st_blocks * 512) for directories and files, matching
 * launcher quota accounting). Missing root or app directory reports 0 bytes
 * and success. Returns 0 on success, -1 for invalid arguments or traversal
 * failures (including symlinks inside the tree).
 */
int edge_app_data_usage(const char *data_root, const char *app_id, uint64_t *out_bytes);

#endif /* EDGE_APP_DATA_H */
