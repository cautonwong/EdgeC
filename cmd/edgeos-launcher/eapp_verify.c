#define _GNU_SOURCE

#include "eapp_verify.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define EAPP_MAGIC "EDGEAPP1\n"
#define EAPP_MAGIC_LEN 9u
#define EAPP_SIGNATURE_LEN 64u
#define EAPP_MAX_PACKAGE (32u * 1024u * 1024u)

static void set_reason(char *reason, size_t size, const char *text) {
    if (reason && size) snprintf(reason, size, "%s", text);
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int read_pubkey(const char *path, uint8_t key[32], char *reason, size_t size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        set_reason(reason, size, "cannot open launcher public key");
        return -1;
    }
    uint8_t raw[130];
    ssize_t n = read(fd, raw, sizeof(raw));
    close(fd);
    if (n == 32) {
        memcpy(key, raw, 32);
        return 0;
    }
    if (n == 64 || (n == 65 && raw[64] == '\n')) {
        for (size_t i = 0; i < 32; i++) {
            int hi = hex_value((char)raw[i * 2]);
            int lo = hex_value((char)raw[i * 2 + 1]);
            if (hi < 0 || lo < 0) {
                set_reason(reason, size, "public key is not hex");
                return -1;
            }
            key[i] = (uint8_t)((hi << 4) | lo);
        }
        return 0;
    }
    set_reason(reason, size, "public key must be 32 raw bytes or 64 hex characters");
    return -1;
}

static int verify_mapped(const uint8_t *map, size_t len, const char *pubkey_path, char *reason,
                         size_t reason_size) {
    if (memcmp(map, EAPP_MAGIC, EAPP_MAGIC_LEN) != 0) {
        set_reason(reason, reason_size, "bad .eapp magic");
        return -1;
    }
    /* The signature covers every byte before it, including the u32 length. */
    size_t signed_len = len - EAPP_SIGNATURE_LEN;
    uint32_t sig_len = (uint32_t)map[signed_len - 4u] |
                       ((uint32_t)map[signed_len - 3u] << 8) |
                       ((uint32_t)map[signed_len - 2u] << 16) |
                       ((uint32_t)map[signed_len - 1u] << 24);
    if (sig_len != EAPP_SIGNATURE_LEN) {
        set_reason(reason, reason_size, "bad .eapp signature length");
        return -1;
    }
    uint8_t key[32];
    if (read_pubkey(pubkey_path, key, reason, reason_size) != 0) return -1;
    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, key, sizeof(key));
    if (!pkey) {
        set_reason(reason, reason_size, "cannot load launcher public key");
        return -1;
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = ctx && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pkey) == 1 &&
             EVP_DigestVerify(ctx, map + signed_len, EAPP_SIGNATURE_LEN, map, signed_len) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    if (!ok) {
        set_reason(reason, reason_size, "app package signature rejected");
        return -1;
    }
    return 0;
}

int launcher_verify_eapp(const char *apps_root, const char *app_id, const char *pubkey_path,
                         char *reason, size_t reason_size) {
    char path[512];
    int n = snprintf(path, sizeof(path), "%s/%s/package.eapp", apps_root, app_id);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        set_reason(reason, reason_size, "app package path too long");
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        set_reason(reason, reason_size, "signed .eapp package missing");
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        set_reason(reason, reason_size, "app package is not a regular file");
        return -1;
    }
    if (st.st_size < (off_t)(EAPP_MAGIC_LEN + 32u + 4u + 4u + 4u + EAPP_SIGNATURE_LEN)) {
        close(fd);
        set_reason(reason, reason_size, "app package truncated");
        return -1;
    }
    if ((uint64_t)st.st_size > EAPP_MAX_PACKAGE) {
        close(fd);
        set_reason(reason, reason_size, "app package too large");
        return -1;
    }
    size_t len = (size_t)st.st_size;
    uint8_t *map = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        set_reason(reason, reason_size, "cannot map app package");
        return -1;
    }
    int rc = verify_mapped(map, len, pubkey_path, reason, reason_size);
    munmap(map, len);
    return rc;
}
