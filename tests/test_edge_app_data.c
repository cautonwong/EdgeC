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

#include <sys/wait.h>
#include "edge_app_data.h"
#include "edge_app_package_store.h"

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

static uint64_t entry_bytes(const char *path) {
    struct stat st;
    assert_int_equal(stat(path, &st), 0);
    uint64_t blocks = st.st_blocks > 0 ? (uint64_t)st.st_blocks * 512ULL : 0;
    uint64_t size = st.st_size > 0 ? (uint64_t)st.st_size : 0;
    return blocks > size ? blocks : size;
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
    if (geteuid() == 0) {
        assert_int_equal(st.st_uid, 12345);
        assert_int_equal(st.st_gid, 12345);
    } else {
        assert_int_equal(st.st_uid, geteuid());
    }
    uint64_t usage = 99;
    assert_int_equal(edge_app_data_usage(g_tmp, "app", &usage), 0);
    assert_int_equal(usage, entry_bytes(app));
    char file[600];
    assert_int_equal(path_join(file, sizeof(file), app, "a.db"), 0);
    assert_int_equal(write_byte(file), 0);
    char sub[600];
    assert_int_equal(path_join(sub, sizeof(sub), app, "sub"), 0);
    assert_int_equal(mkdir(sub, 0700), 0);
    char leaf[600];
    assert_int_equal(path_join(leaf, sizeof(leaf), sub, "b.db"), 0);
    assert_int_equal(write_byte(leaf), 0);
    uint64_t expected = entry_bytes(app) + entry_bytes(file) + entry_bytes(sub) + entry_bytes(leaf);
    assert_int_equal(edge_app_data_usage(g_tmp, "app", &usage), 0);
    assert_int_equal(usage, expected);
    assert_int_equal(edge_app_data_usage(g_tmp, "missing", &usage), 0);
    assert_int_equal(usage, 0);
    assert_int_equal(edge_app_data_usage(g_tmp, "app", NULL), -1);
    assert_int_equal(edge_app_data_purge(g_tmp, "app"), 0);
    assert_int_equal(edge_app_data_usage(g_tmp, "app", &usage), 0);
    assert_int_equal(usage, 0);
}

static void test_prepare_nested_missing_parents_and_symlink(void **state) {
    (void)state;
    char nested[512];
    snprintf(nested, sizeof(nested), "%s/missing/a/b", g_tmp);
    assert_int_equal(edge_app_data_prepare(nested, "app", 4321, 4321), 0);
    char app[600];
    assert_int_equal(path_join(app, sizeof(app), nested, "app"), 0);
    struct stat st;
    assert_int_equal(stat(app, &st), 0);
    assert_true(S_ISDIR(st.st_mode));
    assert_int_equal(st.st_mode & 0777, 0700);
    if (geteuid() == 0) {
        assert_int_equal(st.st_uid, 4321);
        assert_int_equal(st.st_gid, 4321);
    } else {
        assert_int_equal(st.st_uid, geteuid());
    }

    char outside[512];
    char link_root[512];
    assert_int_equal(path_join(outside, sizeof(outside), g_tmp, "outside-root"), 0);
    assert_int_equal(mkdir(outside, 0755), 0);
    assert_int_equal(path_join(link_root, sizeof(link_root), g_tmp, "link-root"), 0);
    assert_int_equal(symlink(outside, link_root), 0);
    assert_int_equal(edge_app_data_prepare(link_root, "app", 4321, 4321), -1);
    char escaped[600];
    assert_int_equal(path_join(escaped, sizeof(escaped), outside, "app"), 0);
    assert_false(exists(escaped));
}

static int nonroot_prepare_child(const char *root) {
    if (setgid(65534) != 0 || setuid(65534) != 0) return 77;
    return edge_app_data_prepare(root, "app", 12345, 12345) == 0 ? 0 : 1;
}

static int run_nonroot_prepare(const char *root, uint32_t uid, uint32_t gid) {
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        if (setgid(65534) != 0 || setuid(65534) != 0) _exit(77);
        _exit(edge_app_data_prepare(root, "app", uid, gid) == 0 ? 0 : 1);
    }
    int status = 0;
    assert_int_equal(waitpid(pid, &status, 0), pid);
    assert_true(WIFEXITED(status));
    return WEXITSTATUS(status);
}

static void test_prepare_nonroot_second_launch_after_launcher_chown(void **state) {
    (void)state;
    if (geteuid() != 0) {
        skip();
        return;
    }
    assert_int_equal(chmod(g_tmp, 0755), 0);
    char root[512];
    assert_int_equal(path_join(root, sizeof(root), g_tmp, "nrt2"), 0);
    assert_int_equal(mkdir(root, 0700), 0);
    assert_int_equal(chown(root, 65534, 65534), 0);
    assert_int_equal(chmod(root, 0700), 0);
    assert_int_equal(run_nonroot_prepare(root, 12345, 12345), 0);
    char app[600];
    assert_int_equal(path_join(app, sizeof(app), root, "app"), 0);
    struct stat st;
    assert_int_equal(stat(app, &st), 0);
    assert_int_equal(st.st_uid, 65534);

    /* Launcher chowns the dir to the sandbox UID/GID after launch #1. */
    assert_int_equal(chown(app, 12345, 12345), 0);
    assert_int_equal(chmod(app, 0700), 0);
    assert_int_equal(run_nonroot_prepare(root, 12345, 12345), 0);
    assert_int_equal(stat(app, &st), 0);
    assert_int_equal(st.st_uid, 12345);
    assert_int_equal(st.st_gid, 12345);

    /* Wrong owner and wrong mode remain fail-closed on the 2nd launch. */
    assert_int_equal(chown(app, 12346, 12345), 0);
    assert_int_equal(run_nonroot_prepare(root, 12345, 12345), 1);
    assert_int_equal(chown(app, 12345, 12345), 0);
    assert_int_equal(chmod(app, 0755), 0);
    assert_int_equal(run_nonroot_prepare(root, 12345, 12345), 1);
    assert_int_equal(chmod(app, 0700), 0);

    /* A symlinked app dir fails closed even if its target matches ownership. */
    char outside[512];
    char root3[512];
    char link_app[600];
    assert_int_equal(path_join(outside, sizeof(outside), g_tmp, "nrt2-out"), 0);
    assert_int_equal(mkdir(outside, 0700), 0);
    assert_int_equal(chown(outside, 65534, 65534), 0);
    assert_int_equal(path_join(root3, sizeof(root3), g_tmp, "nrt3"), 0);
    assert_int_equal(mkdir(root3, 0700), 0);
    assert_int_equal(chown(root3, 65534, 65534), 0);
    assert_int_equal(path_join(link_app, sizeof(link_app), root3, "app"), 0);
    assert_int_equal(symlink(outside, link_app), 0);
    assert_int_equal(run_nonroot_prepare(root3, 12345, 12345), 1);
}

static int write_blob(const char *path, const void *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    const uint8_t *p = data;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n <= 0) {
            close(fd);
            return -1;
        }
        off += (size_t)n;
    }
    return close(fd);
}

static void test_package_store_missing_root_symlinks_and_purge(void **state) {
    (void)state;
    assert_int_equal(chmod(g_tmp, 0755), 0);
    const char blob[] = "EDGEAPP1-package-store-test";
    const size_t blob_len = sizeof(blob) - 1;
    char root[512];
    snprintf(root, sizeof(root), "%s/pkg/nested/apps", g_tmp);
    assert_int_equal(edge_app_package_store_stage(root, "app", blob, blob_len, 1), 0);
    char pkg[700];
    char manifest[700];
    char noprev[700];
    assert_int_equal(path_join(pkg, sizeof(pkg), root, "app/package.eapp"), 0);
    assert_int_equal(path_join(manifest, sizeof(manifest), root, "app/manifest.json"), 0);
    assert_int_equal(path_join(noprev, sizeof(noprev), root, "app/manifest.json.noprev"), 0);
    assert_true(exists(pkg));
    assert_true(exists(noprev));
    uint8_t got[64];
    int fd = open(pkg, O_RDONLY);
    assert_true(fd >= 0);
    ssize_t got_len = read(fd, got, sizeof(got));
    close(fd);
    assert_int_equal(got_len, (ssize_t)blob_len);
    assert_memory_equal(got, blob, blob_len);
    assert_int_equal(edge_app_package_store_commit(root, "app", 0), 0);
    assert_false(exists(noprev));

    /* Purge removes every package/manifest artifact so rmdir can succeed. */
    char pkg_prev[700], pkg_noprev[700], manifest_prev[700], manifest_noprev[700];
    assert_int_equal(path_join(pkg_prev, sizeof(pkg_prev), root, "app/package.eapp.prev"), 0);
    assert_int_equal(path_join(pkg_noprev, sizeof(pkg_noprev), root, "app/package.eapp.noprev"), 0);
    assert_int_equal(path_join(manifest_prev, sizeof(manifest_prev), root,
                               "app/manifest.json.prev"), 0);
    assert_int_equal(path_join(manifest_noprev, sizeof(manifest_noprev), root,
                               "app/manifest.json.noprev"), 0);
    assert_int_equal(write_blob(manifest, "{}", 2), 0);
    assert_int_equal(write_blob(pkg_prev, "prev", 4), 0);
    assert_int_equal(write_blob(pkg_noprev, "", 0), 0);
    assert_int_equal(write_blob(manifest_prev, "{}", 2), 0);
    assert_int_equal(write_blob(manifest_noprev, "", 0), 0);
    assert_int_equal(edge_app_package_store_purge(root, "app"), 0);
    assert_false(exists(pkg));
    assert_false(exists(manifest));
    assert_false(exists(pkg_prev));
    assert_false(exists(pkg_noprev));
    assert_false(exists(manifest_prev));
    assert_false(exists(manifest_noprev));
    char appdir[700];
    assert_int_equal(path_join(appdir, sizeof(appdir), root, "app"), 0);
    assert_int_equal(rmdir(appdir), 0);
    assert_int_equal(edge_app_package_store_purge(root, "app"), 0);

    /* Symlinked apps_root component and symlinked app dir fail closed. */
    char outside[512];
    char sentinel[600];
    assert_int_equal(path_join(outside, sizeof(outside), g_tmp, "pkg-out"), 0);
    assert_int_equal(mkdir(outside, 0755), 0);
    assert_int_equal(path_join(sentinel, sizeof(sentinel), outside, "keep"), 0);
    assert_int_equal(write_byte(sentinel), 0);
    char link_root[512];
    assert_int_equal(path_join(link_root, sizeof(link_root), g_tmp, "pkg-linkroot"), 0);
    assert_int_equal(symlink(outside, link_root), 0);
    assert_int_equal(edge_app_package_store_stage(link_root, "app", blob, blob_len, 1), -1);
    char escaped[700];
    assert_int_equal(path_join(escaped, sizeof(escaped), outside, "app/package.eapp"), 0);
    assert_false(exists(escaped));
    assert_true(exists(sentinel));

    char root2[512];
    char link_app[600];
    assert_int_equal(path_join(root2, sizeof(root2), g_tmp, "pkg2"), 0);
    assert_int_equal(mkdir(root2, 0755), 0);
    assert_int_equal(path_join(link_app, sizeof(link_app), root2, "app"), 0);
    assert_int_equal(symlink(outside, link_app), 0);
    assert_int_equal(edge_app_package_store_stage(root2, "app", blob, blob_len, 1), -1);
    assert_false(exists(escaped));

    /* Symlinked .noprev marker fails closed and does not touch its target. */
    char root3[512];
    char app3[600];
    char noprev_link[700];
    char link_target[600];
    assert_int_equal(path_join(root3, sizeof(root3), g_tmp, "pkg3"), 0);
    assert_int_equal(mkdir(root3, 0755), 0);
    assert_int_equal(path_join(app3, sizeof(app3), root3, "app"), 0);
    assert_int_equal(mkdir(app3, 0755), 0);
    assert_int_equal(path_join(link_target, sizeof(link_target), outside, "marker-target"), 0);
    assert_int_equal(write_byte(link_target), 0);
    assert_int_equal(path_join(noprev_link, sizeof(noprev_link), app3,
                               "manifest.json.noprev"), 0);
    assert_int_equal(symlink(link_target, noprev_link), 0);
    assert_int_equal(edge_app_package_store_stage(root3, "app", blob, blob_len, 1), -1);
    char staged[700];
    assert_int_equal(path_join(staged, sizeof(staged), app3, "package.eapp"), 0);
    assert_false(exists(staged));
    assert_true(exists(link_target));
}

static void test_prepare_nonroot_tolerates_chown_eperm(void **state) {
    (void)state;
    if (geteuid() != 0) {
        skip();
        return;
    }
    assert_int_equal(chmod(g_tmp, 0755), 0);
    char root[512];
    assert_int_equal(path_join(root, sizeof(root), g_tmp, "nrt"), 0);
    assert_int_equal(mkdir(root, 0700), 0);
    assert_int_equal(chown(root, 65534, 65534), 0);
    assert_int_equal(chmod(root, 0700), 0);
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) _exit(nonroot_prepare_child(root));
    int status = 0;
    assert_int_equal(waitpid(pid, &status, 0), pid);
    assert_true(WIFEXITED(status));
    assert_int_equal(WEXITSTATUS(status), 0);
    char app[600];
    assert_int_equal(path_join(app, sizeof(app), root, "app"), 0);
    struct stat st;
    assert_int_equal(stat(app, &st), 0);
    assert_true(S_ISDIR(st.st_mode));
    assert_int_equal(st.st_mode & 0777, 0700);
    assert_int_equal(st.st_uid, 65534);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_negative_roots_rejected),
        cmocka_unit_test(test_symlinks_fail_closed_or_unlinked),
        cmocka_unit_test(test_deep_nesting_capped),
        cmocka_unit_test(test_prepare_and_usage),
        cmocka_unit_test(test_prepare_nested_missing_parents_and_symlink),
        cmocka_unit_test(test_prepare_nonroot_tolerates_chown_eperm),
        cmocka_unit_test(test_prepare_nonroot_second_launch_after_launcher_chown),
        cmocka_unit_test(test_package_store_missing_root_symlinks_and_purge),
    };
    return cmocka_run_group_tests(tests, setup, teardown);
}
