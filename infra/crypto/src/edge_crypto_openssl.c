#include "edge_crypto_openssl.h"

#include <openssl/evp.h>
#include <stdbool.h>
#include <stdint.h>

#include "hal_crypto.h"

static int openssl_gcm(const crypto_key_t *key, const uint8_t *iv, size_t iv_len,
                       const uint8_t *aad, size_t aad_len, uint8_t *payload, size_t payload_len,
                       uint8_t *tag, size_t tag_len, bool encrypt) {
    if (!key || !key->raw_data || (key->len != 16 && key->len != 32) || !iv || iv_len != 12 ||
        !tag || (tag_len != 12 && tag_len != 16))
        return -1;
    const EVP_CIPHER *cipher = key->len == 16 ? EVP_aes_128_gcm() : EVP_aes_256_gcm();
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return -1;
    int out_len = 0;
    int rc = -1;
    if (encrypt) {
        if (EVP_EncryptInit_ex(ctx, cipher, NULL, NULL, NULL) != 1) goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL) != 1) goto out;
        if (EVP_EncryptInit_ex(ctx, NULL, NULL, key->raw_data, iv) != 1) goto out;
        if (aad_len > 0 && EVP_EncryptUpdate(ctx, NULL, &out_len, aad, (int)aad_len) != 1) goto out;
        if (payload_len > 0 &&
            EVP_EncryptUpdate(ctx, payload, &out_len, payload, (int)payload_len) != 1)
            goto out;
        if (EVP_EncryptFinal_ex(ctx, payload + out_len, &out_len) != 1) goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, (int)tag_len, tag) != 1) goto out;
        rc = 0;
    } else {
        if (EVP_DecryptInit_ex(ctx, cipher, NULL, NULL, NULL) != 1) goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL) != 1) goto out;
        if (EVP_DecryptInit_ex(ctx, NULL, NULL, key->raw_data, iv) != 1) goto out;
        if (aad_len > 0 && EVP_DecryptUpdate(ctx, NULL, &out_len, aad, (int)aad_len) != 1) goto out;
        if (payload_len > 0 &&
            EVP_DecryptUpdate(ctx, payload, &out_len, payload, (int)payload_len) != 1)
            goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, (int)tag_len, tag) != 1) goto out;
        if (EVP_DecryptFinal_ex(ctx, payload + out_len, &out_len) != 1) goto out;
        rc = 0;
    }
out:
    EVP_CIPHER_CTX_free(ctx);
    return rc;
}

static const EVP_MD *openssl_digest(crypto_hash_algo_t algo) {
    switch (algo) {
        case CRYPTO_HASH_MD5:
            return EVP_md5();
        case CRYPTO_HASH_SHA1:
            return EVP_sha1();
        case CRYPTO_HASH_SHA256:
            return EVP_sha256();
        case CRYPTO_HASH_SHA384:
            return EVP_sha384();
        case CRYPTO_HASH_SHA512:
            return EVP_sha512();
        case CRYPTO_HASH_SM3:
            return EVP_sm3();
        default:
            return NULL;
    }
}

/* Report only primitives this OpenSSL build actually provides. SM2/SM4 are
 * intentionally absent: they live behind the slot-based soft HSM API in
 * edge_gm_soft_hsm.h, not this raw-key ops table. */
static uint32_t openssl_get_capabilities(void) {
    uint32_t caps = 0;
    if (EVP_aes_128_gcm() != NULL && EVP_aes_256_gcm() != NULL)
        caps |= (uint32_t)CRYPTO_CAP_AES_GCM;
    if (EVP_md5() != NULL) caps |= (uint32_t)CRYPTO_CAP_MD5;
    if (EVP_sha1() != NULL && EVP_sha256() != NULL && EVP_sha384() != NULL &&
        EVP_sha512() != NULL)
        caps |= (uint32_t)CRYPTO_CAP_SHA;
    if (EVP_sm3() != NULL) caps |= (uint32_t)CRYPTO_CAP_SM3;
    caps |= (uint32_t)CRYPTO_CAP_ED25519;
    return caps;
}

static int openssl_hash_calculate(crypto_hash_algo_t algo, const uint8_t *input, size_t ilen,
                                  uint8_t *output) {
    const EVP_MD *md = openssl_digest(algo);
    unsigned int len = 0;
    if (!md || !output) return -1;
    return EVP_Digest(input, ilen, output, &len, md, NULL) == 1 ? 0 : -1;
}

static void *openssl_hash_init(crypto_hash_algo_t algo) {
    const EVP_MD *md = openssl_digest(algo);
    if (!md) return NULL;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return NULL;
    if (EVP_DigestInit_ex(ctx, md, NULL) != 1) {
        EVP_MD_CTX_free(ctx);
        return NULL;
    }
    return ctx;
}

static int openssl_hash_update(void *ctx, const uint8_t *input, size_t ilen) {
    if (!ctx || (!input && ilen > 0)) return -1;
    return EVP_DigestUpdate((EVP_MD_CTX *)ctx, input, ilen) == 1 ? 0 : -1;
}

/* Finalizes and releases the streaming context, per the hal_crypto.h contract. */
static int openssl_hash_finish(void *ctx, uint8_t *output) {
    if (!ctx || !output) return -1;
    unsigned int len = 0;
    int rc = EVP_DigestFinal_ex((EVP_MD_CTX *)ctx, output, &len) == 1 ? 0 : -1;
    EVP_MD_CTX_free((EVP_MD_CTX *)ctx);
    return rc;
}

static int openssl_ed25519_verify(const crypto_key_t *pub_key, const uint8_t *message,
                                  size_t message_len, const uint8_t signature[64]) {
    if (!pub_key || !pub_key->raw_data || pub_key->len != 32 || !signature) return -1;
    EVP_PKEY *key =
        EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub_key->raw_data, pub_key->len);
    if (!key) return -1;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int rc = -1;
    if (ctx && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, key) == 1 &&
        EVP_DigestVerify(ctx, signature, 64, message, message_len) == 1) {
        rc = 0;
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return rc;
}

static int openssl_ed25519_sign(const crypto_key_t *priv_key, const uint8_t *message,
                                size_t message_len, uint8_t signature[64]) {
    if (!priv_key || !priv_key->raw_data || priv_key->len != 32 || !signature) return -1;
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, priv_key->raw_data,
                                                 priv_key->len);
    if (!key) return -1;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    size_t signature_len = 64;
    int rc = -1;
    if (ctx && EVP_DigestSignInit(ctx, NULL, NULL, NULL, key) == 1 &&
        EVP_DigestSign(ctx, signature, &signature_len, message, message_len) == 1 &&
        signature_len == 64) {
        rc = 0;
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return rc;
}

static int openssl_ed25519_public_key(const crypto_key_t *priv_key, uint8_t public_key[32]) {
    if (!priv_key || !priv_key->raw_data || priv_key->len != 32 || !public_key) return -1;
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, priv_key->raw_data,
                                                 priv_key->len);
    if (!key) return -1;
    size_t public_len = 32;
    int rc = EVP_PKEY_get_raw_public_key(key, public_key, &public_len) == 1 && public_len == 32
                 ? 0
                 : -1;
    EVP_PKEY_free(key);
    return rc;
}

static const crypto_ops_t k_openssl_ops = {
    .name = "openssl-aes256gcm",
    .get_capabilities = openssl_get_capabilities,
    .aes_gcm_process = openssl_gcm,
    .hash_calculate = openssl_hash_calculate,
    .hash_init = openssl_hash_init,
    .hash_update = openssl_hash_update,
    .hash_finish = openssl_hash_finish,
    .ed25519_verify = openssl_ed25519_verify,
    .ed25519_sign = openssl_ed25519_sign,
    .ed25519_public_key = openssl_ed25519_public_key,
};

int edge_crypto_openssl_register(void) {
    hal_crypto_register(&k_openssl_ops);
    return 0;
}
