/**
 * @file test_developer_manuals.c
 * @brief CMocka Unit & Physical Consistency Test for EdgeOS Secondary Developer Manuals (AEP-406)
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "datahub_priv.h"

#define MANUAL_TEST_PROD "manual_quickstart_bess"

static void get_repo_root(char *out, size_t max_len) {
    char cwd[1024];
    if (!getcwd(cwd, sizeof(cwd))) {
        snprintf(out, max_len, ".");
        return;
    }
    if (access("docs/manuals/secondary_developer_guide.md", R_OK) == 0) {
        snprintf(out, max_len, "%s", cwd);
    } else if (access("../docs/manuals/secondary_developer_guide.md", R_OK) == 0) {
        snprintf(out, max_len, "%s/..", cwd);
    } else if (access("../../docs/manuals/secondary_developer_guide.md", R_OK) == 0) {
        snprintf(out, max_len, "%s/../..", cwd);
    } else {
        snprintf(out, max_len, ".");
    }
}

static bool file_exists_and_contains(const char *path, const char *keyword) {
    FILE *fp = fopen(path, "r");
    if (!fp) return false;

    char buffer[1024];
    bool found = false;
    while (fgets(buffer, sizeof(buffer), fp)) {
        if (strstr(buffer, keyword)) {
            found = true;
            break;
        }
    }
    fclose(fp);
    return found;
}

static void test_manual_documents_exist(void **state) {
    (void)state;
    /* cwd holds at most 1023 chars; leave room for the "/../.." suffix. */
    char root[1024 + 6];
    get_repo_root(root, sizeof(root));

    char guide_path[2048];
    snprintf(guide_path, sizeof(guide_path), "%s/docs/manuals/secondary_developer_guide.md", root);
    assert_true(file_exists_and_contains(guide_path, "EdgeOS 嵌入式二次开发工程师手册"));
    assert_true(file_exists_and_contains(guide_path, "ADR-0010"));
    assert_true(file_exists_and_contains(guide_path, "标识分层"));
    assert_true(file_exists_and_contains(guide_path, "tools/scaffold.py"));
    assert_true(file_exists_and_contains(guide_path, "依赖倒置"));

    char layers_path[2048];
    snprintf(layers_path, sizeof(layers_path), "%s/docs/design/IDENTIFIER_LAYERS.md", root);
    assert_true(file_exists_and_contains(layers_path, "协议原生标识"));
    assert_true(file_exists_and_contains(layers_path, "稠密句柄"));
    assert_true(file_exists_and_contains(layers_path, "北向名称"));

    char qs_path[2048];
    snprintf(qs_path, sizeof(qs_path), "%s/docs/manuals/quickstart_5min.md", root);
    assert_true(file_exists_and_contains(qs_path, "5分钟极简上手指南"));
    assert_true(file_exists_and_contains(qs_path, "microgrid_box"));
    assert_true(file_exists_and_contains(qs_path, "tools/scaffold.py"));
}

static void test_manual_sdk_headers_available(void **state) {
    (void)state;
    char root[1024 + 6];
    get_repo_root(root, sizeof(root));

    char path[2048];
    snprintf(path, sizeof(path), "%s/sdk/c/include/edgeos/edgeos.h", root);
    assert_true(file_exists_and_contains(path, "edgeos_sdk_init"));

    snprintf(path, sizeof(path), "%s/sdk/c/include/edgeos/datahub.h", root);
    assert_true(file_exists_and_contains(path, "edgeos_datahub_t"));

    snprintf(path, sizeof(path), "%s/sdk/c/include/edgeos/driver.h", root);
    assert_true(file_exists_and_contains(path, "edgeos_driver_t"));

    snprintf(path, sizeof(path), "%s/sdk/c/include/edgeos/anti_corruption.h", root);
    assert_true(file_exists_and_contains(path, "edgeos_acl_entry_t"));
}

static void test_quickstart_scaffold_flow(void **state) {
    (void)state;
    char root[1024 + 6];
    get_repo_root(root, sizeof(root));

    char tmpl[] = "/tmp/edge_manual_quickstart_XXXXXX";
    char *sandbox = mkdtemp(tmpl);
    assert_non_null(sandbox);

    char cmd[8192];
    snprintf(cmd, sizeof(cmd),
             "python3 %s/tools/scaffold.py target %s --out %s > /dev/null 2>&1",
             root, MANUAL_TEST_PROD, sandbox);
    int rc = system(cmd);
    assert_int_equal(rc, 0);

    char path[2048];
    snprintf(path, sizeof(path), "%s/products/%s/product.yaml", sandbox, MANUAL_TEST_PROD);
    assert_true(file_exists_and_contains(path, "schema_version: 1"));

    snprintf(path, sizeof(path), "%s/targets/%s/app/main.c", sandbox, MANUAL_TEST_PROD);
    assert_true(file_exists_and_contains(path, "setvbuf(stdout, NULL, _IOLBF, 0)"));

    snprintf(path, sizeof(path), "%s/targets/%s/mappings/%s_point_mapping.yaml", sandbox,
             MANUAL_TEST_PROD, MANUAL_TEST_PROD);
    assert_true(file_exists_and_contains(path, "kind: edge_point_mapping"));

    snprintf(cmd, sizeof(cmd), "rm -rf %s", sandbox);
    rc = system(cmd);
    (void)rc;
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_manual_documents_exist),
        cmocka_unit_test(test_manual_sdk_headers_available),
        cmocka_unit_test(test_quickstart_scaffold_flow),
    };

    return cmocka_run_group_tests(tests, NULL, NULL);
}
