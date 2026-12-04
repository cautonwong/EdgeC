/**
 * @file edge_crypto_openssl.h
 * @brief Software AES-256-GCM backend for the edge_crypto port (OpenSSL EVP).
 *
 * Products register this once in their composition root. It is the fallback
 * when no hardware key backend is present; the fenced IV length is 12 bytes and
 * the tag is 16 bytes, matching app_secret's on-disk format.
 */
#ifndef EDGE_CRYPTO_OPENSSL_H
#define EDGE_CRYPTO_OPENSSL_H

/** Register the OpenSSL GCM ops table with hal_crypto. Returns 0. */
int edge_crypto_openssl_register(void);

#endif /* EDGE_CRYPTO_OPENSSL_H */
