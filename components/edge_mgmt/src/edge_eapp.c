/**
 * @file edge_eapp.c
 * @brief `.eapp` container parser, bounds checks and Ed25519 verification.
 */

#include "edgeos/edge_eapp.h"

#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_wasm_imports.h"
#include "edgeos/app_manifest.h"
#include "hal_crypto.h"

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int key_id_from_public(const uint8_t public_key[EDGE_EAPP_PUBLIC_KEY_LEN],
                              uint8_t key_id[EDGE_EAPP_KEY_ID_LEN]) {
    const crypto_ops_t *ops = hal_crypto_get_ops();
    if (!ops || !ops->hash_calculate) return -1;
    return ops->hash_calculate(CRYPTO_HASH_SHA256, public_key, EDGE_EAPP_PUBLIC_KEY_LEN, key_id) ==
                   0
               ? 0
               : -1;
}

static int fail(char *reason, size_t reason_size, const char *text) {
    if (reason && reason_size) snprintf(reason, reason_size, "%s", text);
    return -1;
}

/* Strict UTF-8 (RFC 3629): rejects overlong forms, surrogates and >U+10FFFF. */
static int script_utf8_valid(const uint8_t *bytes, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t c = bytes[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t extra = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = (uint32_t)(c & 0x1Fu);
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = (uint32_t)(c & 0x0Fu);
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = (uint32_t)(c & 0x07u);
        } else {
            return 0;
        }
        if (i + extra >= len) return 0;
        for (size_t j = 1; j <= extra; j++) {
            uint8_t follow = bytes[i + j];
            if ((follow & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (uint32_t)(follow & 0x3Fu);
        }
        if ((extra == 1 && cp < 0x80u) || (extra == 2 && cp < 0x800u) ||
            (extra == 3 && cp < 0x10000u)) {
            return 0;
        }
        if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;
        if (cp > 0x10FFFFu) return 0;
        i += extra + 1;
    }
    return 1;
}

static int script_payload_validate(const void *payload, size_t payload_len, char *reason,
                                   size_t reason_size) {
    const uint8_t *bytes = (const uint8_t *)payload;
    if (!bytes || payload_len == 0) return fail(reason, reason_size, "payload is empty");
    if (payload_len > EDGE_EAPP_MAX_SCRIPT) {
        return fail(reason, reason_size, "script payload is too large");
    }
    if (payload_len >= 4 && memcmp(bytes, "\x7f" "ELF", 4) == 0) {
        return fail(reason, reason_size, "script payload must not be an ELF binary");
    }
    if (payload_len >= 2 && bytes[0] == '#' && bytes[1] == '!') {
        return fail(reason, reason_size, "script payload must not use a #! shebang");
    }
    if (memchr(bytes, '\0', payload_len) != NULL) {
        return fail(reason, reason_size, "script payload contains NUL");
    }
    if (!script_utf8_valid(bytes, payload_len)) {
        return fail(reason, reason_size, "script payload is not valid UTF-8");
    }
    return 0;
}

static int verify_ed25519(const uint8_t public_key[EDGE_EAPP_PUBLIC_KEY_LEN], const uint8_t *message,
                          size_t message_len, const uint8_t signature[EDGE_EAPP_SIGNATURE_LEN]) {
    const crypto_ops_t *ops = hal_crypto_get_ops();
    if (!ops || !ops->ed25519_verify) return -1;
    crypto_key_t key = {.raw_data = public_key, .len = EDGE_EAPP_PUBLIC_KEY_LEN};
    return ops->ed25519_verify(&key, message, message_len, signature);
}

int edge_app_payload_validate(const char *execution_profile, const void *payload,
                              size_t payload_len, char *reason, size_t reason_size) {
    if (execution_profile && strcmp(execution_profile, "shared") == 0) {
        return fail(reason, reason_size, "execution_profile shared is not supported");
    }
    if (!execution_profile || strcmp(execution_profile, "wasm") == 0) {
        return edge_wasm_imports_validate(payload, payload_len, reason, reason_size);
    }
    if (strcmp(execution_profile, "script") == 0) {
        return script_payload_validate(payload, payload_len, reason, reason_size);
    }
    if (strcmp(execution_profile, "sidecar") != 0 &&
        strcmp(execution_profile, "native") != 0) {
        return fail(reason, reason_size, "unknown execution_profile");
    }
    const uint8_t *bytes = (const uint8_t *)payload;
    if (!bytes || payload_len == 0) return fail(reason, reason_size, "payload is empty");
    if (payload_len >= 4 && memcmp(bytes, "\x7f" "ELF", 4) == 0) return 0;
    /* A shebang payload is an unverified script; sidecar/native packages are ELF only. */
    return fail(reason, reason_size, "payload is not an ELF executable");
}

typedef struct {
    char profile[APP_SPEC_PROFILE_SIZE];
    char entry_sha256[APP_SPEC_ENTRY_HASH_SIZE];
    int has_entry_sha256;
} manifest_view_t;

/* Read only the fields this file needs; the full manifest schema was validated before. */
static int manifest_view(const char *json, manifest_view_t *out) {
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    cJSON *profile = cJSON_GetObjectItemCaseSensitive(root, "execution_profile");
    int rc = -1;
    if (cJSON_IsString(profile) && profile->valuestring && profile->valuestring[0] &&
        strlen(profile->valuestring) < sizeof(out->profile)) {
        snprintf(out->profile, sizeof(out->profile), "%s", profile->valuestring);
        rc = 0;
    }
    cJSON *hash = cJSON_GetObjectItemCaseSensitive(root, "entry_sha256");
    if (rc == 0 && cJSON_IsString(hash) && hash->valuestring &&
        app_manifest_sha256_hex_valid(hash->valuestring)) {
        snprintf(out->entry_sha256, sizeof(out->entry_sha256), "%s", hash->valuestring);
        out->has_entry_sha256 = 1;
    }
    cJSON_Delete(root);
    return rc;
}

static int hex_digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Compare a SHA-256 digest against a validated 64-hex manifest value without
 * short-circuiting on the first differing byte. */
static int script_digest_matches_hex(const uint8_t digest[32], const char *hex) {
    if (!hex || !app_manifest_sha256_hex_valid(hex)) return 0;
    uint8_t diff = 0;
    for (size_t i = 0; i < 32; i++) {
        int hi = hex_digit_value(hex[i * 2]);
        int lo = hex_digit_value(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return 0;
        diff |= (uint8_t)(digest[i] ^ (uint8_t)((hi << 4) | lo));
    }
    return diff == 0;
}

static int script_payload_hash_ok(const void *payload, size_t payload_len,
                                  const manifest_view_t *view, char *reason, size_t reason_size) {
    if (!view->has_entry_sha256) {
        return fail(reason, reason_size, "entry_sha256 is required for script execution_profile");
    }
    const crypto_ops_t *ops = hal_crypto_get_ops();
    uint8_t digest[32];
    if (!ops || !ops->hash_calculate ||
        ops->hash_calculate(CRYPTO_HASH_SHA256, (const uint8_t *)payload, payload_len, digest) !=
            0) {
        return fail(reason, reason_size, "cannot hash script payload");
    }
    if (!script_digest_matches_hex(digest, view->entry_sha256)) {
        return fail(reason, reason_size, "entry_sha256 mismatch");
    }
    return 0;
}


int edge_eapp_validate(const void *data, size_t len, const edge_eapp_key_t *keys,
                       size_t key_count, edge_eapp_package_t *out, char *reason,
                       size_t reason_size) {
    if (!data || !keys || key_count == 0 || key_count > EDGE_EAPP_KEYRING_MAX || !out) {
        return fail(reason, reason_size, "bad_args");
    }
    memset(out, 0, sizeof(*out));

    const uint8_t *bytes = (const uint8_t *)data;
    if (len > EDGE_EAPP_MAX_PACKAGE) return fail(reason, reason_size, "package_too_large");
    if (len < EDGE_EAPP_MAGIC_LEN + EDGE_EAPP_KEY_ID_LEN + 4) {
        return fail(reason, reason_size, "truncated");
    }
    if (memcmp(bytes, EDGE_EAPP_MAGIC, EDGE_EAPP_MAGIC_LEN) != 0) {
        return fail(reason, reason_size, "bad_magic");
    }

    const uint8_t *key_id = bytes + EDGE_EAPP_MAGIC_LEN;
    const edge_eapp_key_t *signer = NULL;
    uint8_t candidate[EDGE_EAPP_KEY_ID_LEN];
    for (size_t i = 0; i < key_count; i++) {
        if (key_id_from_public(keys[i].public_key, candidate) == 0 &&
            memcmp(candidate, key_id, EDGE_EAPP_KEY_ID_LEN) == 0) {
            signer = &keys[i];
            break;
        }
    }
    if (!signer) return fail(reason, reason_size, "unknown_key");

    size_t pos = EDGE_EAPP_MAGIC_LEN + EDGE_EAPP_KEY_ID_LEN;
    uint32_t manifest_len = read_u32(bytes + pos);
    pos += 4;
    if (manifest_len > EDGE_EAPP_MAX_MANIFEST) {
        return fail(reason, reason_size, "manifest_too_large");
    }
    if (len - pos < (size_t)manifest_len + 4) return fail(reason, reason_size, "truncated");
    const uint8_t *manifest = bytes + pos;
    pos += manifest_len;

    uint32_t wasm_len = read_u32(bytes + pos);
    pos += 4;
    if (wasm_len > EDGE_EAPP_MAX_WASM) return fail(reason, reason_size, "wasm_too_large");
    if (len - pos < (size_t)wasm_len + 4) return fail(reason, reason_size, "truncated");
    const uint8_t *wasm = bytes + pos;
    pos += wasm_len;

    uint32_t signature_len = read_u32(bytes + pos);
    pos += 4;
    if (signature_len != EDGE_EAPP_SIGNATURE_LEN) {
        return fail(reason, reason_size, "bad_signature_len");
    }
    if (len - pos < signature_len) return fail(reason, reason_size, "truncated");
    if (len - pos != signature_len) return fail(reason, reason_size, "trailing_data");

    if (verify_ed25519(signer->public_key, bytes, pos, bytes + pos) != 0) {
        return fail(reason, reason_size, "bad_signature");
    }

    out->manifest_json = malloc((size_t)manifest_len + 1);
    if (!out->manifest_json) return fail(reason, reason_size, "out_of_memory");
    memcpy(out->manifest_json, manifest, manifest_len);
    out->manifest_json[manifest_len] = '\0';
    out->manifest_len = manifest_len;

    char detail[EDGE_EAPP_REASON_SIZE];
    if (edge_app_manifest_validate_json(out->manifest_json, detail, sizeof(detail)) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "manifest: %s", detail);
        edge_eapp_package_free(out);
        return -1;
    }

    manifest_view_t view;
    if (manifest_view(out->manifest_json, &view) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "manifest: invalid profile");
        edge_eapp_package_free(out);
        return -1;
    }
    if (edge_app_payload_validate(view.profile, wasm, wasm_len, detail, sizeof(detail)) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "%s: %s", view.profile, detail);
        edge_eapp_package_free(out);
        return -1;
    }
    if (strcmp(view.profile, "script") == 0 &&
        script_payload_hash_ok(wasm, wasm_len, &view, detail, sizeof(detail)) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "%s: %s", view.profile, detail);
        edge_eapp_package_free(out);
        return -1;
    }

    out->wasm = malloc(wasm_len ? wasm_len : 1);
    if (!out->wasm) {
        edge_eapp_package_free(out);
        return fail(reason, reason_size, "out_of_memory");
    }
    if (wasm_len) memcpy(out->wasm, wasm, wasm_len);
    out->wasm_len = wasm_len;
    snprintf(out->publisher_id, sizeof(out->publisher_id), "%s", signer->publisher_id);
    memcpy(out->signer_key, signer->public_key, EDGE_EAPP_PUBLIC_KEY_LEN);
    out->trust_level = signer->trust_level;
    out->verified = signer->verified;
    return 0;
}

void edge_eapp_package_free(edge_eapp_package_t *pkg) {
    if (!pkg) return;
    free(pkg->manifest_json);
    free(pkg->wasm);
    memset(pkg, 0, sizeof(*pkg));
}

static void write_u32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)((value >> 24) & 0xffu);
}

static int sign_ed25519(const uint8_t private_key[EDGE_EAPP_PUBLIC_KEY_LEN], const uint8_t *message,
                        size_t message_len, uint8_t signature[EDGE_EAPP_SIGNATURE_LEN]) {
    const crypto_ops_t *ops = hal_crypto_get_ops();
    if (!ops || !ops->ed25519_sign) return -1;
    crypto_key_t key = {.raw_data = private_key, .len = EDGE_EAPP_PUBLIC_KEY_LEN};
    return ops->ed25519_sign(&key, message, message_len, signature);
}

int edge_eapp_build(const char *manifest_json, const void *wasm, size_t wasm_len,
                    const uint8_t private_key[EDGE_EAPP_PUBLIC_KEY_LEN], void **out,
                    size_t *out_len, char *reason, size_t reason_size) {
    if (!manifest_json || !private_key || !out || !out_len || (!wasm && wasm_len)) {
        return fail(reason, reason_size, "bad_args");
    }
    *out = NULL;
    *out_len = 0;

    size_t manifest_len = strlen(manifest_json);
    if (manifest_len > EDGE_EAPP_MAX_MANIFEST) {
        return fail(reason, reason_size, "manifest_too_large");
    }
    if (wasm_len > EDGE_EAPP_MAX_WASM) return fail(reason, reason_size, "wasm_too_large");

    size_t total = EDGE_EAPP_MAGIC_LEN + EDGE_EAPP_KEY_ID_LEN + 4 + manifest_len + 4 + wasm_len +
                   4 + EDGE_EAPP_SIGNATURE_LEN;
    if (total > EDGE_EAPP_MAX_PACKAGE) return fail(reason, reason_size, "package_too_large");

    char detail[EDGE_EAPP_REASON_SIZE];
    if (edge_app_manifest_validate_json(manifest_json, detail, sizeof(detail)) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "manifest: %s", detail);
        return -1;
    }
    manifest_view_t view;
    if (manifest_view(manifest_json, &view) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "manifest: invalid profile");
        return -1;
    }
    if (edge_app_payload_validate(view.profile, wasm, wasm_len, detail, sizeof(detail)) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "%s: %s", view.profile, detail);
        return -1;
    }
    if (strcmp(view.profile, "script") == 0 &&
        script_payload_hash_ok(wasm, wasm_len, &view, detail, sizeof(detail)) != 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "%s: %s", view.profile, detail);
        return -1;
    }

    uint8_t *package = malloc(total);
    if (!package) return fail(reason, reason_size, "out_of_memory");

    const crypto_ops_t *ops = hal_crypto_get_ops();
    uint8_t public_key[EDGE_EAPP_PUBLIC_KEY_LEN];
    crypto_key_t key = {.raw_data = private_key, .len = EDGE_EAPP_PUBLIC_KEY_LEN};
    int derived = ops && ops->ed25519_public_key && ops->ed25519_public_key(&key, public_key) == 0;
    uint8_t key_id[EDGE_EAPP_KEY_ID_LEN];
    if (!derived || key_id_from_public(public_key, key_id) != 0) {
        free(package);
        return fail(reason, reason_size, "bad_args");
    }

    size_t pos = 0;
    memcpy(package, EDGE_EAPP_MAGIC, EDGE_EAPP_MAGIC_LEN);
    pos += EDGE_EAPP_MAGIC_LEN;
    memcpy(package + pos, key_id, EDGE_EAPP_KEY_ID_LEN);
    pos += EDGE_EAPP_KEY_ID_LEN;
    write_u32(package + pos, (uint32_t)manifest_len);
    pos += 4;
    memcpy(package + pos, manifest_json, manifest_len);
    pos += manifest_len;
    write_u32(package + pos, (uint32_t)wasm_len);
    pos += 4;
    if (wasm_len) memcpy(package + pos, wasm, wasm_len);
    pos += wasm_len;
    write_u32(package + pos, EDGE_EAPP_SIGNATURE_LEN);
    pos += 4;

    if (sign_ed25519(private_key, package, pos, package + pos) != 0) {
        free(package);
        return fail(reason, reason_size, "sign_failed");
    }

    *out = package;
    *out_len = total;
    return 0;
}
