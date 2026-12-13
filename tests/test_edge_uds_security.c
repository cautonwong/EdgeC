/*
 * edge_uds_bind: a missing parent directory must report UV_ENOENT, not the
 * misleading raw -1 ("operation not permitted" via uv_strerror). The success
 * path must keep binding a mode-0660 socket.
 */
#include <cmocka.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <uv.h>

#include "edge_uds_security.h"

static int make_tmpdir(char *dir, size_t size) {
    strncpy(dir, "/tmp/edge-uds-test-XXXXXX", size);
    return mkdtemp(dir) != NULL ? 0 : -1;
}

/* libuv keeps using the handle until this runs; the pipe lives on the heap. */
static void _close_pipe(uv_handle_t *handle) {
    free(handle);
}

static void test_bind_creates_socket(void **state) {
    (void)state;
    char dir[64];
    assert_int_equal(make_tmpdir(dir, sizeof(dir)), 0);
    char path[128];
    snprintf(path, sizeof(path), "%s/edgec.sock", dir);

    uv_loop_t loop;
    uv_pipe_t *pipe = calloc(1, sizeof(*pipe));
    assert_non_null(pipe);
    assert_int_equal(uv_loop_init(&loop), 0);
    assert_int_equal(uv_pipe_init(&loop, pipe, 0), 0);
    assert_int_equal(edge_uds_bind(pipe, path, 0660), 0);

    struct stat st;
    assert_int_equal(stat(path, &st), 0);
    assert_true(S_ISSOCK(st.st_mode));
    assert_int_equal(st.st_mode & 0777, 0660);

    uv_close((uv_handle_t *)pipe, _close_pipe);
    uv_run(&loop, UV_RUN_DEFAULT);
    assert_int_equal(uv_loop_close(&loop), 0);
    unlink(path);
    rmdir(dir);
}

static void test_missing_parent_reports_enoent(void **state) {
    (void)state;
    char dir[64];
    assert_int_equal(make_tmpdir(dir, sizeof(dir)), 0);
    char path[160];
    snprintf(path, sizeof(path), "%s/missing/edgec.sock", dir);

    uv_loop_t loop;
    uv_pipe_t *pipe = calloc(1, sizeof(*pipe));
    assert_non_null(pipe);
    assert_int_equal(uv_loop_init(&loop), 0);
    assert_int_equal(uv_pipe_init(&loop, pipe, 0), 0);

    int rc = edge_uds_bind(pipe, path, 0660);
    assert_int_equal(rc, UV_ENOENT);
    assert_true(rc != UV_EPERM);
    assert_string_equal(uv_strerror(rc), "no such file or directory");
    assert_int_equal(access(path, F_OK), -1);

    uv_close((uv_handle_t *)pipe, _close_pipe);
    uv_run(&loop, UV_RUN_DEFAULT);
    assert_int_equal(uv_loop_close(&loop), 0);
    rmdir(dir);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_bind_creates_socket),
        cmocka_unit_test(test_missing_parent_reports_enoent),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
