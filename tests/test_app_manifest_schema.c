#include <cmocka.h>
#include <cjson/cJSON.h>
#include <openssl/evp.h>
#include <stdarg.h>
#include <stddef.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

#include "eapp_verify.h"
#include "edge_launcher_port.h"
#include "edgeos/app_manifest.h"

#ifndef F_GET_SEALS
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE 0x0008
#endif

#define SCHEMA_SHA256 \
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static const uint8_t kSchemaSeed[32] = {
    1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
};

static void schema_sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    uint8_t digest[32];
    unsigned int dlen = 0;
    assert_int_equal(EVP_Digest(data, len, digest, &dlen, EVP_sha256(), NULL), 1);
    assert_int_equal(dlen, 32u);
    for (size_t i = 0; i < sizeof(digest); i++) {
        snprintf(out + i * 2, 65 - i * 2, "%02x", digest[i]);
    }
    out[64] = '\0';
}

static void schema_public_key(uint8_t pub[32]) {
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kSchemaSeed,
                                                 sizeof(kSchemaSeed));
    size_t len = 32;
    assert_non_null(key);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, pub, &len), 1);
    EVP_PKEY_free(key);
}

static void schema_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Write a privately signed package for parsing/verification tests. */
static void schema_write_package(const char *root, const char *app_id, const char *manifest,
                                 const uint8_t *body, size_t body_len, size_t *body_offset) {
    char app_dir[256];
    char path[320];
    int n = snprintf(app_dir, sizeof(app_dir), "%s/%s", root, app_id);
    assert_true(n > 0 && (size_t)n < sizeof(app_dir));
    if (mkdir(app_dir, 0755) != 0) assert_int_equal(errno, EEXIST);
    n = snprintf(path, sizeof(path), "%s/package.eapp", app_dir);
    assert_true(n > 0 && (size_t)n < sizeof(path));

    uint8_t pub[32];
    schema_public_key(pub);
    uint8_t key_id[32];
    unsigned int key_len = 0;
    assert_int_equal(EVP_Digest(pub, sizeof(pub), key_id, &key_len, EVP_sha256(), NULL), 1);
    size_t mlen = strlen(manifest);
    size_t cap = 9 + 32 + 4 + mlen + 4 + body_len + 4 + 64;
    uint8_t *package = calloc(1, cap);
    assert_non_null(package);
    size_t pos = 0;
    memcpy(package, "EDGEAPP1\n", 9);
    pos += 9;
    memcpy(package + pos, key_id, 32);
    pos += 32;
    schema_put_u32(package + pos, (uint32_t)mlen);
    pos += 4;
    memcpy(package + pos, manifest, mlen);
    pos += mlen;
    schema_put_u32(package + pos, (uint32_t)body_len);
    pos += 4;
    if (body_offset) *body_offset = pos;
    if (body_len) memcpy(package + pos, body, body_len);
    pos += body_len;
    schema_put_u32(package + pos, 64);
    pos += 4;

    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kSchemaSeed, 32);
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    size_t sig_len = 64;
    assert_non_null(key);
    assert_non_null(md);
    assert_int_equal(EVP_DigestSignInit(md, NULL, NULL, NULL, key), 1);
    assert_int_equal(EVP_DigestSign(md, package + pos, &sig_len, package, pos), 1);
    assert_int_equal(sig_len, 64u);
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert_true(fd >= 0);
    size_t total = pos + 64;
    size_t written = 0;
    while (written < total) {
        ssize_t w = write(fd, package + written, total - written);
        assert_true(w > 0);
        written += (size_t)w;
    }
    close(fd);
    free(package);
}

static void schema_write_pubkey(const char *path) {
    uint8_t pub[32];
    schema_public_key(pub);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(fd >= 0);
    assert_int_equal(write(fd, pub, sizeof(pub)), (ssize_t)sizeof(pub));
    close(fd);
}

static const char *canonical_v2 =
    "{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
    "\"execution_profile\":\"native\",\"entry\":\"bin/app\",\"entry_sha256\":\"" SCHEMA_SHA256
    "\",\"limits\":{\"heapKb\":64,\"storage_kb\":16,\"cpuMsPerSec\":50,\"callsPerSec\":10,"
    "\"publishPerSec\":5},\"capabilities\":{\"device_io\":true,\"command.handle\":true,"
    "\"egress\":{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com\","
    "\"backup.example.com\"]}}}";

static void test_schema_agrees_on_canonical_v2(void **state) {
    (void)state;
    char reason[200];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(canonical_v2, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.abi, 2);
    assert_string_equal(spec.execution_profile, "native");
    assert_string_equal(spec.entry_sha256, SCHEMA_SHA256);
    assert_int_equal(spec.limits.storage_kb, 16);
    assert_int_equal(spec.capabilities.egress, 1);
    assert_int_equal(spec.capabilities.egress_host_count, 2);
    assert_string_equal(spec.capabilities.egress_hosts[0], "api.example.com");
    assert_string_equal(spec.capabilities.egress_hosts[1], "backup.example.com");

    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)canonical_v2,
                                                  strlen(canonical_v2), "ref-driver", info, reason,
                                                  sizeof(reason)),
                     0);
    assert_string_equal(info->execution_profile, "native");
    assert_int_equal(info->has_entry_sha256, 1);
    assert_string_equal(info->entry_sha256, SCHEMA_SHA256);
    assert_int_equal(info->has_storage_kb, 1);
    assert_int_equal(info->storage_kb, 16);
    assert_int_equal(info->egress_host_count, 2);
    assert_string_equal(info->egress_hosts[0], "api.example.com");
    assert_string_equal(info->egress_hosts[1], "backup.example.com");
    free(info);
}

static void test_schema_rejects_shared_invalid_manifests(void **state) {
    (void)state;
    char reason[200];
    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    const struct {
        const char *json;
        const char *app_id;
        const char *why;
    } cases[] = {
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"native\",\"entry\":\"bin/app\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{}}",
         "ref-driver", "native without entry_sha256"},
        {"{\"abi\":1,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"native\",\"entry\":\"bin/app\",\"entry_sha256\":\"" SCHEMA_SHA256
         "\",\"limits\":{\"heapKb\":1,\"storageKb\":1}}",
         "ref-driver", "native on abi 1"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storageKb\":1}}",
         "ref-driver", "abi 2 legacy storageKb"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1}}",
         "ref-driver", "abi 2 missing limits.storage_kb"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"*.example.com\"]}}}",
         "ref-driver", "wildcard egress host"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":true},"
         "\"egress\":[\"api.example.com\"]}",
         "ref-driver", "top-level egress bypass"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:0\"]}}}",
         "ref-driver", "egress host with zero port"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:65536\"]}}}",
         "ref-driver", "egress host with oversized port"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:443:1\"]}}}",
         "ref-driver", "egress host with two ports"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:0443\"]}}}",
         "ref-driver", "egress host with leading-zero port"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert_int_equal(edge_app_manifest_validate_json(cases[i].json, reason, sizeof(reason)),
                         -1);
        assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)cases[i].json,
                                                      strlen(cases[i].json), cases[i].app_id, info,
                                                      reason, sizeof(reason)),
                         -1);
        (void)cases[i].why;
    }
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)canonical_v2,
                                                  strlen(canonical_v2), "other-app", info, reason,
                                                  sizeof(reason)),
                     -1);
    assert_string_equal(reason, "manifest id does not match app_id");
    free(info);
}

static void test_schema_accepts_egress_host_port(void **state) {
    (void)state;
    const char *json =
        "{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"native\",\"entry\":\"bin/app\",\"entry_sha256\":\"" SCHEMA_SHA256
        "\",\"limits\":{\"heapKb\":64,\"storage_kb\":16,\"cpuMsPerSec\":50,\"callsPerSec\":10,"
        "\"publishPerSec\":5},\"capabilities\":{\"egress\":{\"reason\":\"vendor cloud\","
        "\"hosts\":[\"api.example.com:8443\",\"backup.example.com\"]}}}";
    char reason[200];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(json, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.capabilities.egress_host_count, 2);
    assert_string_equal(spec.capabilities.egress_hosts[0], "api.example.com:8443");
    assert_string_equal(spec.capabilities.egress_hosts[1], "backup.example.com");
    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)json, strlen(json),
                                                  "ref-driver", info, reason, sizeof(reason)),
                     0);
    assert_int_equal(info->egress_host_count, 2);
    assert_string_equal(info->egress_hosts[0], "api.example.com:8443");
    assert_string_equal(info->egress_hosts[1], "backup.example.com");
    free(info);
}

static void test_json_parser_ignores_description_spoofing(void **state) {
    (void)state;
    char reason[200];
    app_spec_t spec;
    const char *spoof =
        "{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"description\":\"text \\\"id\\\":\\\"other\\\", "
        "\\\"execution_profile\\\":\\\"native\\\", \\\"entry_sha256\\\":\\\"" SCHEMA_SHA256
        "\\\"\",\"limits\":{\"heapKb\":1,\"storage_kb\":4},"
        "\"capabilities\":{\"egress\":true}}";
    assert_int_equal(edge_app_manifest_parse(spoof, &spec, reason, sizeof(reason)), 0);
    assert_string_equal(spec.id, "ref-driver");
    assert_string_equal(spec.execution_profile, "wasm");
    assert_string_equal(spec.entry_sha256, "");
    assert_int_equal(spec.capabilities.egress, 1);
    assert_int_equal(spec.capabilities.egress_host_count, 0);

    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)spoof, strlen(spoof),
                                                  "ref-driver", info, reason, sizeof(reason)),
                     0);
    assert_string_equal(info->execution_profile, "wasm");
    assert_int_equal(info->has_entry_sha256, 0);
    assert_int_equal(info->egress_host_count, 0);
    free(info);
}


static void test_launcher_read_eapp_rejects_traversal_and_symlinks(void **state) {
    (void)state;
    char root[] = "/tmp/edgec-eapp-verify-XXXXXX";
    assert_non_null(mkdtemp(root));
    char app_dir[256];
    char pkg[320];
    char link_dir[320];
    char link_pkg[320];
    snprintf(app_dir, sizeof(app_dir), "%s/app1", root);
    assert_int_equal(mkdir(app_dir, 0755), 0);
    snprintf(pkg, sizeof(pkg), "%s/package.eapp", app_dir);
    int fd = open(pkg, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert_true(fd >= 0);
    assert_int_equal(write(fd, "not-a-package", 13), 13);
    close(fd);
    snprintf(link_dir, sizeof(link_dir), "%s/linkdir", root);
    assert_int_equal(symlink(app_dir, link_dir), 0);
    snprintf(link_pkg, sizeof(link_pkg), "%s/app2", root);
    assert_int_equal(mkdir(link_pkg, 0755), 0);
    char link_pkg_path[512];
    snprintf(link_pkg_path, sizeof(link_pkg_path), "%s/package.eapp", link_pkg);
    assert_int_equal(symlink(pkg, link_pkg_path), 0);

    eapp_manifest_info_t info;
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    char reason[200];
    const char *bad_ids[] = {"../app1", "app1/..", "..", ".", "a/b", "", "linkdir", "app2"};
    for (size_t i = 0; i < sizeof(bad_ids) / sizeof(bad_ids[0]); i++) {
        assert_int_equal(launcher_read_eapp(root, bad_ids[i], "/nonexistent.pub", &info, &payload,
                                            &payload_len, reason, sizeof(reason)),
                         -1);
        assert_null(payload);
    }
    unlink(link_pkg_path);
    rmdir(link_pkg);
    unlink(link_dir);
    unlink(pkg);
    rmdir(app_dir);
    rmdir(root);
}

static void test_script_manifest_parse_and_grants(void **state) {
    (void)state;
    const char *json =
        "{\"abi\":2,\"id\":\"lang-ts\",\"version\":\"1.0.0\",\"language\":\"ts\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\",\"entry_sha256\":\"" SCHEMA_SHA256
        "\",\"limits\":{\"heapKb\":64,\"storage_kb\":64,\"cpuMsPerSec\":500},"
        "\"capabilities\":{\"tags\":{\"read\":[\"U_A\",\"U_B\"],\"write\":[],"
        "\"reason\":\"sample\"},\"points\":{\"publish\":[\"app.lang-ts.value\"]},"
        "\"log\":true}}";
    char reason[200];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(json, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.abi, 2);
    assert_string_equal(spec.language, "ts");
    assert_string_equal(spec.execution_profile, "script");
    assert_int_equal(spec.capabilities.read_count, 2);
    assert_string_equal(spec.capabilities.read[0], "U_A");
    assert_int_equal(spec.capabilities.publish_count, 1);
    assert_int_equal(spec.capabilities.log, 1);

    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)json, strlen(json), "lang-ts",
                                                  info, reason, sizeof(reason)),
                     0);
    assert_string_equal(info->execution_profile, "script");
    assert_int_equal(info->script_read_count, 2);
    assert_string_equal(info->script_read[1], "U_B");
    assert_int_equal(info->script_publish_count, 1);
    assert_string_equal(info->script_publish[0], "app.lang-ts.value");
    assert_int_equal(info->script_log_allowed, 1);
    assert_int_equal(info->has_heap_kb, 1);
    assert_int_equal(info->heap_kb, 64);
    assert_int_equal(info->has_cpu_ms_per_sec, 1);
    assert_int_equal(info->cpu_ms_per_sec, 500);

    char *grants = NULL;
    assert_int_equal(launcher_build_script_grants(info, &grants, reason, sizeof(reason)), 0);
    assert_non_null(grants);
    cJSON *root = cJSON_Parse(grants);
    assert_non_null(root);
    cJSON *read_list = cJSON_GetObjectItemCaseSensitive(root, "read");
    cJSON *pub = cJSON_GetObjectItemCaseSensitive(root, "publish");
    assert_true(cJSON_IsArray(read_list));
    assert_true(cJSON_IsArray(pub));
    assert_int_equal(cJSON_GetArraySize(read_list), 2);
    assert_string_equal(cJSON_GetArrayItem(read_list, 0)->valuestring, "U_A");
    assert_string_equal(cJSON_GetArrayItem(read_list, 1)->valuestring, "U_B");
    assert_int_equal(cJSON_GetArraySize(pub), 1);
    assert_string_equal(cJSON_GetArrayItem(pub, 0)->valuestring, "app.lang-ts.value");
    assert_true(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "log")));
    cJSON_Delete(root);
    free(grants);
    free(info);
}

static void test_script_manifest_rejections(void **state) {
    (void)state;
    char reason[200];
    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    const char *cases[] = {
        /* script on abi 1 */
        "{\"abi\":1,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"ts\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\",\"limits\":{\"heapKb\":64}}",
        /* ts + wasm */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"ts\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16}}",
        /* script entry not .js */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"ts\","
        "\"execution_profile\":\"script\",\"entry\":\"main.ts\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16}}",
        /* script without entry_sha256 */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"ts\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16}}",
        /* script with unsupported language */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"python\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16}}",
        /* script missing language */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16}}",
        /* non-string grant */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16},"
        "\"capabilities\":{\"tags\":{\"read\":[1]}}}",
        /* empty grant */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16},"
        "\"capabilities\":{\"tags\":{\"read\":[\"\"]}}}",
        /* wildcard grant */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16},"
        "\"capabilities\":{\"tags\":{\"read\":[\"U_*\"]}}}",
        /* publish grant outside app namespace */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16},"
        "\"capabilities\":{\"points\":{\"publish\":[\"other.value\"]}}}",
        /* non-boolean log grant */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16},\"capabilities\":{\"log\":\"yes\"}}",
        /* bad heapKb */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":0,\"storage_kb\":16}}",
        /* bad cpuMsPerSec */
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16,\"cpuMsPerSec\":\"fast\"}}",
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert_int_equal(edge_app_manifest_validate_json(cases[i], reason, sizeof(reason)), -1);
        assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)cases[i], strlen(cases[i]),
                                                      "ref-app", info, reason, sizeof(reason)),
                         -1);
    }

    const char *prefix =
        "{\"abi\":2,\"id\":\"ref-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16},"
        "\"capabilities\":{\"tags\":{\"read\":[";
    static char too_many[2048];
    int off = snprintf(too_many, sizeof(too_many), "%s", prefix);
    assert_true(off > 0 && (size_t)off < sizeof(too_many));
    for (int i = 0; i < 33; i++) {
        int n = snprintf(too_many + off, sizeof(too_many) - (size_t)off, "%s\"U%d\"",
                         i ? "," : "", i);
        assert_true(n > 0 && (size_t)n < sizeof(too_many) - (size_t)off);
        off += n;
    }
    int n = snprintf(too_many + off, sizeof(too_many) - (size_t)off, "]}}}");
    assert_true(n > 0 && (size_t)n < sizeof(too_many) - (size_t)off);
    assert_int_equal(edge_app_manifest_validate_json(too_many, reason, sizeof(reason)), -1);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)too_many, strlen(too_many),
                                                  "ref-app", info, reason, sizeof(reason)),
                     -1);

    static char too_long[1024];
    static char scope[129];
    memset(scope, 'a', 128);
    scope[128] = '\0';
    n = snprintf(too_long, sizeof(too_long),
                 "%s\"%s\"]}}}", prefix, scope);
    assert_true(n > 0 && (size_t)n < sizeof(too_long));
    assert_int_equal(edge_app_manifest_validate_json(too_long, reason, sizeof(reason)), -1);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)too_long, strlen(too_long),
                                                  "ref-app", info, reason, sizeof(reason)),
                     -1);
    free(info);
}

static void build_script_manifest(char *out, size_t cap, const char *app_id, const char *sha) {
    int n = snprintf(out, cap,
                     "{\"abi\":2,\"id\":\"%s\",\"version\":\"1.0.0\",\"language\":\"js\","
                     "\"execution_profile\":\"script\",\"entry\":\"main.js\","
                     "\"entry_sha256\":\"%s\","
                     "\"limits\":{\"heapKb\":64,\"storage_kb\":64,\"cpuMsPerSec\":500},"
                     "\"capabilities\":{\"tags\":{\"read\":[\"U_A\"]},"
                     "\"points\":{\"publish\":[\"app.%s.value\"]},\"log\":true}}",
                     app_id, sha, app_id);
    assert_true(n > 0 && (size_t)n < cap);
}

static void test_launcher_script_read_and_materialize(void **state) {
    (void)state;
    char root[] = "/tmp/edgec-script-verify-XXXXXX";
    assert_non_null(mkdtemp(root));
    char pub[320];
    snprintf(pub, sizeof(pub), "%s/launcher.pub", root);
    schema_write_pubkey(pub);

    const char *js = "edgeos.log('info', 'hello');\n";
    char sha[65];
    schema_sha256_hex((const uint8_t *)js, strlen(js), sha);
    char manifest[1024];
    build_script_manifest(manifest, sizeof(manifest), "scriptapp", sha);
    size_t body_off = 0;
    schema_write_package(root, "scriptapp", manifest, (const uint8_t *)js, strlen(js),
                         &body_off);

    eapp_manifest_info_t info;
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    char reason[200];
    assert_int_equal(launcher_read_eapp(root, "scriptapp", pub, &info, &payload, &payload_len,
                                        reason, sizeof(reason)),
                     0);
    assert_int_equal(payload_len, strlen(js));
    assert_memory_equal(payload, js, strlen(js));
    assert_string_equal(info.execution_profile, "script");
    assert_int_equal(info.script_read_count, 1);
    assert_string_equal(info.script_read[0], "U_A");
    assert_int_equal(info.script_publish_count, 1);
    assert_string_equal(info.script_publish[0], "app.scriptapp.value");
    assert_int_equal(info.script_log_allowed, 1);
    assert_int_equal(info.has_heap_kb, 1);
    assert_int_equal(info.heap_kb, 64);
    assert_int_equal(info.has_cpu_ms_per_sec, 1);
    assert_int_equal(info.cpu_ms_per_sec, 500);

    char out_path[64];
    int fd = -1;
    assert_int_equal(launcher_materialize_script(root, "scriptapp", payload, payload_len,
                                                 info.entry_sha256, out_path, sizeof(out_path),
                                                 &fd, reason, sizeof(reason)),
                     0);
    assert_true(fd >= 0);
    int seals = fcntl(fd, F_GET_SEALS);
    assert_true((seals & (F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)) ==
                (F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL));
    assert_int_equal(lseek(fd, 0, SEEK_SET), 0);
    char buffer[128];
    ssize_t got = read(fd, buffer, sizeof(buffer));
    assert_int_equal(got, (ssize_t)payload_len);
    assert_memory_equal(buffer, js, payload_len);
    close(fd);
    fd = -1;
    free(payload);
    payload = NULL;

    /* Tamper one JS byte after signing: Ed25519 must reject the package. */
    char pkg_path[320];
    snprintf(pkg_path, sizeof(pkg_path), "%s/scriptapp/package.eapp", root);
    int pfd = open(pkg_path, O_RDWR);
    assert_true(pfd >= 0);
    unsigned char byte = 0;
    assert_int_equal((int)pread(pfd, &byte, 1, (off_t)body_off), 1);
    byte ^= 0x01;
    assert_int_equal((int)pwrite(pfd, &byte, 1, (off_t)body_off), 1);
    close(pfd);
    payload = NULL;
    assert_int_equal(launcher_read_eapp(root, "scriptapp", pub, &info, &payload, &payload_len,
                                        reason, sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "signature rejected"));
    assert_null(payload);

    /* Valid signature, lying entry_sha256: hash mismatch must reject. */
    char wrong_sha[65];
    memset(wrong_sha, '0', 64);
    wrong_sha[64] = '\0';
    build_script_manifest(manifest, sizeof(manifest), "scriptwrong", wrong_sha);
    schema_write_package(root, "scriptwrong", manifest, (const uint8_t *)js, strlen(js), NULL);
    payload = NULL;
    assert_int_equal(launcher_read_eapp(root, "scriptwrong", pub, &info, &payload, &payload_len,
                                        reason, sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "sha256 mismatch"));
    assert_null(payload);
    reason[0] = '\0';
    assert_int_equal(launcher_materialize_script(root, "scriptwrong", (const uint8_t *)js,
                                                 strlen(js), wrong_sha, out_path,
                                                 sizeof(out_path), &fd, reason, sizeof(reason)),
                     EDGEC_LAUNCH_ERR_SIGNATURE);
    assert_int_equal(fd, -1);

    /* Payload text rules with matching hashes (signed but bad bodies). */
    const uint8_t elf[] = {0x7f, 'E', 'L', 'F', 0x02, 0x01, 0x01, 0x00};
    const char *shebang = "#!/bin/sh\necho hi\n";
    const uint8_t nul_body[] = {'a', 'b', 'c', 0, 'd', 'e', 'f'};
    const uint8_t bad_utf8[] = {0xC0, 0xAF, 'x'};
    const struct {
        const char *app_id;
        const uint8_t *body;
        size_t len;
        const char *why;
    } bad[] = {
        {"bade1f", elf, sizeof(elf), "must not be an ELF binary"},
        {"badbang", (const uint8_t *)shebang, strlen(shebang), "#! shebang"},
        {"badnul", nul_body, sizeof(nul_body), "contains NUL"},
        {"badutf8", bad_utf8, sizeof(bad_utf8), "not valid UTF-8"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char bad_sha[65];
        schema_sha256_hex(bad[i].body, bad[i].len, bad_sha);
        build_script_manifest(manifest, sizeof(manifest), bad[i].app_id, bad_sha);
        schema_write_package(root, bad[i].app_id, manifest, bad[i].body, bad[i].len, NULL);
        payload = NULL;
        reason[0] = '\0';
        assert_int_equal(launcher_read_eapp(root, bad[i].app_id, pub, &info, &payload,
                                            &payload_len, reason, sizeof(reason)),
                         -1);
        assert_non_null(strstr(reason, bad[i].why));
        assert_null(payload);
        fd = -1;
        reason[0] = '\0';
        assert_int_equal(launcher_materialize_script(root, bad[i].app_id, bad[i].body,
                                                     bad[i].len, bad_sha, out_path,
                                                     sizeof(out_path), &fd, reason,
                                                     sizeof(reason)),
                         EDGEC_LAUNCH_ERR_SIGNATURE);
        assert_non_null(strstr(reason, bad[i].why));
        assert_int_equal(fd, -1);
    }

    /* Oversize script (> 1 MiB) is rejected with a matching hash. */
    size_t big_len = 1024u * 1024u + 1u;
    uint8_t *big = malloc(big_len);
    assert_non_null(big);
    memset(big, 'a', big_len);
    char big_sha[65];
    schema_sha256_hex(big, big_len, big_sha);
    build_script_manifest(manifest, sizeof(manifest), "badbig", big_sha);
    schema_write_package(root, "badbig", manifest, big, big_len, NULL);
    payload = NULL;
    assert_int_equal(launcher_read_eapp(root, "badbig", pub, &info, &payload, &payload_len,
                                        reason, sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "too large"));
    assert_null(payload);
    free(big);
}

static void test_script_grants_escape_and_round_trip(void **state) {
    (void)state;
    char reason[200];
    const char *json =
        "{\"abi\":2,\"id\":\"esc-app\",\"version\":\"1.0.0\",\"language\":\"js\","
        "\"execution_profile\":\"script\",\"entry\":\"main.js\","
        "\"entry_sha256\":\"" SCHEMA_SHA256 "\","
        "\"limits\":{\"heapKb\":64,\"storage_kb\":16},"
        "\"capabilities\":{\"tags\":{\"read\":[\"U\\\"A\\\\B\\u0001C\"]},"
        "\"points\":{\"publish\":[\"app.esc-app.v\"]},\"log\":false}}";
    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)json, strlen(json), "esc-app",
                                                  info, reason, sizeof(reason)),
                     0);
    assert_string_equal(info->script_read[0], "U\"A\\B\x01" "C");
    assert_int_equal(info->has_heap_kb, 1);
    assert_int_equal(info->has_cpu_ms_per_sec, 0);
    char *grants = NULL;
    assert_int_equal(launcher_build_script_grants(info, &grants, reason, sizeof(reason)), 0);
    assert_non_null(grants);
    cJSON *root = cJSON_Parse(grants);
    assert_non_null(root);
    cJSON *read_list = cJSON_GetObjectItemCaseSensitive(root, "read");
    assert_true(cJSON_IsArray(read_list));
    assert_string_equal(cJSON_GetArrayItem(read_list, 0)->valuestring, "U\"A\\B\x01" "C");
    assert_true(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root, "log")));
    cJSON_Delete(root);
    free(grants);
    free(info);
}

static void test_domain_pack_manifest_accepts_fields(void **state) {
    (void)state;
    const char *json =
        "{\"abi\":2,\"id\":\"mfg-oee-vibration-pack\",\"version\":\"1.0.0\","
        "\"language\":\"c\",\"execution_profile\":\"native\","
        "\"entry\":\"bin/mfg-oee-vibration-pack\",\"entry_sha256\":\"" SCHEMA_SHA256
        "\",\"limits\":{\"heapKb\":64,\"storage_kb\":16,\"cpuMsPerSec\":500,"
        "\"callsPerSec\":100,\"publishPerSec\":10},\"capabilities\":{\"log\":true},"
        "\"domain\":\"mfg-oee-vibration\",\"protocols\":[\"opc-ua\"],"
        "\"verification_level\":\"L2_SIM_E2E\","
        "\"dependencies\":[\"opcua-codec (Wave B, not yet merged); sim point injection only\"]}";
    char reason[200];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(json, &spec, reason, sizeof(reason)), 0);
    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)json, strlen(json),
                                                  "mfg-oee-vibration-pack", info, reason,
                                                  sizeof(reason)),
                     0);
    free(info);
}

static void test_domain_pack_rejects_bad_fields(void **state) {
    (void)state;
    char reason[200];
    const struct {
        const char *extra;
    } cases[] = {
        {"\"verification_level\":\"L5_UNKNOWN\""},
        {"\"verification_level\":\"L0_MANIFEST\""},
        {"\"verification_level\":\"L3_HIL\""},
        {"\"verification_level\":\"L4_FIELD\""},
        {"\"verification_level\":\"\""},
        {"\"verification_level\":5"},
        {"\"domain\":\"\""},
        {"\"domain\":7"},
        {"\"protocols\":\"opc-ua\""},
        {"\"protocols\":[\"opc-ua\",\"\"]"},
        {"\"protocols\":[1]"},
        {"\"dependencies\":\"opcua-codec\""},
        {"\"dependencies\":[\"ok\",7]"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char json[1024];
        int n = snprintf(json, sizeof(json),
                         "{\"abi\":2,\"id\":\"mfg-oee-vibration-pack\",\"version\":\"1.0.0\","
                         "\"language\":\"c\",\"execution_profile\":\"native\","
                         "\"entry\":\"bin/app\",\"entry_sha256\":\"" SCHEMA_SHA256
                         "\",\"limits\":{\"heapKb\":64,\"storage_kb\":16},\"capabilities\":{},"
                         "%s}",
                         cases[i].extra);
        assert_true(n > 0 && (size_t)n < sizeof(json));
        assert_int_equal(edge_app_manifest_validate_json(json, reason, sizeof(reason)), -1);
    }
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_schema_agrees_on_canonical_v2),
        cmocka_unit_test(test_schema_accepts_egress_host_port),
        cmocka_unit_test(test_domain_pack_manifest_accepts_fields),
        cmocka_unit_test(test_domain_pack_rejects_bad_fields),
        cmocka_unit_test(test_schema_rejects_shared_invalid_manifests),
        cmocka_unit_test(test_json_parser_ignores_description_spoofing),
        cmocka_unit_test(test_launcher_read_eapp_rejects_traversal_and_symlinks),
        cmocka_unit_test(test_script_manifest_parse_and_grants),
        cmocka_unit_test(test_script_manifest_rejections),
        cmocka_unit_test(test_launcher_script_read_and_materialize),
        cmocka_unit_test(test_script_grants_escape_and_round_trip),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
