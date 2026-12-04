#include "edge_crypto_openssl.h"

#include <openssl/evp.h>
#include <stdbool.h>
#include <stdint.h>

#include "hal_crypto.h"

static int openssl_gcm(const crypto_key_t *key, const uint8_t *iv, size_t iv_len,
                       const uint8_t *aad, size_t aad_len, uint8_t *payload, size_t payload_len,
                       uint8_t *tag, bool encrypt) {
    if (!key || !key->raw_data || key->len != 32 || !iv || iv_len != 12 || !tag) return -1;
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return -1;
    int out_len = 0;
    int rc = -1;
    if (encrypt) {
        if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1) goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL) != 1) goto out;
        if (EVP_EncryptInit_ex(ctx, NULL, NULL, key->raw_data, iv) != 1) goto out;
        if (aad_len > 0 && EVP_EncryptUpdate(ctx, NULL, &out_len, aad, (int)aad_len) != 1) goto out;
        if (payload_len > 0 &&
            EVP_EncryptUpdate(ctx, payload, &out_len, payload, (int)payload_len) != 1)
            goto out;
        if (EVP_EncryptFinal_ex(ctx, payload + out_len, &out_len) != 1) goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag) != 1) goto out;
        rc = 0;
    } else {
        if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1) goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL) != 1) goto out;
        if (EVP_DecryptInit_ex(ctx, NULL, NULL, key->raw_data, iv) != 1) goto out;
        if (aad_len > 0 && EVP_DecryptUpdate(ctx, NULL, &out_len, aad, (int)aad_len) != 1) goto out;
        if (payload_len > 0 &&
            EVP_DecryptUpdate(ctx, payload, &out_len, payload, (int)payload_len) != 1)
            goto out;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag) != 1) goto out;
        if (EVP_DecryptFinal_ex(ctx, payload + out_len, &out_len) != 1) goto out;
        rc = 0;
    }
out:
    EVP_CIPHER_CTX_free(ctx);
    return rc;
}

static const crypto_ops_t k_openssl_ops = {
    .name = "openssl-aes256gcm",
    .aes_gcm_process = openssl_gcm,
};

int edge_crypto_openssl_register(void) {
    hal_crypto_register(&k_openssl_ops);
    return 0;
}
