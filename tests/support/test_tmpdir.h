/**
 * @file test_tmpdir.h
 * @brief Per-test temp directory that is deleted on PASS and kept on FAIL.
 *
 * Creation uses EDGEC_CASE_TMPDIR (a unique subdirectory under it) when set,
 * otherwise mkdtemp("/tmp/edgec_case_XXXXXX"). Cleanup removes the tree on
 * PASS, or preserves it and prints its path on FAIL / when
 * EDGEC_KEEP_FAIL_ARTIFACTS=1.
 */
#ifndef EDGEC_TEST_TMPDIR_H
#define EDGEC_TEST_TMPDIR_H

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct {
    char path[PATH_MAX];
    int active;
} test_tmpdir_t;

static inline int test_tmpdir_remove_tree(const char *path) {
    if (!path) return -1;
    DIR *dir = opendir(path);
    if (!dir) {
        if (errno == ENOENT) return 0;
        return unlink(path) == 0 ? 0 : -1;
    }
    struct dirent *entry;
    int rc = 0;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char child[PATH_MAX];
        if (snprintf(child, sizeof(child), "%s/%s", path, entry->d_name) >= (int)sizeof(child)) {
            rc = -1;
            continue;
        }
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (test_tmpdir_remove_tree(child) != 0) rc = -1;
        } else if (unlink(child) != 0) {
            rc = -1;
        }
    }
    closedir(dir);
    if (rmdir(path) != 0) rc = -1;
    return rc;
}

static inline int test_tmpdir_create(test_tmpdir_t *td, const char *tag) {
    if (!td) return -1;
    memset(td, 0, sizeof(*td));
    const char *base = getenv("EDGEC_CASE_TMPDIR");
    char tmpl[PATH_MAX];
    if (base && base[0] != '\0') {
        struct stat st;
        if (stat(base, &st) != 0) {
            if (mkdir(base, 0700) != 0 && errno != EEXIST) return -1;
        } else if (!S_ISDIR(st.st_mode)) {
            return -1;
        }
        int n = snprintf(tmpl, sizeof(tmpl), "%s/%s_XXXXXX", base, tag ? tag : "case");
        if (n < 0 || n >= (int)sizeof(tmpl)) return -1;
    } else {
        int n = snprintf(tmpl, sizeof(tmpl), "/tmp/edgec_case_XXXXXX");
        if (n < 0 || n >= (int)sizeof(tmpl)) return -1;
    }
    char *made = mkdtemp(tmpl);
    if (!made) return -1;
    if (snprintf(td->path, sizeof(td->path), "%s", made) >= (int)sizeof(td->path)) {
        test_tmpdir_remove_tree(made);
        return -1;
    }
    td->active = 1;
    return 0;
}

static inline const char *test_tmpdir_path(const test_tmpdir_t *td) {
    return td ? td->path : NULL;
}

static inline int test_tmpdir_path_join(const test_tmpdir_t *td, const char *name, char *out,
                                        size_t cap) {
    if (!td || !name || !out || cap == 0) return -1;
    return snprintf(out, cap, "%s/%s", td->path, name) >= (int)cap ? -1 : 0;
}

/* Returns 1 when the directory was preserved, 0 when removed. */
static inline int test_tmpdir_finish(test_tmpdir_t *td, int passed) {
    if (!td || !td->active) return 0;
    const char *keep = getenv("EDGEC_KEEP_FAIL_ARTIFACTS");
    int keep_env = keep && keep[0] != '\0' && strcmp(keep, "0") != 0;
    if (!passed || keep_env) {
        fprintf(stderr, "EDGEC_TEST_TMPDIR_PRESERVED: %s\n", td->path);
        fflush(stderr);
        td->active = 0;
        return 1;
    }
    test_tmpdir_remove_tree(td->path);
    td->active = 0;
    return 0;
}

#endif /* EDGEC_TEST_TMPDIR_H */
