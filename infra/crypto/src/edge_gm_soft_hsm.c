/**
 * @file edge_gm_soft_hsm.c
 * @brief Software GM (SM2/SM3/SM4) slot-based soft HSM backed by OpenSSL EVP.
 *
 * No heap allocation is performed by this module. OpenSSL EVP/provider objects
 * allocate internally and are freed per operation. Secrets are never exported;
 * transient copies of private/SM4 key material on the stack are cleared with
 * edge_secure_zero().
 */

#include "edge_gm_soft_hsm.h"

#include <limits.h>
#include <string.h>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>

#include "edge_common.h"

#define GM_SOFT_HSM_MAGIC 0x474D4853u /* "GMHS" */
#define GM_SLOT_EMPTY 0u
#define GM_SLOT_SM2 1u
#define GM_SLOT_SM4 2u

typedef struct {
    uint32_t kind;
    uint8_t sm2_priv[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t sm2_pub[EDGE_GM_SM2_PUBLIC_LEN];
    uint8_t sm4_key[EDGE_GM_SM4_KEY_LEN];
} gm_slot_t;

struct edge_gm_soft_hsm {
    uint32_t magic;
    edge_gm_soft_hsm_storage_t *storage;
    gm_slot_t slots[EDGE_GM_SOFT_HSM_SLOTS];
};

_Static_assert(sizeof(struct edge_gm_soft_hsm) <= sizeof(edge_gm_soft_hsm_storage_t),
               "edge_gm_soft_hsm exceeds edge_gm_soft_hsm_storage_t");

static int gm_hsm_valid(const edge_gm_soft_hsm_t *hsm) {
    return hsm != NULL && hsm->magic == GM_SOFT_HSM_MAGIC;
}

static int gm_slot_index_valid(unsigned slot) {
    return slot < EDGE_GM_SOFT_HSM_SLOTS;
}

static int gm_sm2_derive_public(const uint8_t priv[EDGE_GM_SM2_PRIVATE_LEN],
                                uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN]) {
    int rc = EDGE_GM_ERR_CRYPTO;
    BN_CTX *bctx = NULL;
    BIGNUM *d = NULL;
    BIGNUM *order = NULL;
    EC_GROUP *group = NULL;
    EC_POINT *point = NULL;

    bctx = BN_CTX_new();
    if (bctx == NULL) goto cleanup;
    group = EC_GROUP_new_by_curve_name(NID_sm2);
    if (group == NULL) goto cleanup;
    order = BN_new();
    if (order == NULL) goto cleanup;
    if (EC_GROUP_get_order(group, order, bctx) != 1) goto cleanup;
    d = BN_bin2bn(priv, EDGE_GM_SM2_PRIVATE_LEN, NULL);
    if (d == NULL) goto cleanup;

    if (BN_is_zero(d) || BN_cmp(d, order) >= 0) {
        rc = EDGE_GM_ERR_INVALID;
        goto cleanup;
    }

    point = EC_POINT_new(group);
    if (point == NULL) goto cleanup;
    if (EC_POINT_mul(group, point, d, NULL, NULL, bctx) != 1) goto cleanup;
    if (EC_POINT_is_at_infinity(group, point) == 1) {
        rc = EDGE_GM_ERR_INVALID;
        goto cleanup;
    }
    if (EC_POINT_point2oct(group, point, POINT_CONVERSION_UNCOMPRESSED, pub,
                           EDGE_GM_SM2_PUBLIC_LEN, bctx) != (size_t)EDGE_GM_SM2_PUBLIC_LEN)
        goto cleanup;

    rc = EDGE_GM_OK;

cleanup:
    if (rc != EDGE_GM_OK && pub != NULL)
        edge_secure_zero(pub, EDGE_GM_SM2_PUBLIC_LEN);
    if (d != NULL) BN_clear_free(d);
    BN_free(order);
    EC_POINT_free(point);
    EC_GROUP_free(group);
    BN_CTX_free(bctx);
    return rc;
}

static int gm_sm2_validate_public(const uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN]) {
    int ok = 0;
    BN_CTX *bctx = NULL;
    EC_GROUP *group = NULL;
    EC_POINT *point = NULL;

    if (pub == NULL || pub[0] != 0x04) return 0;
    bctx = BN_CTX_new();
    if (bctx == NULL) goto cleanup;
    group = EC_GROUP_new_by_curve_name(NID_sm2);
    if (group == NULL) goto cleanup;
    point = EC_POINT_new(group);
    if (point == NULL) goto cleanup;
    if (EC_POINT_oct2point(group, point, pub, EDGE_GM_SM2_PUBLIC_LEN, bctx) != 1) goto cleanup;
    if (EC_POINT_is_at_infinity(group, point) == 1) goto cleanup;
    if (EC_POINT_is_on_curve(group, point, bctx) != 1) goto cleanup;
    ok = 1;

cleanup:
    EC_POINT_free(point);
    EC_GROUP_free(group);
    BN_CTX_free(bctx);
    return ok;
}

static EVP_PKEY *gm_sm2_make_private_key(const uint8_t priv[EDGE_GM_SM2_PRIVATE_LEN],
                                         const uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN]) {
    int ok = 0;
    BIGNUM *d = NULL;
    OSSL_PARAM_BLD *bld = NULL;
    OSSL_PARAM *params = NULL;
    EVP_PKEY_CTX *ctx = NULL;
    EVP_PKEY *pkey = NULL;

    d = BN_bin2bn(priv, EDGE_GM_SM2_PRIVATE_LEN, NULL);
    if (d == NULL) goto cleanup;
    bld = OSSL_PARAM_BLD_new();
    if (bld == NULL) goto cleanup;
    if (OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "SM2", 0) != 1)
        goto cleanup;
    if (OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_PRIV_KEY, d) != 1) goto cleanup;
    if (OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub,
                                         EDGE_GM_SM2_PUBLIC_LEN) != 1)
        goto cleanup;
    params = OSSL_PARAM_BLD_to_param(bld);
    if (params == NULL) goto cleanup;
    ctx = EVP_PKEY_CTX_new_from_name(NULL, "SM2", NULL);
    if (ctx == NULL) goto cleanup;
    if (EVP_PKEY_fromdata_init(ctx) != 1) goto cleanup;
    if (EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_KEYPAIR, params) != 1) {
        pkey = NULL;
        goto cleanup;
    }
    ok = 1;

cleanup:
    if (!ok) {
        EVP_PKEY_free(pkey);
        pkey = NULL;
    }
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    if (d != NULL) BN_clear_free(d);
    return pkey;
}

static EVP_PKEY *gm_sm2_make_public_key(const uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN]) {
    int ok = 0;
    OSSL_PARAM_BLD *bld = NULL;
    OSSL_PARAM *params = NULL;
    EVP_PKEY_CTX *ctx = NULL;
    EVP_PKEY *pkey = NULL;

    bld = OSSL_PARAM_BLD_new();
    if (bld == NULL) goto cleanup;
    if (OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "SM2", 0) != 1)
        goto cleanup;
    if (OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub,
                                         EDGE_GM_SM2_PUBLIC_LEN) != 1)
        goto cleanup;
    params = OSSL_PARAM_BLD_to_param(bld);
    if (params == NULL) goto cleanup;
    ctx = EVP_PKEY_CTX_new_from_name(NULL, "SM2", NULL);
    if (ctx == NULL) goto cleanup;
    if (EVP_PKEY_fromdata_init(ctx) != 1) goto cleanup;
    if (EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_PUBLIC_KEY, params) != 1) {
        pkey = NULL;
        goto cleanup;
    }
    ok = 1;

cleanup:
    if (!ok) {
        EVP_PKEY_free(pkey);
        pkey = NULL;
    }
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    return pkey;
}

static int gm_sm2_set_user_id(EVP_PKEY_CTX *pctx) {
    if (pctx == NULL) return 0;
    return EVP_PKEY_CTX_set1_id(pctx, EDGE_GM_SM2_DEFAULT_USER_ID,
                                (int)(sizeof(EDGE_GM_SM2_DEFAULT_USER_ID) - 1)) == 1;
}

edge_gm_soft_hsm_t *edge_gm_soft_hsm_create_in(edge_gm_soft_hsm_storage_t *storage) {
    edge_gm_soft_hsm_t *hsm;

    if (storage == NULL) return NULL;
    edge_secure_zero(storage, sizeof(*storage));
    hsm = (edge_gm_soft_hsm_t *)(void *)storage->raw;
    hsm->magic = GM_SOFT_HSM_MAGIC;
    hsm->storage = storage;
    return hsm;
}

void edge_gm_soft_hsm_destroy(edge_gm_soft_hsm_t *hsm) {
    edge_gm_soft_hsm_storage_t *storage;

    if (!gm_hsm_valid(hsm)) return;
    storage = hsm->storage;
    if (storage != NULL) {
        edge_secure_zero(storage, sizeof(*storage));
    } else {
        edge_secure_zero(hsm, sizeof(*hsm));
    }
}

uint32_t edge_gm_soft_hsm_capabilities(const edge_gm_soft_hsm_t *hsm) {
    uint32_t caps = 0;
    EVP_PKEY_CTX *pctx;
    EVP_CIPHER *cipher;

    if (!gm_hsm_valid(hsm)) return 0;

    pctx = EVP_PKEY_CTX_new_from_name(NULL, "SM2", NULL);
    if (pctx != NULL) {
        caps |= (uint32_t)EDGE_GM_CAP_SM2;
        EVP_PKEY_CTX_free(pctx);
    } else {
        ERR_clear_error();
    }
    if (EVP_sm3() != NULL) caps |= (uint32_t)EDGE_GM_CAP_SM3;

    cipher = EVP_CIPHER_fetch(NULL, "SM4-CBC", NULL);
    if (cipher != NULL) {
        caps |= (uint32_t)EDGE_GM_CAP_SM4_CBC;
        EVP_CIPHER_free(cipher);
    } else {
        ERR_clear_error();
    }
    cipher = EVP_CIPHER_fetch(NULL, "SM4-GCM", NULL);
    if (cipher != NULL) {
        caps |= (uint32_t)EDGE_GM_CAP_SM4_GCM;
        EVP_CIPHER_free(cipher);
    } else {
        ERR_clear_error();
    }
    return caps;
}

int edge_gm_sm2_generate(edge_gm_soft_hsm_t *hsm, unsigned slot) {
    int rc = EDGE_GM_ERR_CRYPTO;
    uint8_t priv[EDGE_GM_SM2_PRIVATE_LEN];
    uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN];
    EVP_PKEY_CTX *ctx = NULL;
    EVP_PKEY *pkey = NULL;
    BIGNUM *bn = NULL;
    gm_slot_t *s;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    s = &hsm->slots[slot];
    if (s->kind != GM_SLOT_EMPTY) return EDGE_GM_ERR_SLOT;

    edge_secure_zero(priv, sizeof(priv));
    edge_secure_zero(pub, sizeof(pub));

    ctx = EVP_PKEY_CTX_new_from_name(NULL, "SM2", NULL);
    if (ctx == NULL) goto cleanup;
    if (EVP_PKEY_keygen_init(ctx) != 1) goto cleanup;
    if (EVP_PKEY_keygen(ctx, &pkey) != 1) goto cleanup;
    if (EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_PRIV_KEY, &bn) != 1) goto cleanup;
    if (BN_num_bits(bn) > 256) goto cleanup;
    if (BN_bn2binpad(bn, priv, EDGE_GM_SM2_PRIVATE_LEN) != EDGE_GM_SM2_PRIVATE_LEN) goto cleanup;
    if (gm_sm2_derive_public(priv, pub) != EDGE_GM_OK) goto cleanup;

    edge_secure_zero(s, sizeof(*s));
    s->kind = GM_SLOT_SM2;
    memcpy(s->sm2_priv, priv, EDGE_GM_SM2_PRIVATE_LEN);
    memcpy(s->sm2_pub, pub, EDGE_GM_SM2_PUBLIC_LEN);
    rc = EDGE_GM_OK;

cleanup:
    if (bn != NULL) BN_clear_free(bn);
    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(ctx);
    edge_secure_zero(priv, sizeof(priv));
    edge_secure_zero(pub, sizeof(pub));
    return rc;
}

int edge_gm_sm2_import_private(edge_gm_soft_hsm_t *hsm, unsigned slot,
                               const uint8_t priv[EDGE_GM_SM2_PRIVATE_LEN]) {
    int rc;
    uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN];
    gm_slot_t *s;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (priv == NULL) return EDGE_GM_ERR_INVALID;
    s = &hsm->slots[slot];
    if (s->kind != GM_SLOT_EMPTY) return EDGE_GM_ERR_SLOT;

    rc = gm_sm2_derive_public(priv, pub);
    if (rc != EDGE_GM_OK) return rc;

    edge_secure_zero(s, sizeof(*s));
    s->kind = GM_SLOT_SM2;
    memcpy(s->sm2_priv, priv, EDGE_GM_SM2_PRIVATE_LEN);
    memcpy(s->sm2_pub, pub, EDGE_GM_SM2_PUBLIC_LEN);
    edge_secure_zero(pub, sizeof(pub));
    return EDGE_GM_OK;
}

int edge_gm_sm2_export_public(const edge_gm_soft_hsm_t *hsm, unsigned slot,
                              uint8_t out[EDGE_GM_SM2_PUBLIC_LEN]) {
    const gm_slot_t *s;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (out == NULL) return EDGE_GM_ERR_INVALID;
    s = &hsm->slots[slot];
    if (s->kind != GM_SLOT_SM2) return EDGE_GM_ERR_SLOT;
    memcpy(out, s->sm2_pub, EDGE_GM_SM2_PUBLIC_LEN);
    return EDGE_GM_OK;
}

int edge_gm_sm2_sign(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t *msg, size_t len,
                     uint8_t *sig_out, size_t *sig_len) {
    int rc = EDGE_GM_ERR_CRYPTO;
    EVP_PKEY *key = NULL;
    EVP_MD_CTX *md = NULL;
    EVP_PKEY_CTX *pctx = NULL;
    uint8_t sig_tmp[EDGE_GM_SM2_SIGNATURE_MAX_LEN];
    size_t written = sizeof(sig_tmp);
    size_t capacity;
    const uint8_t *message;
    gm_slot_t *s;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (sig_out == NULL || sig_len == NULL || (msg == NULL && len > 0) || len > (size_t)INT_MAX)
        return EDGE_GM_ERR_INVALID;
    s = &hsm->slots[slot];
    if (s->kind != GM_SLOT_SM2) return EDGE_GM_ERR_SLOT;

    capacity = *sig_len;
    message = msg != NULL ? msg : (const uint8_t *)"";

    key = gm_sm2_make_private_key(s->sm2_priv, s->sm2_pub);
    if (key == NULL) goto cleanup;
    md = EVP_MD_CTX_new();
    if (md == NULL) goto cleanup;
    if (EVP_DigestSignInit(md, &pctx, EVP_sm3(), NULL, key) != 1) goto cleanup;
    if (!gm_sm2_set_user_id(pctx)) goto cleanup;
    if (len > 0 && EVP_DigestSignUpdate(md, message, len) != 1) goto cleanup;
    /* Sign into a stack buffer first: DER length varies per signature, so a
     * length probed from a discarded signature cannot size a retry. */
    if (EVP_DigestSignFinal(md, sig_tmp, &written) != 1) goto cleanup;
    if (written > capacity) {
        *sig_len = EDGE_GM_SM2_SIGNATURE_MAX_LEN;
        rc = EDGE_GM_ERR_INVALID;
        goto cleanup;
    }
    memcpy(sig_out, sig_tmp, written);
    *sig_len = written;
    rc = EDGE_GM_OK;

cleanup:
    edge_secure_zero(sig_tmp, sizeof(sig_tmp));
    if (rc != EDGE_GM_OK && rc != EDGE_GM_ERR_INVALID) *sig_len = 0;
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);
    return rc;
}

int edge_gm_sm2_verify(const edge_gm_soft_hsm_t *hsm,
                       const uint8_t pub[EDGE_GM_SM2_PUBLIC_LEN], const uint8_t *msg, size_t len,
                       const uint8_t *sig, size_t sig_len) {
    int rc = EDGE_GM_ERR_CRYPTO;
    EVP_PKEY *key = NULL;
    EVP_MD_CTX *md = NULL;
    EVP_PKEY_CTX *pctx = NULL;
    const uint8_t *message;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (pub == NULL || sig == NULL || (msg == NULL && len > 0) || len > (size_t)INT_MAX)
        return EDGE_GM_ERR_INVALID;
    if (!gm_sm2_validate_public(pub)) return EDGE_GM_ERR_INVALID;

    message = msg != NULL ? msg : (const uint8_t *)"";
    key = gm_sm2_make_public_key(pub);
    if (key == NULL) goto cleanup;
    md = EVP_MD_CTX_new();
    if (md == NULL) goto cleanup;
    if (EVP_DigestVerifyInit(md, &pctx, EVP_sm3(), NULL, key) != 1) goto cleanup;
    if (!gm_sm2_set_user_id(pctx)) goto cleanup;
    if (EVP_DigestVerify(md, sig, sig_len, message, len) == 1) rc = EDGE_GM_OK;

cleanup:
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);
    return rc;
}

int edge_gm_sm4_generate_key(edge_gm_soft_hsm_t *hsm, unsigned slot) {
    int rc = EDGE_GM_ERR_CRYPTO;
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    gm_slot_t *s;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    s = &hsm->slots[slot];
    if (s->kind != GM_SLOT_EMPTY) return EDGE_GM_ERR_SLOT;

    edge_secure_zero(key, sizeof(key));
    if (RAND_bytes(key, EDGE_GM_SM4_KEY_LEN) == 1) {
        edge_secure_zero(s, sizeof(*s));
        s->kind = GM_SLOT_SM4;
        memcpy(s->sm4_key, key, EDGE_GM_SM4_KEY_LEN);
        rc = EDGE_GM_OK;
    }
    edge_secure_zero(key, sizeof(key));
    return rc;
}

int edge_gm_sm4_import_key(edge_gm_soft_hsm_t *hsm, unsigned slot,
                           const uint8_t key[EDGE_GM_SM4_KEY_LEN]) {
    gm_slot_t *s;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (key == NULL) return EDGE_GM_ERR_INVALID;
    s = &hsm->slots[slot];
    if (s->kind != GM_SLOT_EMPTY) return EDGE_GM_ERR_SLOT;
    edge_secure_zero(s, sizeof(*s));
    s->kind = GM_SLOT_SM4;
    memcpy(s->sm4_key, key, EDGE_GM_SM4_KEY_LEN);
    return EDGE_GM_OK;
}

int edge_gm_slot_destroy(edge_gm_soft_hsm_t *hsm, unsigned slot) {
    gm_slot_t *s;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    s = &hsm->slots[slot];
    if (s->kind == GM_SLOT_EMPTY) return EDGE_GM_ERR_SLOT;
    edge_secure_zero(s, sizeof(*s));
    return EDGE_GM_OK;
}

int edge_gm_sm3(const uint8_t *msg, size_t len, uint8_t out[EDGE_GM_SM3_DIGEST_LEN]) {
    const EVP_MD *md;
    unsigned int out_len = 0;
    const uint8_t *message;

    if (out == NULL || (msg == NULL && len > 0) || len > (size_t)INT_MAX)
        return EDGE_GM_ERR_INVALID;
    md = EVP_sm3();
    if (md == NULL) return EDGE_GM_ERR_UNSUPPORTED;
    message = msg != NULL ? msg : (const uint8_t *)"";
    if (EVP_Digest(message, len, out, &out_len, md, NULL) != 1 || out_len != 32u) {
        edge_secure_zero(out, EDGE_GM_SM3_DIGEST_LEN);
        return EDGE_GM_ERR_CRYPTO;
    }
    return EDGE_GM_OK;
}

int edge_gm_sm4_cbc_encrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_IV_LEN], const uint8_t *in, size_t len,
                            uint8_t *out, size_t *out_len) {
    int rc = EDGE_GM_ERR_CRYPTO;
    int outl = 0;
    int finl = 0;
    int may_have_written = 0;
    size_t capacity;
    size_t needed;
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    EVP_CIPHER *cipher = NULL;
    EVP_CIPHER_CTX *ctx = NULL;
    const uint8_t *input;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (iv == NULL || out == NULL || out_len == NULL || (in == NULL && len > 0) ||
        len > (size_t)INT_MAX - EDGE_GM_SM4_BLOCK_LEN)
        return EDGE_GM_ERR_INVALID;
    if (hsm->slots[slot].kind != GM_SLOT_SM4) return EDGE_GM_ERR_SLOT;

    needed = ((len / EDGE_GM_SM4_BLOCK_LEN) + 1u) * EDGE_GM_SM4_BLOCK_LEN;
    capacity = *out_len;
    if (capacity < needed) {
        *out_len = needed;
        return EDGE_GM_ERR_INVALID;
    }

    edge_secure_zero(key, sizeof(key));
    memcpy(key, hsm->slots[slot].sm4_key, EDGE_GM_SM4_KEY_LEN);
    input = in != NULL ? in : (const uint8_t *)"";

    cipher = EVP_CIPHER_fetch(NULL, "SM4-CBC", NULL);
    if (cipher == NULL) {
        ERR_clear_error();
        rc = EDGE_GM_ERR_UNSUPPORTED;
        goto cleanup;
    }
    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) goto cleanup;
    if (EVP_EncryptInit_ex(ctx, cipher, NULL, key, iv) != 1) goto cleanup;
    if (EVP_CIPHER_CTX_set_padding(ctx, 1) != 1) goto cleanup;
    if (len > 0) {
        may_have_written = 1;
        if (EVP_EncryptUpdate(ctx, out, &outl, input, (int)len) != 1) goto cleanup;
    }
    may_have_written = 1;
    if (EVP_EncryptFinal_ex(ctx, out + outl, &finl) != 1) goto cleanup;
    *out_len = (size_t)outl + (size_t)finl;
    rc = EDGE_GM_OK;

cleanup:
    if (rc != EDGE_GM_OK && may_have_written) edge_secure_zero(out, needed);
    EVP_CIPHER_CTX_free(ctx);
    EVP_CIPHER_free(cipher);
    edge_secure_zero(key, sizeof(key));
    return rc;
}

int edge_gm_sm4_cbc_decrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_IV_LEN], const uint8_t *in, size_t len,
                            uint8_t *out, size_t *out_len) {
    int rc = EDGE_GM_ERR_CRYPTO;
    int outl = 0;
    int finl = 0;
    int may_have_written = 0;
    size_t capacity;
    size_t clear_len;
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    EVP_CIPHER *cipher = NULL;
    EVP_CIPHER_CTX *ctx = NULL;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (iv == NULL || in == NULL || out == NULL || out_len == NULL) return EDGE_GM_ERR_INVALID;
    if (hsm->slots[slot].kind != GM_SLOT_SM4) return EDGE_GM_ERR_SLOT;

    capacity = *out_len;
    clear_len = capacity < len ? capacity : len;
    if (len == 0 || (len % EDGE_GM_SM4_BLOCK_LEN) != 0 || len > (size_t)INT_MAX) {
        if (clear_len > 0) edge_secure_zero(out, clear_len);
        *out_len = 0;
        return EDGE_GM_ERR_INVALID;
    }
    if (capacity < len) {
        *out_len = len;
        return EDGE_GM_ERR_INVALID;
    }

    edge_secure_zero(key, sizeof(key));
    memcpy(key, hsm->slots[slot].sm4_key, EDGE_GM_SM4_KEY_LEN);

    cipher = EVP_CIPHER_fetch(NULL, "SM4-CBC", NULL);
    if (cipher == NULL) {
        ERR_clear_error();
        rc = EDGE_GM_ERR_UNSUPPORTED;
        goto cleanup;
    }
    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) goto cleanup;
    if (EVP_DecryptInit_ex(ctx, cipher, NULL, key, iv) != 1) goto cleanup;
    if (EVP_CIPHER_CTX_set_padding(ctx, 1) != 1) goto cleanup;
    may_have_written = 1;
    if (EVP_DecryptUpdate(ctx, out, &outl, in, (int)len) != 1) goto cleanup;
    if (EVP_DecryptFinal_ex(ctx, out + outl, &finl) != 1) goto cleanup;
    *out_len = (size_t)outl + (size_t)finl;
    rc = EDGE_GM_OK;

cleanup:
    if (rc != EDGE_GM_OK) {
        if (may_have_written && len > 0) edge_secure_zero(out, len);
        *out_len = 0;
    }
    EVP_CIPHER_CTX_free(ctx);
    EVP_CIPHER_free(cipher);
    edge_secure_zero(key, sizeof(key));
    return rc;
}

int edge_gm_sm4_gcm_encrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_GCM_IV_LEN], const uint8_t *aad,
                            size_t aad_len, const uint8_t *in, size_t len, uint8_t *out,
                            uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN]) {
    int rc = EDGE_GM_ERR_CRYPTO;
    int outl = 0;
    int finl = 0;
    int may_have_written = 0;
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    EVP_CIPHER *cipher = NULL;
    EVP_CIPHER_CTX *ctx = NULL;
    const uint8_t *input;
    const uint8_t *aad_data;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (iv == NULL || tag == NULL || out == NULL || (in == NULL && len > 0) ||
        (aad == NULL && aad_len > 0) || len > (size_t)INT_MAX || aad_len > (size_t)INT_MAX)
        return EDGE_GM_ERR_INVALID;
    if (hsm->slots[slot].kind != GM_SLOT_SM4) return EDGE_GM_ERR_SLOT;

    edge_secure_zero(key, sizeof(key));
    memcpy(key, hsm->slots[slot].sm4_key, EDGE_GM_SM4_KEY_LEN);
    input = in != NULL ? in : (const uint8_t *)"";
    aad_data = aad != NULL ? aad : (const uint8_t *)"";

    cipher = EVP_CIPHER_fetch(NULL, "SM4-GCM", NULL);
    if (cipher == NULL) {
        ERR_clear_error();
        rc = EDGE_GM_ERR_UNSUPPORTED;
        goto cleanup;
    }
    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) goto cleanup;
    if (EVP_EncryptInit_ex(ctx, cipher, NULL, NULL, NULL) != 1) goto cleanup;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, EDGE_GM_SM4_GCM_IV_LEN, NULL) != 1)
        goto cleanup;
    if (EVP_EncryptInit_ex(ctx, NULL, NULL, key, iv) != 1) goto cleanup;
    if (aad_len > 0) {
        int aad_out = 0;
        if (EVP_EncryptUpdate(ctx, NULL, &aad_out, aad_data, (int)aad_len) != 1) goto cleanup;
    }
    if (len > 0) {
        may_have_written = 1;
        if (EVP_EncryptUpdate(ctx, out, &outl, input, (int)len) != 1) goto cleanup;
    }
    may_have_written = 1;
    if (EVP_EncryptFinal_ex(ctx, out + outl, &finl) != 1) goto cleanup;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, EDGE_GM_SM4_GCM_TAG_LEN, tag) != 1)
        goto cleanup;
    rc = EDGE_GM_OK;

cleanup:
    if (rc != EDGE_GM_OK && may_have_written && len > 0) edge_secure_zero(out, len);
    EVP_CIPHER_CTX_free(ctx);
    EVP_CIPHER_free(cipher);
    edge_secure_zero(key, sizeof(key));
    return rc;
}

int edge_gm_sm4_gcm_decrypt(edge_gm_soft_hsm_t *hsm, unsigned slot,
                            const uint8_t iv[EDGE_GM_SM4_GCM_IV_LEN], const uint8_t *aad,
                            size_t aad_len, const uint8_t *in, size_t len, uint8_t *out,
                            const uint8_t tag[EDGE_GM_SM4_GCM_TAG_LEN]) {
    int rc = EDGE_GM_ERR_CRYPTO;
    int outl = 0;
    int finl = 0;
    int may_have_written = 0;
    uint8_t key[EDGE_GM_SM4_KEY_LEN];
    uint8_t tag_copy[EDGE_GM_SM4_GCM_TAG_LEN];
    EVP_CIPHER *cipher = NULL;
    EVP_CIPHER_CTX *ctx = NULL;
    const uint8_t *input;
    const uint8_t *aad_data;

    if (!gm_hsm_valid(hsm)) return EDGE_GM_ERR_INVALID;
    if (!gm_slot_index_valid(slot)) return EDGE_GM_ERR_SLOT;
    if (iv == NULL || tag == NULL || out == NULL || (in == NULL && len > 0) ||
        (aad == NULL && aad_len > 0) || len > (size_t)INT_MAX || aad_len > (size_t)INT_MAX)
        return EDGE_GM_ERR_INVALID;
    if (hsm->slots[slot].kind != GM_SLOT_SM4) return EDGE_GM_ERR_SLOT;

    edge_secure_zero(key, sizeof(key));
    memcpy(key, hsm->slots[slot].sm4_key, EDGE_GM_SM4_KEY_LEN);
    memcpy(tag_copy, tag, EDGE_GM_SM4_GCM_TAG_LEN);
    input = in != NULL ? in : (const uint8_t *)"";
    aad_data = aad != NULL ? aad : (const uint8_t *)"";

    cipher = EVP_CIPHER_fetch(NULL, "SM4-GCM", NULL);
    if (cipher == NULL) {
        ERR_clear_error();
        rc = EDGE_GM_ERR_UNSUPPORTED;
        goto cleanup;
    }
    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) goto cleanup;
    if (EVP_DecryptInit_ex(ctx, cipher, NULL, NULL, NULL) != 1) goto cleanup;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, EDGE_GM_SM4_GCM_IV_LEN, NULL) != 1)
        goto cleanup;
    if (EVP_DecryptInit_ex(ctx, NULL, NULL, key, iv) != 1) goto cleanup;
    if (aad_len > 0) {
        int aad_out = 0;
        if (EVP_DecryptUpdate(ctx, NULL, &aad_out, aad_data, (int)aad_len) != 1) goto cleanup;
    }
    if (len > 0) {
        may_have_written = 1;
        if (EVP_DecryptUpdate(ctx, out, &outl, input, (int)len) != 1) goto cleanup;
    }
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, EDGE_GM_SM4_GCM_TAG_LEN, tag_copy) != 1)
        goto cleanup;
    may_have_written = 1;
    if (EVP_DecryptFinal_ex(ctx, out + outl, &finl) != 1) goto cleanup;
    rc = EDGE_GM_OK;

cleanup:
    if (rc != EDGE_GM_OK && may_have_written && len > 0) edge_secure_zero(out, len);
    EVP_CIPHER_CTX_free(ctx);
    EVP_CIPHER_free(cipher);
    edge_secure_zero(key, sizeof(key));
    return rc;
}

static int gm_ops_sm2_generate(void *ctx, unsigned slot) {
    return edge_gm_sm2_generate((edge_gm_soft_hsm_t *)ctx, slot);
}

static int gm_ops_sm2_import_private(void *ctx, unsigned slot, const uint8_t priv[32]) {
    return edge_gm_sm2_import_private((edge_gm_soft_hsm_t *)ctx, slot, priv);
}

static int gm_ops_sm2_export_public(void *ctx, unsigned slot, uint8_t out[65]) {
    return edge_gm_sm2_export_public((const edge_gm_soft_hsm_t *)ctx, slot, out);
}

static int gm_ops_sm2_sign(void *ctx, unsigned slot, const uint8_t *msg, size_t len,
                           uint8_t *sig_out, size_t *sig_len) {
    return edge_gm_sm2_sign((edge_gm_soft_hsm_t *)ctx, slot, msg, len, sig_out, sig_len);
}

static int gm_ops_sm2_verify(void *ctx, const uint8_t pub[65], const uint8_t *msg, size_t len,
                             const uint8_t *sig, size_t sig_len) {
    return edge_gm_sm2_verify((const edge_gm_soft_hsm_t *)ctx, pub, msg, len, sig, sig_len);
}

static int gm_ops_sm4_generate_key(void *ctx, unsigned slot) {
    return edge_gm_sm4_generate_key((edge_gm_soft_hsm_t *)ctx, slot);
}

static int gm_ops_sm4_import_key(void *ctx, unsigned slot, const uint8_t key[16]) {
    return edge_gm_sm4_import_key((edge_gm_soft_hsm_t *)ctx, slot, key);
}

static int gm_ops_sm4_cbc_encrypt(void *ctx, unsigned slot, const uint8_t iv[16],
                                  const uint8_t *in, size_t len, uint8_t *out, size_t *out_len) {
    return edge_gm_sm4_cbc_encrypt((edge_gm_soft_hsm_t *)ctx, slot, iv, in, len, out, out_len);
}

static int gm_ops_sm4_cbc_decrypt(void *ctx, unsigned slot, const uint8_t iv[16],
                                  const uint8_t *in, size_t len, uint8_t *out, size_t *out_len) {
    return edge_gm_sm4_cbc_decrypt((edge_gm_soft_hsm_t *)ctx, slot, iv, in, len, out, out_len);
}

static int gm_ops_sm4_gcm_encrypt(void *ctx, unsigned slot, const uint8_t iv[12],
                                  const uint8_t *aad, size_t aad_len, const uint8_t *in,
                                  size_t len, uint8_t *out, uint8_t tag[16]) {
    return edge_gm_sm4_gcm_encrypt((edge_gm_soft_hsm_t *)ctx, slot, iv, aad, aad_len, in, len,
                                   out, tag);
}

static int gm_ops_sm4_gcm_decrypt(void *ctx, unsigned slot, const uint8_t iv[12],
                                  const uint8_t *aad, size_t aad_len, const uint8_t *in,
                                  size_t len, uint8_t *out, const uint8_t tag[16]) {
    return edge_gm_sm4_gcm_decrypt((edge_gm_soft_hsm_t *)ctx, slot, iv, aad, aad_len, in, len,
                                   out, tag);
}

static int gm_ops_slot_destroy(void *ctx, unsigned slot) {
    return edge_gm_slot_destroy((edge_gm_soft_hsm_t *)ctx, slot);
}

static uint32_t gm_ops_capabilities(void *ctx) {
    return edge_gm_soft_hsm_capabilities((const edge_gm_soft_hsm_t *)ctx);
}

static int gm_ops_sm3(void *ctx, const uint8_t *msg, size_t len, uint8_t out[32]) {
    if (!gm_hsm_valid((const edge_gm_soft_hsm_t *)ctx)) return EDGE_GM_ERR_INVALID;
    return edge_gm_sm3(msg, len, out);
}

int edge_gm_soft_hsm_ops(edge_gm_soft_hsm_t *hsm, edge_gm_hsm_ops_t *ops, void **ctx) {
    if (!gm_hsm_valid(hsm) || ops == NULL || ctx == NULL) return EDGE_GM_ERR_INVALID;
    memset(ops, 0, sizeof(*ops));
    ops->sm2_generate = gm_ops_sm2_generate;
    ops->sm2_import_private = gm_ops_sm2_import_private;
    ops->sm2_export_public = gm_ops_sm2_export_public;
    ops->sm2_sign = gm_ops_sm2_sign;
    ops->sm2_verify = gm_ops_sm2_verify;
    ops->sm4_generate_key = gm_ops_sm4_generate_key;
    ops->sm4_import_key = gm_ops_sm4_import_key;
    ops->sm4_cbc_encrypt = gm_ops_sm4_cbc_encrypt;
    ops->sm4_cbc_decrypt = gm_ops_sm4_cbc_decrypt;
    ops->sm4_gcm_encrypt = gm_ops_sm4_gcm_encrypt;
    ops->sm4_gcm_decrypt = gm_ops_sm4_gcm_decrypt;
    ops->slot_destroy = gm_ops_slot_destroy;
    ops->capabilities = gm_ops_capabilities;
    ops->sm3 = gm_ops_sm3;
    *ctx = hsm;
    return EDGE_GM_OK;
}
