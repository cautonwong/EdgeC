#ifndef EDGE_APP_DATA_H
#define EDGE_APP_DATA_H

/**
 * Remove `<data_root>/<app_id>` without following symlinks anywhere in the
 * path or tree. The data root must be an absolute normalized path. Missing
 * root or app directory succeeds (idempotent). Any symlink, open failure, or
 * removal failure fails closed with -1; entries outside the app directory are
 * never touched.
 */
int edge_app_data_purge(const char *data_root, const char *app_id);

#endif /* EDGE_APP_DATA_H */
