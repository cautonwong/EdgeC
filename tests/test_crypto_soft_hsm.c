/**
 * @file test_crypto_soft_hsm.c
 * @brief Standard vectors, four-remote frame signing and fail-closed checks
 *        for the software GM HSM (SM2/SM3/SM4).
 */
#include <cmocka.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "edge_crypto_openssl.h"
#include "edge_gm_soft_hsm.h"
#include "hal_crypto.h"

/* GB/T 32905-2016 SM3 vectors. */
#define SM3_ABC_HEX "66c7f0f462eeedd9d1f2d46bdc10e4e24167c4875cf2f7a2297da02b8f4ba8e0"
#define SM3_EMPTY_HEX "1ab21d8355cfa17f8e61194831e81a8f22bec8c728fefb747ed035eb5082aa2b"

/* GB/T 32907-2016 SM4 key/plaintext; ECB vector equals CBC first block with IV=0. */
#define SM4_KEY_HEX "0123456789abcdeffedcba9876543210"
#define SM4_PT_HEX "0123456789abcdeffedcba9876543210"
#define SM4_FIRST_BLOCK_HEX "681edf34d206965e86b3e94f536e4246"

/* GM/T 0003 SM2 generator G, uncompressed point. */
#define SM2_G_X_HEX "32C4AE2C1F1981195F9904466A39C9948FE30BBFF2660BE1715A4589334C74C7"
#define SM2_G_Y_HEX "BC3736A2F4F6779C59BDCEE36B692153D0A9877CC62A474002DF32E52139F0A0"

/* SM2 curve order n. */
#define SM2_ORDER_HEX "FFFFFFFEFFFFFFFFFFFFFFFFFFFFFFFF7203DF6B21C6052B53BBF40939D54123"

static uint8_t hex_nibble(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    fail_msg("invalid hex digit");
    return 0;
}

static void hex_decode(const char *hex, uint8_t *out, size_t out_len) {
    assert_int_equal(strlen(hex), out_len * 2);
    for (size_t i = 0; i < out_len; i++) {
        uint8_t hi = hex_nibble(hex[2 * i]);
        uint8_t lo = hex_nibble(hex[2 * i + 1]);
        out[i] = (uint8_t)((uint8_t)(hi << 4) | lo);
    }
}

static void expect_generator_pub(const uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN]) {
    uint8_t expected[EDGE_GM_SM2_PUBLIC_LEN];
    expected[0] = 0x04;
    hex_decode(SM2_G_X_HEX, expected + 1, 32);
    hex_decode(SM2_G_Y_HEX, expected + 33, 32);
    assert_memory_equal(pub, expected, EDGE_GM_SM2_PUBLIC_LEN);
}

static void test_sm3_vectors(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm = edge_gm_soft_hsm_create_in(&storage);
    uint8_t digest[EDGE_GM_SM3_DIGEST_LEN];
    uint8_t expected[EDGE_GM_SM3_DIGEST_LEN];
    const crypto_ops_t *ops;

    assert_non_null(hsm);
    assert_int_equal(edge_gm_sm3((const uint8_t *)"abc", 3, digest), EDGE_GM_OK);
    hex_decode(SM3_ABC_HEX, expected, sizeof(expected));
    assert_memory_equal(digest, expected, sizeof(expected));

    assert_int_equal(edge_gm_sm3(NULL, 0, digest), EDGE_GM_OK);
    hex_decode(SM3_EMPTY_HEX, expected, sizeof(expected));
    assert_memory_equal(digest, expected, sizeof(expected));

    assert_int_equal(edge_gm_sm3(NULL, 3, digest), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm3((const uint8_t *)"a", 1, NULL), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm3((const uint8_t *)"a", (size_t)INT_MAX + 1, digest),
                     EDGE_GM_ERR_INVALID);

    assert_int_equal(edge_crypto_openssl_register(), 0);
    ops = hal_crypto_get_ops();
    assert_non_null(ops);
    assert_non_null(ops->get_capabilities);
    uint32_t caps = ops->get_capabilities();
    assert_true((caps & CRYPTO_CAP_AES_GCM) != 0);
    assert_true((caps & CRYPTO_CAP_MD5) != 0);
    assert_true((caps & CRYPTO_CAP_SHA) != 0);
    assert_true((caps & CRYPTO_CAP_SM3) != 0);
    assert_true((caps & CRYPTO_CAP_ED25519) != 0);

    assert_int_equal(ops->hash_calculate(CRYPTO_HASH_SM3, (const uint8_t *)"abc", 3, digest), 0);
    hex_decode(SM3_ABC_HEX, expected, sizeof(expected));
    assert_memory_equal(digest, expected, sizeof(expected));

    (void)hsm;
    edge_gm_soft_hsm_destroy(hsm);
}

static void test_sm4_cbc_vector_and_roundtrip(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm = edge_gm_soft_hsm_create_in(&storage);
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    uint8_t iv[EDGE_GM_SM4_IV_LEN];
    uint8_t pt[EDGE_GM_SM4_BLOCK_LEN];
    uint8_t expected_first[EDGE_GM_SM4_BLOCK_LEN];
    uint8_t out[32];
    uint8_t dec[32];
    uint8_t inplace[32];

    assert_non_null(hsm);
    hex_decode(SM4_KEY_HEX, key, sizeof(key));
    hex_decode(SM4_PT_HEX, pt, sizeof(pt));
    hex_decode(SM4_FIRST_BLOCK_HEX, expected_first, sizeof(expected_first));
    memset(iv, 0, sizeof(iv));

    assert_int_equal(edge_gm_sm4_import_key(hsm, 0, key), EDGE_GM_OK);
    size_t out_len = sizeof(out);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, sizeof(pt), out, &out_len),
                     EDGE_GM_OK);
    assert_int_equal(out_len, 32);
    assert_memory_equal(out, expected_first, sizeof(expected_first));

    size_t dec_len = sizeof(dec);
    assert_int_equal(edge_gm_sm4_cbc_decrypt(hsm, 0, iv, out, out_len, dec, &dec_len),
                     EDGE_GM_OK);
    assert_int_equal(dec_len, sizeof(pt));
    assert_memory_equal(dec, pt, sizeof(pt));

    /* In-place encryption/decryption is supported. */
    memset(inplace, 0xAA, sizeof(inplace));
    memcpy(inplace, pt, sizeof(pt));
    size_t ip_len = sizeof(inplace);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, inplace, sizeof(pt), inplace, &ip_len),
                     EDGE_GM_OK);
    assert_int_equal(ip_len, 32);
    assert_memory_equal(inplace, out, out_len);
    size_t ip_dec_len = sizeof(inplace);
    assert_int_equal(edge_gm_sm4_cbc_decrypt(hsm, 0, iv, inplace, ip_len, inplace, &ip_dec_len),
                     EDGE_GM_OK);
    assert_int_equal(ip_dec_len, sizeof(pt));
    assert_memory_equal(inplace, pt, sizeof(pt));

    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 1, iv, pt, sizeof(pt), out, &out_len),
                     EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(NULL, 0, iv, pt, sizeof(pt), out, &out_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, NULL, pt, sizeof(pt), out, &out_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, NULL, sizeof(pt), out, &out_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, sizeof(pt), NULL, &out_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, sizeof(pt), out, NULL),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, EDGE_GM_SOFT_HSM_SLOTS, iv, pt, sizeof(pt), out,
                                             &out_len),
                     EDGE_GM_ERR_SLOT);
    assert_int_equal(
        edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, (size_t)INT_MAX + 1, out, &out_len),
        EDGE_GM_ERR_INVALID);

    /* Encrypt needs a full padding block: report required length when short. */
    uint8_t small_out[EDGE_GM_SM4_BLOCK_LEN];
    size_t small_len = sizeof(small_out);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, sizeof(pt), small_out, &small_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(small_len, 32);

    uint8_t small_dec[16];
    size_t small_dec_len = sizeof(small_dec);
    assert_int_equal(edge_gm_sm4_cbc_decrypt(hsm, 0, iv, out, out_len, small_dec, &small_dec_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(small_dec_len, 32);

    edge_gm_soft_hsm_destroy(hsm);
}

static void test_cbc_fail_closed(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm = edge_gm_soft_hsm_create_in(&storage);
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    uint8_t iv[EDGE_GM_SM4_IV_LEN];
    uint8_t pt[EDGE_GM_SM4_BLOCK_LEN];
    uint8_t ct[32];
    uint8_t bad_ct[32];
    uint8_t out[32];

    assert_non_null(hsm);
    hex_decode(SM4_KEY_HEX, key, sizeof(key));
    hex_decode(SM4_PT_HEX, pt, sizeof(pt));
    memset(iv, 0, sizeof(iv));
    assert_int_equal(edge_gm_sm4_import_key(hsm, 0, key), EDGE_GM_OK);
    size_t ct_len = sizeof(ct);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, sizeof(pt), ct, &ct_len),
                     EDGE_GM_OK);
    assert_int_equal(ct_len, 32);

    /* Force a deterministic invalid PKCS#7 padding: CBC P2' = P2 XOR delta on C1. */
    memcpy(bad_ct, ct, sizeof(bad_ct));
    bad_ct[15] ^= 0x01;
    memset(out, 0xAA, sizeof(out));
    size_t out_len = sizeof(out);
    assert_int_equal(edge_gm_sm4_cbc_decrypt(hsm, 0, iv, bad_ct, sizeof(bad_ct), out, &out_len),
                     EDGE_GM_ERR_CRYPTO);
    assert_int_equal(out_len, 0);
    for (size_t i = 0; i < sizeof(out); i++) assert_int_equal(out[i], 0);

    /* Truncated ciphertext (not a block multiple) fails and clears output. */
    memset(out, 0xAA, sizeof(out));
    out_len = sizeof(out);
    assert_int_equal(edge_gm_sm4_cbc_decrypt(hsm, 0, iv, ct, sizeof(ct) - 1, out, &out_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(out_len, 0);
    for (size_t i = 0; i < sizeof(ct) - 1; i++) assert_int_equal(out[i], 0);

    /* Empty ciphertext is truncated too. */
    memset(out, 0xAA, sizeof(out));
    out_len = sizeof(out);
    assert_int_equal(edge_gm_sm4_cbc_decrypt(hsm, 0, iv, ct, 0, out, &out_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(out_len, 0);

    edge_gm_soft_hsm_destroy(hsm);
}

static void test_sm2_vectors_and_sign_verify(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm = edge_gm_soft_hsm_create_in(&storage);
    uint8_t d1[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN];
    uint8_t pub_gen[EDGE_GM_SM2_PUBLIC_LEN];
    uint8_t sig[EDGE_GM_SM2_SIGNATURE_MAX_LEN];
    uint8_t sig_gen[EDGE_GM_SM2_SIGNATURE_MAX_LEN];
    uint8_t tiny[8];

    assert_non_null(hsm);
    uint32_t caps = edge_gm_soft_hsm_capabilities(hsm);
    assert_true((caps & EDGE_GM_CAP_SM2) != 0);
    assert_true((caps & EDGE_GM_CAP_SM3) != 0);
    assert_true((caps & EDGE_GM_CAP_SM4_CBC) != 0);

    memset(d1, 0, sizeof(d1));
    d1[31] = 1;
    assert_int_equal(edge_gm_sm2_import_private(hsm, 0, d1), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_OK);
    expect_generator_pub(pub);

    assert_int_equal(edge_gm_sm2_generate(hsm, 1), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 1, pub_gen), EDGE_GM_OK);
    assert_int_equal(pub_gen[0], 0x04);
    assert_true(memcmp(pub_gen, pub, sizeof(pub)) != 0);

    /* sign/verify over imported key. */
    size_t sig_len = sizeof(sig);
    assert_int_equal(
        edge_gm_sm2_sign(hsm, 0, (const uint8_t *)"abc", 3, sig, &sig_len), EDGE_GM_OK);
    assert_true(sig_len > 0 && sig_len <= sizeof(sig));
    assert_int_equal(edge_gm_sm2_verify(hsm, pub, (const uint8_t *)"abc", 3, sig, sig_len),
                     EDGE_GM_OK);

    /* sign/verify over generated key. */
    size_t sig_gen_len = sizeof(sig_gen);
    assert_int_equal(
        edge_gm_sm2_sign(hsm, 1, (const uint8_t *)"abc", 3, sig_gen, &sig_gen_len),
        EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_verify(hsm, pub_gen, (const uint8_t *)"abc", 3, sig_gen,
                                        sig_gen_len),
                     EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_verify(hsm, pub, (const uint8_t *)"abc", 3, sig_gen,
                                        sig_gen_len),
                     EDGE_GM_ERR_CRYPTO);

    /* Empty message is signable/verifiable. */
    size_t empty_sig_len = sizeof(sig);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, NULL, 0, sig, &empty_sig_len), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_verify(hsm, pub, NULL, 0, sig, empty_sig_len), EDGE_GM_OK);

    /* Buffer too small fails and reports the required length. */
    size_t need = sizeof(tiny);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, (const uint8_t *)"abc", 3, tiny, &need),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(need, EDGE_GM_SM2_SIGNATURE_MAX_LEN);
    sig_len = need;
    assert_int_equal(
        edge_gm_sm2_sign(hsm, 0, (const uint8_t *)"abc", 3, sig, &sig_len), EDGE_GM_OK);
    assert_true(sig_len > 0 && sig_len <= need);
    assert_int_equal(edge_gm_sm2_verify(hsm, pub, (const uint8_t *)"abc", 3, sig, sig_len),
                     EDGE_GM_OK);

    /* Invalid peer public keys fail closed. */
    uint8_t bad_pub[EDGE_GM_SM2_PUBLIC_LEN];
    memset(bad_pub, 0, sizeof(bad_pub));
    assert_int_equal(edge_gm_sm2_verify(hsm, bad_pub, (const uint8_t *)"abc", 3, sig, sig_len),
                     EDGE_GM_ERR_INVALID);
    memcpy(bad_pub, pub, sizeof(bad_pub));
    bad_pub[0] = 0x02;
    assert_int_equal(edge_gm_sm2_verify(hsm, bad_pub, (const uint8_t *)"abc", 3, sig, sig_len),
                     EDGE_GM_ERR_INVALID);

    assert_int_equal(edge_gm_sm2_sign(NULL, 0, (const uint8_t *)"abc", 3, sig, &sig_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, NULL, 3, sig, &sig_len), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, (const uint8_t *)"abc", 3, NULL, &sig_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, (const uint8_t *)"abc", 3, sig, NULL),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_sign(hsm, EDGE_GM_SOFT_HSM_SLOTS, (const uint8_t *)"abc", 3, sig,
                                      &sig_len),
                     EDGE_GM_ERR_SLOT);

    edge_gm_soft_hsm_destroy(hsm);
}

/* Self-constructed DL/T 698-style telemetry (four-remote) sample frame bytes. */
static const uint8_t kFourRemoteFrame[] = {
    0x68, 0x1A, 0x00, 0x43, 0x05, 0x01, 0x00, 0x40, 0x01, 0x02, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x16, 0x00,
};

static void test_sm2_four_remote_frame(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm = edge_gm_soft_hsm_create_in(&storage);
    uint8_t d1[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN];
    uint8_t other_pub[EDGE_GM_SM2_PUBLIC_LEN];
    uint8_t sig[EDGE_GM_SM2_SIGNATURE_MAX_LEN];
    uint8_t other_sig[EDGE_GM_SM2_SIGNATURE_MAX_LEN];
    uint8_t tampered[sizeof(kFourRemoteFrame)];
    uint8_t bad_sig[EDGE_GM_SM2_SIGNATURE_MAX_LEN];

    assert_non_null(hsm);
    memset(d1, 0, sizeof(d1));
    d1[31] = 1;
    assert_int_equal(edge_gm_sm2_import_private(hsm, 0, d1), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_OK);
    expect_generator_pub(pub);
    assert_int_equal(edge_gm_sm2_generate(hsm, 1), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 1, other_pub), EDGE_GM_OK);

    size_t sig_len = sizeof(sig);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, kFourRemoteFrame, sizeof(kFourRemoteFrame), sig,
                                      &sig_len),
                     EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_verify(hsm, pub, kFourRemoteFrame, sizeof(kFourRemoteFrame),
                                        sig, sig_len),
                     EDGE_GM_OK);

    /* Flipping any frame byte invalidates the signature. */
    for (size_t i = 0; i < sizeof(kFourRemoteFrame); i++) {
        memcpy(tampered, kFourRemoteFrame, sizeof(kFourRemoteFrame));
        tampered[i] ^= 0x01;
        assert_int_equal(edge_gm_sm2_verify(hsm, pub, tampered, sizeof(kFourRemoteFrame), sig,
                                            sig_len),
                         EDGE_GM_ERR_CRYPTO);
    }

    /* Flipping any signature byte invalidates it. */
    for (size_t i = 0; i < sig_len; i++) {
        memcpy(bad_sig, sig, sig_len);
        bad_sig[i] ^= 0x01;
        assert_int_equal(edge_gm_sm2_verify(hsm, pub, kFourRemoteFrame,
                                            sizeof(kFourRemoteFrame), bad_sig, sig_len),
                         EDGE_GM_ERR_CRYPTO);
    }

    /* Wrong public key, truncated signature, and swapped signature fail. */
    assert_int_equal(edge_gm_sm2_verify(hsm, other_pub, kFourRemoteFrame,
                                        sizeof(kFourRemoteFrame), sig, sig_len),
                     EDGE_GM_ERR_CRYPTO);
    assert_int_equal(edge_gm_sm2_verify(hsm, pub, kFourRemoteFrame, sizeof(kFourRemoteFrame), sig,
                                        sig_len - 1),
                     EDGE_GM_ERR_CRYPTO);

    size_t other_sig_len = sizeof(other_sig);
    assert_int_equal(edge_gm_sm2_sign(hsm, 1, kFourRemoteFrame, sizeof(kFourRemoteFrame),
                                      other_sig, &other_sig_len),
                     EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_verify(hsm, pub, kFourRemoteFrame, sizeof(kFourRemoteFrame),
                                        other_sig, other_sig_len),
                     EDGE_GM_ERR_CRYPTO);

    edge_gm_soft_hsm_destroy(hsm);
}

static void test_slot_lifecycle_and_errors(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm;
    uint8_t d1[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t d2[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t zero[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t order[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN];
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    uint8_t other_key[EDGE_GM_SM4_KEY_LEN];
    uint8_t iv[EDGE_GM_SM4_IV_LEN];
    uint8_t pt[EDGE_GM_SM4_BLOCK_LEN];
    uint8_t expected_first[EDGE_GM_SM4_BLOCK_LEN];
    uint8_t ct[32];
    uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN];
    uint8_t gcm_iv[EDGE_GM_SM4_GCM_IV_LEN];
    uint8_t sig[EDGE_GM_SM2_SIGNATURE_MAX_LEN];
    edge_gm_hsm_ops_t ops;
    void *ops_ctx = NULL;

    assert_null(edge_gm_soft_hsm_create_in(NULL));

    memset(&storage, 0xAA, sizeof(storage));
    hsm = edge_gm_soft_hsm_create_in(&storage);
    assert_non_null(hsm);

    memset(d1, 0, sizeof(d1));
    d1[31] = 1;
    memset(d2, 0, sizeof(d2));
    d2[31] = 2;
    memset(zero, 0, sizeof(zero));
    hex_decode(SM2_ORDER_HEX, order, sizeof(order));
    hex_decode(SM4_KEY_HEX, key, sizeof(key));
    hex_decode(SM4_PT_HEX, pt, sizeof(pt));
    hex_decode(SM4_FIRST_BLOCK_HEX, expected_first, sizeof(expected_first));
    memset(iv, 0, sizeof(iv));
    memset(gcm_iv, 0, sizeof(gcm_iv));
    memset(other_key, 0xFF, sizeof(other_key));

    /* NULL handles and out-of-range slots. */
    assert_int_equal(edge_gm_sm2_generate(NULL, 0), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_import_private(NULL, 0, d1), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_export_public(NULL, 0, pub), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_verify(NULL, pub, pt, 1, sig, 1), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_generate_key(NULL, 0), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_import_key(NULL, 0, key), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_slot_destroy(NULL, 0), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_soft_hsm_capabilities(NULL), 0);
    assert_int_equal(edge_gm_sm2_generate(hsm, EDGE_GM_SOFT_HSM_SLOTS), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_import_private(hsm, EDGE_GM_SOFT_HSM_SLOTS, d1),
                     EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_export_public(hsm, EDGE_GM_SOFT_HSM_SLOTS, pub),
                     EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm4_import_key(hsm, EDGE_GM_SOFT_HSM_SLOTS, key), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_slot_destroy(hsm, EDGE_GM_SOFT_HSM_SLOTS), EDGE_GM_ERR_SLOT);

    /* Invalid private scalars are rejected and leave the slot empty. */
    assert_int_equal(edge_gm_sm2_import_private(hsm, 0, zero), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_import_private(hsm, 0, order), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_ERR_SLOT);
    size_t sig_len = sizeof(sig);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, (const uint8_t *)"abc", 3, sig, &sig_len),
                     EDGE_GM_ERR_SLOT);

    /* Valid import then occupied-slot overwrite is rejected. */
    assert_int_equal(edge_gm_sm2_import_private(hsm, 0, d1), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_generate(hsm, 0), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_import_private(hsm, 0, d2), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm4_import_key(hsm, 0, key), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_OK);
    expect_generator_pub(pub);

    /* SM4 occupied overwrite leaves the original key intact. */
    assert_int_equal(edge_gm_sm4_import_key(hsm, 1, key), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm4_generate_key(hsm, 1), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm4_import_key(hsm, 1, other_key), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_import_private(hsm, 1, d1), EDGE_GM_ERR_SLOT);

    /* Wrong key type in a slot fails. */
    assert_int_equal(edge_gm_sm2_sign(hsm, 1, (const uint8_t *)"abc", 3, sig, &sig_len),
                     EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 1, pub), EDGE_GM_ERR_SLOT);
    size_t ct_len = sizeof(ct);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, sizeof(pt), ct, &ct_len),
                     EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm4_gcm_encrypt(hsm, 0, gcm_iv, NULL, 0, pt, sizeof(pt), ct, tag),
                     EDGE_GM_ERR_SLOT);

    ct_len = sizeof(ct);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 1, iv, pt, sizeof(pt), ct, &ct_len),
                     EDGE_GM_OK);
    assert_int_equal(ct_len, 32);
    assert_memory_equal(ct, expected_first, sizeof(expected_first));

    /* Slot destroy zeroes and frees for reuse; empty destroy fails. */
    assert_int_equal(edge_gm_slot_destroy(hsm, 0), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_slot_destroy(hsm, 0), EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm2_import_private(hsm, 0, d1), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_OK);
    expect_generator_pub(pub);

    assert_int_equal(edge_gm_slot_destroy(hsm, 1), EDGE_GM_OK);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 1, iv, pt, sizeof(pt), ct, &ct_len),
                     EDGE_GM_ERR_SLOT);
    assert_int_equal(edge_gm_sm4_import_key(hsm, 1, key), EDGE_GM_OK);

    /* Whole-HSM destroy clears the full 4 KiB storage; repeat destroy is safe. */
    edge_gm_soft_hsm_destroy(hsm);
    for (size_t i = 0; i < sizeof(storage.raw); i++) assert_int_equal(storage.raw[i], 0);
    assert_int_equal(edge_gm_soft_hsm_capabilities(hsm), 0);
    assert_int_equal(edge_gm_sm2_export_public(hsm, 0, pub), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm2_sign(hsm, 0, (const uint8_t *)"abc", 3, sig, &sig_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_cbc_encrypt(hsm, 0, iv, pt, sizeof(pt), ct, &ct_len),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_soft_hsm_ops(hsm, &ops, &ops_ctx), EDGE_GM_ERR_INVALID);
    edge_gm_soft_hsm_destroy(hsm);
    for (size_t i = 0; i < sizeof(storage.raw); i++) assert_int_equal(storage.raw[i], 0);
}

static void test_sm4_gcm_conditional(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm = edge_gm_soft_hsm_create_in(&storage);
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    uint8_t iv[EDGE_GM_SM4_GCM_IV_LEN];
    const uint8_t aad[] = {0x01, 0x02, 0x03, 0x04};
    const uint8_t msg[] = "four-remote-telemetry-payload";
    uint8_t ct[sizeof(msg)];
    uint8_t pt[sizeof(msg)];
    uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN];

    assert_non_null(hsm);
    hex_decode(SM4_KEY_HEX, key, sizeof(key));
    memset(iv, 0x5A, sizeof(iv));
    assert_int_equal(edge_gm_sm4_import_key(hsm, 0, key), EDGE_GM_OK);

    uint32_t caps = edge_gm_soft_hsm_capabilities(hsm);
    if ((caps & EDGE_GM_CAP_SM4_GCM) != 0) {
        assert_int_equal(edge_gm_sm4_gcm_encrypt(hsm, 0, iv, aad, sizeof(aad), msg,
                                                 sizeof(msg), ct, tag),
                         EDGE_GM_OK);
        assert_int_equal(edge_gm_sm4_gcm_decrypt(hsm, 0, iv, aad, sizeof(aad), ct, sizeof(ct), pt,
                                                 tag),
                         EDGE_GM_OK);
        assert_memory_equal(pt, msg, sizeof(msg));

        uint8_t bad_tag[EDGE_GM_SM4_GCM_TAG_LEN];
        memcpy(bad_tag, tag, sizeof(bad_tag));
        bad_tag[0] ^= 0x01;
        memset(pt, 0xAA, sizeof(pt));
        assert_int_equal(edge_gm_sm4_gcm_decrypt(hsm, 0, iv, aad, sizeof(aad), ct, sizeof(ct), pt,
                                                 bad_tag),
                         EDGE_GM_ERR_CRYPTO);
        for (size_t i = 0; i < sizeof(pt); i++) assert_int_equal(pt[i], 0);

        uint8_t bad_ct[sizeof(ct)];
        memcpy(bad_ct, ct, sizeof(bad_ct));
        bad_ct[0] ^= 0x01;
        memset(pt, 0xAA, sizeof(pt));
        assert_int_equal(edge_gm_sm4_gcm_decrypt(hsm, 0, iv, aad, sizeof(aad), bad_ct,
                                                 sizeof(bad_ct), pt, tag),
                         EDGE_GM_ERR_CRYPTO);
        for (size_t i = 0; i < sizeof(pt); i++) assert_int_equal(pt[i], 0);

        uint8_t bad_aad[sizeof(aad)];
        memcpy(bad_aad, aad, sizeof(bad_aad));
        bad_aad[0] ^= 0x01;
        memset(pt, 0xAA, sizeof(pt));
        assert_int_equal(edge_gm_sm4_gcm_decrypt(hsm, 0, iv, bad_aad, sizeof(bad_aad), ct,
                                                 sizeof(ct), pt, tag),
                         EDGE_GM_ERR_CRYPTO);
        for (size_t i = 0; i < sizeof(pt); i++) assert_int_equal(pt[i], 0);
    } else {
        memset(ct, 0xAA, sizeof(ct));
        memset(tag, 0xAA, sizeof(tag));
        assert_int_equal(edge_gm_sm4_gcm_encrypt(hsm, 0, iv, aad, sizeof(aad), msg, sizeof(msg),
                                                 ct, tag),
                         EDGE_GM_ERR_UNSUPPORTED);
        assert_int_equal(edge_gm_sm4_gcm_decrypt(hsm, 0, iv, aad, sizeof(aad), ct, sizeof(ct),
                                                 pt, tag),
                         EDGE_GM_ERR_UNSUPPORTED);
    }

    assert_int_equal(edge_gm_sm4_gcm_encrypt(hsm, 0, NULL, aad, sizeof(aad), msg, sizeof(msg), ct,
                                             tag),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_gcm_encrypt(hsm, 0, iv, aad, sizeof(aad), msg, sizeof(msg), ct,
                                             NULL),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_gcm_decrypt(hsm, 0, iv, aad, sizeof(aad), ct, sizeof(ct), pt,
                                             NULL),
                     EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_sm4_gcm_encrypt(hsm, 0, iv, NULL, sizeof(aad), msg, sizeof(msg), ct,
                                             tag),
                     EDGE_GM_ERR_INVALID);

    edge_gm_soft_hsm_destroy(hsm);
}

static void test_ops_table(void **state) {
    (void)state;
    edge_gm_soft_hsm_storage_t storage;
    edge_gm_soft_hsm_t *hsm = edge_gm_soft_hsm_create_in(&storage);
    edge_gm_hsm_ops_t ops;
    void *ops_ctx = NULL;
    uint8_t d1[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN];
    uint8_t sig[EDGE_GM_SM2_SIGNATURE_MAX_LEN];
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    uint8_t iv[EDGE_GM_SM4_IV_LEN];
    uint8_t pt[EDGE_GM_SM4_BLOCK_LEN];
    uint8_t expected_first[EDGE_GM_SM4_BLOCK_LEN];
    uint8_t ct[32];
    uint8_t digest[EDGE_GM_SM3_DIGEST_LEN];
    uint8_t expected_digest[EDGE_GM_SM3_DIGEST_LEN];

    assert_non_null(hsm);
    memset(&ops, 0, sizeof(ops));
    assert_int_equal(edge_gm_soft_hsm_ops(hsm, &ops, &ops_ctx), EDGE_GM_OK);
    assert_true(ops_ctx == (void *)hsm);
    assert_non_null(ops.sm2_generate);
    assert_non_null(ops.sm2_import_private);
    assert_non_null(ops.sm2_export_public);
    assert_non_null(ops.sm2_sign);
    assert_non_null(ops.sm2_verify);
    assert_non_null(ops.sm4_generate_key);
    assert_non_null(ops.sm4_import_key);
    assert_non_null(ops.sm4_cbc_encrypt);
    assert_non_null(ops.sm4_cbc_decrypt);
    assert_non_null(ops.sm4_gcm_encrypt);
    assert_non_null(ops.sm4_gcm_decrypt);
    assert_non_null(ops.slot_destroy);
    assert_non_null(ops.capabilities);
    assert_non_null(ops.sm3);

    assert_int_equal(edge_gm_soft_hsm_ops(NULL, &ops, &ops_ctx), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_soft_hsm_ops(hsm, NULL, &ops_ctx), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_soft_hsm_ops(hsm, &ops, NULL), EDGE_GM_ERR_INVALID);
    assert_int_equal(edge_gm_soft_hsm_ops(hsm, &ops, &ops_ctx), EDGE_GM_OK);

    memset(d1, 0, sizeof(d1));
    d1[31] = 1;
    assert_int_equal(ops.sm2_import_private(ops_ctx, 0, d1), EDGE_GM_OK);
    assert_int_equal(ops.sm2_export_public(ops_ctx, 0, pub), EDGE_GM_OK);
    expect_generator_pub(pub);

    size_t sig_len = sizeof(sig);
    assert_int_equal(ops.sm2_sign(ops_ctx, 0, (const uint8_t *)"ops", 3, sig, &sig_len),
                     EDGE_GM_OK);
    assert_int_equal(ops.sm2_verify(ops_ctx, pub, (const uint8_t *)"ops", 3, sig, sig_len),
                     EDGE_GM_OK);

    hex_decode(SM4_KEY_HEX, key, sizeof(key));
    hex_decode(SM4_PT_HEX, pt, sizeof(pt));
    hex_decode(SM4_FIRST_BLOCK_HEX, expected_first, sizeof(expected_first));
    memset(iv, 0, sizeof(iv));
    assert_int_equal(ops.sm4_import_key(ops_ctx, 1, key), EDGE_GM_OK);
    size_t ct_len = sizeof(ct);
    assert_int_equal(ops.sm4_cbc_encrypt(ops_ctx, 1, iv, pt, sizeof(pt), ct, &ct_len),
                     EDGE_GM_OK);
    assert_int_equal(ct_len, 32);
    assert_memory_equal(ct, expected_first, sizeof(expected_first));

    assert_int_equal(ops.sm3(ops_ctx, (const uint8_t *)"abc", 3, digest), EDGE_GM_OK);
    hex_decode(SM3_ABC_HEX, expected_digest, sizeof(expected_digest));
    assert_memory_equal(digest, expected_digest, sizeof(expected_digest));
    assert_int_equal(ops.capabilities(ops_ctx), edge_gm_soft_hsm_capabilities(hsm));

    edge_gm_soft_hsm_destroy(hsm);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_sm3_vectors),
        cmocka_unit_test(test_sm4_cbc_vector_and_roundtrip),
        cmocka_unit_test(test_cbc_fail_closed),
        cmocka_unit_test(test_sm2_vectors_and_sign_verify),
        cmocka_unit_test(test_sm2_four_remote_frame),
        cmocka_unit_test(test_slot_lifecycle_and_errors),
        cmocka_unit_test(test_sm4_gcm_conditional),
        cmocka_unit_test(test_ops_table),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
