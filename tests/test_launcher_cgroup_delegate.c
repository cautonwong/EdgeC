#define _GNU_SOURCE

#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sandbox.h"

#define EXPECTED_SUBTREE "+memory +pids +cpu\n"

static void _write_empty(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(fd >= 0);
    close(fd);
}

static void _read_text(const char *path, char *out, size_t out_size) {
    int fd = open(path, O_RDONLY);
    assert_true(fd >= 0);
    ssize_t n = read(fd, out, out_size - 1);
    close(fd);
    assert_true(n >= 0);
    out[n] = '\0';
}

static int _remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static void _remove_tree(const char *path) {
    nftw(path, _remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

static void _make_root(char *tmp, size_t tmp_size, char *root, size_t root_size) {
    snprintf(tmp, tmp_size, "/tmp/edgec-cgroup-XXXXXX");
    assert_non_null(mkdtemp(tmp));
    snprintf(root, root_size, "%s/cgroup", tmp);
    assert_int_equal(mkdir(root, 0755), 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/cgroup.procs", root);
    _write_empty(path);
    snprintf(path, sizeof(path), "%s/cgroup.subtree_control", root);
    _write_empty(path);
}

static void test_delegation_sequence_top_down(void **state) {
    (void)state;
    char tmp[128];
    char root[256];
    _make_root(tmp, sizeof(tmp), root, sizeof(root));
    char daemon[512];
    char edgeos[512];
    char path[512];
    snprintf(daemon, sizeof(daemon), "%s/daemon", root);
    snprintf(edgeos, sizeof(edgeos), "%s/edgeos", root);
    assert_int_equal(mkdir(daemon, 0755), 0);
    assert_int_equal(mkdir(edgeos, 0755), 0);
    snprintf(path, sizeof(path), "%s/cgroup.procs", daemon);
    _write_empty(path);
    snprintf(path, sizeof(path), "%s/cgroup.subtree_control", edgeos);
    _write_empty(path);

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    assert_true(ifd >= 0);
    int wd_root = inotify_add_watch(ifd, root, IN_MODIFY);
    int wd_daemon = inotify_add_watch(ifd, daemon, IN_MODIFY);
    int wd_edgeos = inotify_add_watch(ifd, edgeos, IN_MODIFY);
    assert_true(wd_root >= 0 && wd_daemon >= 0 && wd_edgeos >= 0);

    assert_int_equal(launcher_cgroup_delegate(root), 0);

    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    const char *order[8];
    int order_count = 0;
    for (;;) {
        ssize_t n = read(ifd, buf, sizeof(buf));
        if (n <= 0) break;
        char *p = buf;
        while (p < buf + n) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            p += sizeof(*ev) + ev->len;
            assert_true((ev->mask & IN_MODIFY) != 0);
            assert_true(ev->len > 0);
            if (order_count >= 8) continue;
            if (ev->wd == wd_daemon && strcmp(ev->name, "cgroup.procs") == 0) {
                order[order_count++] = "daemon/cgroup.procs";
            } else if (ev->wd == wd_root && strcmp(ev->name, "cgroup.subtree_control") == 0) {
                order[order_count++] = "root/cgroup.subtree_control";
            } else if (ev->wd == wd_edgeos &&
                       strcmp(ev->name, "cgroup.subtree_control") == 0) {
                order[order_count++] = "edgeos/cgroup.subtree_control";
            }
        }
    }
    close(ifd);
    assert_int_equal(order_count, 3);
    assert_string_equal(order[0], "daemon/cgroup.procs");
    assert_string_equal(order[1], "root/cgroup.subtree_control");
    assert_string_equal(order[2], "edgeos/cgroup.subtree_control");

    char content[64];
    char expected_pid[32];
    snprintf(expected_pid, sizeof(expected_pid), "%d\n", (int)getpid());
    snprintf(path, sizeof(path), "%s/cgroup.procs", daemon);
    _read_text(path, content, sizeof(content));
    assert_string_equal(content, expected_pid);
    snprintf(path, sizeof(path), "%s/cgroup.subtree_control", root);
    _read_text(path, content, sizeof(content));
    assert_string_equal(content, EXPECTED_SUBTREE);
    snprintf(path, sizeof(path), "%s/cgroup.subtree_control", edgeos);
    _read_text(path, content, sizeof(content));
    assert_string_equal(content, EXPECTED_SUBTREE);
    _remove_tree(tmp);
}

static void test_delegation_creates_daemon_and_edgeos(void **state) {
    (void)state;
    char tmp[128];
    char root[256];
    _make_root(tmp, sizeof(tmp), root, sizeof(root));

    assert_int_equal(launcher_cgroup_delegate(root), 0);

    char path[512];
    char content[64];
    char expected_pid[32];
    snprintf(expected_pid, sizeof(expected_pid), "%d\n", (int)getpid());
    snprintf(path, sizeof(path), "%s/daemon/cgroup.procs", root);
    _read_text(path, content, sizeof(content));
    assert_string_equal(content, expected_pid);
    snprintf(path, sizeof(path), "%s/cgroup.subtree_control", root);
    _read_text(path, content, sizeof(content));
    assert_string_equal(content, EXPECTED_SUBTREE);
    snprintf(path, sizeof(path), "%s/edgeos/cgroup.subtree_control", root);
    _read_text(path, content, sizeof(content));
    assert_string_equal(content, EXPECTED_SUBTREE);
    _remove_tree(tmp);
}

static void test_delegation_skips_non_cgroup_root(void **state) {
    (void)state;
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "/tmp/edgec-cgroup-XXXXXX");
    assert_non_null(mkdtemp(tmp));

    assert_int_equal(launcher_cgroup_delegate(tmp), 0);

    char path[512];
    struct stat st;
    snprintf(path, sizeof(path), "%s/daemon", tmp);
    assert_int_equal(stat(path, &st), -1);
    assert_int_equal(errno, ENOENT);
    snprintf(path, sizeof(path), "%s/edgeos", tmp);
    assert_int_equal(stat(path, &st), -1);
    assert_int_equal(errno, ENOENT);
    _remove_tree(tmp);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_delegation_sequence_top_down),
        cmocka_unit_test(test_delegation_creates_daemon_and_edgeos),
        cmocka_unit_test(test_delegation_skips_non_cgroup_root),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
