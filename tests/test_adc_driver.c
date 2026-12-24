#define _GNU_SOURCE

#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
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

static void _send_frame_with_fd(int sock, const PipeMsg *msg, int fd) {
    struct msghdr mh;
    memset(&mh, 0, sizeof(mh));
    struct iovec iov = {.iov_base = (void *)msg, .iov_len = sizeof(*msg)};
    char control[CMSG_SPACE(sizeof(int))];
    memset(control, 0, sizeof(control));
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = control;
    mh.msg_controllen = sizeof(control);
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&mh);
    assert_non_null(cmsg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));
    assert_int_equal(sendmsg(sock, &mh, 0), (ssize_t)sizeof(*msg));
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

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_handshake_rejects_invalid_metadata),
        cmocka_unit_test(test_truncated_frame_is_rejected),
        cmocka_unit_test(test_valid_scm_rights_frame),
        cmocka_unit_test(test_negative_buffer_index_is_unsigned),
        cmocka_unit_test(test_mmap_failure_does_not_crash),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
