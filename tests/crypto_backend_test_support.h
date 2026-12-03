#ifndef CRYPTO_BACKEND_TEST_SUPPORT_H
#define CRYPTO_BACKEND_TEST_SUPPORT_H

#include <stddef.h>

/* Registers a real AES-256-GCM implementation of the edge_crypto port. */
void test_crypto_register_openssl_gcm(void);

/* Writes a 32-byte 0600 device key to a unique /tmp path, points
 * EDGEC_DEVICE_KEY_PATH at it, and returns 0. */
int test_crypto_install_device_key(char *path, size_t cap);

#endif
