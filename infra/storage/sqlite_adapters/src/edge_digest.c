#include "edge_digest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal_crypto.h"

/* SHA-256 runs through the crypto port; this adapter never touches OpenSSL. */
struct edge_sha256_s {
    const crypto_ops_t *ops;
    void *ctx;
};

static const crypto_ops_t *sha256_ops(void) {
    const crypto_ops_t *ops = hal_crypto_get_ops();
    if (!ops || !ops->hash_init || !ops->hash_update || !ops->hash_finish) return NULL;
    return ops;
}

int edge_sha256_file(const char *path, char hex[65], unsigned long long *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    const crypto_ops_t *ops = sha256_ops();
    void *ctx = ops ? ops->hash_init(CRYPTO_HASH_SHA256) : NULL;
    uint8_t digest[64];
    unsigned long long total = 0;
    char buf[512];
    size_t got;
    int ok = ctx != NULL;
    while (ok && (got = fread(buf, 1, sizeof(buf), f)) > 0) {
        total += got;
        if (ops->hash_update(ctx, (const uint8_t *)buf, got) != 0) ok = 0;
    }
    if (ok) ok = ops->hash_finish(ctx, digest) == 0;
    fclose(f);
    if (!ok) return -1;
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    if (size_out) *size_out = total;
    return 0;
}

edge_sha256_t *edge_sha256_start(void) {
    const crypto_ops_t *ops = sha256_ops();
    if (!ops) return NULL;
    edge_sha256_t *hash = malloc(sizeof(*hash));
    if (!hash) return NULL;
    hash->ops = ops;
    hash->ctx = ops->hash_init(CRYPTO_HASH_SHA256);
    if (!hash->ctx) {
        free(hash);
        return NULL;
    }
    return hash;
}

int edge_sha256_update(edge_sha256_t *ctx, const void *data, size_t len) {
    if (!ctx || !ctx->ctx || (!data && len > 0)) return -1;
    return ctx->ops->hash_update(ctx->ctx, (const uint8_t *)data, len);
}

int edge_sha256_finish_hex(edge_sha256_t *ctx, char hex[65]) {
    if (!ctx || !ctx->ctx || !hex) return -1;
    uint8_t digest[64];
    int rc = ctx->ops->hash_finish(ctx->ctx, digest);
    ctx->ctx = NULL; /* hash_finish releases the context */
    if (rc != 0) return -1;
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return 0;
}

void edge_sha256_free(edge_sha256_t *ctx) {
    if (!ctx) return;
    if (ctx->ctx) {
        uint8_t discard[64];
        ctx->ops->hash_finish(ctx->ctx, discard);
    }
    free(ctx);
}
