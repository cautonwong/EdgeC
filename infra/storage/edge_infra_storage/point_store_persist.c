/**
 * @file point_store_persist.c
 * @brief Snapshot/WAL persistence for the point store (OS file IO lives here).
 *
 * The component owns the store and the public contract (point_store.h); this
 * adapter owns the on-disk format and the POSIX file IO, so components never
 * open() files. Replay restores records through point_store_restore_slot() and
 * reads/advances the generation through point_store_persist_epoch().
 */

#include "point_store.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "edge_fs_sync.h"

#define PS_EMPTY_HANDLE UINT32_MAX
#define PS_SNAPSHOT_MAGIC 0x50534e41u /* "PSNA" */
#define PS_WAL_MAGIC 0x5053574cu      /* "PSWL" */
/* v3 adds a CRC32 over the header (with crc32 zeroed) and every record.
 * v2 snapshots carry no checksum and are explicitly rejected on load rather
 * than silently accepting unauthenticated/corrupt state. */
#define PS_FORMAT_VERSION 3u
#define PS_SNAPSHOT_TEMP_RETRIES 16

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t record_size;
    uint32_t product_cap;
    uint32_t app_cap;
    uint32_t total_cap;
    uint32_t crc32; /* valid when serialized; zero when computing the CRC */
    uint64_t epoch;
} ps_snapshot_header_t;

typedef struct {
    uint32_t magic;
    uint32_t size;
    uint64_t epoch;
} ps_wal_header_t;

_Static_assert(sizeof(ps_snapshot_header_t) == 32, "snapshot header layout");
_Static_assert(sizeof(ps_wal_header_t) == 16, "wal header layout");
_Static_assert(sizeof(point_slot_t) == 64, "slot record size");

static uint32_t ps_crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return crc;
}

static uint32_t ps_crc32(const uint8_t *data, size_t len) {
    return ~ps_crc32_update(0xFFFFFFFFu, data, len);
}

/* The frame CRC covers the epoch and the record so neither can be edited
 * without detection (a stale frame must not become a fresh one). */
static uint32_t ps_wal_frame_crc(const ps_wal_header_t *header, const point_slot_t *record) {
    uint8_t covered[sizeof(header->epoch) + sizeof(point_slot_t)];

    memcpy(covered, &header->epoch, sizeof(header->epoch));
    memcpy(covered + sizeof(header->epoch), record, sizeof(*record));
    return ps_crc32(covered, sizeof(covered));
}

static int ps_write_all(int fd, const void *buf, size_t len) {
    const uint8_t *cursor = buf;

    while (len > 0) {
        ssize_t written = write(fd, cursor, len);

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -errno;
        }
        if (written == 0) {
            return -EIO;
        }
        cursor += (size_t)written;
        len -= (size_t)written;
    }
    return 0;
}

/* 0 = full read, 1 = EOF before any byte, 2 = truncated after a partial read. */
static int ps_read_exact(int fd, void *buf, size_t len) {
    uint8_t *cursor = buf;
    size_t got = 0;

    while (got < len) {
        ssize_t n = read(fd, cursor + got, len - got);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -errno;
        }
        if (n == 0) {
            return got == 0 ? 1 : 2;
        }
        got += (size_t)n;
    }
    return 0;
}

static void ps_empty_record(point_slot_t *record) {
    memset(record, 0, sizeof(*record));
    record->handle = PS_EMPTY_HANDLE;
}

static uint64_t ps_random_nonce(void) {
    uint64_t nonce = 0;
    size_t got = 0;

    while (got < sizeof(nonce)) {
        ssize_t n = getrandom((uint8_t *)&nonce + got, sizeof(nonce) - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        got += (size_t)n;
    }
    if (got == sizeof(nonce)) return nonce;

    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    nonce ^= ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec;
    nonce ^= (uint64_t)getpid() << 16;
    nonce ^= (uint64_t)(uintptr_t)&nonce;
    return nonce;
}

/* Create a unique sibling temp file with O_EXCL|O_NOFOLLOW. No pre-unlink and
 * no PID-only name, so a planted symlink or a concurrent saver cannot redirect
 * or truncate another write. */
static int ps_open_temp_snapshot(const char *path, char *tmp_path, size_t cap) {
    for (unsigned attempt = 0; attempt < PS_SNAPSHOT_TEMP_RETRIES; attempt++) {
        uint64_t nonce = ps_random_nonce() ^ ((uint64_t)attempt << 56);
        int n = snprintf(tmp_path, cap, "%s.tmp.%ld.%016llx", path, (long)getpid(),
                         (unsigned long long)nonce);
        if (n < 0 || (size_t)n >= cap) {
            errno = ENAMETOOLONG;
            return -1;
        }
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0) return fd;
        if (errno != EEXIST) return -1;
    }
    errno = EEXIST;
    return -1;
}

int point_store_save_snapshot(point_store_t *st, const char *path) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }

    char tmp_path[PATH_MAX];
    int fd = ps_open_temp_snapshot(path, tmp_path, sizeof(tmp_path));
    if (fd < 0) {
        return -errno;
    }

    ps_snapshot_header_t header = {
        .magic = PS_SNAPSHOT_MAGIC,
        .version = PS_FORMAT_VERSION,
        .record_size = (uint16_t)sizeof(point_slot_t),
        .product_cap = st->product_cap,
        .app_cap = st->app_cap,
        .total_cap = st->total_cap,
        .crc32 = 0,
        .epoch = point_store_persist_epoch(st) + 1u,
    };
    uint32_t crc = ps_crc32_update(0xFFFFFFFFu, (const uint8_t *)&header, sizeof(header));
    int rc = ps_write_all(fd, &header, sizeof(header));

    for (uint32_t i = 0; rc == 0 && i < st->total_cap; i++) {
        point_slot_t record;
        bool stale;

        int read_rc = point_store_read(st, i, &record, &stale);

        if (read_rc == -ENOENT) {
            ps_empty_record(&record);
        } else if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        crc = ps_crc32_update(crc, (const uint8_t *)&record, sizeof(record));
        rc = ps_write_all(fd, &record, sizeof(record));
    }
    if (rc == 0) {
        header.crc32 = ~crc;
        if (lseek(fd, 0, SEEK_SET) != 0) {
            rc = -errno;
        } else {
            rc = ps_write_all(fd, &header, sizeof(header));
        }
    }
    if (rc == 0 && fsync(fd) != 0) {
        rc = -errno;
    }
    if (close(fd) != 0 && rc == 0) {
        rc = -errno;
    }
    if (rc == 0 && rename(tmp_path, path) != 0) {
        rc = -errno;
    }
    if (rc == 0) {
        edge_fs_fsync_parent(path);
        /* Only a durable snapshot advances the generation; WAL frames below it
         * are now stale and replay skips them. */
        point_store_set_persist_epoch(st, header.epoch);
    } else {
        unlink(tmp_path);
    }
    return rc;
}

static int ps_validate_snapshot_record(const point_slot_t *record, uint32_t index) {
    if ((record->flags & EDGE_POINT_FLAG_VALID) == 0) {
        return 0;
    }
    if (record->handle != index) {
        return -EINVAL;
    }
    if (record->value_type < (uint8_t)EDGE_VAL_F64 ||
        record->value_type > (uint8_t)EDGE_VAL_BOOL) {
        return -EINVAL;
    }
    if (record->quality > (uint8_t)EDGE_QUAL_BAD) {
        return -EINVAL;
    }
    return 0;
}

int point_store_load_snapshot(point_store_t *st, const char *path) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);

    if (fd < 0) {
        return -errno;
    }

    struct stat stbuf;
    int rc = 0;
    if (fstat(fd, &stbuf) != 0) {
        rc = -errno;
    }
    size_t expected_size = sizeof(ps_snapshot_header_t) +
                           (size_t)st->total_cap * sizeof(point_slot_t);
    if (rc == 0 && !S_ISREG(stbuf.st_mode)) {
        rc = -EINVAL;
    }
    if (rc == 0 && ((uint64_t)stbuf.st_size != (uint64_t)expected_size ||
                    expected_size > (size_t)64 * 1024 * 1024)) {
        rc = -EINVAL;
    }
    uint8_t *buf = NULL;
    if (rc == 0) {
        buf = malloc(expected_size);
        if (!buf) rc = -ENOMEM;
    }
    if (rc == 0 && ps_read_exact(fd, buf, expected_size) != 0) {
        rc = -EINVAL;
    }
    close(fd);
    if (rc != 0) {
        free(buf);
        return rc;
    }

    /* Validate the complete snapshot (header schema, checksum and every
     * record) before touching the live store: either the whole snapshot is
     * committed or nothing changes. */
    ps_snapshot_header_t header;
    memcpy(&header, buf, sizeof(header));
    if (header.magic != PS_SNAPSHOT_MAGIC ||
        header.version != PS_FORMAT_VERSION ||
        header.record_size != (uint16_t)sizeof(point_slot_t) ||
        header.product_cap != st->product_cap || header.app_cap != st->app_cap ||
        header.total_cap != st->total_cap) {
        free(buf);
        return -EINVAL;
    }
    uint32_t stored_crc = header.crc32;
    header.crc32 = 0;
    uint32_t crc = ps_crc32_update(0xFFFFFFFFu, (const uint8_t *)&header, sizeof(header));
    const uint8_t *records = buf + sizeof(ps_snapshot_header_t);
    for (uint32_t i = 0; i < st->total_cap; i++) {
        point_slot_t record;
        memcpy(&record, records + (size_t)i * sizeof(record), sizeof(record));
        if (ps_validate_snapshot_record(&record, i) != 0) {
            free(buf);
            return -EINVAL;
        }
        crc = ps_crc32_update(crc, records + (size_t)i * sizeof(record), sizeof(record));
    }
    if (~crc != stored_crc) {
        free(buf);
        return -EINVAL;
    }

    uint32_t words = (st->total_cap + 63u) / 64u;
    bool loaded_any = false;

    for (uint32_t w = 0; w < words; w++) {
        __atomic_store_n(&st->dirty[w], 0ULL, __ATOMIC_RELAXED);
    }
    for (uint32_t i = 0; i < st->total_cap; i++) {
        point_slot_t record;
        memcpy(&record, records + (size_t)i * sizeof(record), sizeof(record));
        rc = point_store_restore_slot(st, i, (record.flags & EDGE_POINT_FLAG_VALID) ? &record
                                                                                     : NULL);
        if (rc != 0) {
            break;
        }
        if (record.flags & EDGE_POINT_FLAG_VALID) {
            loaded_any = true;
        }
    }
    if (rc == 0) {
        /* Restored only after the full snapshot validated; wal_replay uses it
         * to discard pre-snapshot frames left by a crash before truncation. */
        point_store_set_persist_epoch(st, header.epoch);
    }
    free(buf);
    if (rc == 0 && loaded_any && st->wakeup != NULL) {
        st->wakeup(st->wakeup_ctx);
    }
    return rc;
}

int point_store_wal_append(point_store_t *st, const char *path, uint32_t handle) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }
    if (handle >= st->total_cap) {
        return -ERANGE;
    }

    point_slot_t record;
    bool stale;
    int rc = point_store_read(st, handle, &record, &stale);

    if (rc != 0) {
        return rc;
    }

    uint8_t frame[sizeof(ps_wal_header_t) + sizeof(point_slot_t) + sizeof(uint32_t)];
    ps_wal_header_t header = {
        .magic = PS_WAL_MAGIC,
        .size = (uint32_t)sizeof(point_slot_t),
        .epoch = point_store_persist_epoch(st),
    };
    uint32_t crc = ps_wal_frame_crc(&header, &record);

    memcpy(frame, &header, sizeof(header));
    memcpy(frame + sizeof(header), &record, sizeof(record));
    memcpy(frame + sizeof(header) + sizeof(record), &crc, sizeof(crc));

    /* shortcut: WAL append assumes a serialized writer; O_APPEND keeps each
     * frame's offset atomic but callers must not interleave concurrent frames. */
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);

    if (fd < 0) {
        return -errno;
    }
    rc = ps_write_all(fd, frame, sizeof(frame));
    if (rc == 0 && fsync(fd) != 0) {
        rc = -errno;
    }
    if (close(fd) != 0 && rc == 0) {
        rc = -errno;
    }
    return rc;
}

int point_store_wal_replay(point_store_t *st, const char *path) {
    if (st == NULL || path == NULL) {
        return -EINVAL;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return -errno;
    }

    int applied = 0;
    int rc = 0;

    for (;;) {
        ps_wal_header_t header;
        int read_rc = ps_read_exact(fd, &header, sizeof(header));

        if (read_rc == 1 || read_rc == 2) {
            break; /* clean EOF or a frame torn by a crash */
        }
        if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        if (header.magic != PS_WAL_MAGIC || header.size != (uint32_t)sizeof(point_slot_t)) {
            rc = -EINVAL;
            break;
        }

        point_slot_t record;
        uint32_t stored_crc;

        read_rc = ps_read_exact(fd, &record, sizeof(record));
        if (read_rc == 1 || read_rc == 2) {
            break;
        }
        if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        read_rc = ps_read_exact(fd, &stored_crc, sizeof(stored_crc));
        if (read_rc == 1 || read_rc == 2) {
            break;
        }
        if (read_rc != 0) {
            rc = read_rc;
            break;
        }
        if (stored_crc != ps_wal_frame_crc(&header, &record)) {
            rc = -EINVAL;
            break;
        }
        if (header.epoch < point_store_persist_epoch(st)) {
            /* Frame predates the loaded snapshot: it was left behind by a crash
             * between snapshot rename and WAL truncation. Applying it would
             * overwrite a newer snapshot value. */
            continue;
        }
        if (record.handle >= st->total_cap ||
            (record.flags & EDGE_POINT_FLAG_VALID) == 0) {
            rc = -EINVAL;
            break;
        }
        rc = point_store_restore_slot(st, record.handle, &record);
        if (rc != 0) {
            break;
        }
        applied++;
    }
    close(fd);
    if (rc == 0 && applied > 0 && st->wakeup != NULL) {
        st->wakeup(st->wakeup_ctx);
    }
    return rc == 0 ? applied : rc;
}
