#include <cmocka.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <uv.h>

#include "shmring.h"

#define TEST_RING_NAME "test_memfd_bus"
#define TEST_SLOT_COUNT 1024
#define TEST_WRITE_COUNT 500

static int setup(void** state) {
    shm_ring_t* ring = malloc(sizeof(shm_ring_t));
    // memfd_create 不需要 unlink
    if (shmring_create(ring, TEST_RING_NAME, TEST_SLOT_COUNT) != 0) {
        free(ring);
        return -1;
    }
    *state = ring;
    return 0;
}

static int teardown(void** state) {
    shm_ring_t* ring = (shm_ring_t*)*state;
    shmring_destroy(ring);
    free(ring);
    return 0;
}

static void test_single_thread_read_write(void** state) {
    shm_ring_t* ring = (shm_ring_t*)*state;
    stream_event_t write_msg = {0}, read_msg = {0};
    uint64_t seq = 0;

    write_msg.tag_id = 101;
    write_msg.payload.val.f = 99.9;
    shm_ring_write(ring, &write_msg);

    assert_int_equal(shm_ring_read(ring, &seq, &read_msg), 0);
    assert_float_equal(read_msg.payload.val.f, 99.9, 0.001);
}

static void test_multi_process_concurrency(void** state) {
    shm_ring_t* ring_parent = (shm_ring_t*)*state;

    pid_t pid = fork();

    if (pid == 0) {
        // 子进程：Writer

        // 直接利用继承的 ring_parent 指针即可，因为 mmap 是 MAP_SHARED

        for (int i = 0; i < TEST_WRITE_COUNT; i++) {
            stream_event_t msg = {0};

            msg.payload.val.i = i;

            shm_ring_write(ring_parent, &msg);

            // 极高频模拟

            if (i % 50 == 0) usleep(10);
        }

        exit(0);

    } else {
        // 父进程：Reader

        stream_event_t msg;

        uint64_t seq = 0;

        int count = 0;

        int timeout_ms = 2000;  // 2秒超时

        while (count < TEST_WRITE_COUNT && timeout_ms > 0) {
            if (shm_ring_read(ring_parent, &seq, &msg) == 0) {
                count++;

            } else {
                usleep(1000);

                timeout_ms -= 1;
            }
        }

        int status;
        waitpid(pid, &status, 0);
        assert_int_equal(count, TEST_WRITE_COUNT);
        printf("[Test] Read all %d items via anonymous memfd successfully\n", count);
    }
}

static void test_rejects_invalid_slot_counts(void** state) {
    (void)state;
    shm_ring_t ring;
    assert_int_not_equal(shmring_create(&ring, "bad", 0), 0);
    assert_int_not_equal(shmring_create(&ring, "bad", 1000), 0);
    assert_int_not_equal(shmring_create(&ring, "bad", SHMRING_MAX_SLOTS * 2), 0);
}

static void test_init_from_fd_validates_header(void** state) {
    shm_ring_t* ring = (shm_ring_t*)*state;
    shm_ring_t attached;
    memset(&attached, 0, sizeof(attached));
    assert_int_not_equal(shmring_init_from_fd(&attached, shmring_get_fd(ring),
                                              sizeof(ShmRingHeader)),
                         0);
    int dupfd = dup(shmring_get_fd(ring));
    assert_true(dupfd >= 0);
    memset(&attached, 0, sizeof(attached));
    assert_int_equal(shmring_init_from_fd(&attached, dupfd, ring->map_size), 0);
    assert_int_equal(attached.hdr->slot_count, ring->hdr->slot_count);
    assert_int_equal(attached.event_fd, -1);
    shmring_close(&attached);
}

static void test_init_from_fd_keeps_stdin_open(void** state) {
    shm_ring_t* ring = (shm_ring_t*)*state;
    int dupfd = dup(shmring_get_fd(ring));
    assert_true(dupfd >= 0);
    shm_ring_t attached;
    memset(&attached, 0xff, sizeof(attached));
    assert_int_equal(shmring_init_from_fd(&attached, dupfd, ring->map_size), 0);
    assert_int_equal(attached.event_fd, -1);
    int before = fcntl(STDIN_FILENO, F_GETFD);
    shmring_close(&attached);
    assert_int_equal(fcntl(STDIN_FILENO, F_GETFD), before);
}

static void test_init_from_fd_rejects_short_backing(void** state) {
    (void)state;
    char path[] = "/tmp/edgec-short-ring-XXXXXX";
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    unlink(path);
    assert_int_equal(ftruncate(fd, 128), 0);
    shm_ring_t attached;
    memset(&attached, 0, sizeof(attached));
    assert_int_not_equal(shmring_init_from_fd(&attached, fd, 4096), 0);
    assert_int_equal(close(fd), 0);
}

static void test_stalled_writer_recovers(void** state) {
    (void)state;
    shm_ring_t ring;
    assert_int_equal(shmring_create(&ring, "stall", 4), 0);

    /* Reserve position 0 and mark it in flight: a producer stalled inside its
     * write window. */
    uint64_t pos0 = atomic_fetch_add_explicit(&ring.hdr->write_idx, 1, memory_order_relaxed);
    assert_int_equal(pos0, 0);
    atomic_store_explicit(&ring.slot_seq[0], 1, memory_order_release);

    stream_event_t msg = {0};
    for (int i = 1; i <= 4; i++) {
        msg.payload.val.i = i;
        shm_ring_write(&ring, &msg);
    }

    /* Finish the stalled producer, then prove later writes reclaim slot 0. */
    memset(&ring.slots[0], 0, sizeof(ring.slots[0]));
    atomic_store_explicit(&ring.slot_seq[0], 2, memory_order_release);
    uint64_t drops_before = atomic_load_explicit(&ring.hdr->drop_count, memory_order_relaxed);
    for (int i = 5; i <= 24; i++) {
        msg.payload.val.i = i;
        shm_ring_write(&ring, &msg);
    }
    assert_int_equal(atomic_load_explicit(&ring.hdr->drop_count, memory_order_relaxed),
                     drops_before);
    assert_int_equal(atomic_load_explicit(&ring.hdr->seq, memory_order_relaxed), 25u);

    /* The high-water mark lets the reader drain the newest four values. */
    uint64_t seq = 21;
    stream_event_t out = {0};
    int seen = 0;
    int last = 20;
    while (shm_ring_read(&ring, &seq, &out) >= 0) {
        assert_true((int)out.payload.val.i > last);
        last = (int)out.payload.val.i;
        seen++;
    }
    assert_int_equal(seen, 4);
    assert_int_equal(last, 24);
    shmring_destroy(&ring);
}

/* A stalled writer leaves its slot odd. Later positions on that slot drop;
 * each drop must publish a skip marker so the reader advances past it instead
 * of wedging until a full ring wrap. */
static void test_dropped_slot_skip_markers(void** state) {
    (void)state;
    shm_ring_t ring;
    assert_int_equal(shmring_create(&ring, "skip", 4), 0);

    uint64_t pos0 = atomic_fetch_add_explicit(&ring.hdr->write_idx, 1, memory_order_relaxed);
    assert_int_equal(pos0, 0);
    atomic_store_explicit(&ring.slot_seq[0], 1, memory_order_release);

    stream_event_t msg = {0};
    uint64_t seq = 4;
    stream_event_t out = {0};
    int total_dropped = 0;

    /* Batch 1: positions 1..3 publish, position 4 drops; write 5 to wake. */
    for (int i = 1; i <= 5; i++) {
        memset(&msg, 0, sizeof(msg));
        msg.payload.val.i = i;
        shm_ring_write(&ring, &msg);
    }
    assert_int_equal(atomic_load_explicit(&ring.hdr->drop_count, memory_order_relaxed), 1u);
    assert_int_equal(atomic_load_explicit(&ring.hdr->total_writes, memory_order_relaxed), 4u);
    int rc = shm_ring_read(&ring, &seq, &out);
    assert_int_equal(rc, 1);
    assert_int_equal((int)out.payload.val.i, 5);
    assert_int_equal(seq, 6u);
    total_dropped += rc;

    /* Batch 2: position 8 drops on the same stalled slot; reader skips it. */
    for (int i = 6; i <= 9; i++) {
        memset(&msg, 0, sizeof(msg));
        msg.payload.val.i = i;
        shm_ring_write(&ring, &msg);
    }
    assert_int_equal(atomic_load_explicit(&ring.hdr->drop_count, memory_order_relaxed), 2u);
    const int expected2[] = {6, 7, 9};
    const int drops2[] = {0, 0, 1};
    for (int i = 0; i < 3; i++) {
        rc = shm_ring_read(&ring, &seq, &out);
        assert_int_equal(rc, drops2[i]);
        assert_int_equal((int)out.payload.val.i, expected2[i]);
        total_dropped += rc;
    }
    assert_int_equal(seq, 10u);

    /* Batch 3: position 12 drops too; skip range has accumulated 4/8/12. */
    for (int i = 10; i <= 13; i++) {
        memset(&msg, 0, sizeof(msg));
        msg.payload.val.i = i;
        shm_ring_write(&ring, &msg);
    }
    assert_int_equal(atomic_load_explicit(&ring.hdr->drop_count, memory_order_relaxed), 3u);
    assert_int_equal(atomic_load_explicit(&ring.hdr->total_writes, memory_order_relaxed), 10u);
    assert_int_equal(atomic_load_explicit(&ring.hdr->seq, memory_order_relaxed), 14u);
    const int expected3[] = {10, 11, 13};
    const int drops3[] = {0, 0, 1};
    for (int i = 0; i < 3; i++) {
        rc = shm_ring_read(&ring, &seq, &out);
        assert_int_equal(rc, drops3[i]);
        assert_int_equal((int)out.payload.val.i, expected3[i]);
        total_dropped += rc;
    }
    assert_int_equal(shm_ring_read(&ring, &seq, &out), -1);
    assert_int_equal(seq, 14u);
    assert_int_equal(total_dropped, 3);
    assert_int_equal(atomic_load_explicit(&ring.hdr->drop_count, memory_order_relaxed), 3u);
    shmring_destroy(&ring);
}

static void test_name_is_nul_terminated(void** state) {
    (void)state;
    shm_ring_t ring;
    char long_name[240];
    memset(long_name, 'n', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    assert_int_equal(shmring_create(&ring, long_name, 16), 0);
    assert_int_equal(ring.name[sizeof(ring.name) - 1], '\0');
    assert_int_equal(strlen(ring.name), sizeof(long_name) - 1);
    shmring_destroy(&ring);
}

static void test_wraparound_small_ring(void** state) {
    (void)state;
    shm_ring_t ring;
    assert_int_equal(shmring_create(&ring, "wrap", 4), 0);
    uint64_t seq = 0;
    stream_event_t msg = {0};
    stream_event_t out = {0};
    for (int i = 0; i < 100; i++) {
        memset(&msg, 0, sizeof(msg));
        msg.payload.val.i = i;
        shm_ring_write(&ring, &msg);
    }
    int seen = 0;
    int last = -1;
    while (shm_ring_read(&ring, &seq, &out) >= 0) {
        assert_true(out.payload.val.i > last);
        last = (int)out.payload.val.i;
        seen++;
    }
    assert_int_equal(seen, 4); /* only the newest ring window survives */
    shmring_destroy(&ring);
}

static void test_multi_producer_positions(void** state) {
    (void)state;
    shm_ring_t* ring = (shm_ring_t*)*state;
    enum { PER_WRITER = 200 };
    for (int writer = 1; writer <= 2; writer++) {
        pid_t pid = fork();
        assert_true(pid >= 0);
        if (pid == 0) {
            for (int i = 0; i < PER_WRITER; i++) {
                stream_event_t msg = {0};
                msg.device_id = (uint32_t)writer;
                msg.payload.val.i = i;
                shm_ring_write(ring, &msg);
            }
            _exit(0);
        }
    }
    int status = 0;
    for (int i = 0; i < 2; i++) {
        pid_t reaped = wait(&status);
        assert_true(reaped > 0);
        assert_int_equal(WEXITSTATUS(status), 0);
    }
    uint64_t seq = 0;
    stream_event_t out = {0};
    int last[3] = {-1, -1, -1};
    int seen = 0;
    while (shm_ring_read(ring, &seq, &out) >= 0) {
        int writer = (int)out.device_id;
        assert_true(writer == 1 || writer == 2);
        assert_true((int)out.payload.val.i > last[writer]);
        last[writer] = (int)out.payload.val.i;
        seen++;
    }
    uint64_t written = atomic_load(&ring->hdr->total_writes);
    assert_int_equal((uint64_t)seen, written);
    assert_true(written >= 300);
}

static void test_edge_fd_send_recv(void** state) {
    (void)state;
    int pair[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    int fd = open("/dev/null", O_RDONLY);
    assert_true(fd >= 0);
    assert_int_equal(edge_fd_send(pair[0], fd), 0);
    int received = edge_fd_recv(pair[1]);
    assert_true(received >= 0);
    struct stat expected, actual;
    assert_int_equal(fstat(fd, &expected), 0);
    assert_int_equal(fstat(received, &actual), 0);
    assert_int_equal(actual.st_ino, expected.st_ino);
    close(received);
    close(fd);
    close(pair[0]);
    close(pair[1]);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_single_thread_read_write, setup, teardown),
        cmocka_unit_test_setup_teardown(test_multi_process_concurrency, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rejects_invalid_slot_counts, setup, teardown),
        cmocka_unit_test_setup_teardown(test_init_from_fd_validates_header, setup, teardown),
        cmocka_unit_test_setup_teardown(test_init_from_fd_keeps_stdin_open, setup, teardown),
        cmocka_unit_test_setup_teardown(test_init_from_fd_rejects_short_backing, setup, teardown),
        cmocka_unit_test_setup_teardown(test_stalled_writer_recovers, setup, teardown),
        cmocka_unit_test_setup_teardown(test_dropped_slot_skip_markers, setup, teardown),
        cmocka_unit_test_setup_teardown(test_name_is_nul_terminated, setup, teardown),
        cmocka_unit_test_setup_teardown(test_wraparound_small_ring, setup, teardown),
        cmocka_unit_test_setup_teardown(test_multi_producer_positions, setup, teardown),
        cmocka_unit_test_setup_teardown(test_edge_fd_send_recv, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}