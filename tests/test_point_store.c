/*
 * point_store: layout, dense addressing, seqlock contention, re-entrant
 * subscribers, dirty bitmap, snapshot/WAL recovery.
 */

#include <cmocka.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "point_store.h"

#define TEST_PRODUCT_CAP 8u
#define TEST_APP_CAP 4u
#define TEST_TOTAL (TEST_PRODUCT_CAP + TEST_APP_CAP)

static point_store_t g_store;
static point_slot_t g_slots[TEST_TOTAL];
static _Atomic int g_wakeups;

static void count_wakeup(void *ctx) {
    (void)ctx;
    atomic_fetch_add(&g_wakeups, 1);
}

static int setup_store(void **state) {
    (void)state;
    atomic_store(&g_wakeups, 0);
    return point_store_init(&g_store, g_slots, TEST_PRODUCT_CAP, TEST_APP_CAP, count_wakeup,
                            NULL);
}

static void make_value(point_slot_t *value, double f) {
    memset(value, 0, sizeof(*value));
    value->value_type = (uint8_t)EDGE_VAL_F64;
    value->quality = (uint8_t)EDGE_QUAL_GOOD;
    value->flags = EDGE_POINT_FLAG_VALID;
    value->val.f64 = f;
}

static void test_layout(void **state) {
    (void)state;
    assert_int_equal(sizeof(point_slot_t), 64);
    assert_int_equal(_Alignof(point_slot_t), 64);
    assert_int_equal(offsetof(point_slot_t, val), 40);
    assert_int_equal(offsetof(point_slot_t, _pad1), 48);
}

static void test_init_bounds(void **state) {
    (void)state;
    assert_int_equal(point_store_init(NULL, g_slots, 1, 1, NULL, NULL), -EINVAL);
    assert_int_equal(point_store_init(&g_store, NULL, 1, 1, NULL, NULL), -EINVAL);
    assert_int_equal(point_store_init(&g_store, g_slots, POINT_STORE_MAX_PRODUCT_SLOTS + 1u, 0,
                                      NULL, NULL),
                     -ERANGE);
    assert_int_equal(point_store_init(&g_store, g_slots, 0, POINT_STORE_MAX_APP_SLOTS + 1u, NULL,
                                      NULL),
                     -ERANGE);
}

static void test_handle_bounds_and_unread(void **state) {
    (void)state;
    point_slot_t value;
    point_slot_t out;
    bool stale = true;

    make_value(&value, 12.5);
    assert_int_equal(point_store_write(&g_store, TEST_TOTAL, &value), -ERANGE);
    assert_int_equal(point_store_read(&g_store, TEST_TOTAL, &out, &stale), -ERANGE);
    assert_int_equal(point_store_read(&g_store, UINT32_MAX, &out, &stale), -ERANGE);
    assert_int_equal(point_store_read(&g_store, 0, &out, &stale), -ENOENT);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    assert_int_equal(point_store_read(&g_store, 0, &out, &stale), 0);
    assert_int_equal(out.handle, 0);
    assert_true((out.flags & EDGE_POINT_FLAG_VALID) != 0);
    assert_true(out.server_ts_ns != 0);
    assert_true(out.val.f64 == 12.5);
    assert_false(stale);

    value.value_type = 0;
    assert_int_equal(point_store_write(&g_store, 0, &value), -EINVAL);
    value.value_type = (uint8_t)EDGE_VAL_F64;
    value.quality = 9;
    assert_int_equal(point_store_write(&g_store, 0, &value), -EINVAL);
}

static void test_app_region(void **state) {
    (void)state;
    point_slot_t value;
    point_slot_t out;
    bool stale = false;

    make_value(&value, 7.0);
    assert_int_equal(point_store_write(&g_store, TEST_PRODUCT_CAP, &value), 0);
    assert_int_equal(point_store_write(&g_store, TEST_TOTAL - 1u, &value), 0);
    assert_int_equal(point_store_read(&g_store, TEST_PRODUCT_CAP, &out, &stale), 0);
    assert_int_equal(out.handle, TEST_PRODUCT_CAP);
    assert_int_equal(point_store_read(&g_store, TEST_TOTAL - 1u, &out, &stale), 0);
    assert_int_equal(out.handle, TEST_TOTAL - 1u);
}

typedef struct {
    int calls;
    int expected_handle;
    uint32_t last_handle;
} handler_state_t;

static void record_handler(void *ctx, uint32_t handle, const point_slot_t *slot) {
    handler_state_t *state = ctx;

    assert_int_equal(handle, state->expected_handle);
    assert_int_equal(slot->handle, handle);
    state->calls++;
    state->last_handle = handle;
}

static void test_dirty_drain_and_wakeup(void **state) {
    (void)state;
    point_slot_t value;
    handler_state_t handler_state = {.expected_handle = 2};

    make_value(&value, 1.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    assert_int_equal(point_store_write(&g_store, 2, &value), 0);
    assert_int_equal(point_store_write(&g_store, 5, &value), 0);
    assert_int_equal(atomic_load(&g_wakeups), 3);

    assert_int_equal(point_store_drain_dirty(&g_store), 3);
    assert_int_equal(point_store_drain_dirty(&g_store), 0);

    int token = point_store_subscribe(&g_store, record_handler, &handler_state);

    assert_int_equal(token, 1);
    assert_int_equal(point_store_write(&g_store, 2, &value), 0);
    assert_int_equal(point_store_drain_dirty(&g_store), 1);
    assert_int_equal(handler_state.calls, 1);
    assert_int_equal(point_store_unsubscribe(&g_store, token), 0);
    assert_int_equal(point_store_unsubscribe(&g_store, token), -ENOENT);
    assert_int_equal(point_store_drain_dirty(&g_store), 0);
}

static void test_sparse_subscribers(void **state) {
    (void)state;
    handler_state_t first = {.expected_handle = 0};
    handler_state_t second = {.expected_handle = 0};
    handler_state_t third = {.expected_handle = 0};

    int token_first = point_store_subscribe(&g_store, record_handler, &first);
    int token_second = point_store_subscribe(&g_store, record_handler, &second);
    int token_third = point_store_subscribe(&g_store, record_handler, &third);

    assert_int_equal(token_first, 1);
    assert_int_equal(token_second, 2);
    assert_int_equal(token_third, 3);
    assert_int_equal(point_store_unsubscribe(&g_store, token_first), 0);

    point_slot_t value;

    make_value(&value, 4.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    assert_int_equal(point_store_drain_dirty(&g_store), 1);
    assert_int_equal(first.calls, 0);
    assert_int_equal(second.calls, 1);
    assert_int_equal(third.calls, 1);
}

static void test_stale_predicate(void **state) {
    (void)state;
    point_slot_t slot;

    memset(&slot, 0, sizeof(slot));
    slot.server_ts_ns = 1000ULL;
    slot.stale_after_ms = 1;
    assert_false(point_store_is_stale(&slot, 1000ULL));
    assert_false(point_store_is_stale(&slot, 1000ULL + 1000000ULL));
    assert_true(point_store_is_stale(&slot, 1000ULL + 1000001ULL));
    slot.stale_after_ms = 0;
    assert_false(point_store_is_stale(&slot, UINT64_MAX));
    assert_false(point_store_is_stale(NULL, UINT64_MAX));

    point_slot_t value;
    bool stale = false;

    make_value(&value, 3.0);
    value.stale_after_ms = 1;
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    usleep(5000);
    point_slot_t out;
    assert_int_equal(point_store_read(&g_store, 0, &out, &stale), 0);
    assert_true(stale);
}

#define STRESS_WRITERS 4u
#define STRESS_READERS 4u
#define STRESS_ITERATIONS 20000u

static _Atomic int stress_stop;
static _Atomic long stress_errors;
static _Atomic int stress_writer_done[STRESS_WRITERS];

static void *stress_writer(void *arg) {
    uintptr_t index = (uintptr_t)arg;

    for (uint32_t i = 0; i < STRESS_ITERATIONS; i++) {
        point_slot_t value;

        memset(&value, 0, sizeof(value));
        value.value_type = (uint8_t)EDGE_VAL_F64;
        value.flags = EDGE_POINT_FLAG_VALID;
        uint64_t pattern = ((uint64_t)(index + 1u) << 32) | (uint64_t)i;
        value.source_ts_ns = pattern;
        value.owner_id = (uint32_t)pattern;
        value.val.u64 = pattern;
        int rc = point_store_write(&g_store, (uint32_t)index, &value);

        if (rc != 0 && rc != -EAGAIN) {
            atomic_fetch_add(&stress_errors, 1);
        }
    }
    atomic_store(&stress_writer_done[index], 1);
    return NULL;
}

static void *stress_reader(void *arg) {
    (void)arg;

    while (atomic_load(&stress_stop) == 0) {
        for (uint32_t h = 0; h < STRESS_WRITERS; h++) {
            point_slot_t out;
            bool stale = false;
            int rc = point_store_read(&g_store, h, &out, &stale);

            if (rc == 0) {
                if (out.handle != h || out.val.u64 != out.source_ts_ns) {
                    atomic_fetch_add(&stress_errors, 1);
                }
            } else if (rc != -ENOENT && rc != -EAGAIN) {
                atomic_fetch_add(&stress_errors, 1);
            }
        }
    }
    return NULL;
}

static void test_seqlock_threads(void **state) {
    (void)state;
    pthread_t writers[STRESS_WRITERS];
    pthread_t readers[STRESS_READERS];

    atomic_store(&stress_stop, 0);
    atomic_store(&stress_errors, 0);
    for (uint32_t i = 0; i < STRESS_WRITERS; i++) {
        atomic_store(&stress_writer_done[i], 0);
    }
    for (uintptr_t i = 0; i < STRESS_READERS; i++) {
        assert_int_equal(pthread_create(&readers[i], NULL, stress_reader, NULL), 0);
    }
    for (uintptr_t i = 0; i < STRESS_WRITERS; i++) {
        assert_int_equal(pthread_create(&writers[i], NULL, stress_writer, (void *)i), 0);
    }
    for (uint32_t i = 0; i < STRESS_WRITERS; i++) {
        assert_int_equal(pthread_join(writers[i], NULL), 0);
    }
    atomic_store(&stress_stop, 1);
    for (uint32_t i = 0; i < STRESS_READERS; i++) {
        assert_int_equal(pthread_join(readers[i], NULL), 0);
    }
    assert_int_equal(atomic_load(&stress_errors), 0);
    assert_true(point_store_drain_dirty(&g_store) > 0);
}

typedef struct {
    point_store_t *store;
    int token;
    int calls;
    int second_calls;
    int second_token;
    uint32_t write_handle;
} reentrant_state_t;

static void second_handler(void *ctx, uint32_t handle, const point_slot_t *slot) {
    reentrant_state_t *state = ctx;

    (void)handle;
    (void)slot;
    state->second_calls++;
}

static void reentrant_handler(void *ctx, uint32_t handle, const point_slot_t *slot) {
    reentrant_state_t *state = ctx;

    (void)handle;
    (void)slot;
    state->calls++;
    if (state->token > 0) {
        assert_int_equal(point_store_unsubscribe(state->store, state->token), 0);
        state->token = 0;
    }
    state->second_token = point_store_subscribe(state->store, second_handler, state);
    point_slot_t value;

    make_value(&value, 9.0);
    assert_int_equal(point_store_write(state->store, state->write_handle, &value), 0);
}

static void test_reentrant_subscribe(void **state) {
    (void)state;
    reentrant_state_t handler_state = {
        .store = &g_store,
        .write_handle = 6u,
    };
    point_slot_t value;

    make_value(&value, 2.0);
    handler_state.token = point_store_subscribe(&g_store, reentrant_handler, &handler_state);
    assert_int_equal(handler_state.token, 1);
    assert_int_equal(point_store_write(&g_store, 1, &value), 0);
    assert_int_equal(point_store_drain_dirty(&g_store), 1);
    assert_int_equal(handler_state.calls, 1);
    assert_int_equal(handler_state.second_calls, 0);
    assert_int_equal(point_store_drain_dirty(&g_store), 1);
    assert_int_equal(handler_state.second_calls, 1);
}

static int write_file(const char *path, const void *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    if (fd < 0) {
        return -1;
    }
    const uint8_t *cursor = data;
    size_t written = 0;

    while (written < len) {
        ssize_t n = write(fd, cursor + written, len - written);

        if (n <= 0) {
            close(fd);
            return -1;
        }
        written += (size_t)n;
    }
    return close(fd);
}

static ssize_t read_file(const char *path, void *data, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return -1;
    }
    ssize_t got = read(fd, data, cap);

    close(fd);
    return got;
}

static void test_snapshot_roundtrip_and_corruption(void **state) {
    (void)state;
    char dir[] = "/tmp/edge_point_store_test_XXXXXX";
    char snap[512];
    char trunc[512];

    assert_non_null(mkdtemp(dir));
    snprintf(snap, sizeof(snap), "%s/snapshot.bin", dir);
    snprintf(trunc, sizeof(trunc), "%s/snapshot.trunc", dir);

    point_slot_t values[2];
    make_value(&values[0], 1.5);
    make_value(&values[1], 2.5);
    assert_int_equal(point_store_write(&g_store, 0, &values[0]), 0);
    assert_int_equal(point_store_write(&g_store, 3, &values[1]), 0);
    assert_int_equal(point_store_save_snapshot(&g_store, snap), 0);

    char temp_path[640];
    snprintf(temp_path, sizeof(temp_path), "%s.tmp.%ld", snap, (long)getpid());
    struct stat stbuf;
    assert_int_not_equal(stat(temp_path, &stbuf), 0);

    point_store_t loaded;
    point_slot_t loaded_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&loaded, loaded_slots, TEST_PRODUCT_CAP, TEST_APP_CAP, NULL,
                                      NULL),
                     0);
    assert_int_equal(point_store_load_snapshot(&loaded, snap), 0);
    point_slot_t out;
    bool stale = false;
    assert_int_equal(point_store_read(&loaded, 0, &out, &stale), 0);
    assert_true(out.val.f64 == 1.5);
    assert_int_equal(point_store_read(&loaded, 3, &out, &stale), 0);
    assert_true(out.val.f64 == 2.5);

    uint8_t file_buf[4096];
    ssize_t file_len = read_file(snap, file_buf, sizeof(file_buf));
    assert_true(file_len > 64);
    assert_int_equal(write_file(trunc, file_buf, (size_t)file_len - 20), 0);

    make_value(&values[0], 42.0);
    assert_int_equal(point_store_write(&loaded, 0, &values[0]), 0);
    assert_int_equal(point_store_load_snapshot(&loaded, trunc), -EINVAL);
    assert_int_equal(point_store_read(&loaded, 0, &out, &stale), 0);
    assert_true(out.val.f64 == 42.0);

    unlink(snap);
    unlink(trunc);
    rmdir(dir);
}


static uint32_t test_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

static void patch_snapshot_crc(uint8_t *buf, size_t len) {
    buf[20] = buf[21] = buf[22] = buf[23] = 0;
    uint32_t crc = test_crc32(buf, len);
    buf[20] = (uint8_t)(crc & 0xFFu);
    buf[21] = (uint8_t)((crc >> 8) & 0xFFu);
    buf[22] = (uint8_t)((crc >> 16) & 0xFFu);
    buf[23] = (uint8_t)((crc >> 24) & 0xFFu);
}

static void test_snapshot_crc_all_or_nothing_and_v2_reject(void **state) {
    (void)state;
    char dir[] = "/tmp/edge_point_store_crc_XXXXXX";
    char snap[512];
    char bad[512];
    char old[512];
    assert_non_null(mkdtemp(dir));
    snprintf(snap, sizeof(snap), "%s/snapshot.bin", dir);
    snprintf(bad, sizeof(bad), "%s/snapshot.bad", dir);
    snprintf(old, sizeof(old), "%s/snapshot.v2", dir);

    point_slot_t values[2];
    make_value(&values[0], 1.5);
    make_value(&values[1], 2.5);
    assert_int_equal(point_store_write(&g_store, 0, &values[0]), 0);
    assert_int_equal(point_store_write(&g_store, 3, &values[1]), 0);
    assert_int_equal(point_store_save_snapshot(&g_store, snap), 0);

    uint8_t buf[4096];
    ssize_t len = read_file(snap, buf, sizeof(buf));
    assert_true(len > 100);
    /* The header locks the format version to v3 (CRC-bearing). */
    assert_int_equal(buf[4], 3);
    assert_int_equal(buf[5], 0);

    /* A single flipped payload byte must fail the CRC and leave every live
     * slot untouched (all-or-nothing). */
    uint8_t tampered[4096];
    memcpy(tampered, buf, (size_t)len);
    tampered[32 + 40] ^= 0xFFu; /* record 0 value byte */
    assert_int_equal(write_file(bad, tampered, (size_t)len), 0);

    point_store_t loaded;
    point_slot_t loaded_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&loaded, loaded_slots, TEST_PRODUCT_CAP, TEST_APP_CAP, NULL,
                                      NULL),
                     0);
    make_value(&values[0], 42.0);
    assert_int_equal(point_store_write(&loaded, 0, &values[0]), 0);
    assert_int_equal(point_store_load_snapshot(&loaded, bad), -EINVAL);
    point_slot_t out;
    bool stale = false;
    assert_int_equal(point_store_read(&loaded, 0, &out, &stale), 0);
    assert_true(out.val.f64 == 42.0);
    assert_int_equal(point_store_read(&loaded, 3, &out, &stale), -ENOENT);

    /* Even with a recomputed valid CRC, an invalid record is rejected before
     * any slot is restored. */
    uint8_t invalid[4096];
    memcpy(invalid, buf, (size_t)len);
    invalid[32 + 3 * 64 + 36] = 0; /* record 3 value_type = invalid */
    patch_snapshot_crc(invalid, (size_t)len);
    assert_int_equal(write_file(bad, invalid, (size_t)len), 0);
    assert_int_equal(point_store_load_snapshot(&loaded, bad), -EINVAL);
    assert_int_equal(point_store_read(&loaded, 0, &out, &stale), 0);
    assert_true(out.val.f64 == 42.0);

    /* Legacy v2 snapshots (no CRC) are explicitly rejected. */
    uint8_t legacy[4096];
    memcpy(legacy, buf, (size_t)len);
    legacy[4] = 2;
    legacy[5] = 0;
    assert_int_equal(write_file(old, legacy, (size_t)len), 0);
    assert_int_equal(point_store_load_snapshot(&loaded, old), -EINVAL);
    assert_true(out.val.f64 == 42.0);

    /* No temp artifacts survive a successful save. */
    char temp_path[640];
    snprintf(temp_path, sizeof(temp_path), "%s.tmp.%ld", snap, (long)getpid());
    struct stat stbuf;
    assert_int_not_equal(stat(temp_path, &stbuf), 0);

    unlink(snap);
    unlink(bad);
    unlink(old);
    rmdir(dir);
}

static void test_wal_replay_and_torn_tail(void **state) {
    (void)state;
    char dir[] = "/tmp/edge_point_store_wal_XXXXXX";
    char wal[512];
    char torn[512];
    char bad[512];

    assert_non_null(mkdtemp(dir));
    snprintf(wal, sizeof(wal), "%s/wal.bin", dir);
    snprintf(torn, sizeof(torn), "%s/wal.torn", dir);
    snprintf(bad, sizeof(bad), "%s/wal.bad", dir);

    point_slot_t value;
    make_value(&value, 11.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    make_value(&value, 22.0);
    assert_int_equal(point_store_write(&g_store, 1, &value), 0);
    assert_int_equal(point_store_wal_append(&g_store, wal, 0), 0);
    assert_int_equal(point_store_wal_append(&g_store, wal, 1), 0);

    point_store_t replayed;
    point_slot_t replay_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&replayed, replay_slots, TEST_PRODUCT_CAP, TEST_APP_CAP,
                                      NULL, NULL),
                     0);
    assert_int_equal(point_store_wal_replay(&replayed, wal), 2);
    point_slot_t out;
    bool stale = false;
    assert_int_equal(point_store_read(&replayed, 1, &out, &stale), 0);
    assert_true(out.val.f64 == 22.0);

    uint8_t file_buf[4096];
    ssize_t file_len = read_file(wal, file_buf, sizeof(file_buf));
    assert_true(file_len > 100);
    assert_int_equal(write_file(torn, file_buf, (size_t)file_len - 10), 0);
    point_store_t torn_store;
    point_slot_t torn_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&torn_store, torn_slots, TEST_PRODUCT_CAP, TEST_APP_CAP,
                                      NULL, NULL),
                     0);
    assert_int_equal(point_store_wal_replay(&torn_store, torn), 1);

    file_buf[8 + 10] ^= 0xFFu;
    assert_int_equal(write_file(bad, file_buf, (size_t)file_len), 0);
    point_store_t bad_store;
    point_slot_t bad_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&bad_store, bad_slots, TEST_PRODUCT_CAP, TEST_APP_CAP, NULL,
                                      NULL),
                     0);
    assert_int_equal(point_store_wal_replay(&bad_store, bad), -EINVAL);

    unlink(wal);
    unlink(torn);
    unlink(bad);
    rmdir(dir);
}

static void test_point_store_wal_epoch_crash_window(void **state) {
    (void)state;
    char dir[] = "/tmp/edge_point_store_epoch_XXXXXX";
    char snap[512];
    char wal[512];
    char bad[512];

    assert_non_null(mkdtemp(dir));
    snprintf(snap, sizeof(snap), "%s/snapshot.bin", dir);
    snprintf(wal, sizeof(wal), "%s/wal.bin", dir);
    snprintf(bad, sizeof(bad), "%s/wal.bad", dir);

    point_slot_t value;
    point_slot_t out;
    bool stale = false;

    /* (1) Snapshot epoch 1 must win over the pre-snapshot epoch-0 WAL frame.
     * The WAL is deliberately NOT truncated: this is the crash window. */
    make_value(&value, 10.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    assert_int_equal(point_store_wal_append(&g_store, wal, 0), 0); /* epoch 0 */
    make_value(&value, 20.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    assert_int_equal(point_store_save_snapshot(&g_store, snap), 0); /* epoch 1 */

    point_store_t recovered;
    point_slot_t recovered_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&recovered, recovered_slots, TEST_PRODUCT_CAP, TEST_APP_CAP,
                                      NULL, NULL),
                     0);
    assert_int_equal(point_store_load_snapshot(&recovered, snap), 0);
    assert_int_equal(point_store_wal_replay(&recovered, wal), 0); /* stale frame skipped */
    assert_int_equal(point_store_read(&recovered, 0, &out, &stale), 0);
    assert_true(out.val.f64 == 20.0);

    /* (2) A frame appended after the snapshot (epoch 1) must still apply. */
    make_value(&value, 30.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    assert_int_equal(point_store_wal_append(&g_store, wal, 0), 0); /* epoch 1 */

    point_store_t recovered2;
    point_slot_t recovered2_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&recovered2, recovered2_slots, TEST_PRODUCT_CAP,
                                      TEST_APP_CAP, NULL, NULL),
                     0);
    assert_int_equal(point_store_load_snapshot(&recovered2, snap), 0);
    assert_int_equal(point_store_wal_replay(&recovered2, wal), 1);
    assert_int_equal(point_store_read(&recovered2, 0, &out, &stale), 0);
    assert_true(out.val.f64 == 30.0);

    /* (3) CRC covers the epoch: flipping an epoch byte is a checksum mismatch. */
    uint8_t file_buf[4096];
    ssize_t file_len = read_file(wal, file_buf, sizeof(file_buf));
    assert_true(file_len > 16); /* one 16-byte WAL header */
    file_buf[8] ^= 0xFFu; /* first frame's epoch, little-endian byte 0 */
    assert_int_equal(write_file(bad, file_buf, (size_t)file_len), 0);

    point_store_t bad_store;
    point_slot_t bad_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&bad_store, bad_slots, TEST_PRODUCT_CAP, TEST_APP_CAP, NULL,
                                      NULL),
                     0);
    assert_int_equal(point_store_wal_replay(&bad_store, bad), -EINVAL);

    unlink(snap);
    unlink(wal);
    unlink(bad);
    rmdir(dir);
}

typedef struct {
    const char *wal_path;
    int attempts;
    int successes;
} wal_retry_ctx_t;

/* Mirrors the IEMS drain handler: a failed WAL append re-queues the handle so
 * the next drain retries instead of silently dropping the update. */
static void wal_retry_handler(void *ctx_v, uint32_t handle, const point_slot_t *slot) {
    (void)slot;
    wal_retry_ctx_t *ctx = (wal_retry_ctx_t *)ctx_v;

    ctx->attempts++;
    if (ctx->attempts == 1) {
        assert_int_not_equal(point_store_wal_append(&g_store, "/nonexistent-edgec/wal", handle), 0);
        point_store_mark_dirty(&g_store, handle);
    } else {
        assert_int_equal(point_store_wal_append(&g_store, ctx->wal_path, handle), 0);
        ctx->successes++;
    }
}

static void test_wal_append_failure_requeues_dirty(void **state) {
    (void)state;
    char dir[] = "/tmp/edge_point_store_retry_XXXXXX";
    char wal[512];

    assert_non_null(mkdtemp(dir));
    snprintf(wal, sizeof(wal), "%s/wal.bin", dir);

    wal_retry_ctx_t ctx = {.wal_path = wal, .attempts = 0, .successes = 0};
    int token = point_store_subscribe(&g_store, wal_retry_handler, &ctx);
    assert_true(token >= 0);

    point_slot_t value;
    make_value(&value, 77.0);
    assert_int_equal(point_store_write(&g_store, 5, &value), 0);

    /* First drain: the append fails and the handler re-queues the handle. */
    assert_int_equal(point_store_drain_dirty(&g_store), 1);
    assert_int_equal(ctx.attempts, 1);
    assert_int_equal(ctx.successes, 0);

    /* Second drain: the retried append succeeds. */
    assert_int_equal(point_store_drain_dirty(&g_store), 1);
    assert_int_equal(ctx.attempts, 2);
    assert_int_equal(ctx.successes, 1);

    /* The retried frame reached the WAL and replays cleanly. */
    point_store_t replayed;
    point_slot_t replayed_slots[TEST_TOTAL];
    assert_int_equal(point_store_init(&replayed, replayed_slots, TEST_PRODUCT_CAP, TEST_APP_CAP,
                                      NULL, NULL),
                     0);
    assert_int_equal(point_store_wal_replay(&replayed, wal), 1);
    point_slot_t out;
    bool stale = false;
    assert_int_equal(point_store_read(&replayed, 5, &out, &stale), 0);
    assert_true(out.val.f64 == 77.0);

    point_store_unsubscribe(&g_store, token);
    unlink(wal);
    rmdir(dir);
}

static void test_dirty_eagain_requeues(void **state) {
    (void)state;
    point_slot_t value;
    handler_state_t hs = {.expected_handle = 1};

    make_value(&value, 3.0);
    assert_int_equal(point_store_write(&g_store, 1, &value), 0);
    point_store_mark_dirty(&g_store, 1);

    /* A writer stuck on the odd sequence makes every read retry fail. */
    __atomic_store_n(&g_store.slots[1].seq, 1ull, __ATOMIC_RELAXED);
    int token = point_store_subscribe(&g_store, record_handler, &hs);
    assert_true(token > 0);

    assert_int_equal(point_store_drain_dirty(&g_store), 0);
    assert_int_equal(hs.calls, 0);
    assert_true((__atomic_load_n(&g_store.dirty[0], __ATOMIC_RELAXED) & (1ull << 1)) != 0);

    /* Release the seqlock; the retained dirty bit must deliver the update. */
    __atomic_store_n(&g_store.slots[1].seq, 2ull, __ATOMIC_RELEASE);
    assert_int_equal(point_store_drain_dirty(&g_store), 1);
    assert_int_equal(hs.calls, 1);
    assert_int_equal(point_store_unsubscribe(&g_store, token), 0);
}

typedef struct {
    point_store_t *store;
    int token;
    int calls;
} self_unsub_state_t;

static void self_unsub_handler(void *ctx, uint32_t handle, const point_slot_t *slot) {
    (void)handle;
    (void)slot;
    self_unsub_state_t *s = ctx;

    s->calls++;
    if (s->calls == 1) {
        assert_int_equal(point_store_unsubscribe(s->store, s->token), 0);
        s->token = -1;
    }
}

static void test_unsubscribe_from_handler(void **state) {
    (void)state;
    point_slot_t value;
    self_unsub_state_t s = {.store = &g_store, .token = 0, .calls = 0};

    s.token = point_store_subscribe(&g_store, self_unsub_handler, &s);
    assert_true(s.token > 0);

    make_value(&value, 5.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);
    assert_int_equal(point_store_write(&g_store, 1, &value), 0);

    /* Two dirty handles, but the handler unsubscribes on the first call: the
     * second handle must not invoke it again (its context may be gone). */
    assert_int_equal(point_store_drain_dirty(&g_store), 2);
    assert_int_equal(s.calls, 1);
    assert_int_equal(point_store_drain_dirty(&g_store), 0);
}


typedef struct {
    point_store_t *store;
    _Atomic int entered;
    _Atomic int release;
    _Atomic int finished;
    _Atomic int calls;
} inflight_drain_t;

typedef struct {
    inflight_drain_t *env;
} drain_thread_arg_t;

static void blocking_handler(void *ctx, uint32_t handle, const point_slot_t *slot) {
    (void)handle;
    (void)slot;
    inflight_drain_t *env = (inflight_drain_t *)ctx;

    atomic_fetch_add(&env->calls, 1);
    atomic_store(&env->entered, 1);
    while (atomic_load(&env->release) == 0) {
        usleep(1000);
    }
    /* Context is still owned here until the handler returns; unsubscribe must
     * not return (and allow the caller to free ctx) before this point. */
    assert_int_equal(env->calls, 1);
    atomic_store(&env->finished, 1);
}

static void *drain_thread_fn(void *arg) {
    drain_thread_arg_t *a = (drain_thread_arg_t *)arg;
    assert_int_equal(point_store_drain_dirty(a->env->store), 1);
    return NULL;
}

static void *release_thread_fn(void *arg) {
    inflight_drain_t *env = (inflight_drain_t *)arg;
    while (atomic_load(&env->entered) == 0) usleep(1000);
    usleep(100000);
    atomic_store(&env->release, 1);
    return NULL;
}

static void test_unsubscribe_waits_for_inflight_drain(void **state) {
    (void)state;
    point_slot_t value;
    inflight_drain_t env;
    memset(&env, 0, sizeof(env));
    env.store = &g_store;
    drain_thread_arg_t arg = {.env = &env};

    int token = point_store_subscribe(&g_store, blocking_handler, &env);
    assert_true(token > 0);
    make_value(&value, 6.0);
    assert_int_equal(point_store_write(&g_store, 0, &value), 0);

    pthread_t drain_thread;
    pthread_t release_thread;
    assert_int_equal(pthread_create(&release_thread, NULL, release_thread_fn, &env), 0);
    assert_int_equal(pthread_create(&drain_thread, NULL, drain_thread_fn, &arg), 0);

    while (atomic_load(&env.entered) == 0) usleep(1000);
    /* Returns only after the in-flight handler has finished. */
    assert_int_equal(point_store_unsubscribe(&g_store, token), 0);
    assert_int_equal(atomic_load(&env.finished), 1);
    assert_int_equal(atomic_load(&env.calls), 1);

    assert_int_equal(pthread_join(drain_thread, NULL), 0);
    assert_int_equal(pthread_join(release_thread, NULL), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup(test_layout, setup_store),
        cmocka_unit_test_setup(test_init_bounds, setup_store),
        cmocka_unit_test_setup(test_handle_bounds_and_unread, setup_store),
        cmocka_unit_test_setup(test_app_region, setup_store),
        cmocka_unit_test_setup(test_dirty_drain_and_wakeup, setup_store),
        cmocka_unit_test_setup(test_sparse_subscribers, setup_store),
        cmocka_unit_test_setup(test_stale_predicate, setup_store),
        cmocka_unit_test_setup(test_seqlock_threads, setup_store),
        cmocka_unit_test_setup(test_reentrant_subscribe, setup_store),
        cmocka_unit_test_setup(test_snapshot_roundtrip_and_corruption, setup_store),
        cmocka_unit_test_setup(test_snapshot_crc_all_or_nothing_and_v2_reject, setup_store),
        cmocka_unit_test_setup(test_wal_replay_and_torn_tail, setup_store),
        cmocka_unit_test_setup(test_point_store_wal_epoch_crash_window, setup_store),
        cmocka_unit_test_setup(test_wal_append_failure_requeues_dirty, setup_store),
        cmocka_unit_test_setup(test_dirty_eagain_requeues, setup_store),
        cmocka_unit_test_setup(test_unsubscribe_from_handler, setup_store),
        cmocka_unit_test_setup(test_unsubscribe_waits_for_inflight_drain, setup_store),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
