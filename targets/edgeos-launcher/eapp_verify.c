#define _GNU_SOURCE

#include "eapp_verify.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "edge_launcher_port.h"

#define EAPP_MAGIC "EDGEAPP1\n"
#define EAPP_MAGIC_LEN 9u
#define EAPP_SIGNATURE_LEN 64u
#define EAPP_MAX_MANIFEST (64u * 1024u)
#define EAPP_MAX_PAYLOAD (16u * 1024u * 1024u)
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

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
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

/* The signed manifest must name the app directory it was installed under. */
static int manifest_id_matches(const uint8_t *manifest, size_t len, const char *app_id) {
    static const char needle[] = "\"id\"";
    size_t needle_len = sizeof(needle) - 1;
    for (size_t i = 0; i + needle_len <= len; i++) {
        if (memcmp(manifest + i, needle, needle_len) != 0) continue;
        size_t p = i + needle_len;
        while (p < len && isspace((unsigned char)manifest[p])) p++;
        if (p >= len || manifest[p] != ':') return -1;
        p++;
        while (p < len && isspace((unsigned char)manifest[p])) p++;
        if (p >= len || manifest[p] != '"') return -1;
        p++;
        size_t start = p;
        while (p < len && manifest[p] != '"') {
            if (manifest[p] == '\\') return -1;
            p++;
        }
        if (p >= len) return -1;
        size_t id_len = p - start;
        size_t app_len = strlen(app_id);
        return id_len == app_len && memcmp(manifest + start, app_id, app_len) == 0 ? 0 : -1;
    }
    return -1;
}

/* The signed manifest decides the execution profile; absent means v1 wasm. */
static int manifest_profile(const uint8_t *manifest, size_t len, char *out, size_t cap) {
    static const char needle[] = "\"execution_profile\"";
    size_t needle_len = sizeof(needle) - 1;
    for (size_t i = 0; i + needle_len <= len; i++) {
        if (memcmp(manifest + i, needle, needle_len) != 0) continue;
        size_t p = i + needle_len;
        while (p < len && isspace((unsigned char)manifest[p])) p++;
        if (p >= len || manifest[p] != ':') return -1;
        p++;
        while (p < len && isspace((unsigned char)manifest[p])) p++;
        if (p >= len || manifest[p] != '"') return -1;
        p++;
        size_t start = p;
        while (p < len && manifest[p] != '"') p++;
        if (p >= len || p == start || p - start >= cap) return -1;
        memcpy(out, manifest + start, p - start);
        out[p - start] = '\0';
        return 0;
    }
    snprintf(out, cap, "%s", "wasm");
    return 0;
}

static int verify_signature(const uint8_t *message, size_t message_len,
                            const uint8_t signature[EAPP_SIGNATURE_LEN], const char *pubkey_path,
                            char *reason, size_t reason_size) {
    uint8_t key[32];
    if (read_pubkey(pubkey_path, key, reason, reason_size) != 0) return -1;
    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, key, sizeof(key));
    if (!pkey) {
        set_reason(reason, reason_size, "cannot load launcher public key");
        return -1;
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = ctx && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pkey) == 1 &&
             EVP_DigestVerify(ctx, signature, EAPP_SIGNATURE_LEN, message, message_len) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    if (!ok) {
        set_reason(reason, reason_size, "app package signature rejected");
        return -1;
    }
    return 0;
}

int launcher_read_eapp(const char *apps_root, const char *app_id, const char *pubkey_path,
                       char *profile, size_t profile_size, uint8_t **payload,
                       size_t *payload_len, char *reason, size_t reason_size) {
    if (!apps_root || !app_id || !pubkey_path || !profile || !profile_size || !payload ||
        !payload_len) {
        set_reason(reason, reason_size, "bad package arguments");
        return -1;
    }
    *payload = NULL;
    *payload_len = 0;

    char path[512];
    int n = snprintf(path, sizeof(path), "%s/%s/package.eapp", apps_root, app_id);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        set_reason(reason, reason_size, "app package path too long");
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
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

    int rc = -1;
    size_t pos = 0;
    uint32_t manifest_len = 0;
    uint32_t body_len = 0;
    uint32_t signature_len = 0;
    const uint8_t *manifest = NULL;
    const uint8_t *body = NULL;
    uint8_t *copy = NULL;
    if (memcmp(map, EAPP_MAGIC, EAPP_MAGIC_LEN) != 0) {
        set_reason(reason, reason_size, "bad .eapp magic");
        goto out;
    }
    pos = EAPP_MAGIC_LEN + 32u;
    if (len - pos < 4u) {
        set_reason(reason, reason_size, "app package truncated");
        goto out;
    }
    manifest_len = read_u32(map + pos);
    pos += 4;
    if (manifest_len > EAPP_MAX_MANIFEST || len - pos < (size_t)manifest_len + 4u) {
        set_reason(reason, reason_size, "app package manifest out of bounds");
        goto out;
    }
    manifest = map + pos;
    pos += manifest_len;
    body_len = read_u32(map + pos);
    pos += 4;
    if (body_len > EAPP_MAX_PAYLOAD || len - pos < (size_t)body_len + 4u) {
        set_reason(reason, reason_size, "app package payload out of bounds");
        goto out;
    }
    body = map + pos;
    pos += body_len;
    signature_len = read_u32(map + pos);
    pos += 4;
    if (signature_len != EAPP_SIGNATURE_LEN || len - pos != signature_len) {
        set_reason(reason, reason_size, "bad .eapp signature length");
        goto out;
    }
    if (verify_signature(map, pos, map + pos, pubkey_path, reason, reason_size) != 0) goto out;
    if (manifest_id_matches(manifest, manifest_len, app_id) != 0) {
        set_reason(reason, reason_size, "manifest id does not match app_id");
        goto out;
    }
    if (manifest_profile(manifest, manifest_len, profile, profile_size) != 0) {
        set_reason(reason, reason_size, "manifest execution_profile is invalid");
        goto out;
    }

    copy = malloc(body_len ? body_len : 1u);
    if (!copy) {
        set_reason(reason, reason_size, "out of memory");
        goto out;
    }
    if (body_len) memcpy(copy, body, body_len);
    *payload = copy;
    *payload_len = body_len;
    rc = 0;
out:
    munmap(map, len);
    return rc;
}

static int hash_file(int fd, uint8_t out[32]) {
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return -1;
    uint8_t buffer[512];
    int rc = EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1 ? 0 : -1;
    while (rc == 0) {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n == 0) break;
        if (n < 0) {
            rc = -1;
            break;
        }
        if (EVP_DigestUpdate(ctx, buffer, (size_t)n) != 1) rc = -1;
    }
    unsigned int len = 0;
    if (rc == 0 && EVP_DigestFinal_ex(ctx, out, &len) != 1) rc = -1;
    if (rc == 0 && len != 32) rc = -1;
    EVP_MD_CTX_free(ctx);
    return rc;
}

static int write_all(int fd, const uint8_t *data, size_t len) {
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n <= 0) return -1;
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

int launcher_materialize_sidecar(const char *apps_root, const char *app_id,
                                 const uint8_t *payload, size_t payload_len, char *out,
                                 size_t out_size, int *out_fd, char *reason,
                                 size_t reason_size) {
    if (!apps_root || !app_id || !payload || payload_len == 0 || !out || !out_fd) {
        set_reason(reason, reason_size, "bad sidecar payload arguments");
        return EDGEC_LAUNCH_ERR_ARG;
    }
    if (payload_len < 4 || (memcmp(payload, "\x7f" "ELF", 4) != 0 &&
                            !(payload_len >= 2 && payload[0] == '#' && payload[1] == '!'))) {
        set_reason(reason, reason_size, "sidecar payload is not an executable entry");
        return EDGEC_LAUNCH_ERR_PATH;
    }

    char root_real[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    char dir[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    char expected[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    if (!realpath(apps_root, root_real)) {
        set_reason(reason, reason_size, "sidecar app directory escapes apps root");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    int n = snprintf(dir, sizeof(dir), "%s/%s", root_real, app_id);
    if (n < 0 || (size_t)n >= sizeof(dir) || !realpath(dir, expected) ||
        strcmp(dir, expected) != 0) {
        set_reason(reason, reason_size, "sidecar app directory escapes apps root");
        return EDGEC_LAUNCH_ERR_PATH;
    }

    char target[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    char tmp[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    n = snprintf(target, sizeof(target), "%s/app.payload", expected);
    if (n < 0 || (size_t)n >= sizeof(target)) {
        set_reason(reason, reason_size, "sidecar payload path too long");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    n = snprintf(tmp, sizeof(tmp), "%s.tmp", target);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        set_reason(reason, reason_size, "sidecar payload path too long");
        return EDGEC_LAUNCH_ERR_PATH;
    }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0755);
    if (fd < 0 || write_all(fd, payload, payload_len) != 0 || fchmod(fd, 0755) != 0 ||
        fsync(fd) != 0) {
        int saved = errno;
        if (fd >= 0) close(fd);
        unlink(tmp);
        errno = saved;
        set_reason(reason, reason_size, "cannot write sidecar payload");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    close(fd);

    uint8_t expected_hash[32];
    unsigned int hash_len = 0;
    if (EVP_Digest(payload, payload_len, expected_hash, &hash_len, EVP_sha256(), NULL) != 1 ||
        hash_len != sizeof(expected_hash)) {
        unlink(tmp);
        set_reason(reason, reason_size, "cannot hash sidecar payload");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    fd = open(tmp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    uint8_t file_hash[32];
    int hash_rc = fd >= 0 ? hash_file(fd, file_hash) : -1;
    if (fd >= 0) close(fd);
    if (hash_rc != 0 || CRYPTO_memcmp(expected_hash, file_hash, sizeof(file_hash)) != 0) {
        unlink(tmp);
        set_reason(reason, reason_size, "sidecar payload hash mismatch");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    if (rename(tmp, target) != 0) {
        unlink(tmp);
        set_reason(reason, reason_size, "cannot publish sidecar payload");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }

    int is_script = payload[0] == '#' && payload[1] == '!';
    int opened = open(target, (is_script ? O_RDONLY : O_PATH) | O_CLOEXEC);
    struct stat st;
    if (opened < 0 || fstat(opened, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & (S_ISUID | S_ISGID)) || (st.st_mode & S_IXUSR) == 0) {
        if (opened >= 0) close(opened);
        set_reason(reason, reason_size, "sidecar payload is not a root-owned executable");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    int high = fcntl(opened, F_DUPFD_CLOEXEC, 256);
    close(opened);
    if (high < 0) {
        set_reason(reason, reason_size, "cannot hold sidecar payload fd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int path_len = snprintf(out, out_size, "%s", target);
    if (path_len < 0 || (size_t)path_len >= out_size) {
        close(high);
        set_reason(reason, reason_size, "sidecar payload path too long");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    *out_fd = high;
    return EDGEC_LAUNCH_OK;
}
