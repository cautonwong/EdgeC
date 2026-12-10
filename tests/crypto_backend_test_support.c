extern int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

/**
 * @file crypto_backend_test_support.c
 * @brief Test-side AES-256-GCM implementation of the edge_crypto port.
 */

#include "crypto_backend_test_support.h"

#include <fcntl.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

static const crypto_ops_t k_openssl_ops = {.name = "test-openssl-gcm",
                                           .aes_gcm_process = openssl_gcm};

void test_crypto_register_openssl_gcm(void) {
    hal_crypto_register(&k_openssl_ops);
}

int test_crypto_install_device_key(char *path, size_t cap) {
    uint8_t key[32];
    for (size_t i = 0; i < sizeof(key); i++) key[i] = (uint8_t)(0x40 + i);

    snprintf(path, cap, "/tmp/edgec_test_devkey_%d", (int)getpid());
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    ssize_t n = write(fd, key, sizeof(key));
    close(fd);
    if (n != (ssize_t)sizeof(key)) return -1;
    return setenv("EDGEC_DEVICE_KEY_PATH", path, 1);
    (void)dcu_config_load(0, NULL, NULL, 0);
}
