/**
 * @file snapshot_csv_maintenance.c
 * @brief Snapshot backup rotation, markers, verification and quota maintenance
 *        (split from snapshot_csv_adapter.c).
 */

#define _GNU_SOURCE
#include "snapshot_csv_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>

#include "edge_digest.h"

/* ------------------------------------------------------------------------- */
/* Name lists                                                                */
/* ------------------------------------------------------------------------- */

typedef struct {
    char **names;
    size_t count;
    size_t capacity;
} name_list_t;

static void name_list_free(name_list_t *list) {
    for (size_t i = 0; i < list->count; i++) free(list->names[i]);
    free(list->names);
    memset(list, 0, sizeof(*list));
}

static int name_list_push(name_list_t *list, const char *name) {
    if (list->count == list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 8;
        char **names = malloc(capacity * sizeof(*names));
        if (!names) return -1;
        if (list->count > 0) memcpy(names, list->names, list->count * sizeof(*names));
        free(list->names);
        list->names = names;
        list->capacity = capacity;
    }
    char *copy = strdup(name);
    if (!copy) return -1;
    /* memcpy keeps the ownership transfer visible to GCC -fanalyzer. */
    memcpy(&list->names[list->count], &copy, sizeof(copy));
    list->count++;
    return 0;
}

static int name_list_contains(const name_list_t *list, const char *name) {
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->names[i], name) == 0) return 1;
    }
    return 0;
}

static int name_compare(const void *a, const void *b) {
    const char *const *left = a;
    const char *const *right = b;
    return strcmp(*left, *right);
}

static void name_list_sort(name_list_t *list) {
    if (list->count > 1) qsort(list->names, list->count, sizeof(*list->names), name_compare);
}

static int scan_dir(const char *path, name_list_t *out) {
    DIR *dir = opendir(path);
    if (!dir) return -1;
    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (name_list_push(out, entry->d_name) != 0) {
            closedir(dir);
            return -1;
        }
    }
    return closedir(dir) == 0 ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* Completion marker                                                         */
/* ------------------------------------------------------------------------- */

enum {
    SNAP_MARKER_OK = 0,
    SNAP_MARKER_MISSING = 1,
    SNAP_MARKER_INVALID = 2,
    SNAP_MARKER_NOT_REGULAR = 3,
    SNAP_MARKER_IO = -1,
};

static int marker_name(const char *name) {
    return strcmp(name, SNAP_MARKER_NAME) == 0 || strcmp(name, SNAP_MARKER_TMP_NAME) == 0;
}

static edge_history_result_t write_marker(const char *dir, char *reason, size_t reason_size) {
    name_list_t entries = {0};
    name_list_t files = {0};
    edge_history_result_t rc = EDGE_HISTORY_OK;
    int fd;
    int failed = 0;
    int saved;
    if (scan_dir(dir, &entries) != 0) {
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot scan snapshot directory");
        goto out;
    }
    for (size_t i = 0; i < entries.count; i++) {
        const char *name = entries.names[i];
        if (marker_name(name)) continue;
        if (strchr(name, '\r') || strchr(name, '\n')) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                      "snapshot file name contains CR or LF");
            goto out;
        }
        char path[SNAP_PATH_MAX];
        struct stat st;
        if (edge_snapshot_join_path(path, sizeof(path), dir, name) != 0 || lstat(path, &st) != 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot stat snapshot file for marker");
            goto out;
        }
        if (!S_ISREG(st.st_mode)) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                      "snapshot directory holds a non-regular entry");
            goto out;
        }
        if (name_list_push(&files, name) != 0) {
            rc = edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
            goto out;
        }
    }
    name_list_sort(&files);

    char tmp_path[SNAP_PATH_MAX];
    char final_path[SNAP_PATH_MAX];
    if (edge_snapshot_join_path(tmp_path, sizeof(tmp_path), dir, SNAP_MARKER_TMP_NAME) != 0 ||
        edge_snapshot_join_path(final_path, sizeof(final_path), dir, SNAP_MARKER_NAME) != 0) {
        rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot marker path is too long");
        goto out;
    }
    fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, (mode_t)0644);
    if (fd < 0) {
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot create snapshot marker");
        goto out;
    }
    if (edge_snapshot_write_all_fd(fd, SNAP_MARKER_HEADER, strlen(SNAP_MARKER_HEADER)) != 0) failed = 1;
    for (size_t i = 0; !failed && i < files.count; i++) {
        char path[SNAP_PATH_MAX];
        char sha[65];
        unsigned long long size = 0;
        if (edge_snapshot_join_path(path, sizeof(path), dir, files.names[i]) != 0 ||
            edge_sha256_file(path, sha, &size) != 0) {
            failed = 1;
            break;
        }
        char line[SNAP_LINE_MAX];
        int len = snprintf(line, sizeof(line), "%s %llu %s\n", sha, size, files.names[i]);
        if (len < 0 || (size_t)len >= sizeof(line) || edge_snapshot_write_all_fd(fd, line, (size_t)len) != 0) {
            failed = 1;
            break;
        }
    }
    if (!failed && fsync(fd) != 0) failed = 1;
    saved = errno;
    if (close(fd) != 0 && !failed) {
        failed = 1;
        saved = errno;
    }
    errno = saved;
    if (failed) {
        (void)unlink(tmp_path);
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot write snapshot marker");
        goto out;
    }
    if (rename(tmp_path, final_path) != 0) {
        saved = errno;
        (void)unlink(tmp_path);
        errno = saved;
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot commit snapshot marker");
        goto out;
    }
    if (edge_snapshot_fsync_dir(dir) != 0) rc = edge_snapshot_fs_fail(reason, reason_size, "cannot sync snapshot directory");
out:
    name_list_free(&entries);
    name_list_free(&files);
    return rc;
}

static int marker_line_parse(char *line, char sha[65], unsigned long long *size,
                             const char **name) {
    size_t len = strlen(line);
    if (len == 0 || line[len - 1] != '\n') return -1;
    line[len - 1] = '\0';
    char *space = strchr(line, ' ');
    if (!space || (size_t)(space - line) != 64) return -1;
    if (strspn(line, "0123456789abcdef") != 64) return -1;
    memcpy(sha, line, 64);
    sha[64] = '\0';
    errno = 0;
    char *end = NULL;
    unsigned long long value = strtoull(space + 1, &end, 10);
    if (errno != 0 || end == space + 1 || *end != ' ') return -1;
    const char *file = end + 1;
    if (*file == '\0' || strchr(file, '/') || strchr(file, '\r') || marker_name(file)) return -1;
    *size = value;
    *name = file;
    return 0;
}

static int verify_marker(const char *dir, char *reason, size_t reason_size) {
    char path[SNAP_PATH_MAX];
    if (edge_snapshot_join_path(path, sizeof(path), dir, SNAP_MARKER_NAME) != 0) return SNAP_MARKER_INVALID;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return SNAP_MARKER_MISSING;
        if (errno == ELOOP || errno == ENXIO) return SNAP_MARKER_NOT_REGULAR;
        if (reason && reason_size) {
            snprintf(reason, reason_size, "cannot open snapshot marker: %s", strerror(errno));
        }
        return SNAP_MARKER_IO;
    }
    struct stat opened_st;
    if (fstat(fd, &opened_st) != 0) {
        int saved = errno;
        (void)close(fd);
        errno = saved;
        return SNAP_MARKER_IO;
    }
    if (!S_ISREG(opened_st.st_mode)) {
        (void)close(fd);
        return SNAP_MARKER_NOT_REGULAR;
    }
    FILE *file = fdopen(fd, "r");
    if (!file) {
        int saved = errno;
        (void)close(fd);
        errno = saved;
        return SNAP_MARKER_IO;
    }
    char line[SNAP_LINE_MAX];
    if (!fgets(line, sizeof(line), file) || strcmp(line, SNAP_MARKER_HEADER) != 0) {
        (void)fclose(file);
        return SNAP_MARKER_INVALID;
    }
    name_list_t listed = {0};
    int state = SNAP_MARKER_OK;
    while (state == SNAP_MARKER_OK && fgets(line, sizeof(line), file)) {
        char sha[65];
        unsigned long long size = 0;
        const char *name = NULL;
        if (marker_line_parse(line, sha, &size, &name) != 0 || name_list_contains(&listed, name)) {
            state = SNAP_MARKER_INVALID;
            break;
        }
        char file_path[SNAP_PATH_MAX];
        struct stat st;
        if (edge_snapshot_join_path(file_path, sizeof(file_path), dir, name) != 0 ||
            lstat(file_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
            (unsigned long long)st.st_size != size) {
            state = SNAP_MARKER_INVALID;
            break;
        }
        char actual[65];
        unsigned long long actual_size = 0;
        if (edge_sha256_file(file_path, actual, &actual_size) != 0) {
            state = SNAP_MARKER_INVALID;
            break;
        }
        if (actual_size != size || strcmp(actual, sha) != 0) {
            state = SNAP_MARKER_INVALID;
            break;
        }
        if (name_list_push(&listed, name) != 0) {
            state = SNAP_MARKER_IO;
            break;
        }
    }
    if (state == SNAP_MARKER_OK && ferror(file)) state = SNAP_MARKER_IO;
    if (fclose(file) != 0 && state == SNAP_MARKER_OK) state = SNAP_MARKER_IO;
    if (state != SNAP_MARKER_OK) {
        name_list_free(&listed);
        return state;
    }

    name_list_t entries = {0};
    if (scan_dir(dir, &entries) != 0) {
        name_list_free(&entries);
        name_list_free(&listed);
        return SNAP_MARKER_IO;
    }
    for (size_t i = 0; i < entries.count && state == SNAP_MARKER_OK; i++) {
        if (strcmp(entries.names[i], SNAP_MARKER_NAME) == 0) continue;
        if (!name_list_contains(&listed, entries.names[i])) state = SNAP_MARKER_INVALID;
    }
    name_list_free(&entries);
    name_list_free(&listed);
    return state;
}

/* ------------------------------------------------------------------------- */
/* Backup comparison, copy and move                                          */
/* ------------------------------------------------------------------------- */

static int files_match(const char *a, const char *b) {
    char sha_a[65];
    char sha_b[65];
    unsigned long long size_a = 0;
    unsigned long long size_b = 0;
    if (edge_sha256_file(a, sha_a, &size_a) != 0) return -1;
    if (edge_sha256_file(b, sha_b, &size_b) != 0) return -1;
    return size_a == size_b && strcmp(sha_a, sha_b) == 0;
}

static int backup_covers(const char *local_dir, const char *backup_dir, char *reason,
                         size_t reason_size) {
    name_list_t entries = {0};
    if (scan_dir(local_dir, &entries) != 0) {
        name_list_free(&entries);
        return -1;
    }
    int covered = 1;
    for (size_t i = 0; i < entries.count; i++) {
        const char *name = entries.names[i];
        if (marker_name(name)) continue;
        char local_path[SNAP_PATH_MAX];
        char backup_path[SNAP_PATH_MAX];
        struct stat local_st;
        struct stat backup_st;
        if (edge_snapshot_join_path(local_path, sizeof(local_path), local_dir, name) != 0 ||
            edge_snapshot_join_path(backup_path, sizeof(backup_path), backup_dir, name) != 0 ||
            lstat(local_path, &local_st) != 0 || !S_ISREG(local_st.st_mode) ||
            lstat(backup_path, &backup_st) != 0 || !S_ISREG(backup_st.st_mode)) {
            covered = 0;
            break;
        }
        int match = files_match(local_path, backup_path);
        if (match < 0) {
            covered = -1;
            break;
        }
        if (!match) {
            covered = 0;
            break;
        }
    }
    name_list_free(&entries);
    if (covered < 0 && reason && reason_size) {
        snprintf(reason, reason_size, "cannot hash snapshot backup: %s", strerror(errno));
    }
    return covered;
}

static edge_history_result_t copy_files(const char *src_dir, const char *dst_dir, char *reason,
                                        size_t reason_size) {
    name_list_t entries = {0};
    if (scan_dir(src_dir, &entries) != 0) {
        name_list_free(&entries);
        return edge_snapshot_fs_fail(reason, reason_size, "cannot scan snapshot source");
    }
    edge_history_result_t rc = EDGE_HISTORY_OK;
    for (size_t i = 0; i < entries.count; i++) {
        const char *name = entries.names[i];
        if (marker_name(name)) continue;
        char src_path[SNAP_PATH_MAX];
        char dst_path[SNAP_PATH_MAX];
        if (edge_snapshot_join_path(src_path, sizeof(src_path), src_dir, name) != 0 ||
            edge_snapshot_join_path(dst_path, sizeof(dst_path), dst_dir, name) != 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot build snapshot copy path");
            break;
        }
        int in = open(src_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (in < 0) {
            if (errno == ELOOP || errno == ENXIO) {
                rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                          "snapshot copy source is not a regular file");
                break;
            }
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot open snapshot copy source");
            break;
        }
        struct stat st;
        if (fstat(in, &st) != 0) {
            int saved = errno;
            (void)close(in);
            errno = saved;
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot stat snapshot copy source");
            break;
        }
        if (!S_ISREG(st.st_mode)) {
            (void)close(in);
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                      "snapshot copy source is not a regular file");
            break;
        }
        int out = open(dst_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, (mode_t)0644);
        if (out < 0) {
            int saved = errno;
            (void)close(in);
            errno = saved;
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot create snapshot copy");
            break;
        }
        char buffer[SNAP_COPY_BUF];
        int failed = 0;
        for (;;) {
            ssize_t got = read(in, buffer, sizeof(buffer));
            if (got < 0) {
                if (errno == EINTR) continue;
                failed = 1;
                break;
            }
            if (got == 0) break;
            if (edge_snapshot_write_all_fd(out, buffer, (size_t)got) != 0) {
                failed = 1;
                break;
            }
        }
        if (!failed && fsync(out) != 0) failed = 1;
        int saved = errno;
        if (close(out) != 0 && !failed) {
            failed = 1;
            saved = errno;
        }
        errno = saved;
        if (close(in) != 0 && !failed) {
            failed = 1;
            saved = errno;
            errno = saved;
        }
        if (failed) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot copy snapshot file");
            break;
        }
        int match = files_match(src_path, dst_path);
        if (match < 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot verify snapshot copy");
            break;
        }
        if (!match) {
            rc = edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size,
                      "snapshot copy does not match its source");
            break;
        }
    }
    name_list_free(&entries);
    return rc;
}

static edge_history_result_t copy_move(const char *local_dir, const char *backup_root,
                                       const char *date, edge_snapshot_retention_result_t *result,
                                       char *reason, size_t reason_size) {
    char temp[SNAP_PATH_MAX];
    char backup_dir[SNAP_PATH_MAX];
    int len = snprintf(temp, sizeof(temp), "%s/%s%s-%ld", backup_root, SNAP_COPY_PREFIX, date,
                       (long)getpid());
    if (edge_snapshot_join_path(backup_dir, sizeof(backup_dir), backup_root, date) != 0 || len < 0 ||
        (size_t)len >= sizeof(temp)) {
        result->failed_dirs++;
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot copy path is too long");
    }
    if (edge_snapshot_remove_tree(temp) != 0) {
        result->failed_dirs++;
        return edge_snapshot_fs_fail(reason, reason_size, "cannot clear stale snapshot copy");
    }
    if (mkdir(temp, 0755) != 0) {
        result->failed_dirs++;
        return edge_snapshot_fs_fail(reason, reason_size, "cannot create snapshot copy directory");
    }
    edge_history_result_t rc = copy_files(local_dir, temp, reason, reason_size);
    if (rc == EDGE_HISTORY_OK) rc = write_marker(temp, reason, reason_size);
    if (rc == EDGE_HISTORY_OK && edge_snapshot_fsync_dir(temp) != 0) {
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot sync snapshot copy directory");
    }
    if (rc == EDGE_HISTORY_OK && rename(temp, backup_dir) != 0) {
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot commit snapshot copy");
    }
    if (rc != EDGE_HISTORY_OK) {
        (void)edge_snapshot_remove_tree(temp);
        result->failed_dirs++;
        return rc;
    }
    if (edge_snapshot_fsync_dir(backup_root) != 0) {
        result->failed_dirs++;
        return edge_snapshot_fs_fail(reason, reason_size, "cannot sync snapshot backup root");
    }
    result->moved_dirs++;
    if (edge_snapshot_remove_tree(local_dir) != 0) {
        result->failed_dirs++;
        return edge_snapshot_fs_fail(reason, reason_size, "cannot remove snapshot local directory");
    }
    return EDGE_HISTORY_OK;
}

static edge_history_result_t move_one(const char *local_root, const char *backup_root,
                                      const char *date, bool force_copy,
                                      edge_snapshot_retention_result_t *result, char *reason,
                                      size_t reason_size) {
    char local_dir[SNAP_PATH_MAX];
    char backup_dir[SNAP_PATH_MAX];
    char marker_tmp[SNAP_PATH_MAX];
    if (edge_snapshot_join_path(local_dir, sizeof(local_dir), local_root, date) != 0 ||
        edge_snapshot_join_path(backup_dir, sizeof(backup_dir), backup_root, date) != 0 ||
        edge_snapshot_join_path(marker_tmp, sizeof(marker_tmp), local_dir, SNAP_MARKER_TMP_NAME) != 0) {
        result->failed_dirs++;
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
    }
    int backup_fd = open(backup_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (backup_fd >= 0) {
        (void)close(backup_fd);
        int covered = backup_covers(local_dir, backup_dir, reason, reason_size);
        if (covered < 0) {
            result->failed_dirs++;
            return EDGE_HISTORY_IO;
        }
        if (!covered) {
            result->conflicts++;
            return EDGE_HISTORY_OK;
        }
        if (edge_snapshot_remove_tree(local_dir) != 0) {
            result->failed_dirs++;
            return edge_snapshot_fs_fail(reason, reason_size, "cannot remove duplicated snapshot directory");
        }
        result->deduped_local_dirs++;
        return EDGE_HISTORY_OK;
    }
    if (errno == ENOTDIR || errno == ELOOP) {
        result->conflicts++;
        return EDGE_HISTORY_OK;
    }
    if (errno != ENOENT) {
        result->failed_dirs++;
        return edge_snapshot_fs_fail(reason, reason_size, "cannot inspect snapshot backup directory");
    }

    if (unlink(marker_tmp) != 0 && errno != ENOENT) {
        result->failed_dirs++;
        return edge_snapshot_fs_fail(reason, reason_size, "cannot remove stale snapshot marker");
    }
    int marker = verify_marker(local_dir, reason, reason_size);
    if (marker == SNAP_MARKER_IO) {
        result->failed_dirs++;
        return EDGE_HISTORY_IO;
    }
    if (marker == SNAP_MARKER_NOT_REGULAR) {
        result->conflicts++;
        return EDGE_HISTORY_OK;
    }
    if (marker == SNAP_MARKER_INVALID) {
        result->failed_dirs++;
        return edge_snapshot_fail(EDGE_HISTORY_CORRUPT, reason, reason_size,
                    "snapshot completion marker is invalid");
    }
    if (marker == SNAP_MARKER_MISSING) {
        edge_history_result_t rc = write_marker(local_dir, reason, reason_size);
        if (rc != EDGE_HISTORY_OK) {
            result->failed_dirs++;
            return rc;
        }
    }
    if (force_copy) return copy_move(local_dir, backup_root, date, result, reason, reason_size);
    if (rename(local_dir, backup_dir) == 0) {
        if (edge_snapshot_fsync_dir(backup_root) != 0) {
            result->failed_dirs++;
            return edge_snapshot_fs_fail(reason, reason_size, "cannot sync snapshot backup root");
        }
        result->moved_dirs++;
        return EDGE_HISTORY_OK;
    }
    if (errno == EXDEV) return copy_move(local_dir, backup_root, date, result, reason, reason_size);
    result->failed_dirs++;
    return edge_snapshot_fs_fail(reason, reason_size, "cannot move snapshot directory");
}

static edge_history_result_t cleanup_temp_dirs(const char *backup_root, char *reason,
                                               size_t reason_size) {
    name_list_t entries = {0};
    if (scan_dir(backup_root, &entries) != 0) {
        name_list_free(&entries);
        return edge_snapshot_fs_fail(reason, reason_size, "cannot scan snapshot backup root");
    }
    edge_history_result_t rc = EDGE_HISTORY_OK;
    for (size_t i = 0; i < entries.count; i++) {
        const char *name = entries.names[i];
        if (strncmp(name, SNAP_DELETING_PREFIX, strlen(SNAP_DELETING_PREFIX)) != 0 &&
            strncmp(name, SNAP_COPY_PREFIX, strlen(SNAP_COPY_PREFIX)) != 0) {
            continue;
        }
        char path[SNAP_PATH_MAX];
        struct stat st;
        if (edge_snapshot_join_path(path, sizeof(path), backup_root, name) != 0) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
            break;
        }
        if (lstat(path, &st) != 0) {
            if (errno == ENOENT) continue;
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot inspect snapshot temporary directory");
            break;
        }
        if (!S_ISDIR(st.st_mode)) continue;
        if (edge_snapshot_remove_tree(path) != 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot remove snapshot temporary directory");
            break;
        }
    }
    name_list_free(&entries);
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Backup quota                                                              */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *backup_root;
    const char *today;
    uint32_t threshold;
    uint32_t max_delete;
    uint32_t usage_override;
    uint32_t deleted;
    int counted;
    edge_snapshot_retention_result_t *result;
} snapshot_quota_t;

static edge_history_result_t usage_state(const char *backup_root, uint32_t threshold,
                                         uint32_t override_percent, uint32_t *percent, int *over,
                                         char *reason, size_t reason_size) {
    if (override_percent != 0) {
        *percent = override_percent;
        *over = override_percent > threshold;
        return EDGE_HISTORY_OK;
    }
    struct statvfs info;
    if (statvfs(backup_root, &info) != 0) {
        return edge_snapshot_fs_fail(reason, reason_size, "cannot read snapshot backup filesystem");
    }
    if (info.f_blocks == 0) {
        return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size,
                    "snapshot backup filesystem reports zero blocks");
    }
    uint64_t blocks = (uint64_t)info.f_blocks;
    uint64_t available = (uint64_t)info.f_bavail;
    uint64_t used = blocks > available ? blocks - available : 0;
    *percent = (uint32_t)(used * 100u / blocks);
    *over = used * 100u > (uint64_t)threshold * blocks;
    return EDGE_HISTORY_OK;
}

static edge_history_result_t quota_pass(snapshot_quota_t *quota, char *reason, size_t reason_size) {
    if (quota->threshold == 0) return EDGE_HISTORY_OK;
    uint32_t percent = 0;
    int over = 0;
    int report;
    edge_history_result_t rc =
        usage_state(quota->backup_root, quota->threshold, quota->usage_override, &percent, &over,
                    reason, reason_size);
    if (rc != EDGE_HISTORY_OK) return rc;
    quota->result->usage_known = 1;
    quota->result->usage_percent_after = percent;
    quota->result->still_over_threshold = over ? 1 : 0;
    if (!over || quota->deleted >= quota->max_delete) return EDGE_HISTORY_OK;

    name_list_t entries = {0};
    name_list_t dates = {0};
    if (scan_dir(quota->backup_root, &entries) != 0) {
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot scan snapshot backup root");
        goto out;
    }
    report = !quota->counted;
    for (size_t i = 0; i < entries.count; i++) {
        const char *name = entries.names[i];
        char path[SNAP_PATH_MAX];
        struct stat st;
        if (edge_snapshot_join_path(path, sizeof(path), quota->backup_root, name) != 0) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
            goto out;
        }
        if (lstat(path, &st) != 0) {
            if (errno == ENOENT) continue;
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot inspect snapshot backup entry");
            goto out;
        }
        if (!S_ISDIR(st.st_mode) || edge_snapshot_parse_date(name) != 0 || strcmp(name, quota->today) >= 0) {
            if (report) quota->result->skipped_unknown++;
            continue;
        }
        if (name_list_push(&dates, name) != 0) {
            rc = edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
            goto out;
        }
    }
    quota->counted = 1;
    name_list_sort(&dates);
    for (size_t i = 0; i < dates.count && quota->deleted < quota->max_delete; i++) {
        char dir[SNAP_PATH_MAX];
        if (edge_snapshot_join_path(dir, sizeof(dir), quota->backup_root, dates.names[i]) != 0) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
            break;
        }
        int marker = verify_marker(dir, reason, reason_size);
        if (marker == SNAP_MARKER_MISSING) {
            if (report) quota->result->skipped_unknown++;
            continue;
        }
        if (marker == SNAP_MARKER_INVALID || marker == SNAP_MARKER_NOT_REGULAR) {
            if (report) quota->result->conflicts++;
            continue;
        }
        if (marker == SNAP_MARKER_IO) {
            rc = EDGE_HISTORY_IO;
            break;
        }
        char temp[SNAP_PATH_MAX];
        int len = snprintf(temp, sizeof(temp), "%s/%s%s-%ld", quota->backup_root,
                           SNAP_DELETING_PREFIX, dates.names[i], (long)getpid());
        if (len < 0 || (size_t)len >= sizeof(temp)) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
            break;
        }
        if (rename(dir, temp) != 0) {
            if (errno == ENOENT) continue;
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot rename snapshot backup directory");
            break;
        }
        if (edge_snapshot_remove_tree(temp) != 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot delete snapshot backup directory");
            break;
        }
        quota->deleted++;
        quota->result->deleted_backup_dirs++;
        rc = usage_state(quota->backup_root, quota->threshold, quota->usage_override, &percent,
                         &over, reason, reason_size);
        if (rc != EDGE_HISTORY_OK) break;
        quota->result->usage_percent_after = percent;
        quota->result->still_over_threshold = over ? 1 : 0;
        if (!over) break;
    }
out:
    name_list_free(&entries);
    name_list_free(&dates);
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Maintenance entry point                                                   */
/* ------------------------------------------------------------------------- */

static edge_history_result_t move_expired(const edge_snapshot_retention_policy_t *policy,
                                          const char *today,
                                          edge_snapshot_retention_result_t *result, char *reason,
                                          size_t reason_size) {
    name_list_t entries = {0};
    name_list_t past = {0};
    edge_history_result_t rc = EDGE_HISTORY_OK;
    size_t keep;
    size_t limit;
    if (scan_dir(policy->local_root, &entries) != 0) {
        name_list_free(&entries);
        return edge_snapshot_fs_fail(reason, reason_size, "cannot scan snapshot local root");
    }
    for (size_t i = 0; i < entries.count; i++) {
        const char *name = entries.names[i];
        char path[SNAP_PATH_MAX];
        struct stat st;
        if (edge_snapshot_join_path(path, sizeof(path), policy->local_root, name) != 0) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
            goto out;
        }
        if (lstat(path, &st) != 0) {
            if (errno == ENOENT) continue;
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot inspect snapshot local entry");
            goto out;
        }
        if (S_ISDIR(st.st_mode) && edge_snapshot_parse_date(name) == 0) {
            if (strcmp(name, today) < 0) {
                if (name_list_push(&past, name) != 0) {
                    rc = edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
                    goto out;
                }
            } else if (strcmp(name, today) > 0) {
                result->skipped_unknown++;
            }
        } else {
            result->skipped_unknown++;
        }
    }
    name_list_sort(&past);
    keep = (size_t)policy->keep_local_days;
    limit = past.count > keep ? past.count - keep : 0;
    if (!past.names) goto out;
    for (size_t i = 0; i < limit; i++) {
        rc = move_one(policy->local_root, policy->backup_root, past.names[i],
                      policy->force_copy, result, reason, reason_size);
        if (rc != EDGE_HISTORY_OK) break;
    }
out:
    name_list_free(&entries);
    name_list_free(&past);
    return rc;
}

edge_history_result_t edge_snapshot_maintain(const struct tm *local_now,
                                             const edge_snapshot_retention_policy_t *policy,
                                             edge_snapshot_retention_result_t *result, char *reason,
                                             size_t reason_size) {
    if (reason && reason_size) reason[0] = '\0';
    if (!local_now || !policy || !result || !policy->local_root || policy->local_root[0] == '\0') {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot policy is invalid");
    }
    memset(result, 0, sizeof(*result));
    char today[SNAP_DATE_LEN + 1];
    if (edge_snapshot_date_from_tm(local_now, today) != 0) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "local time is invalid");
    }
    struct stat local_st;
    if (stat(policy->local_root, &local_st) != 0) {
        return edge_snapshot_fs_fail(reason, reason_size, "snapshot local root is unavailable");
    }
    if (!S_ISDIR(local_st.st_mode)) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot local root is not a dir");
    }
    if (!policy->backup_root || policy->backup_root[0] == '\0') {
        result->backup_unavailable = 1;
        return EDGE_HISTORY_OK;
    }
    struct stat backup_st;
    if (stat(policy->backup_root, &backup_st) != 0) {
        result->backup_unavailable = 1;
        return edge_snapshot_fs_fail(reason, reason_size, "snapshot backup root is unavailable");
    }
    if (!S_ISDIR(backup_st.st_mode)) {
        result->backup_unavailable = 1;
        return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "snapshot backup root is not a dir");
    }
    if (local_st.st_dev == backup_st.st_dev && local_st.st_ino == backup_st.st_ino) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                    "snapshot local and backup roots are the same directory");
    }

    edge_history_result_t rc = cleanup_temp_dirs(policy->backup_root, reason, reason_size);
    if (rc != EDGE_HISTORY_OK) return rc;

    snapshot_quota_t quota;
    memset(&quota, 0, sizeof(quota));
    quota.backup_root = policy->backup_root;
    quota.today = today;
    quota.threshold = policy->usage_threshold_percent;
    quota.max_delete = policy->max_delete_dirs ? policy->max_delete_dirs : SNAP_DEFAULT_MAX_DELETE;
    quota.usage_override = policy->usage_percent_override;
    quota.result = result;

    rc = quota_pass(&quota, reason, reason_size);
    if (rc != EDGE_HISTORY_OK) return rc;
    rc = move_expired(policy, today, result, reason, reason_size);
    if (rc != EDGE_HISTORY_OK) return rc;
    rc = quota_pass(&quota, reason, reason_size);
    if (rc != EDGE_HISTORY_OK) return rc;
    if (result->conflicts > 0) {
        return edge_snapshot_fail(EDGE_HISTORY_CONFLICT, reason, reason_size,
                    "snapshot backup verification failed");
    }
    if (result->failed_dirs > 0) {
        return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "snapshot directory operation failed");
    }
    return EDGE_HISTORY_OK;
}
