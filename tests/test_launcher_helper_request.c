/* Release 构建带 -DNDEBUG，assert() 会被抹成空语句 → 测试变空壳 */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../targets/edgeos-launcher/helper_request.h"

static helper_request_t base_request(uint32_t op) {
    helper_request_t r;
    memset(&r, 0, sizeof(r));
    r.magic = HELPER_MAGIC;
    r.version = HELPER_VERSION;
    r.op = op;
    r.uid = 20000;
    r.gid = 20000;
    strcpy(r.app_id, "iems-1");
    return r;
}

static helper_request_t base_spawn(uint32_t target_kind) {
    helper_request_t r = base_request(HELPER_OP_SPAWN);
    r.flags = HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_MINIMAL;
    r.target_kind = target_kind;
    strcpy(r.spec.app_id, "iems-1");
    r.spec.uid = r.uid;
    r.spec.gid = r.gid;
    r.spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    r.spec.pids_max = 8;
    r.spec.mem_max_bytes = 4u * 1024u * 1024u;
    return r;
}

static void set_spawn_tail(helper_request_t *r) {
    r->argv_count = 2;
    r->env_count = 1;
    r->egress_count = 1;
    r->spec.argv_count = r->argv_count;
    r->spec.env_count = r->env_count;
    r->payload_len = 0;
}

static void test_spawn_valid_and_version(void) {
    helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
    assert(helper_request_validate(&r) == 0);
    r.magic = 0x12345678u;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.version = 2;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.error_code = 1u;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.reserved = 1;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.op = 99;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.op = HELPER_OP_NONE;
    assert(helper_request_validate(&r) < 0);
    helper_request_t ping = base_request(HELPER_OP_PING);
    assert(helper_request_validate(&ping) == 0);
    ping.payload_len = 1;
    assert(helper_request_validate(&ping) < 0);
    ping = base_request(HELPER_OP_PING);
    ping.fd_count = 1;
    assert(helper_request_validate(&ping) < 0);
    ping = base_request(HELPER_OP_PING);
    ping.target_kind = HELPER_TARGET_APP_HOST;
    assert(helper_request_validate(&ping) < 0);
}

static void test_uid_gid_pool_boundaries(void) {
    const uint32_t cases[] = {0, 19999, 20000, 29999, 30000, 65534};
    const int expect[] = {-1, -1, 0, 0, -1, -1};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
        r.uid = cases[i];
        r.spec.uid = cases[i];
        int rc = helper_request_validate(&r);
        assert((rc == 0) == (expect[i] == 0));
        r = base_spawn(HELPER_TARGET_APP_HOST);
        r.gid = cases[i];
        r.spec.gid = cases[i];
        rc = helper_request_validate(&r);
        assert((rc == 0) == (expect[i] == 0));
    }
}

static void test_uid_gid_pool_boundaries_non_spawn(void) {
    const uint32_t ops[] = {HELPER_OP_PREPARE_DATA_DIR, HELPER_OP_QUERY_USAGE};
    const uint32_t cases[] = {0, 19999, 20000, 29999, 30000};
    const int expect[] = {-1, -1, 0, 0, -1};
    for (size_t o = 0; o < sizeof(ops) / sizeof(ops[0]); o++) {
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            helper_request_t r = base_request(ops[o]);
            r.uid = cases[i];
            int rc = helper_request_validate(&r);
            assert((rc == 0) == (expect[i] == 0));
            r = base_request(ops[o]);
            r.gid = cases[i];
            rc = helper_request_validate(&r);
            assert((rc == 0) == (expect[i] == 0));
        }
    }
}

static void test_app_id_charset_and_traversal(void) {
    static const char *bad[] = {"", ".", "../etc", "a/b", "a..b", "bad id", "a\\b"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
        memset(r.app_id, 0, sizeof(r.app_id));
        memset(r.spec.app_id, 0, sizeof(r.spec.app_id));
        snprintf(r.app_id, sizeof(r.app_id), "%s", bad[i]);
        snprintf(r.spec.app_id, sizeof(r.spec.app_id), "%s", bad[i]);
        assert(helper_request_validate(&r) < 0);
    }
    /* Spec grammar accepts [a-zA-Z0-9_.-]; these were previously rejected. */
    static const char *good[] = {"a_b-9", "UPPER", "a.b", "-lead", "_lead"};
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
        memset(r.app_id, 0, sizeof(r.app_id));
        memset(r.spec.app_id, 0, sizeof(r.spec.app_id));
        snprintf(r.app_id, sizeof(r.app_id), "%s", good[i]);
        snprintf(r.spec.app_id, sizeof(r.spec.app_id), "%s", good[i]);
        assert(helper_request_validate(&r) == 0);
    }
    helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
    memset(r.app_id, 'a', sizeof(r.app_id));
    memset(r.spec.app_id, 'a', sizeof(r.spec.app_id));
    assert(helper_request_validate(&r) < 0); /* 64 bytes, no NUL within bound */
    r = base_spawn(HELPER_TARGET_APP_HOST);
    memset(r.app_id, 'a', HELPER_APP_ID_MAX - 1);
    memset(r.spec.app_id, 'a', HELPER_APP_ID_MAX - 1);
    r.app_id[HELPER_APP_ID_MAX - 1] = '\0';
    r.spec.app_id[HELPER_APP_ID_MAX - 1] = '\0';
    assert(helper_request_validate(&r) == 0); /* 63 bytes is the max legal length */
}

static void test_data_dir_constraints(void) {
    assert(helper_data_dir_text_valid("/data/apps/app") == 1);
    assert(helper_data_dir_text_valid("/data/apps/app/sub") == 1);
    assert(helper_data_dir_text_valid("relative") == 0);
    assert(helper_data_dir_text_valid("/") == 0);
    assert(helper_data_dir_text_valid("/data/apps/../etc") == 0);
    assert(helper_data_dir_text_valid("/data/apps/./app") == 0);
    assert(helper_data_dir_text_valid("/data/apps/app/") == 0);
    assert(helper_data_dir_text_valid("/data/apps//app") == 0);
    assert(helper_data_dir_text_valid("/etc") == 1);
    const char *roots[] = {"/data/apps", "/other"};
    const char *leaf = NULL;
    assert(helper_data_dir_under_any("/data/apps/app", roots, 2, &leaf) == 1);
    assert(leaf && strcmp(leaf, "app") == 0);
    assert(helper_data_dir_under_any("/data/apps/app/sub", roots, 2, NULL) == 0);
    assert(helper_data_dir_under_any("/data/apps2/app", roots, 2, NULL) == 0);
    assert(helper_data_dir_under_any("/data/apps/..", roots, 2, NULL) == 0);
    assert(helper_data_dir_under_any("/etc", roots, 2, NULL) == 0);
    assert(helper_data_dir_under_root_for_app("/data/apps/app", roots, 2, "app") == 1);
    assert(helper_data_dir_under_root_for_app("/data/apps/app", roots, 2, "victim") == 0);
    assert(helper_data_dir_under_root_for_app("", roots, 2, "app") == 0);
    assert(helper_cgroup_path_allowed("app", "") == 1);
    assert(helper_cgroup_path_allowed("app", "edgeos/app") == 1);
    assert(helper_cgroup_path_allowed("app", "edgeos/victim") == 0);
    assert(helper_cgroup_path_allowed("app", "daemon") == 0);
    assert(helper_cgroup_path_allowed("app", "edgeos/app/child") == 0);

    helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
    strcpy(r.data_dir, "/data/apps/app");
    strcpy(r.spec.data_dir, "/data/apps/app");
    assert(helper_request_validate(&r) == 0);
    strcpy(r.data_dir, "/data/apps/../etc");
    strcpy(r.spec.data_dir, "/data/apps/../etc");
    assert(helper_request_validate(&r) < 0);
    strcpy(r.data_dir, "relative/app");
    strcpy(r.spec.data_dir, "relative/app");
    assert(helper_request_validate(&r) < 0);
    /* cgroup_path may only be empty or derived from app_id. */
    r = base_spawn(HELPER_TARGET_APP_HOST);
    strcpy(r.spec.cgroup_path, "edgeos/iems-1");
    assert(helper_request_validate(&r) == 0);
    strcpy(r.spec.cgroup_path, "edgeos/victim");
    assert(helper_request_validate(&r) < 0);
    strcpy(r.spec.cgroup_path, "daemon");
    assert(helper_request_validate(&r) < 0);
}

static void test_target_kind_and_sha_combinations(void) {
    uint8_t digest[32];
    memset(digest, 0x5a, sizeof(digest));
    helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
    memcpy(r.sha256, digest, sizeof(digest));
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_NATIVE_MEMFD);
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_NATIVE_MEMFD);
    memcpy(r.sha256, digest, sizeof(digest));
    r.flags = HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_NATIVE;
    assert(helper_request_validate(&r) == 0);
    r = base_spawn(HELPER_TARGET_NATIVE_MEMFD);
    memcpy(r.sha256, digest, sizeof(digest));
    r.flags = HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_MINIMAL;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_NATIVE_MEMFD);
    memcpy(r.sha256, digest, sizeof(digest));
    r.flags = HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_NATIVE;
    r.spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_SIDECAR_PAYLOAD);
    memcpy(r.sha256, digest, sizeof(digest));
    assert(helper_request_validate(&r) == 0);
    r = base_spawn(HELPER_TARGET_SIDECAR_PAYLOAD);
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST_SCRIPT);
    memcpy(r.sha256, digest, sizeof(digest));
    r.fd_count = 2;
    r.spec.fd_count = 2;
    r.exclude_fd = EDGEC_LAUNCH_FD_BASE + 1;
    assert(helper_request_validate(&r) == 0);
    r = base_spawn(HELPER_TARGET_APP_HOST_SCRIPT);
    memcpy(r.sha256, digest, sizeof(digest));
    r.fd_count = 2;
    r.spec.fd_count = 2;
    r.exclude_fd = 0;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST_SCRIPT);
    memcpy(r.sha256, digest, sizeof(digest));
    r.fd_count = 2;
    r.spec.fd_count = 2;
    r.exclude_fd = EDGEC_LAUNCH_FD_BASE + 2;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST_SCRIPT);
    r.fd_count = 2;
    r.spec.fd_count = 2;
    r.exclude_fd = EDGEC_LAUNCH_FD_BASE + 1;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    memcpy(r.sha256, digest, sizeof(digest));
    r.fd_count = 2;
    r.spec.fd_count = 2;
    r.exclude_fd = EDGEC_LAUNCH_FD_BASE + 1;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST_SCRIPT);
    memcpy(r.sha256, digest, sizeof(digest));
    r.flags = HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_NATIVE;
    r.fd_count = 2;
    r.spec.fd_count = 2;
    r.exclude_fd = EDGEC_LAUNCH_FD_BASE + 1;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.flags = HELPER_FLAG_RO_ROOT | (1u << 9);
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.flags = HELPER_FLAG_SECCOMP_MINIMAL | HELPER_FLAG_SECCOMP_NATIVE;
    assert(helper_request_validate(&r) < 0);
}

static void test_tail_argv_env_egress(void) {
    helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
    r.argv_count = 2;
    r.env_count = 1;
    r.egress_count = 2;
    r.spec.argv_count = 2;
    r.spec.env_count = 1;
    const char tail[] = "arg0\0arg1\0APP_MODE=fast\0api.example.com:443\0evil.example.com\0";
    r.payload_len = sizeof(tail) - 1;
    helper_tail_strings_t ts;
    assert(helper_tail_parse(&r, (const uint8_t *)tail, sizeof(tail) - 1, &ts) == 0);
    assert(strcmp(ts.argv[0], "arg0") == 0);
    assert(strcmp(ts.argv[1], "arg1") == 0);
    assert(strcmp(ts.env[0], "APP_MODE=fast") == 0);
    assert(strcmp(ts.egress[0], "api.example.com:443") == 0);
    assert(strcmp(ts.egress[1], "evil.example.com") == 0);
    assert(helper_request_validate(&r) == 0);
    r.payload_len--;
    assert(helper_tail_parse(&r, (const uint8_t *)tail, sizeof(tail) - 2, &ts) < 0);
    r.payload_len = sizeof(tail) - 1;
    assert(helper_tail_parse(&r, (const uint8_t *)tail, sizeof(tail) - 2, &ts) < 0);

    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.env_count = 1;
    r.spec.env_count = 1;
    const char bad_env[] = "LD_PRELOAD=/tmp/x.so";
    r.payload_len = sizeof(bad_env);
    assert(helper_tail_parse(&r, (const uint8_t *)bad_env, sizeof(bad_env), &ts) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.egress_count = 1;
    const char bad_egress[] = "*.example.com";
    r.payload_len = sizeof(bad_egress);
    assert(helper_tail_parse(&r, (const uint8_t *)bad_egress, sizeof(bad_egress), &ts) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.egress_count = HELPER_EGRESS_MAX + 1;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.argv_count = HELPER_ARG_MAX + 1;
    r.spec.argv_count = r.argv_count;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.env_count = HELPER_ARG_MAX + 1;
    r.spec.env_count = r.env_count;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.fd_count = HELPER_FD_MAX + 1;
    r.spec.fd_count = r.fd_count;
    assert(helper_request_validate(&r) < 0);

    assert(helper_egress_entry_allowed("api.example.com:443", "api.example.com:443,x:80") == 1);
    assert(helper_egress_entry_allowed("api.example.com", "api.example.com:443") == 1);
    assert(helper_egress_entry_allowed("api.example.com", "api.example.com:80") == 0);
    assert(helper_egress_entry_allowed("evil.example.com", "api.example.com") == 0);
    assert(helper_egress_entry_allowed("api.example.com", "") == 0);

    /* Oversized argv string (> 4096) rejects without consuming the buffer. */
    static char big[HELPER_ARG_BYTES_MAX + 2];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.argv_count = 1;
    r.spec.argv_count = 1;
    r.payload_len = sizeof(big);
    assert(helper_tail_parse(&r, (const uint8_t *)big, sizeof(big), &ts) < 0);
    (void)set_spawn_tail;
}

static void test_spec_consistency_and_app_dir(void) {
    helper_request_t r = base_spawn(HELPER_TARGET_APP_HOST);
    strcpy(r.spec.app_id, "other");
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.spec.uid++;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.spec.argv_count = 1;
    assert(helper_request_validate(&r) < 0);
    r = base_spawn(HELPER_TARGET_APP_HOST);
    r.spec.fd_count = 1;
    assert(helper_request_validate(&r) < 0);

    char out[128] = {0};
    assert(helper_app_dir("/var/edgeos/apps", "iems-1", out, sizeof(out)) == 0);
    assert(strcmp(out, "/var/edgeos/apps/iems-1") == 0);
    assert(helper_app_dir("/var/edgeos/apps", "UPPER.x", out, sizeof(out)) == 0);
    assert(strcmp(out, "/var/edgeos/apps/UPPER.x") == 0);
    assert(helper_app_dir("/var/../etc", "iems-1", out, sizeof(out)) < 0);
    assert(helper_app_dir("relative", "iems-1", out, sizeof(out)) < 0);
    assert(helper_app_dir("/var/edgeos/apps", "..", out, sizeof(out)) < 0);
}

int main(void) {
    test_spawn_valid_and_version();
    test_uid_gid_pool_boundaries();
    test_uid_gid_pool_boundaries_non_spawn();
    test_app_id_charset_and_traversal();
    test_data_dir_constraints();
    test_target_kind_and_sha_combinations();
    test_tail_argv_env_egress();
    test_spec_consistency_and_app_dir();
    printf("test_launcher_helper_request: all ok\n");
    return 0;
}
