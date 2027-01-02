/**
 * @file edge_gm_soft_hsm.h
 * @brief Software GM (SM2/SM3/SM4) HSM-style slot API backed by OpenSSL EVP.
 *
 * Relationship to the crypto port (docs/design/CRYPTO_PORT.md):
 * `foundation/include/hal_crypto.h` stays the only raw-key crypto port and only
 * gained the SM3 digest algorithm/capability. SM2 signing and SM4 encryption
 * never expose raw private/key material, so they live here behind an opaque
 * slot handle; `edge_gm_hsm_ops_t` is the backend port a future SPI HSM driver
 * can implement with the same table.
 *
 * Compliance notice:
 *  - This is a software implementation. It carries no commercial cryptography
 *    product certification and no MLPS (等保) assessment conclusion.
 *  - Keys are held in process memory in this storage object and are not
 *    protected against a compromised host, core dumps, or swapped memory.
 *  - Side-channel / fault-injection resistance is not claimed.
 *  - It cannot replace the compliance requirements of a certified hardware HSM.
 *
 * SM2 signature semantics:
 *  - SM3 digest, DER-encoded signature.
 *  - Default user ID is "1234567812345678" (16 bytes), the GB/T 32918 default.
 *
 * SM4-GCM availability depends on the linked OpenSSL provider. Missing
 * support is reported as EDGE_GM_ERR_UNSUPPORTED and never falls back to
 * CBC/CTR; the capability bit is advertised only when the cipher fetches.
 */

#ifndef EDGE_GM_SOFT_HSM_H
#define EDGE_GM_SOFT_HSM_H

#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_GM_SOFT_HSM_SLOTS 8
#define EDGE_GM_SM2_PRIVATE_LEN 32
#define EDGE_GM_SM2_PUBLIC_LEN 65
#define EDGE_GM_SM2_SIGNATURE_MAX_LEN 72
#define EDGE_GM_SM4_KEY_LEN 16
#define EDGE_GM_SM4_BLOCK_LEN 16
#define EDGE_GM_SM4_IV_LEN 16
#define EDGE_GM_SM4_GCM_IV_LEN 12
#define EDGE_GM_SM4_GCM_TAG_LEN 16
#define EDGE_GM_SM3_DIGEST_LEN 32
#define EDGE_GM_SM2_DEFAULT_USER_ID "1234567812345678"

/** Result codes. */
typedef enum {
    EDGE_GM_OK = 0,
    /** Invalid argument or invalid/destroyed handle. */
    EDGE_GM_ERR_INVALID = -1,
    /** Algorithm/cipher not provided by the linked OpenSSL build. */
    EDGE_GM_ERR_UNSUPPORTED = -2,
    /** OpenSSL operation failed (including verification/tag/padding failure). */
    EDGE_GM_ERR_CRYPTO = -3,
    /** Slot out of range, empty, wrong key type, or already occupied. */
    EDGE_GM_ERR_SLOT = -4
} edge_gm_status_t;

/** Capability bits reported by edge_gm_soft_hsm_capabilities(). */
typedef enum {
    EDGE_GM_CAP_SM2 = 1 << 0,
    EDGE_GM_CAP_SM3 = 1 << 1,
    EDGE_GM_CAP_SM4_CBC = 1 << 2,
    EDGE_GM_CAP_SM4_GCM = 1 << 3
} edge_gm_cap_t;

/**
 * Caller-allocated storage for the soft HSM state (4 KiB, max-aligned).
 * Destroy clears the whole storage, not just the live struct.
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[4096];
} edge_gm_soft_hsm_storage_t;

/** Opaque soft HSM handle, placed inside the caller's storage. */
typedef struct edge_gm_soft_hsm edge_gm_soft_hsm_t;

/**
 * Placement-construct the soft HSM in caller storage.
 * Clears the storage first. No heap allocation is performed by this module
 * (OpenSSL EVP objects allocate internally and are freed per operation).
 * Returns NULL when storage is NULL.
 */
edge_gm_soft_hsm_t *edge_gm_soft_hsm_create_in(edge_gm_soft_hsm_storage_t *storage);

/**
 * Zero the entire storage and invalidate the handle. Safe on NULL and on an
 * already-destroyed handle; all operations on a destroyed handle fail.
 */
void edge_gm_soft_hsm_destroy(edge_gm_soft_hsm_t *hsm);

/** Capability bitmap; returns 0 for NULL/destroyed handles. */
uint32_t edge_gm_soft_hsm_capabilities(const edge_gm_soft_hsm_t *hsm);

/**
 * Slot lifecycle:
 * - 8 slots, each holds either an SM2 key pair or an SM4 key.
 * - Occupied slots are never overwritten: generate/import return
 *   EDGE_GM_ERR_SLOT until edge_gm_slot_destroy() zeroes the slot.
 * - Slots hold keys only; there is no API to export a private/SM4 key.
 */

/** Generate an SM2 key pair into an empty slot. */
int edge_gm_sm2_generate(edge_gm_soft_hsm_t *hsm, unsigned slot);

/**
 * Provision an SM2 private scalar (32-byte big-endian, 0 < d < n) and derive
 * its public key. This is the provisioning boundary; the key only enters.
 * Invalid scalars return EDGE_GM_ERR_INVALID and leave the slot empty.
 */
int edge_gm_sm2_import_private(edge_gm_soft_hsm_t *hsm, unsigned slot,
                               const uint8_t priv[EDGE_GM_SM2_PRIVATE_LEN]);

/**
 * Export the public key as an uncompressed point 04||X||Y (65 bytes).
 * The public key is the only SM2 key material that can leave the module.
 */
int edge_gm_sm2_export_public(const edge_gm_soft_hsm_t *hsm, unsigned slot,
                              uint8_t out[EDGE_GM_SM2_PUBLIC_LEN]);

/**
 * Sign msg with the SM2 private key in slot (SM3 + default user ID, DER).
 * On input *sig_len is the capacity of sig_out; on success it receives the
 * signature length. If the buffer is too small, returns EDGE_GM_ERR_INVALID
 * and writes EDGE_GM_SM2_SIGNATURE_MAX_LEN to *sig_len (DER length varies per
 * signature, so size buffers for the maximum).
 */
int edge_gm_sm2_sign(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t *msg, size_t len,
                     uint8_t *sig_out, size_t *sig_len);

/**
 * Verify a DER SM2 signature against a peer uncompressed public key (65 bytes)
 * with SM3 + default user ID. The point must be on the SM2 curve.
 * Returns EDGE_GM_OK on success, EDGE_GM_ERR_CRYPTO on mismatch.
 */
int edge_gm_sm2_verify(const edge_gm_soft_hsm_t *hsm,
                       const uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN], const uint8_t *msg, size_t len,
                       const uint8_t *sig, size_t sig_len);

/** Generate a random 16-byte SM4 key into an empty slot. */
int edge_gm_sm4_generate_key(edge_gm_soft_hsm_t *hsm, unsigned slot);

/** Provision a 16-byte SM4 key into an empty slot. */
int edge_gm_sm4_import_key(edge_gm_soft_hsm_t *hsm, unsigned slot,
                           const uint8_t key[EDGE_GM_SM4_KEY_LEN]);

/** Zero and free a slot. Returns EDGE_GM_ERR_SLOT if the slot is empty. */
int edge_gm_slot_destroy(edge_gm_soft_hsm_t *hsm, unsigned slot);

/** Independent one-shot SM3 digest (GB/T 32905). */
int edge_gm_sm3(const uint8_t *msg, size_t len, uint8_t out[EDGE_GM_SM3_DIGEST_LEN]);

/**
 * SM4-CBC with PKCS#7 padding (EVP default).
 * in == out is supported for in-place operation.
 * On input *out_len is the capacity of out; on success it receives the bytes
 * written. Encrypt requires room for one full padding block; if capacity is
 * insufficient it returns EDGE_GM_ERR_INVALID and writes the required size to
 * *out_len. Decrypt requires capacity >= len. Decrypt failure (bad padding,
 * truncated input) returns an error and zeroes the accessible output bytes.
 */
int edge_gm_sm4_cbc_encrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_IV_LEN], const uint8_t *in, size_t len,
                            uint8_t *out, size_t *out_len);
int edge_gm_sm4_cbc_decrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_IV_LEN], const uint8_t *in, size_t len,
                            uint8_t *out, size_t *out_len);

/**
 * SM4-GCM with 12-byte IV and 16-byte tag. Returns EDGE_GM_ERR_UNSUPPORTED
 * when the OpenSSL build lacks SM4-GCM (no fallback cipher is used).
 * Decrypt verifies the tag and zeroes the output on failure.
 * in == out is supported for in-place operation.
 */
int edge_gm_sm4_gcm_encrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_GCM_IV_LEN], const uint8_t *aad,
                            size_t aad_len, const uint8_t *in, size_t len, uint8_t *out,
                            uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN]);
int edge_gm_sm4_gcm_decrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_GCM_IV_LEN], const uint8_t *aad,
                            size_t aad_len, const uint8_t *in, size_t len, uint8_t *out,
                            const uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN]);

/**
 * Backend ops table mirroring the slot operations; first argument is `ctx`.
 * A future SPI HSM driver can expose the same table.
 */
typedef struct {
    int (*sm2_generate)(void *ctx, unsigned slot);
    int (*sm2_import_private)(void *ctx, unsigned slot,
                              const uint8_t priv[EDGE_GM_SM2_PRIVATE_LEN]);
    int (*sm2_export_public)(void *ctx, unsigned slot, uint8_t out[EDGE_GM_SM2_PUBLIC_LEN]);
    int (*sm2_sign)(void *ctx, unsigned slot, const uint8_t *msg, size_t len, uint8_t *sig_out,
                    size_t *sig_len);
    int (*sm2_verify)(void *ctx, const uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN], const uint8_t *msg,
                      size_t len, const uint8_t *sig, size_t sig_len);
    int (*sm4_generate_key)(void *ctx, unsigned slot);
    int (*sm4_import_key)(void *ctx, unsigned slot, const uint8_t key[EDGE_GM_SM4_KEY_LEN]);
    int (*sm4_cbc_encrypt)(void *ctx, unsigned slot, const uint8_t iv[EDGE_GM_SM4_IV_LEN],
                           const uint8_t *in, size_t len, uint8_t *out, size_t *out_len);
    int (*sm4_cbc_decrypt)(void *ctx, unsigned slot, const uint8_t iv[EDGE_GM_SM4_IV_LEN],
                           const uint8_t *in, size_t len, uint8_t *out, size_t *out_len);
    int (*sm4_gcm_encrypt)(void *ctx, unsigned slot, const uint8_t iv[EDGE_GM_SM4_GCM_IV_LEN],
                           const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
                           uint8_t *out, uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN]);
    int (*sm4_gcm_decrypt)(void *ctx, unsigned slot, const uint8_t iv[EDGE_GM_SM4_GCM_IV_LEN],
                           const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
                           uint8_t *out, const uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN]);
    int (*slot_destroy)(void *ctx, unsigned slot);
    uint32_t (*capabilities)(void *ctx);
    int (*sm3)(void *ctx, const uint8_t *msg, size_t len, uint8_t out[EDGE_GM_SM3_DIGEST_LEN]);
} edge_gm_hsm_ops_t;

/**
 * Populate the soft HSM ops table and backend context. Returns EDGE_GM_OK.
 */
int edge_gm_soft_hsm_ops(edge_gm_soft_hsm_t *hsm, edge_gm_hsm_ops_t *ops, void **ctx);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_GM_SOFT_HSM_H */
