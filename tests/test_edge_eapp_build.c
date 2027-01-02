/**
 * @file test_edge_eapp_build.c
 * @brief Build-then-verify round trips for `.eapp` packages.
 */

#include <cmocka.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edgeos/edge_eapp.h"

#include "edge_crypto_openssl.h"

static const char *kManifest =
    "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"2.1.0\",\"language\":\"c\","
    "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
    "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
    "\"publishPerSec\":1}}";

static const uint8_t kWasm[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};

static const char *kSidecarManifest =
    "{\"abi\":1,\"id\":\"sidecar-app\",\"version\":\"1.0.0\",\"language\":\"go\","
    "\"execution_profile\":\"sidecar\",\"entry\":\"app\","
    "\"limits\":{\"heapKb\":64}}";

static const char *kNativeManifest =
    "{\"abi\":2,\"id\":\"native-app\",\"version\":\"1.0.0\",\"language\":\"c\","
    "\"execution_profile\":\"native\",\"entry\":\"bin/app\","
    "\"entry_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\","
    "\"limits\":{\"heapKb\":64,\"storage_kb\":16}}";

static const uint8_t kElfPayload[] = {0x7f, 'E', 'L', 'F', 0x02, 0x01, 0x01, 0x00};

static const uint8_t kSeed[32] = {
    9,  8,  7,  6,  5,  4,  3,  2,  1,  0,  11, 12, 13, 14, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
};

static void derive_public(const uint8_t seed[32], uint8_t pub[32]) {
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, 32);
    size_t len = 32;
    assert_non_null(key);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, pub, &len), 1);
    assert_int_equal(len, 32);
    EVP_PKEY_free(key);
}

static void test_build_round_trip(void **state) {
    (void)state;
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(kManifest, kWasm, sizeof(kWasm), kSeed, &package, &package_len,
                                     reason, sizeof(reason)),
                     0);
    assert_non_null(package);
    assert_true(package_len > sizeof(kWasm));

    uint8_t pub[32];
    derive_public(kSeed, pub);
    edge_eapp_key_t ring;
    memset(&ring, 0, sizeof(ring));
    snprintf(ring.publisher_id, sizeof(ring.publisher_id), "test");
    memcpy(ring.public_key, pub, sizeof(pub));
    edge_eapp_package_t verified;
    assert_int_equal(
        edge_eapp_validate(package, package_len, &ring, 1, &verified, reason, sizeof(reason)), 0);
    assert_string_equal(verified.manifest_json, kManifest);
    assert_int_equal(verified.wasm_len, sizeof(kWasm));
    assert_memory_equal(verified.wasm, kWasm, sizeof(kWasm));
    edge_eapp_package_free(&verified);
    free(package);
}

static void test_build_is_deterministic(void **state) {
    (void)state;
    void *first = NULL;
    void *second = NULL;
    size_t first_len = 0;
    size_t second_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(
        edge_eapp_build(kManifest, kWasm, sizeof(kWasm), kSeed, &first, &first_len, reason,
                        sizeof(reason)),
        0);
    assert_int_equal(
        edge_eapp_build(kManifest, kWasm, sizeof(kWasm), kSeed, &second, &second_len, reason,
                        sizeof(reason)),
        0);
    assert_int_equal(first_len, second_len);
    assert_memory_equal(first, second, first_len);
    free(first);
    free(second);
}

static void test_build_rejects_invalid_manifest(void **state) {
    (void)state;
    void *package = (void *)0x1;
    size_t package_len = 7;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build("{}", kWasm, sizeof(kWasm), kSeed, &package, &package_len,
                                     reason, sizeof(reason)),
                     -1);
    assert_null(package);
    assert_int_equal(package_len, 0);
    assert_int_equal(strncmp(reason, "manifest: ", 10), 0);
}

static void test_build_rejects_denied_import(void **state) {
    (void)state;
    uint8_t wasm[64];
    const uint8_t header[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    memcpy(wasm, header, sizeof(header));
    size_t pos = sizeof(header);
    wasm[pos++] = 0x02; /* import section */
    size_t size_pos = pos++;
    wasm[pos++] = 1;
    const char *module = "env";
    wasm[pos++] = (uint8_t)strlen(module);
    memcpy(wasm + pos, module, strlen(module));
    pos += strlen(module);
    const char *name = "system_execute";
    wasm[pos++] = (uint8_t)strlen(name);
    memcpy(wasm + pos, name, strlen(name));
    pos += strlen(name);
    wasm[pos++] = 0x00;
    wasm[pos++] = 0x00;
    wasm[size_pos] = (uint8_t)(pos - size_pos - 1);

    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(kManifest, wasm, pos, kSeed, &package, &package_len, reason,
                                     sizeof(reason)),
                     -1);
    assert_null(package);
    assert_int_equal(strncmp(reason, "wasm: denied_import: env.system_execute",
                             strlen("wasm: denied_import: env.system_execute")),
                     0);
}

static void test_build_rejects_oversize_manifest(void **state) {
    (void)state;
    size_t len = EDGE_EAPP_MAX_MANIFEST + 1;
    char *manifest = malloc(len + 1);
    assert_non_null(manifest);
    memset(manifest, 'a', len);
    manifest[len] = '\0';

    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(manifest, kWasm, sizeof(kWasm), kSeed, &package, &package_len,
                                     reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "manifest_too_large");
    free(manifest);
}

static void test_build_sidecar_round_trip(void **state) {
    (void)state;
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(kSidecarManifest, kElfPayload, sizeof(kElfPayload), kSeed,
                                     &package, &package_len, reason, sizeof(reason)),
                     0);
    uint8_t pub[32];
    derive_public(kSeed, pub);
    edge_eapp_key_t ring;
    memset(&ring, 0, sizeof(ring));
    snprintf(ring.publisher_id, sizeof(ring.publisher_id), "test");
    memcpy(ring.public_key, pub, sizeof(pub));
    edge_eapp_package_t verified;
    assert_int_equal(
        edge_eapp_validate(package, package_len, &ring, 1, &verified, reason, sizeof(reason)), 0);
    assert_int_equal(verified.wasm_len, sizeof(kElfPayload));
    assert_memory_equal(verified.wasm, kElfPayload, sizeof(kElfPayload));
    edge_eapp_package_free(&verified);
    free(package);
}

static void test_build_rejects_non_executable_sidecar(void **state) {
    (void)state;
    static const uint8_t plain[] = "plain payload";
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(kSidecarManifest, plain, sizeof(plain) - 1, kSeed, &package,
                                     &package_len, reason, sizeof(reason)),
                     -1);
    assert_null(package);
    assert_int_equal(strncmp(reason, "sidecar: payload is not an ELF executable",
                             strlen("sidecar: payload is not an ELF executable")),
                     0);
}

static void test_build_native_round_trip_and_reject_non_elf(void **state) {
    (void)state;
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(kNativeManifest, kElfPayload, sizeof(kElfPayload), kSeed,
                                     &package, &package_len, reason, sizeof(reason)),
                     0);
    uint8_t pub[32];
    derive_public(kSeed, pub);
    edge_eapp_key_t ring;
    memset(&ring, 0, sizeof(ring));
    snprintf(ring.publisher_id, sizeof(ring.publisher_id), "test");
    memcpy(ring.public_key, pub, sizeof(pub));
    edge_eapp_package_t verified;
    assert_int_equal(
        edge_eapp_validate(package, package_len, &ring, 1, &verified, reason, sizeof(reason)), 0);
    assert_int_equal(verified.wasm_len, sizeof(kElfPayload));
    assert_memory_equal(verified.wasm, kElfPayload, sizeof(kElfPayload));
    edge_eapp_package_free(&verified);
    free(package);

    static const uint8_t plain[] = "plain payload";
    package = NULL;
    package_len = 0;
    assert_int_equal(edge_eapp_build(kNativeManifest, plain, sizeof(plain) - 1, kSeed, &package,
                                     &package_len, reason, sizeof(reason)),
                     -1);
    assert_null(package);
    assert_int_equal(strncmp(reason, "native: payload is not an ELF executable",
                             strlen("native: payload is not an ELF executable")),
                     0);
}

static void test_build_bad_args(void **state) {
    (void)state;
    void *package = NULL;
    size_t package_len = 0;
    char reason[EDGE_EAPP_REASON_SIZE];
    assert_int_equal(edge_eapp_build(NULL, kWasm, sizeof(kWasm), kSeed, &package, &package_len,
                                     reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "bad_args");
}

static void eapp_sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    uint8_t digest[32];
    unsigned int dlen = 0;
    assert_int_equal(EVP_Digest(data, len, digest, &dlen, EVP_sha256(), NULL), 1);
    assert_int_equal(dlen, 32u);
    for (size_t i = 0; i < sizeof(digest); i++) {
        snprintf(out + i * 2, 65 - i * 2, "%02x", digest[i]);
    }
    out[64] = '\0';
}

static void script_manifest(char *out, size_t cap, const char *sha) {
    int n = snprintf(out, cap,
                     "{\"abi\":2,\"id\":\"script-app\",\"version\":\"1.0.0\","
                     "\"language\":\"ts\",\"execution_profile\":\"script\","
                     "\"entry\":\"main.js\",\"entry_sha256\":\"%s\","
                     "\"limits\":{\"heapKb\":64,\"storage_kb\":16,\"cpuMsPerSec\":500},"
                     "\"capabilities\":{\"tags\":{\"read\":[\"U_A\"]},"
                     "\"points\":{\"publish\":[\"app.script-app.value\"]},\"log\":true}}",
                     sha);
    assert_true(n > 0 && (size_t)n < cap);
}

/* Sign a raw package without running the build-side manifest/hash checks. */
static int sign_raw_package(const char *manifest, const uint8_t *payload, size_t payload_len,
                            void **out, size_t *out_len) {
    uint8_t pub[32];
    derive_public(kSeed, pub);
    uint8_t key_id[32];
    unsigned int key_len = 0;
    assert_int_equal(EVP_Digest(pub, sizeof(pub), key_id, &key_len, EVP_sha256(), NULL), 1);
    size_t mlen = strlen(manifest);
    size_t total = 9 + 32 + 4 + mlen + 4 + payload_len + 4 + 64;
    uint8_t *package = calloc(1, total);
    if (!package) return -1;
    size_t pos = 0;
    memcpy(package, "EDGEAPP1\n", 9);
    pos += 9;
    memcpy(package + pos, key_id, 32);
    pos += 32;
    package[pos++] = (uint8_t)(mlen & 0xffu);
    package[pos++] = (uint8_t)((mlen >> 8) & 0xffu);
    package[pos++] = (uint8_t)((mlen >> 16) & 0xffu);
    package[pos++] = (uint8_t)((mlen >> 24) & 0xffu);
    memcpy(package + pos, manifest, mlen);
    pos += mlen;
    package[pos++] = (uint8_t)(payload_len & 0xffu);
    package[pos++] = (uint8_t)((payload_len >> 8) & 0xffu);
    package[pos++] = (uint8_t)((payload_len >> 16) & 0xffu);
    package[pos++] = (uint8_t)((payload_len >> 24) & 0xffu);
    if (payload_len) memcpy(package + pos, payload, payload_len);
    pos += payload_len;
    package[pos++] = 64;
    package[pos++] = 0;
    package[pos++] = 0;
    package[pos++] = 0;

    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, kSeed, 32);
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    size_t sig_len = 64;
    assert_non_null(key);
    assert_non_null(md);
    assert_int_equal(EVP_DigestSignInit(md, NULL, NULL, NULL, key), 1);
    assert_int_equal(EVP_DigestSign(md, package + pos, &sig_len, package, pos), 1);
    assert_int_equal(sig_len, 64u);
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);
    *out = package;
    *out_len = pos + 64;
    return 0;
}

static void eapp_ring_for_seed(edge_eapp_key_t *ring) {
    memset(ring, 0, sizeof(*ring));
    snprintf(ring->publisher_id, sizeof(ring->publisher_id), "test");
    derive_public(kSeed, ring->public_key);
}

static void test_script_round_trip_and_hash_checks(void **state) {
    (void)state;
    static const uint8_t js[] = "edgeos.log('info', 'hi');\n";
    char sha[65];
    eapp_sha256_hex(js, sizeof(js) - 1, sha);
    char manifest[512];
    script_manifest(manifest, sizeof(manifest), sha);
    char reason[EDGE_EAPP_REASON_SIZE];

    void *package = NULL;
    size_t package_len = 0;
    assert_int_equal(edge_eapp_build(manifest, js, sizeof(js) - 1, kSeed, &package, &package_len,
                                     reason, sizeof(reason)),
                     0);
    assert_non_null(package);
    edge_eapp_key_t ring;
    eapp_ring_for_seed(&ring);
    edge_eapp_package_t verified;
    assert_int_equal(edge_eapp_validate(package, package_len, &ring, 1, &verified, reason,
                                        sizeof(reason)),
                     0);
    assert_int_equal(verified.wasm_len, sizeof(js) - 1);
    assert_memory_equal(verified.wasm, js, sizeof(js) - 1);
    edge_eapp_package_free(&verified);

    /* Tampered payload byte in a signed package fails the Ed25519 signature. */
    size_t payload_off = 9 + 32 + 4 + strlen(manifest) + 4;
    ((uint8_t *)package)[payload_off] ^= 0x01u;
    memset(&verified, 0, sizeof(verified));
    assert_int_equal(edge_eapp_validate(package, package_len, &ring, 1, &verified, reason,
                                        sizeof(reason)),
                     -1);
    assert_string_equal(reason, "bad_signature");
    free(package);

    /* Valid manifest schema, wrong entry_sha256: build refuses before signing. */
    char zeros[65];
    memset(zeros, '0', 64);
    zeros[64] = '\0';
    script_manifest(manifest, sizeof(manifest), zeros);
    package = NULL;
    package_len = 0;
    assert_int_equal(edge_eapp_build(manifest, js, sizeof(js) - 1, kSeed, &package, &package_len,
                                     reason, sizeof(reason)),
                     -1);
    assert_null(package);
    assert_non_null(strstr(reason, "entry_sha256 mismatch"));

    /* Re-signed package with a lying manifest rejects after signature verify. */
    assert_int_equal(sign_raw_package(manifest, js, sizeof(js) - 1, &package, &package_len), 0);
    memset(&verified, 0, sizeof(verified));
    assert_int_equal(edge_eapp_validate(package, package_len, &ring, 1, &verified, reason,
                                        sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "entry_sha256 mismatch"));
    assert_null(strstr(reason, "bad_signature"));
    free(package);
}

static void test_script_payload_rejections(void **state) {
    (void)state;
    char reason[EDGE_EAPP_REASON_SIZE];
    static const uint8_t elf[] = {0x7f, 'E', 'L', 'F', 0x02};
    static const char shebang[] = "#!/bin/sh\necho hi\n";
    static const uint8_t nul[] = {'a', 'b', 0, 'c'};
    static const uint8_t bad_utf8[] = {0xC0, 0xAF, 'x'};
    const struct {
        const uint8_t *body;
        size_t len;
        const char *why;
    } cases[] = {
        {NULL, 0, "payload is empty"},
        {elf, sizeof(elf), "must not be an ELF binary"},
        {(const uint8_t *)shebang, sizeof(shebang) - 1, "#! shebang"},
        {nul, sizeof(nul), "contains NUL"},
        {bad_utf8, sizeof(bad_utf8), "not valid UTF-8"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char sha[65];
        eapp_sha256_hex(cases[i].body ? cases[i].body : (const uint8_t *)"", cases[i].len, sha);
        char manifest[512];
        script_manifest(manifest, sizeof(manifest), sha);
        void *package = NULL;
        size_t package_len = 0;
        reason[0] = '\0';
        assert_int_equal(edge_eapp_build(manifest, cases[i].body, cases[i].len, kSeed, &package,
                                         &package_len, reason, sizeof(reason)),
                         -1);
        assert_null(package);
        assert_non_null(strstr(reason, cases[i].why));
    }

    size_t big_len = EDGE_EAPP_MAX_SCRIPT + 1u;
    uint8_t *big = malloc(big_len);
    assert_non_null(big);
    memset(big, 'a', big_len);
    char sha[65];
    eapp_sha256_hex(big, big_len, sha);
    char manifest[512];
    script_manifest(manifest, sizeof(manifest), sha);
    void *package = NULL;
    size_t package_len = 0;
    assert_int_equal(edge_eapp_build(manifest, big, big_len, kSeed, &package, &package_len,
                                     reason, sizeof(reason)),
                     -1);
    assert_null(package);
    assert_non_null(strstr(reason, "too large"));
    free(big);

    /* Unknown profile fails closed; NULL remains the wasm path; UTF-8 passes. */
    static const uint8_t wasm[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    assert_int_equal(edge_app_payload_validate(NULL, wasm, sizeof(wasm), reason,
                                               sizeof(reason)),
                     0);
    assert_int_equal(edge_app_payload_validate("wasm", wasm, sizeof(wasm), reason,
                                               sizeof(reason)),
                     0);
    assert_int_equal(edge_app_payload_validate("bogus", wasm, sizeof(wasm), reason,
                                               sizeof(reason)),
                     -1);
    static const uint8_t utf8_js[] = "const s = '\xE4\xB8\xAD';";
    assert_int_equal(edge_app_payload_validate("script", utf8_js, sizeof(utf8_js) - 1, reason,
                                               sizeof(reason)),
                     0);
}

int main(void) {
    assert_int_equal(edge_crypto_openssl_register(), 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_build_round_trip),
        cmocka_unit_test(test_build_is_deterministic),
        cmocka_unit_test(test_build_rejects_invalid_manifest),
        cmocka_unit_test(test_build_rejects_denied_import),
        cmocka_unit_test(test_build_sidecar_round_trip),
        cmocka_unit_test(test_build_rejects_non_executable_sidecar),
        cmocka_unit_test(test_build_native_round_trip_and_reject_non_elf),
        cmocka_unit_test(test_build_rejects_oversize_manifest),
        cmocka_unit_test(test_build_bad_args),
        cmocka_unit_test(test_script_round_trip_and_hash_checks),
        cmocka_unit_test(test_script_payload_rejections),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
