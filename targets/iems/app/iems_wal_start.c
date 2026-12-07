/**
 * @file iems_wal_start.c
 * @brief point_store snapshot/WAL recovery and compaction for IEMS.
 */

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "edge_log.h"
#include "iems_app.h"
#include "point_store.h"

int iems_app_wal_start(point_store_t *store, const char *wal_path) {
    if (!store || !wal_path) return -1;
    int rc = point_store_wal_replay(store, wal_path);
    if (rc < 0 && rc != -ENOENT) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS: WAL replay failed for %s (rc=%d)", wal_path, rc);
        return -1;
    }
    return 0;
}

int iems_app_persist_compact(point_store_t *store, const char *snapshot_path,
                             const char *wal_path) {
    if (!store || !snapshot_path) return -1;
    int rc = point_store_save_snapshot(store, snapshot_path);
    if (rc != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS: snapshot compaction failed for %s (rc=%d)",
                  snapshot_path, rc);
        return rc;
    }
    if (wal_path && wal_path[0]) {
        int fd = open(wal_path, O_WRONLY | O_TRUNC | O_CREAT | O_CLOEXEC, 0644);
        if (fd >= 0) {
            close(fd);
        } else if (errno != ENOENT) {
            LOG_WARN(LOG_CAT_CORE, "IEMS: WAL truncate failed for %s: %s", wal_path,
                     strerror(errno));
        }
    }
    return 0;
}
