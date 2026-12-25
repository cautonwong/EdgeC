#define _GNU_SOURCE

#include <cmocka.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "adc_driver.h"

extern volatile bool g_adc_running;

typedef struct {
    int calls;
    uint32_t tag_id;
    size_t count;
    float values[4];
} adc_capture_t;

static int _on_samples(void *ctx, uint32_t tag_id, const float *data, size_t count) {
    adc_capture_t *capture = (adc_capture_t *)ctx;
    if (!capture || !data) return -1;
    capture->calls++;
    capture->tag_id = tag_id;
    capture->count = count;
    for (size_t i = 0; i < count && i < 4; i++) capture->values[i] = data[i];
    return 0;
}

typedef struct {
    int fd;
    const adc_bus_port_t *bus;
} conn_args_t;

static void *_conn_thread(void *arg) {
    conn_args_t *args = (conn_args_t *)arg;
    adc_driver_handle_connection(args->fd, args->bus);
    return NULL;
}

static void _make_pair(int sv[2]) {
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
}

static void _send_handshake(int sock, uint32_t block_size, uint32_t buffer_count) {
    struct {
        uint32_t block_size;
        uint32_t buffer_count;
    } meta = {block_size, buffer_count};
    assert_int_equal(write(sock, &meta, sizeof(meta)), (ssize_t)sizeof(meta));
}

static void _send_bytes_with_fds(int sock, const void *data, size_t len, const int *fds,
                                 size_t fd_count) {
    struct msghdr mh;
    memset(&mh, 0, sizeof(mh));
    struct iovec iov = {.iov_base = (void *)data, .iov_len = len};
    char control[CMSG_SPACE(sizeof(int) * 2)];
    memset(control, 0, sizeof(control));
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = control;
    mh.msg_controllen = CMSG_SPACE(sizeof(int) * fd_count);
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&mh);
    assert_non_null(cmsg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int) * fd_count);
    memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * fd_count);
    assert_int_equal(sendmsg(sock, &mh, 0), (ssize_t)len);
}

static void _send_frame_with_fd(int sock, const PipeMsg *msg, int fd) {
    _send_bytes_with_fds(sock, msg, sizeof(*msg), &fd, 1);
}

static int _count_open_fds(void) {
    DIR *dir = opendir("/proc/self/fd");
    assert_non_null(dir);
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        count++;
    }
    closedir(dir);
    return count;
}

static bool _memfd_is_mapped(const char *name) {
    FILE *maps = fopen("/proc/self/maps", "r");
    assert_non_null(maps);
    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), maps) != NULL) {
        if (strstr(line, name) != NULL) {
            found = true;
            break;
        }
    }
    fclose(maps);
    return found;
}

static void _fill_pipe_msg(PipeMsg *msg, uint32_t tag_id, int32_t raw_buf_idx) {
    memset(msg, 0, sizeof(*msg));
    msg->tag_id = tag_id;
    msg->ts = 1234;
    msg->type = PIPEMSG_TYPE_SCALAR;
    memcpy((uint8_t *)msg + 60, &raw_buf_idx, sizeof(raw_buf_idx));
}

static int _join_with_timeout(pthread_t tid, int timeout_ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_timedjoin_np(tid, NULL, &ts);
}

static void _assert_handshake_rejected(uint32_t block_size, uint32_t buffer_count) {
    int sv[2];
    _make_pair(sv);
    _send_handshake(sv[0], block_size, buffer_count);
    adc_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    adc_bus_port_t bus = {.ctx = &capture, .samples = _on_samples};
    conn_args_t args = {.fd = sv[1], .bus = &bus};
    g_adc_running = true;
    pthread_t tid;
    assert_int_equal(pthread_create(&tid, NULL, _conn_thread, &args), 0);
    int joined = _join_with_timeout(tid, 300);
    if (joined != 0) {
        g_adc_running = false;
        assert_int_equal(shutdown(sv[0], SHUT_WR), 0);
        assert_int_equal(pthread_join(tid, NULL), 0);
    }
    g_adc_running = false;
    close(sv[0]);
    assert_int_equal(joined, 0);
    assert_int_equal(capture.calls, 0);
}

static void test_handshake_rejects_invalid_metadata(void **state) {
    (void)state;
    _assert_handshake_rejected(0, 4);
    _assert_handshake_rejected(UINT32_MAX, 4);
    _assert_handshake_rejected(4, 0);
    _assert_handshake_rejected(4, 17);
}

static void test_truncated_frame_is_rejected(void **state) {
    (void)state;
    int sv[2];
    _make_pair(sv);
    _send_handshake(sv[0], 4, 2);
    const uint8_t partial[10] = {0xAA, 0xBB, 0xCC};
    assert_int_equal(write(sv[0], partial, sizeof(partial)), (ssize_t)sizeof(partial));
    assert_int_equal(shutdown(sv[0], SHUT_WR), 0);

    adc_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    adc_bus_port_t bus = {.ctx = &capture, .samples = _on_samples};
    g_adc_running = true;
    adc_driver_handle_connection(sv[1], &bus);
    g_adc_running = false;
    close(sv[0]);
    assert_int_equal(capture.calls, 0);
}

static void _run_valid_frame_case(int32_t raw_buf_idx) {
    int sv[2];
    _make_pair(sv);
    _send_handshake(sv[0], 4, 16);

    int mfd = memfd_create("adc_driver_test", 0);
    assert_true(mfd >= 0);
    const float values[4] = {1.5f, -2.0f, 3.25f, 4.0f};
    assert_int_equal(write(mfd, values, sizeof(values)), (ssize_t)sizeof(values));

    const uint32_t tag_id = 0x20000200u;
    PipeMsg msg;
    _fill_pipe_msg(&msg, tag_id, raw_buf_idx);
    _send_frame_with_fd(sv[0], &msg, mfd);
    close(mfd);
    assert_int_equal(shutdown(sv[0], SHUT_WR), 0);

    adc_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    adc_bus_port_t bus = {.ctx = &capture, .samples = _on_samples};
    g_adc_running = true;
    adc_driver_handle_connection(sv[1], &bus);
    g_adc_running = false;
    close(sv[0]);

    assert_int_equal(capture.calls, 1);
    assert_int_equal(capture.tag_id, tag_id);
    assert_int_equal(capture.count, 4);
    for (size_t i = 0; i < 4; i++) assert_float_equal(capture.values[i], values[i], 0.0001f);
}

static void test_valid_scm_rights_frame(void **state) {
    (void)state;
    _run_valid_frame_case(0);
}

static void test_negative_buffer_index_is_unsigned(void **state) {
    (void)state;
    _run_valid_frame_case(-1);
}

static void test_mmap_failure_does_not_crash(void **state) {
    (void)state;
    int sv[2];
    _make_pair(sv);
    _send_handshake(sv[0], 4, 2);

    int pipe_fds[2];
    assert_int_equal(pipe(pipe_fds), 0);
    PipeMsg msg;
    _fill_pipe_msg(&msg, 0x20000201u, 0);
    _send_frame_with_fd(sv[0], &msg, pipe_fds[0]);
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    assert_int_equal(shutdown(sv[0], SHUT_WR), 0);

    adc_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    adc_bus_port_t bus = {.ctx = &capture, .samples = _on_samples};
    g_adc_running = true;
    adc_driver_handle_connection(sv[1], &bus);
    g_adc_running = false;
    close(sv[0]);
    assert_int_equal(capture.calls, 0);
}

static void test_small_buffer_count_negative_index_no_leak(void **state) {
    (void)state;
    int fds_before = _count_open_fds();
    int sv[2];
    _make_pair(sv);
    _send_handshake(sv[0], 4, 2);

    int mfd = memfd_create("adc_driver_test", 0);
    assert_true(mfd >= 0);
    const float values[4] = {5.0f, 6.0f, 7.0f, 8.0f};
    assert_int_equal(write(mfd, values, sizeof(values)), (ssize_t)sizeof(values));

    PipeMsg msg;
    _fill_pipe_msg(&msg, 0x20000202u, -1);
    _send_frame_with_fd(sv[0], &msg, mfd);
    close(mfd);
    assert_int_equal(shutdown(sv[0], SHUT_WR), 0);

    adc_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    adc_bus_port_t bus = {.ctx = &capture, .samples = _on_samples};
    g_adc_running = true;
    adc_driver_handle_connection(sv[1], &bus);
    g_adc_running = false;
    close(sv[0]);

    assert_int_equal(capture.calls, 1);
    assert_float_equal(capture.values[0], values[0], 0.0001f);
    assert_false(_memfd_is_mapped("adc_driver_test"));
    assert_int_equal(_count_open_fds(), fds_before);
}

static void test_truncated_frame_closes_received_fd(void **state) {
    (void)state;
    int fds_before = _count_open_fds();
    int sv[2];
    _make_pair(sv);
    _send_handshake(sv[0], 4, 2);

    int mfd = memfd_create("adc_driver_test", 0);
    assert_true(mfd >= 0);
    const uint8_t partial[10] = {0xAA, 0xBB, 0xCC};
    _send_bytes_with_fds(sv[0], partial, sizeof(partial), &mfd, 1);
    close(mfd);
    assert_int_equal(shutdown(sv[0], SHUT_WR), 0);

    adc_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    adc_bus_port_t bus = {.ctx = &capture, .samples = _on_samples};
    g_adc_running = true;
    adc_driver_handle_connection(sv[1], &bus);
    g_adc_running = false;
    close(sv[0]);

    assert_int_equal(capture.calls, 0);
    assert_false(_memfd_is_mapped("adc_driver_test"));
    assert_int_equal(_count_open_fds(), fds_before);
}

static void test_multi_fd_scm_rights_closes_extra_fd(void **state) {
    (void)state;
    int fds_before = _count_open_fds();
    int sv[2];
    _make_pair(sv);
    _send_handshake(sv[0], 4, 2);

    int mfd1 = memfd_create("adc_driver_test", 0);
    int mfd2 = memfd_create("adc_driver_test_extra", 0);
    assert_true(mfd1 >= 0 && mfd2 >= 0);
    const float values[4] = {9.0f, -1.5f, 2.25f, 0.5f};
    assert_int_equal(write(mfd1, values, sizeof(values)), (ssize_t)sizeof(values));
    const float extra[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    assert_int_equal(write(mfd2, extra, sizeof(extra)), (ssize_t)sizeof(extra));

    PipeMsg msg;
    _fill_pipe_msg(&msg, 0x20000203u, 0);
    int fds[2] = {mfd1, mfd2};
    _send_bytes_with_fds(sv[0], &msg, sizeof(msg), fds, 2);
    close(mfd1);
    close(mfd2);
    assert_int_equal(shutdown(sv[0], SHUT_WR), 0);

    adc_capture_t capture;
    memset(&capture, 0, sizeof(capture));
    adc_bus_port_t bus = {.ctx = &capture, .samples = _on_samples};
    g_adc_running = true;
    adc_driver_handle_connection(sv[1], &bus);
    g_adc_running = false;
    close(sv[0]);

    assert_int_equal(capture.calls, 1);
    assert_float_equal(capture.values[0], values[0], 0.0001f);
    assert_false(_memfd_is_mapped("adc_driver_test_extra"));
    assert_false(_memfd_is_mapped("adc_driver_test"));
    assert_int_equal(_count_open_fds(), fds_before);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_handshake_rejects_invalid_metadata),
        cmocka_unit_test(test_truncated_frame_is_rejected),
        cmocka_unit_test(test_valid_scm_rights_frame),
        cmocka_unit_test(test_negative_buffer_index_is_unsigned),
        cmocka_unit_test(test_mmap_failure_does_not_crash),
        cmocka_unit_test(test_small_buffer_count_negative_index_no_leak),
        cmocka_unit_test(test_truncated_frame_closes_received_fd),
        cmocka_unit_test(test_multi_fd_scm_rights_closes_extra_fd),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
