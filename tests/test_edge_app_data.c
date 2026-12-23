#define _GNU_SOURCE

#include <cmocka.h>

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "edge_app_data.h"

static char g_tmp[128];

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static int path_join(char *out, size_t cap, const char *a, const char *b) {
    int n = snprintf(out, cap, "%s/%s", a, b);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static int write_byte(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    ssize_t n = write(fd, "x", 1);
    close(fd);
    return n == 1 ? 0 : -1;
}

static int exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

static int make_chain(const char *root, const char *app_id, int levels, char *leaf, size_t cap) {
    char path[1024];
    if (path_join(path, sizeof(path), root, app_id) != 0) return -1;
    if (mkdir(path, 0755) != 0) return -1;
    for (int i = 0; i < levels; i++) {
        char next[1024];
        int n = snprintf(next, sizeof(next), "%s/d%d", path, i);
        if (n <= 0 || (size_t)n >= sizeof(next)) return -1;
        if (mkdir(next, 0755) != 0) return -1;
        memcpy(path, next, (size_t)n + 1);
    }
    int n = snprintf(leaf, cap, "%s/leaf", path);
    if (n <= 0 || (size_t)n >= cap) return -1;
    return write_byte(leaf);
}

static int setup(void **state) {
    (void)state;
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/edgec-app-data-XXXXXX");
    return mkdtemp(g_tmp) ? 0 : -1;
}

static int teardown(void **state) {
    (void)state;
    if (g_tmp[0] != '\0') nftw(g_tmp, remove_entry, 64, FTW_DEPTH | FTW_PHYS);
    return 0;
}

static void test_negative_roots_rejected(void **state) {
    (void)state;
    char app[512];
    char file[512];
    assert_int_equal(path_join(app, sizeof(app), g_tmp, "sample"), 0);
    assert_int_equal(mkdir(app, 0755), 0);
    assert_int_equal(path_join(file, sizeof(file), app, "keep"), 0);
    assert_int_equal(write_byte(file), 0);

    assert_int_equal(edge_app_data_purge(NULL, "sample"), -1);
    assert_int_equal(edge_app_data_purge("", "sample"), -1);
    assert_int_equal(edge_app_data_purge("relative/path", "sample"), -1);
    assert_int_equal(edge_app_data_purge("/", "sample"), -1);
    assert_int_equal(edge_app_data_purge("//", "sample"), -1);
    assert_int_equal(edge_app_data_purge("/.", "sample"), -1);
    assert_int_equal(edge_app_data_purge("/..", "sample"), -1);
    assert_int_equal(edge_app_data_purge("/tmp/..", "sample"), -1);
    assert_int_equal(edge_app_data_purge("/tmp//edgec", "sample"), -1);
    assert_int_equal(edge_app_data_purge("/tmp/edgec/", "sample"), -1);
    assert_true(exists(app));
    assert_true(exists(file));

    assert_int_equal(edge_app_data_purge(g_tmp, ""), -1);
    assert_int_equal(edge_app_data_purge(g_tmp, "."), -1);
    assert_int_equal(edge_app_data_purge(g_tmp, ".."), -1);
    assert_int_equal(edge_app_data_purge(g_tmp, "a/b"), -1);
    assert_int_equal(edge_app_data_purge(g_tmp, "missing"), 0);
}

static void test_symlinks_fail_closed_or_unlinked(void **state) {
    (void)state;
    char root[512];
    char app[512];
    char outside[512];
    char sentinel[512];
    assert_int_equal(path_join(root, sizeof(root), g_tmp, "root"), 0);
    assert_int_equal(mkdir(root, 0755), 0);
    assert_int_equal(path_join(outside, sizeof(outside), g_tmp, "outside"), 0);
    assert_int_equal(mkdir(outside, 0755), 0);
    assert_int_equal(path_join(sentinel, sizeof(sentinel), outside, "keep"), 0);
    assert_int_equal(write_byte(sentinel), 0);

    assert_int_equal(path_join(app, sizeof(app), root, "app"), 0);
    assert_int_equal(symlink(outside, app), 0);
    assert_int_equal(edge_app_data_purge(root, "app"), -1);
    assert_true(exists(sentinel));
    assert_true(exists(app));

    char root_link[512];
    assert_int_equal(path_join(root_link, sizeof(root_link), g_tmp, "rootlink"), 0);
    assert_int_equal(symlink(root, root_link), 0);
    assert_int_equal(edge_app_data_purge(root_link, "app"), -1);
    assert_true(exists(sentinel));

    char root3[512];
    char app3[512];
    char inner_link[512];
    assert_int_equal(path_join(root3, sizeof(root3), g_tmp, "root3"), 0);
    assert_int_equal(mkdir(root3, 0755), 0);
    assert_int_equal(path_join(app3, sizeof(app3), root3, "app"), 0);
    assert_int_equal(mkdir(app3, 0755), 0);
    assert_int_equal(path_join(inner_link, sizeof(inner_link), app3, "escape"), 0);
    assert_int_equal(symlink(outside, inner_link), 0);
    assert_int_equal(edge_app_data_purge(root3, "app"), 0);
    assert_false(exists(app3));
    assert_true(exists(sentinel));
    assert_true(exists(outside));
}

static void test_deep_nesting_capped(void **state) {
    (void)state;
    char leaf[1024];
    assert_int_equal(make_chain(g_tmp, "deep", 40, leaf, sizeof(leaf)), 0);
    assert_int_equal(edge_app_data_purge(g_tmp, "deep"), -1);
    assert_true(exists(leaf));

    char ok_leaf[1024];
    assert_int_equal(make_chain(g_tmp, "capok", 32, ok_leaf, sizeof(ok_leaf)), 0);
    assert_int_equal(edge_app_data_purge(g_tmp, "capok"), 0);
    assert_false(exists(ok_leaf));
    char ok_app[512];
    assert_int_equal(path_join(ok_app, sizeof(ok_app), g_tmp, "capok"), 0);
    assert_false(exists(ok_app));
}

static void test_prepare_and_usage(void **state) {
    (void)state;
    assert_int_equal(edge_app_data_prepare(NULL, "app", 12345, 12345), -1);
    assert_int_equal(edge_app_data_prepare(g_tmp, "", 12345, 12345), -1);
    assert_int_equal(edge_app_data_prepare(g_tmp, "app", 12345, 12345), 0);
    char app[512];
    assert_int_equal(path_join(app, sizeof(app), g_tmp, "app"), 0);
    struct stat st;
    assert_int_equal(stat(app, &st), 0);
    assert_true(S_ISDIR(st.st_mode));
    assert_int_equal(st.st_mode & 0777, 0700);
    assert_int_equal(st.st_uid, 12345);
    assert_int_equal(st.st_gid, 12345);
    uint64_t usage = 99;
    assert_int_equal(edge_app_data_usage(g_tmp, "app", &usage), 0);
    assert_int_equal(usage, 0);
    char file[600];
    assert_int_equal(path_join(file, sizeof(file), app, "a.db"), 0);
    assert_int_equal(write_byte(file), 0);
    char sub[600];
    assert_int_equal(path_join(sub, sizeof(sub), app, "sub"), 0);
    assert_int_equal(mkdir(sub, 0700), 0);
    char leaf[600];
    assert_int_equal(path_join(leaf, sizeof(leaf), sub, "b.db"), 0);
    assert_int_equal(write_byte(leaf), 0);
    assert_int_equal(edge_app_data_usage(g_tmp, "app", &usage), 0);
    assert_int_equal(usage, 2);
    assert_int_equal(edge_app_data_usage(g_tmp, "missing", &usage), 0);
    assert_int_equal(usage, 0);
    assert_int_equal(edge_app_data_usage(g_tmp, "app", NULL), -1);
    assert_int_equal(edge_app_data_purge(g_tmp, "app"), 0);
    assert_int_equal(edge_app_data_usage(g_tmp, "app", &usage), 0);
    assert_int_equal(usage, 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_negative_roots_rejected),
        cmocka_unit_test(test_symlinks_fail_closed_or_unlinked),
        cmocka_unit_test(test_deep_nesting_capped),
        cmocka_unit_test(test_prepare_and_usage),
    };
    return cmocka_run_group_tests(tests, setup, teardown);
}
