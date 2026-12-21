/**
 * @file snapshot_csv_adapter.c
 * @brief Snapshot CSV writer and shared file/date helpers (split from snapshot_csv_maintenance.c).
 */

#define _GNU_SOURCE
#include "snapshot_csv_adapter.h"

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
#include "snapshot_csv_internal.h"

edge_history_result_t edge_snapshot_fail(edge_history_result_t rc, char *reason, size_t reason_size,
                                  const char *text) {
    if (reason && reason_size) snprintf(reason, reason_size, "%s", text);
    return rc;
}

edge_history_result_t edge_snapshot_fs_fail(char *reason, size_t reason_size, const char *what) {
    int saved = errno;
    if (reason && reason_size) snprintf(reason, reason_size, "%s: %s", what, strerror(saved));
    return (saved == ENOSPC || saved == EDQUOT) ? EDGE_HISTORY_NO_SPACE : EDGE_HISTORY_IO;
}

int edge_snapshot_write_all_fd(int fd, const void *data, size_t len) {
    const unsigned char *bytes = data;
    size_t offset = 0;
    while (offset < len) {
        ssize_t written = write(fd, bytes + offset, len - offset);
        if (written < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (written == 0) {
            errno = EIO;
            return -1;
        }
        offset += (size_t)written;
    }
    return 0;
}

int edge_snapshot_join_path(char *out, size_t size, const char *a, const char *b) {
    int len = snprintf(out, size, "%s/%s", a, b);
    return len > 0 && (size_t)len < size ? 0 : -1;
}

int edge_snapshot_fsync_dir(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    int rc = fsync(fd);
    int saved = errno;
    if (close(fd) != 0 && rc == 0) {
        rc = -1;
        saved = errno;
    }
    errno = saved;
    return rc;
}

int edge_snapshot_remove_tree(const char *path) {
    if (unlink(path) == 0 || errno == ENOENT) return 0;
    if (errno != EISDIR && errno != EPERM) return -1;
    int dirfd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dirfd < 0) return errno == ENOENT ? 0 : -1;
    DIR *dir = fdopendir(dirfd);
    if (!dir) {
        int saved = errno;
        (void)close(dirfd);
        errno = saved;
        return -1;
    }
    int rc = 0;
    struct dirent *entry = NULL;
    char child[SNAP_PATH_MAX];
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (edge_snapshot_join_path(child, sizeof(child), path, entry->d_name) != 0 || edge_snapshot_remove_tree(child) != 0) {
            rc = -1;
            break;
        }
    }
    if (closedir(dir) != 0 && rc == 0) rc = -1;
    if (rc == 0 && rmdir(path) != 0 && errno != ENOENT) rc = -1;
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Calendar dates                                                            */
/* ------------------------------------------------------------------------- */

static int is_leap_year(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

static int days_in_month(int year, int month) {
    static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    if (month == 2 && is_leap_year(year)) return 29;
    return days[month - 1];
}

static int valid_date(int year, int month, int day) {
    if (year < 1000 || year > 9999 || month < 1 || month > 12) return 0;
    return day >= 1 && day <= days_in_month(year, month);
}

int edge_snapshot_date_from_tm(const struct tm *now, char out[SNAP_DATE_LEN + 1]) {
    if (now->tm_mon < 0 || now->tm_mon > 11) return -1;
    if (now->tm_hour < 0 || now->tm_hour > 23) return -1;
    if (now->tm_min < 0 || now->tm_min > 59) return -1;
    if (now->tm_sec < 0 || now->tm_sec > 59) return -1;
    if (now->tm_year < 0 - 1900 || now->tm_year > 9999 - 1900) return -1;
    int year = now->tm_year + 1900;
    int month = now->tm_mon + 1;
    if (!valid_date(year, month, now->tm_mday)) return -1;
    out[0] = (char)('0' + (year / 1000) % 10);
    out[1] = (char)('0' + (year / 100) % 10);
    out[2] = (char)('0' + (year / 10) % 10);
    out[3] = (char)('0' + year % 10);
    out[4] = '-';
    out[5] = (char)('0' + month / 10);
    out[6] = (char)('0' + month % 10);
    out[7] = '-';
    out[8] = (char)('0' + now->tm_mday / 10);
    out[9] = (char)('0' + now->tm_mday % 10);
    out[10] = '\0';
    return 0;
}

int edge_snapshot_parse_date(const char *name) {
    if (strlen(name) != SNAP_DATE_LEN) return -1;
    for (int i = 0; i < SNAP_DATE_LEN; i++) {
        if (i == 4 || i == 7) {
            if (name[i] != '-') return -1;
        } else if (name[i] < '0' || name[i] > '9') {
            return -1;
        }
    }
    int year =
        (name[0] - '0') * 1000 + (name[1] - '0') * 100 + (name[2] - '0') * 10 + (name[3] - '0');
    int month = (name[5] - '0') * 10 + (name[6] - '0');
    int day = (name[8] - '0') * 10 + (name[9] - '0');
    return valid_date(year, month, day) ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* Snapshot CSV writer                                                       */
/* ------------------------------------------------------------------------- */

typedef struct {
    int fd;
    char date[SNAP_DATE_LEN + 1];
    edge_snapshot_column_t *columns;
    size_t column_count;
    unsigned long long fail_after;
    unsigned long long payload_written;
} snapshot_csv_writer_t;

static int label_needs_quotes(const char *label) {
    return strchr(label, ',') != NULL || strchr(label, '"') != NULL;
}

static int build_header(const edge_snapshot_column_t *columns, size_t count, char **out,
                        size_t *out_len, char *reason, size_t reason_size) {
    size_t total = 3 + 4 + 1;
    for (size_t i = 0; i < count; i++) {
        const char *label = columns[i].label;
        if (!label) return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "column label is NULL");
        if (columns[i].kind != EDGE_SNAPSHOT_CELL_INT &&
            columns[i].kind != EDGE_SNAPSHOT_CELL_FLOAT &&
            columns[i].kind != EDGE_SNAPSHOT_CELL_EMPTY) {
            return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "column kind is unknown");
        }
        if (strchr(label, '\r') || strchr(label, '\n')) {
            return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                        "column label contains CR or LF");
        }
        size_t length = strlen(label);
        size_t quotes = 0;
        if (label_needs_quotes(label)) {
            for (size_t j = 0; j < length; j++) {
                if (label[j] == '"') quotes++;
            }
            total += 2;
        }
        total += 1 + length + quotes;
        if (total > SNAP_HEADER_MAX) {
            return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot header is too large");
        }
    }
    char *header = malloc(total + 1);
    if (!header) return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
    size_t offset = 0;
    header[offset++] = (char)0xEF;
    header[offset++] = (char)0xBB;
    header[offset++] = (char)0xBF;
    memcpy(header + offset, "time", 4);
    offset += 4;
    for (size_t i = 0; i < count; i++) {
        const char *label = columns[i].label;
        header[offset++] = ',';
        if (label_needs_quotes(label)) {
            header[offset++] = '"';
            for (const char *p = label; *p; p++) {
                if (*p == '"') header[offset++] = '"';
                header[offset++] = *p;
            }
            header[offset++] = '"';
        } else {
            size_t length = strlen(label);
            memcpy(header + offset, label, length);
            offset += length;
        }
    }
    header[offset++] = '\n';
    header[offset] = '\0';
    *out = header;
    *out_len = offset;
    return 0;
}

static int truncate_to_newline(int fd, off_t size, off_t floor) {
    char buffer[SNAP_COPY_BUF];
    off_t end = size;
    while (end > floor) {
        off_t chunk = end - floor;
        if (chunk > (off_t)sizeof(buffer)) chunk = (off_t)sizeof(buffer);
        ssize_t got = pread(fd, buffer, (size_t)chunk, end - chunk);
        if (got != (ssize_t)chunk) return -1;
        for (ssize_t i = got - 1; i >= 0; i--) {
            if (buffer[i] == '\n') return ftruncate(fd, end - chunk + i + 1);
        }
        end -= chunk;
    }
    return ftruncate(fd, floor);
}

static edge_history_result_t prepare_existing(int fd, const char *header, size_t header_len,
                                              char *reason, size_t reason_size) {
    off_t size = lseek(fd, 0, SEEK_END);
    if (size < 0) return edge_snapshot_fs_fail(reason, reason_size, "cannot size snapshot file");
    char *prefix = malloc(header_len);
    if (!prefix) return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
    size_t amount = (size_t)size < header_len ? (size_t)size : header_len;
    ssize_t got = pread(fd, prefix, amount, 0);
    edge_history_result_t rc = EDGE_HISTORY_OK;
    if (got < 0 || (size_t)got != amount) {
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot read snapshot header");
    } else if ((size_t)size < header_len) {
        if (memcmp(prefix, header, amount) == 0) {
            if (ftruncate(fd, 0) != 0 || lseek(fd, 0, SEEK_SET) < 0 ||
                edge_snapshot_write_all_fd(fd, header, header_len) != 0 || fsync(fd) != 0) {
                rc = edge_snapshot_fs_fail(reason, reason_size, "cannot rewrite snapshot header");
            }
        } else if (amount >= 3 && memcmp(prefix, "\xEF\xBB\xBF", 3) == 0) {
            rc = edge_snapshot_fail(EDGE_HISTORY_CONFLICT, reason, reason_size,
                      "snapshot header differs from the configured columns");
        } else {
            rc = edge_snapshot_fail(EDGE_HISTORY_CORRUPT, reason, reason_size,
                      "snapshot file does not start with a BOM");
        }
    } else if (memcmp(prefix, header, header_len) == 0) {
        if ((off_t)header_len < size) {
            char last = 0;
            if (pread(fd, &last, 1, size - 1) != 1) {
                rc = edge_snapshot_fs_fail(reason, reason_size, "cannot read snapshot tail");
            } else if (last != '\n') {
                if (truncate_to_newline(fd, size, (off_t)header_len) != 0) {
                    rc = edge_snapshot_fs_fail(reason, reason_size, "cannot repair snapshot half row");
                }
            }
        }
        if (rc == EDGE_HISTORY_OK && lseek(fd, 0, SEEK_END) < 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot seek snapshot file");
        }
    } else if (memcmp(prefix, "\xEF\xBB\xBF", 3) == 0) {
        rc = edge_snapshot_fail(EDGE_HISTORY_CONFLICT, reason, reason_size,
                  "snapshot header differs from the configured columns");
    } else {
        rc = edge_snapshot_fail(EDGE_HISTORY_CORRUPT, reason, reason_size,
                  "snapshot file does not start with a BOM");
    }
    free(prefix);
    return rc;
}

static void writer_destroy(snapshot_csv_writer_t *writer) {
    if (!writer) return;
    if (writer->fd >= 0) {
        (void)fsync(writer->fd);
        (void)close(writer->fd);
    }
    for (size_t i = 0; i < writer->column_count; i++) free((void *)writer->columns[i].label);
    free(writer->columns);
    free(writer);
}

static edge_history_result_t writer_append_cb(void *opaque, const struct tm *local_now,
                                              const edge_snapshot_cell_t *cells, size_t count,
                                              char *reason, size_t reason_size);
static edge_history_result_t writer_flush_cb(void *opaque, char *reason, size_t reason_size);
static void writer_close_cb(void *opaque);

edge_history_result_t snapshot_csv_writer_open(const char *local_root, const struct tm *local_now,
                                               const char *file_stem,
                                               const edge_snapshot_column_t *columns,
                                               size_t column_count,
                                               edge_snapshot_writer_port_t *out, char *reason,
                                               size_t reason_size) {
    if (reason && reason_size) reason[0] = '\0';
    if (!out) return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "output port is NULL");
    memset(out, 0, sizeof(*out));
    if (!local_root || local_root[0] == '\0' || !local_now || !file_stem || file_stem[0] == '\0' ||
        file_stem[0] == '.' || strchr(file_stem, '/') || strchr(file_stem, '\r') ||
        strchr(file_stem, '\n')) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot arguments are invalid");
    }
    if (column_count > 0 && !columns) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "columns are missing");
    }
    char date[SNAP_DATE_LEN + 1];
    if (edge_snapshot_date_from_tm(local_now, date) != 0) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "local time is invalid");
    }
    char *header = NULL;
    size_t header_len = 0;
    edge_history_result_t rc =
        build_header(columns, column_count, &header, &header_len, reason, reason_size);
    if (rc != EDGE_HISTORY_OK) return rc;

    struct stat root_st;
    if (stat(local_root, &root_st) != 0) {
        free(header);
        return edge_snapshot_fs_fail(reason, reason_size, "snapshot local root is unavailable");
    }
    if (!S_ISDIR(root_st.st_mode)) {
        free(header);
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot local root is not a dir");
    }
    char date_dir[SNAP_PATH_MAX];
    char csv_path[SNAP_PATH_MAX];
    char file_name[SNAP_PATH_MAX];
    int name_len = snprintf(file_name, sizeof(file_name), "%s.csv", file_stem);
    if (edge_snapshot_join_path(date_dir, sizeof(date_dir), local_root, date) != 0 || name_len < 0 ||
        (size_t)name_len >= sizeof(file_name) ||
        edge_snapshot_join_path(csv_path, sizeof(csv_path), date_dir, file_name) != 0) {
        free(header);
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
    }

    snapshot_csv_writer_t *writer = calloc(1, sizeof(*writer));
    if (!writer) {
        free(header);
        return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
    }
    writer->fd = -1;
    if (column_count > 0) {
        writer->columns = calloc(column_count, sizeof(*writer->columns));
        if (!writer->columns) {
            free(header);
            writer_destroy(writer);
            return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
        }
        for (size_t i = 0; i < column_count; i++) {
            writer->columns[i].kind = columns[i].kind;
            char *label = strdup(columns[i].label);
            if (!label) {
                free(header);
                writer_destroy(writer);
                return edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "out of memory");
            }
            writer->columns[i].label = label;
            writer->column_count = i + 1;
        }
    }
    memcpy(writer->date, date, sizeof(writer->date));

    if (mkdir(date_dir, 0755) != 0) {
        if (errno != EEXIST) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot create snapshot date directory");
            free(header);
            writer_destroy(writer);
            return rc;
        }
        struct stat dir_st;
        if (stat(date_dir, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
            rc = edge_snapshot_fail(EDGE_HISTORY_IO, reason, reason_size, "snapshot date path is not a dir");
            free(header);
            writer_destroy(writer);
            return rc;
        }
    }
    char marker_path[SNAP_PATH_MAX];
    struct stat marker_st;
    if (edge_snapshot_join_path(marker_path, sizeof(marker_path), date_dir, SNAP_MARKER_NAME) != 0) {
        free(header);
        writer_destroy(writer);
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot path is too long");
    }
    if (lstat(marker_path, &marker_st) == 0) {
        free(header);
        writer_destroy(writer);
        return edge_snapshot_fail(EDGE_HISTORY_CONFLICT, reason, reason_size,
                    "snapshot date directory is already archived");
    }
    if (errno != ENOENT) {
        rc = edge_snapshot_fs_fail(reason, reason_size, "cannot inspect snapshot date directory");
        free(header);
        writer_destroy(writer);
        return rc;
    }

    int fd = open(csv_path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, (mode_t)0644);
    int created = 1;
    if (fd < 0) {
        if (errno != EEXIST) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot create snapshot file");
            free(header);
            writer_destroy(writer);
            return rc;
        }
        created = 0;
        fd = open(csv_path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot open snapshot file");
            free(header);
            writer_destroy(writer);
            return rc;
        }
    }
    if (created) {
        if (edge_snapshot_write_all_fd(fd, header, header_len) != 0 || fsync(fd) != 0) {
            int saved = errno;
            (void)close(fd);
            (void)unlink(csv_path);
            errno = saved;
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot write snapshot header");
            free(header);
            writer_destroy(writer);
            return rc;
        }
    } else {
        rc = prepare_existing(fd, header, header_len, reason, reason_size);
        if (rc != EDGE_HISTORY_OK) {
            (void)close(fd);
            free(header);
            writer_destroy(writer);
            return rc;
        }
    }
    free(header);
    writer->fd = fd;
    out->ctx = writer;
    out->append = writer_append_cb;
    out->flush = writer_flush_cb;
    out->close = writer_close_cb;
    return EDGE_HISTORY_OK;
}

static edge_history_result_t writer_write(snapshot_csv_writer_t *writer, const char *data,
                                          size_t len, char *reason, size_t reason_size) {
    if (writer->fail_after > 0 &&
        writer->payload_written + (unsigned long long)len > writer->fail_after) {
        unsigned long long allowed = 0;
        if (writer->payload_written < writer->fail_after) {
            allowed = writer->fail_after - writer->payload_written;
        }
        if (allowed > (unsigned long long)len) allowed = (unsigned long long)len;
        if (allowed > 0 && edge_snapshot_write_all_fd(writer->fd, data, (size_t)allowed) != 0) {
            return edge_snapshot_fs_fail(reason, reason_size, "snapshot write failed");
        }
        writer->payload_written += allowed;
        return edge_snapshot_fail(EDGE_HISTORY_NO_SPACE, reason, reason_size, "snapshot write failed: disk full");
    }
    if (edge_snapshot_write_all_fd(writer->fd, data, len) != 0) {
        return edge_snapshot_fs_fail(reason, reason_size, "snapshot write failed");
    }
    writer->payload_written += (unsigned long long)len;
    return EDGE_HISTORY_OK;
}

static edge_history_result_t writer_append_cb(void *opaque, const struct tm *local_now,
                                              const edge_snapshot_cell_t *cells, size_t count,
                                              char *reason, size_t reason_size) {
    snapshot_csv_writer_t *writer = opaque;
    if (reason && reason_size) reason[0] = '\0';
    if (!writer || !local_now) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot writer is invalid");
    }
    if (count != writer->column_count) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot cell count mismatch");
    }
    if (count > 0 && !cells) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot cells are missing");
    }
    char date[SNAP_DATE_LEN + 1];
    if (edge_snapshot_date_from_tm(local_now, date) != 0 || strcmp(date, writer->date) != 0) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                    "snapshot row date differs from the open date");
    }
    for (size_t i = 0; i < count; i++) {
        if (cells[i].kind != writer->columns[i].kind) {
            return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size,
                        "snapshot cell kind differs from its column");
        }
    }
    off_t start = lseek(writer->fd, 0, SEEK_END);
    if (start < 0) return edge_snapshot_fs_fail(reason, reason_size, "cannot seek snapshot file");
    unsigned long long start_payload = writer->payload_written;
    char stamp[32];
    int written = snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d",
                           local_now->tm_year + 1900, local_now->tm_mon + 1, local_now->tm_mday,
                           local_now->tm_hour, local_now->tm_min, local_now->tm_sec);
    edge_history_result_t rc = EDGE_HISTORY_OK;
    if (written < 0 || (size_t)written >= sizeof(stamp)) {
        rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot time is invalid");
    } else {
        rc = writer_write(writer, stamp, (size_t)written, reason, reason_size);
    }
    for (size_t i = 0; rc == EDGE_HISTORY_OK && i < count; i++) {
        char value[SNAP_LINE_MAX];
        int len = 0;
        if (cells[i].kind == EDGE_SNAPSHOT_CELL_INT) {
            len = snprintf(value, sizeof(value), ",%lld", (long long)cells[i].integer);
        } else if (cells[i].kind == EDGE_SNAPSHOT_CELL_FLOAT) {
            len = snprintf(value, sizeof(value), ", %.2f", cells[i].real);
        } else {
            len = snprintf(value, sizeof(value), ", ");
        }
        if (len < 0 || (size_t)len >= sizeof(value)) {
            rc = edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot cell value is too long");
        } else {
            rc = writer_write(writer, value, (size_t)len, reason, reason_size);
        }
    }
    if (rc == EDGE_HISTORY_OK) {
        rc = writer_write(writer, "\n", 1, reason, reason_size);
    }
    if (rc != EDGE_HISTORY_OK) {
        if (ftruncate(writer->fd, start) != 0 || lseek(writer->fd, start, SEEK_SET) < 0) {
            rc = edge_snapshot_fs_fail(reason, reason_size, "cannot roll back snapshot partial row");
        }
        writer->payload_written = start_payload;
    }
    return rc;
}

static edge_history_result_t writer_flush_cb(void *opaque, char *reason, size_t reason_size) {
    snapshot_csv_writer_t *writer = opaque;
    if (reason && reason_size) reason[0] = '\0';
    if (!writer || writer->fd < 0) {
        return edge_snapshot_fail(EDGE_HISTORY_INVALID, reason, reason_size, "snapshot writer is invalid");
    }
    if (fsync(writer->fd) != 0) return edge_snapshot_fs_fail(reason, reason_size, "snapshot flush failed");
    return EDGE_HISTORY_OK;
}

static void writer_close_cb(void *opaque) {
    writer_destroy(opaque);
}

void snapshot_csv_writer_close(edge_snapshot_writer_port_t *port) {
    if (!port) return;
    if (port->close) port->close(port->ctx);
    memset(port, 0, sizeof(*port));
}

void snapshot_csv_writer_set_fail_after(edge_snapshot_writer_port_t *port,
                                        unsigned long long bytes) {
    if (!port || !port->ctx) return;
    ((snapshot_csv_writer_t *)port->ctx)->fail_after = bytes;
}
