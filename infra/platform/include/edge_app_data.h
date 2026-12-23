#ifndef EDGE_APP_DATA_H
#define EDGE_APP_DATA_H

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

#endif /* EDGE_APP_DATA_H */
