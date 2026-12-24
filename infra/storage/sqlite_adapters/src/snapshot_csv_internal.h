/**
 * @file snapshot_csv_internal.h
 * @brief Private declarations shared by the split snapshot CSV translation units.
 */
#ifndef SNAPSHOT_CSV_INTERNAL_H
#define SNAPSHOT_CSV_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "snapshot_csv_adapter.h"

#define SNAP_PATH_MAX 512
#define SNAP_HEADER_MAX (64u * 1024u)
#define SNAP_DATE_LEN 10
#define SNAP_LINE_MAX 512
#define SNAP_COPY_BUF 512
#define SNAP_DEFAULT_MAX_DELETE 10u
#define SNAP_MARKER_NAME ".edgeos-snapshot-complete"
#define SNAP_MARKER_TMP_NAME ".edgeos-snapshot-complete.tmp"
#define SNAP_MARKER_HEADER "edgeos-snapshot/1\n"
#define SNAP_DELETING_PREFIX ".deleting-"
#define SNAP_COPY_PREFIX ".tmp-"

edge_history_result_t edge_snapshot_fail(edge_history_result_t rc, char *reason, size_t reason_size,
                                         const char *text);
edge_history_result_t edge_snapshot_fs_fail(char *reason, size_t reason_size, const char *what);
int edge_snapshot_write_all_fd(int fd, const void *data, size_t len);
int edge_snapshot_join_path(char *out, size_t size, const char *a, const char *b);
int edge_snapshot_fsync_dir(const char *path);
int edge_snapshot_remove_tree(const char *path);
int edge_snapshot_date_from_tm(const struct tm *now, char out[SNAP_DATE_LEN + 1]);
int edge_snapshot_parse_date(const char *name);

#endif
