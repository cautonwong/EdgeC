#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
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
    memset(&attached, 0, sizeof(attached));
    assert_int_equal(shmring_init_from_fd(&attached, shmring_get_fd(ring), ring->map_size), 0);
    assert_int_equal(attached.hdr->slot_count, ring->hdr->slot_count);
    munmap(attached.hdr, attached.map_size);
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

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_single_thread_read_write, setup, teardown),
        cmocka_unit_test_setup_teardown(test_multi_process_concurrency, setup, teardown),
        cmocka_unit_test_setup_teardown(test_rejects_invalid_slot_counts, setup, teardown),
        cmocka_unit_test_setup_teardown(test_init_from_fd_validates_header, setup, teardown),
        cmocka_unit_test_setup_teardown(test_name_is_nul_terminated, setup, teardown),
        cmocka_unit_test_setup_teardown(test_wraparound_small_ring, setup, teardown),
        cmocka_unit_test_setup_teardown(test_multi_producer_positions, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}