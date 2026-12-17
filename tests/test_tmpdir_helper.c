/* Release builds strip assert(); use check() below. */
#undef NDEBUG
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "test_tmpdir.h"

static int failures;

#define CHECK(cond, label)                                                                   \
    do {                                                                                     \
        if (cond) {                                                                          \
            printf("  PASS %s\n", label);                                                    \
        } else {                                                                             \
            printf("  FAIL %s\n", label);                                                    \
            failures++;                                                                      \
        }                                                                                    \
    } while (0)

static int capture_finish(test_tmpdir_t *td, int passed, char *out, size_t cap) {
    char capture[PATH_MAX];
    snprintf(capture, sizeof(capture), "/tmp/tmpdir_capture_%d.log", (int)getpid());
    int fd = open(capture, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    int saved = dup(STDERR_FILENO);
    if (saved < 0) {
        close(fd);
        unlink(capture);
        return -1;
    }
    fflush(stderr);
    if (dup2(fd, STDERR_FILENO) < 0) {
        close(saved);
        close(fd);
        unlink(capture);
        return -1;
    }
    int preserved = test_tmpdir_finish(td, passed);
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    close(fd);

    FILE *in = fopen(capture, "r");
    if (!in) return -1;
    size_t n = fread(out, 1, cap - 1, in);
    out[n] = '\0';
    fclose(in);
    unlink(capture);
    return preserved;
}

static int write_file(const char *dir, const char *name) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs("evidence\n", f);
    fclose(f);
    return 0;
}

static int path_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

int main(void) {
    unsetenv("EDGEC_CASE_TMPDIR");
    unsetenv("EDGEC_KEEP_FAIL_ARTIFACTS");

    /* 1. PASS removes the tree. */
    test_tmpdir_t pass_td;
    CHECK(test_tmpdir_create(&pass_td, "pass") == 0, "create under /tmp");
    CHECK(strncmp(pass_td.path, "/tmp/edgec_case_", strlen("/tmp/edgec_case_")) == 0,
          "default mkdtemp prefix");
    CHECK(write_file(pass_td.path, "artifact.txt") == 0, "write artifact in pass dir");
    CHECK(test_tmpdir_finish(&pass_td, 1) == 0, "PASS finish reports removed");
    CHECK(!path_exists(pass_td.path), "PASS removes tree");

    /* 2. FAIL preserves the tree and prints its path. */
    test_tmpdir_t fail_td;
    CHECK(test_tmpdir_create(&fail_td, "fail") == 0, "create fail dir");
    CHECK(write_file(fail_td.path, "evidence.txt") == 0, "write artifact in fail dir");
    char out[1024];
    int preserved = capture_finish(&fail_td, 0, out, sizeof(out));
    CHECK(preserved == 1, "FAIL finish reports preserved");
    CHECK(path_exists(fail_td.path), "FAIL preserves tree");
    char file_path[PATH_MAX];
    CHECK(test_tmpdir_path_join(&fail_td, "evidence.txt", file_path, sizeof(file_path)) == 0,
          "join preserved artifact path");
    CHECK(path_exists(file_path), "FAIL preserves inner artifact");
    CHECK(strstr(out, "EDGEC_TEST_TMPDIR_PRESERVED:") != NULL, "FAIL prints marker");
    CHECK(strstr(out, fail_td.path) != NULL, "FAIL prints preserved path");
    test_tmpdir_remove_tree(fail_td.path);

    /* 3. EDGEC_CASE_TMPDIR is honored as parent. */
    char parent[] = "/tmp/tmpdir_parent_XXXXXX";
    CHECK(mkdtemp(parent) != NULL, "create EDGEC_CASE_TMPDIR parent");
    setenv("EDGEC_CASE_TMPDIR", parent, 1);
    test_tmpdir_t case_td;
    CHECK(test_tmpdir_create(&case_td, "case") == 0, "create under EDGEC_CASE_TMPDIR");
    CHECK(strncmp(case_td.path, parent, strlen(parent)) == 0, "path is under parent");
    CHECK(strchr(case_td.path + strlen(parent), '/') != NULL, "per-test subdir under parent");
    CHECK(write_file(case_td.path, "x.txt") == 0, "write artifact in case dir");
    CHECK(test_tmpdir_finish(&case_td, 1) == 0, "PASS finish under case parent");
    CHECK(!path_exists(case_td.path), "PASS removes case subdir");
    CHECK(path_exists(parent), "case parent remains");
    unsetenv("EDGEC_CASE_TMPDIR");
    test_tmpdir_remove_tree(parent);

    /* 4. EDGEC_KEEP_FAIL_ARTIFACTS=1 preserves even on PASS. */
    setenv("EDGEC_KEEP_FAIL_ARTIFACTS", "1", 1);
    test_tmpdir_t keep_td;
    CHECK(test_tmpdir_create(&keep_td, "keep") == 0, "create keep dir");
    CHECK(write_file(keep_td.path, "keep.txt") == 0, "write artifact in keep dir");
    preserved = capture_finish(&keep_td, 1, out, sizeof(out));
    CHECK(preserved == 1, "KEEP env finish reports preserved");
    CHECK(path_exists(keep_td.path), "KEEP env preserves on PASS");
    CHECK(strstr(out, keep_td.path) != NULL, "KEEP env prints path");
    test_tmpdir_remove_tree(keep_td.path);
    unsetenv("EDGEC_KEEP_FAIL_ARTIFACTS");

    if (failures) {
        printf("TEST_TMPDIR_HELPER FAIL: %d failure(s)\n", failures);
        return 1;
    }
    printf("TEST_TMPDIR_HELPER PASS\n");
    return 0;
}
