#define _GNU_SOURCE

#include "eapp_verify.h"

#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/memfd.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE 0x0008
#endif
#ifndef SYS_memfd_create
#define SYS_memfd_create __NR_memfd_create
#endif

#include "edge_launcher_port.h"

#define EAPP_MAGIC "EDGEAPP1\n"
#define EAPP_MAGIC_LEN 9u
#define EAPP_SIGNATURE_LEN 64u
#define EAPP_MAX_MANIFEST (64u * 1024u)
#define EAPP_MAX_PAYLOAD (16u * 1024u * 1024u)
#define EAPP_MAX_PACKAGE (32u * 1024u * 1024u)
#define EAPP_MAX_SCRIPT (1024u * 1024u)

static void set_reason(char *reason, size_t size, const char *text) {
    if (reason && size) snprintf(reason, size, "%s", text);
}

/* Strict UTF-8 (RFC 3629); duplicated from edge_mgmt so the launcher keeps no
 * dependency on the product manifest/payload validator. */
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

static int script_payload_valid(const uint8_t *payload, size_t len, char *reason, size_t size) {
    if (!payload || len == 0) {
        set_reason(reason, size, "script payload is empty");
        return -1;
    }
    if (len > EAPP_MAX_SCRIPT) {
        set_reason(reason, size, "script payload is too large");
        return -1;
    }
    if (len >= 4 && memcmp(payload, "\x7f" "ELF", 4) == 0) {
        set_reason(reason, size, "script payload must not be an ELF binary");
        return -1;
    }
    if (len >= 2 && payload[0] == '#' && payload[1] == '!') {
        set_reason(reason, size, "script payload must not use a #! shebang");
        return -1;
    }
    if (memchr(payload, '\0', len) != NULL) {
        set_reason(reason, size, "script payload contains NUL");
        return -1;
    }
    if (!script_utf8_valid(payload, len)) {
        set_reason(reason, size, "script payload is not valid UTF-8");
        return -1;
    }
    return 0;
}

/* app_id is a single path component under apps_root: no '/', no "..",
 * bounded to EDGEC_LAUNCH_APP_ID_MAX - 1 bytes. Grammar matches
 * infra/platform/src/edge_launcher_spec.c valid_app_id(). */
static int eapp_app_id_valid(const char *id) {
    if (!id || id[0] == '\0') return 0;
    size_t len = 0;
    while (len < EDGEC_LAUNCH_APP_ID_MAX && id[len] != '\0') len++;
    if (len == 0 || len >= EDGEC_LAUNCH_APP_ID_MAX) return 0;
    if (strcmp(id, ".") == 0 || strstr(id, "..") != NULL) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = id[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || c == '.') {
            continue;
        }
        return 0;
    }
    return 1;
}

static uint64_t eapp_random_nonce(void) {
    uint64_t nonce = 0;
    size_t got = 0;
    while (got < sizeof(nonce)) {
        ssize_t n = getrandom((uint8_t *)&nonce + got, sizeof(nonce) - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        got += (size_t)n;
    }
    if (got == sizeof(nonce)) return nonce;
    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    nonce ^= ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec;
    nonce ^= (uint64_t)getpid() << 16;
    nonce ^= (uint64_t)(uintptr_t)&nonce;
    return nonce;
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
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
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

static int hex_to_digest(const char *hex, uint8_t digest[32]) {
    if (!app_manifest_sha256_hex_valid(hex)) return -1;
    for (size_t i = 0; i < 32; i++) {
        int hi = hex_value(hex[i * 2]);
        int lo = hex_value(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        digest[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static int digest_matches_hex(const uint8_t digest[32], const char *hex) {
    uint8_t expected[32];
    if (hex_to_digest(hex, expected) != 0) return 0;
    return CRYPTO_memcmp(digest, expected, sizeof(expected)) == 0;
}

static int parse_positive_u32(cJSON *item, uint32_t *out, const char *message, char *reason,
                              size_t size) {
    if (!cJSON_IsNumber(item)) {
        set_reason(reason, size, message);
        return -1;
    }
    double value = item->valuedouble;
    if (!(value >= 1.0) || !(value <= (double)UINT32_MAX) || value != (double)(uint32_t)value) {
        set_reason(reason, size, message);
        return -1;
    }
    *out = (uint32_t)value;
    return 0;
}

static int parse_manifest_identity(cJSON *root, const char *app_id, int *abi_out,
                                   const char **profile_out, char *reason, size_t size) {
    if (cJSON_GetObjectItemCaseSensitive(root, "egress") ||
        cJSON_GetObjectItemCaseSensitive(root, "egress_allowlist")) {
        set_reason(reason, size, "manifest egress must be declared under capabilities.egress");
        return -1;
    }
    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (!cJSON_IsString(id) || strcmp(id->valuestring, app_id) != 0) {
        set_reason(reason, size, "manifest id does not match app_id");
        return -1;
    }
    int abi = 1;
    cJSON *abi_item = cJSON_GetObjectItemCaseSensitive(root, "abi");
    if (abi_item) {
        if (!cJSON_IsNumber(abi_item) ||
            !(abi_item->valuedouble == 1.0 || abi_item->valuedouble == 2.0)) {
            set_reason(reason, size, "manifest abi is invalid");
            return -1;
        }
        abi = (int)abi_item->valuedouble;
    }
    cJSON *profile = cJSON_GetObjectItemCaseSensitive(root, "execution_profile");
    const char *profile_value = "wasm";
    if (!profile && abi == 2) {
        set_reason(reason, size, "manifest execution_profile is required for abi 2");
        return -1;
    }
    if (profile) {
        if (!cJSON_IsString(profile)) {
            set_reason(reason, size, "manifest execution_profile is invalid");
            return -1;
        }
        profile_value = profile->valuestring;
    }
    int profile_ok;
    if (abi == 2) {
        profile_ok = strcmp(profile_value, "wasm") == 0 || strcmp(profile_value, "native") == 0 ||
                     strcmp(profile_value, "script") == 0;
    } else {
        profile_ok = strcmp(profile_value, "wasm") == 0 ||
                     strcmp(profile_value, "sidecar") == 0 ||
                     strcmp(profile_value, "shared") == 0;
    }
    if (!profile_ok) {
        set_reason(reason, size, "manifest execution_profile is invalid");
        return -1;
    }
    *abi_out = abi;
    *profile_out = profile_value;
    return 0;
}

static int parse_manifest_limits(cJSON *limits, int abi, int is_script, eapp_manifest_info_t *out,
                                 char *reason, size_t size) {
    if (abi == 2 && !limits) {
        set_reason(reason, size, "manifest limits.storage_kb is required for abi 2");
        return -1;
    }
    if (!limits) return 0;
    if (!cJSON_IsObject(limits)) {
        set_reason(reason, size, "manifest limits must be an object");
        return -1;
    }
    cJSON *storage_kb = cJSON_GetObjectItemCaseSensitive(limits, "storage_kb");
    cJSON *storage_alias = cJSON_GetObjectItemCaseSensitive(limits, "storageKb");
    if (abi == 2) {
        if (storage_alias) {
            set_reason(reason, size,
                       "manifest limits.storageKb is a v1 alias; use limits.storage_kb");
            return -1;
        }
        if (!storage_kb) {
            set_reason(reason, size, "manifest limits.storage_kb is required for abi 2");
            return -1;
        }
        if (parse_positive_u32(storage_kb, &out->storage_kb,
                               "manifest limits.storage_kb must be a positive integer", reason,
                               size) != 0) {
            return -1;
        }
        out->has_storage_kb = 1;
    } else {
        if (storage_kb && storage_alias) {
            set_reason(reason, size, "manifest limits must not set both storage_kb and storageKb");
            return -1;
        }
        cJSON *chosen = storage_kb ? storage_kb : storage_alias;
        if (chosen) {
            if (parse_positive_u32(chosen, &out->storage_kb,
                                   "manifest limits.storage_kb must be a positive integer", reason,
                                   size) != 0) {
                return -1;
            }
            out->has_storage_kb = 1;
        }
    }
    if (is_script) {
        cJSON *heap = cJSON_GetObjectItemCaseSensitive(limits, "heapKb");
        if (heap) {
            if (parse_positive_u32(heap, &out->heap_kb,
                                   "manifest limits.heapKb must be a positive integer", reason,
                                   size) != 0) {
                return -1;
            }
            out->has_heap_kb = 1;
        }
        cJSON *cpu = cJSON_GetObjectItemCaseSensitive(limits, "cpuMsPerSec");
        if (cpu) {
            if (parse_positive_u32(cpu, &out->cpu_ms_per_sec,
                                   "manifest limits.cpuMsPerSec must be a positive integer",
                                   reason, size) != 0) {
                return -1;
            }
            out->has_cpu_ms_per_sec = 1;
        }
    }
    return 0;
}

static int parse_script_scope_array(cJSON *array, const char *field, const char *prefix,
                                    char (*dst)[APP_SPEC_SCOPE_SIZE], size_t *count_out,
                                    char *reason, size_t size) {
    if (!cJSON_IsArray(array)) {
        snprintf(reason, size, "manifest %s must be an array", field);
        return -1;
    }
    size_t count = 0;
    for (cJSON *item = array->child; item; item = item->next) {
        if (!cJSON_IsString(item) || !item->valuestring || !item->valuestring[0]) {
            snprintf(reason, size, "manifest %s must be non-empty strings", field);
            return -1;
        }
        if (strchr(item->valuestring, '*')) {
            snprintf(reason, size, "manifest %s wildcards are not allowed", field);
            return -1;
        }
        if (prefix && strncmp(item->valuestring, prefix, strlen(prefix)) != 0) {
            snprintf(reason, size, "manifest %s outside app namespace", field);
            return -1;
        }
        size_t len = strlen(item->valuestring);
        if (len >= APP_SPEC_SCOPE_SIZE) {
            snprintf(reason, size, "manifest %s scope is too long", field);
            return -1;
        }
        if (count >= (size_t)APP_SPEC_MAX_SCOPES) {
            snprintf(reason, size, "manifest %s has too many scopes", field);
            return -1;
        }
        memcpy(dst[count], item->valuestring, len + 1);
        count++;
    }
    *count_out = count;
    return 0;
}

static int parse_manifest_script_grants(cJSON *caps, const char *app_id, eapp_manifest_info_t *out,
                                        char *reason, size_t size) {
    if (!caps) return 0;
    if (!cJSON_IsObject(caps)) {
        set_reason(reason, size, "manifest capabilities must be an object");
        return -1;
    }
    cJSON *tags = cJSON_GetObjectItemCaseSensitive(caps, "tags");
    if (tags) {
        if (!cJSON_IsObject(tags)) {
            set_reason(reason, size, "manifest capabilities.tags must be an object");
            return -1;
        }
        cJSON *read_list = cJSON_GetObjectItemCaseSensitive(tags, "read");
        if (read_list && parse_script_scope_array(read_list, "capabilities.tags.read", NULL,
                                                  out->script_read, &out->script_read_count, reason,
                                                  size) != 0) {
            return -1;
        }
    }
    cJSON *points = cJSON_GetObjectItemCaseSensitive(caps, "points");
    if (points) {
        if (!cJSON_IsObject(points)) {
            set_reason(reason, size, "manifest capabilities.points must be an object");
            return -1;
        }
        cJSON *publish = cJSON_GetObjectItemCaseSensitive(points, "publish");
        if (publish) {
            char prefix[96];
            int n = snprintf(prefix, sizeof(prefix), "app.%s.", app_id ? app_id : "");
            if (n <= 0 || (size_t)n >= sizeof(prefix)) {
                set_reason(reason, size, "manifest id is too long");
                return -1;
            }
            if (parse_script_scope_array(publish, "capabilities.points.publish", prefix,
                                         out->script_publish, &out->script_publish_count, reason,
                                         size) != 0) {
                return -1;
            }
        }
    }
    cJSON *log_item = cJSON_GetObjectItemCaseSensitive(caps, "log");
    if (log_item) {
        if (!cJSON_IsBool(log_item)) {
            set_reason(reason, size, "manifest capabilities.log must be boolean");
            return -1;
        }
        out->script_log_allowed = cJSON_IsTrue(log_item) ? 1 : 0;
    }
    return 0;
}

static int parse_manifest_egress(cJSON *caps, int abi, eapp_manifest_info_t *out, char *reason,
                                 size_t size) {
    if (!caps) return 0;
    if (!cJSON_IsObject(caps)) {
        set_reason(reason, size, "manifest capabilities must be an object");
        return -1;
    }
    cJSON *egress = cJSON_GetObjectItemCaseSensitive(caps, "egress");
    if (!egress) return 0;
    if (abi != 2) {
        set_reason(reason, size, "manifest capabilities.egress requires abi 2");
        return -1;
    }
    if (cJSON_IsBool(egress)) return 0;
    if (!cJSON_IsObject(egress)) {
        set_reason(reason, size, "manifest capabilities.egress must be boolean or object");
        return -1;
    }
    for (cJSON *field = egress->child; field; field = field->next) {
        if (strcmp(field->string, "reason") != 0 && strcmp(field->string, "hosts") != 0) {
            set_reason(reason, size, "manifest capabilities.egress has an unknown field");
            return -1;
        }
    }
    cJSON *egress_reason = cJSON_GetObjectItemCaseSensitive(egress, "reason");
    if (egress_reason && (!cJSON_IsString(egress_reason) || !egress_reason->valuestring[0])) {
        set_reason(reason, size,
                   "manifest capabilities.egress.reason must be a non-empty string");
        return -1;
    }
    cJSON *hosts = cJSON_GetObjectItemCaseSensitive(egress, "hosts");
    if (!hosts) return 0;
    if (!cJSON_IsArray(hosts)) {
        set_reason(reason, size, "manifest capabilities.egress.hosts must be an array");
        return -1;
    }
    for (cJSON *host = hosts->child; host; host = host->next) {
        if (!cJSON_IsString(host) || !app_manifest_egress_entry_valid(host->valuestring)) {
            set_reason(reason, size,
                       "manifest capabilities.egress.hosts contains an invalid host");
            return -1;
        }
        if (out->egress_host_count >= APP_SPEC_MAX_EGRESS_HOSTS) {
            set_reason(reason, size, "too many egress hosts");
            return -1;
        }
        size_t host_len = strlen(host->valuestring);
        memcpy(out->egress_hosts[out->egress_host_count], host->valuestring, host_len + 1);
        out->egress_host_count++;
    }
    return 0;
}

int launcher_parse_eapp_manifest(const uint8_t *manifest, size_t len, const char *app_id,
                                 eapp_manifest_info_t *out, char *reason, size_t reason_size) {
    char dummy[1];
    if (!reason || reason_size == 0) {
        reason = dummy;
        reason_size = sizeof(dummy);
    }
    reason[0] = '\0';
    if (!manifest || len == 0 || !app_id || !out) {
        set_reason(reason, reason_size, "bad manifest arguments");
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (memchr(manifest, '\0', len) != NULL) {
        set_reason(reason, reason_size, "manifest is not valid JSON");
        return -1;
    }
    char *json = malloc(len + 1u);
    if (!json) {
        set_reason(reason, reason_size, "out of memory");
        return -1;
    }
    memcpy(json, manifest, len);
    json[len] = '\0';
    cJSON *root = cJSON_Parse(json);
    free(json);
    if (!root) {
        set_reason(reason, reason_size, "manifest is not valid JSON");
        return -1;
    }
    int rc = -1;
    int abi = 1;
    int is_script = 0;
    const char *profile_value = "wasm";
    size_t profile_len = 0;
    cJSON *entry_sha256 = NULL;
    cJSON *language = NULL;
    cJSON *entry = NULL;
    if (!cJSON_IsObject(root)) {
        set_reason(reason, reason_size, "manifest is not valid JSON");
        goto done;
    }
    if (parse_manifest_identity(root, app_id, &abi, &profile_value, reason, reason_size) != 0) {
        goto done;
    }
    profile_len = strlen(profile_value);
    if (profile_len >= sizeof(out->execution_profile)) {
        set_reason(reason, reason_size, "manifest execution_profile is invalid");
        goto done;
    }
    memcpy(out->execution_profile, profile_value, profile_len + 1);
    is_script = strcmp(profile_value, "script") == 0;
    language = cJSON_GetObjectItemCaseSensitive(root, "language");
    if (language && cJSON_IsString(language) && language->valuestring &&
        strcmp(language->valuestring, "ts") == 0 && !is_script) {
        set_reason(reason, reason_size, "manifest language ts requires script profile");
        goto done;
    }
    if (is_script) {
        if (!cJSON_IsString(language) ||
            (strcmp(language->valuestring, "ts") != 0 &&
             strcmp(language->valuestring, "js") != 0)) {
            set_reason(reason, reason_size, "manifest language must be ts or js for script");
            goto done;
        }
        entry = cJSON_GetObjectItemCaseSensitive(root, "entry");
        if (!cJSON_IsString(entry) || !entry->valuestring ||
            strlen(entry->valuestring) <= 3 ||
            strcmp(entry->valuestring + strlen(entry->valuestring) - 3, ".js") != 0) {
            set_reason(reason, reason_size, "manifest entry must end in .js for script");
            goto done;
        }
    }
    entry_sha256 = cJSON_GetObjectItemCaseSensitive(root, "entry_sha256");
    if (entry_sha256) {
        if (!cJSON_IsString(entry_sha256) ||
            !app_manifest_sha256_hex_valid(entry_sha256->valuestring)) {
            set_reason(reason, reason_size, "manifest entry_sha256 is invalid");
            goto done;
        }
        memcpy(out->entry_sha256, entry_sha256->valuestring, APP_SPEC_ENTRY_HASH_SIZE);
        out->has_entry_sha256 = 1;
    }
    if (is_script && !entry_sha256) {
        set_reason(reason, reason_size, "manifest entry_sha256 is required for script");
        goto done;
    }
    if (strcmp(profile_value, "native") == 0 && !entry_sha256) {
        set_reason(reason, reason_size, "manifest entry_sha256 is required for native");
        goto done;
    }
    if (parse_manifest_limits(cJSON_GetObjectItemCaseSensitive(root, "limits"), abi, is_script,
                              out, reason, reason_size) != 0) {
        goto done;
    }
    if (parse_manifest_egress(cJSON_GetObjectItemCaseSensitive(root, "capabilities"), abi, out,
                              reason, reason_size) != 0) {
        goto done;
    }
    if (is_script &&
        parse_manifest_script_grants(cJSON_GetObjectItemCaseSensitive(root, "capabilities"),
                                     app_id, out, reason, reason_size) != 0) {
        goto done;
    }
    rc = 0;
done:
    cJSON_Delete(root);
    if (rc != 0) memset(out, 0, sizeof(*out));
    return rc;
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
                       eapp_manifest_info_t *info_out, uint8_t **payload,
                       size_t *payload_len, char *reason, size_t reason_size) {
    if (!apps_root || !app_id || !pubkey_path || !info_out || !payload || !payload_len) {
        set_reason(reason, reason_size, "bad package arguments");
        return -1;
    }
    memset(info_out, 0, sizeof(*info_out));
    *payload = NULL;
    *payload_len = 0;

    if (!eapp_app_id_valid(app_id)) {
        set_reason(reason, reason_size, "invalid app_id");
        return -1;
    }
    char dir_path[512];
    int n = snprintf(dir_path, sizeof(dir_path), "%s/%s", apps_root, app_id);
    if (n < 0 || (size_t)n >= sizeof(dir_path)) {
        set_reason(reason, reason_size, "app package path too long");
        return -1;
    }
    /* Anchor the app directory with O_NOFOLLOW|O_DIRECTORY and open the
     * package with openat(O_NOFOLLOW), so neither a traversal app_id nor a
     * symlinked app directory/package can redirect the read. */
    int dirfd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dirfd < 0) {
        set_reason(reason, reason_size, "signed .eapp package missing");
        return -1;
    }
    int fd = openat(dirfd, "package.eapp", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    close(dirfd);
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
    /* Read into memory instead of mmap(): a concurrent truncate of the file
     * would turn an mmap load into SIGBUS, which a verifier must never allow
     * an unprivileged writer to trigger. */
    uint8_t *map = malloc(len);
    if (!map) {
        close(fd);
        set_reason(reason, reason_size, "out of memory");
        return -1;
    }
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, map + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got != len) {
        free(map);
        set_reason(reason, reason_size, "app package truncated");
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
    eapp_manifest_info_t *info = NULL;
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
    info = calloc(1, sizeof(*info));
    if (!info) {
        set_reason(reason, reason_size, "out of memory");
        goto out;
    }
    if (launcher_parse_eapp_manifest(manifest, manifest_len, app_id, info, reason,
                                     reason_size) != 0) {
        goto out;
    }
    if (strcmp(info->execution_profile, "native") == 0) {
        if (!info->has_entry_sha256 || !app_manifest_sha256_hex_valid(info->entry_sha256)) {
            set_reason(reason, reason_size, "manifest entry_sha256 is required for native");
            goto out;
        }
        uint8_t digest[32];
        unsigned int digest_len = 0;
        if (EVP_Digest(body, body_len, digest, &digest_len, EVP_sha256(), NULL) != 1 ||
            digest_len != sizeof(digest)) {
            set_reason(reason, reason_size, "cannot hash native payload");
            goto out;
        }
        if (!digest_matches_hex(digest, info->entry_sha256)) {
            set_reason(reason, reason_size, "native payload sha256 mismatch");
            goto out;
        }
        if (body_len < 4 || memcmp(body, "\x7f" "ELF", 4) != 0) {
            set_reason(reason, reason_size, "native payload must be an ELF binary");
            goto out;
        }
    } else if (strcmp(info->execution_profile, "script") == 0) {
        if (!info->has_entry_sha256 || !app_manifest_sha256_hex_valid(info->entry_sha256)) {
            set_reason(reason, reason_size, "manifest entry_sha256 is required for script");
            goto out;
        }
        if (script_payload_valid(body, body_len, reason, reason_size) != 0) goto out;
        uint8_t digest[32];
        unsigned int digest_len = 0;
        if (EVP_Digest(body, body_len, digest, &digest_len, EVP_sha256(), NULL) != 1 ||
            digest_len != sizeof(digest)) {
            set_reason(reason, reason_size, "cannot hash script payload");
            goto out;
        }
        if (!digest_matches_hex(digest, info->entry_sha256)) {
            set_reason(reason, reason_size, "script payload sha256 mismatch");
            goto out;
        }
    }
    *info_out = *info;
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
    free(info);
    free(map);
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
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

/* Native ELF runs from a sealed memfd verified in place, never a disk path. */
int launcher_materialize_native(const char *apps_root, const char *app_id,
                                const uint8_t *payload, size_t payload_len,
                                const char *entry_sha256, char *out, size_t out_size,
                                int *out_fd, char *reason, size_t reason_size) {
    (void)apps_root;
    (void)app_id;
    if (!payload || payload_len == 0 || !out || !out_fd || !entry_sha256 ||
        !app_manifest_sha256_hex_valid(entry_sha256)) {
        set_reason(reason, reason_size, "manifest entry_sha256 is required for native");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    uint8_t expected[32];
    if (hex_to_digest(entry_sha256, expected) != 0) {
        set_reason(reason, reason_size, "manifest entry_sha256 is invalid");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    if (payload_len < 4 || memcmp(payload, "\x7f" "ELF", 4) != 0) {
        set_reason(reason, reason_size, "native payload must be an ELF binary");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    int fd = (int)syscall(SYS_memfd_create, "edgeos-native", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        set_reason(reason, reason_size, "cannot create sealed native memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    uint8_t memfd_hash[32];
    if (write_all(fd, payload, payload_len) != 0 || lseek(fd, 0, SEEK_SET) != 0 ||
        hash_file(fd, memfd_hash) != 0) {
        close(fd);
        set_reason(reason, reason_size, "cannot verify sealed native memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (CRYPTO_memcmp(expected, memfd_hash, sizeof(expected)) != 0) {
        close(fd);
        set_reason(reason, reason_size, "native payload sha256 mismatch");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    if (lseek(fd, 0, SEEK_SET) != 0 ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        close(fd);
        set_reason(reason, reason_size, "cannot seal native memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int high = fcntl(fd, F_DUPFD_CLOEXEC, 256);
    close(fd);
    if (high < 0) {
        set_reason(reason, reason_size, "cannot hold sealed native memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int path_len = snprintf(out, out_size, "memfd:edgeos-native");
    if (path_len < 0 || (size_t)path_len >= out_size) {
        close(high);
        set_reason(reason, reason_size, "payload path too long");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    *out_fd = high;
    return EDGEC_LAUNCH_OK;
}

int launcher_materialize_script(const char *apps_root, const char *app_id,
                                const uint8_t *payload, size_t payload_len,
                                const char *entry_sha256, char *out, size_t out_size,
                                int *out_fd, char *reason, size_t reason_size) {
    (void)apps_root;
    (void)app_id;
    if (!payload || payload_len == 0 || !out || !out_fd || !entry_sha256 ||
        !app_manifest_sha256_hex_valid(entry_sha256)) {
        set_reason(reason, reason_size, "manifest entry_sha256 is required for script");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    if (script_payload_valid(payload, payload_len, reason, reason_size) != 0) {
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    uint8_t expected[32];
    if (hex_to_digest(entry_sha256, expected) != 0) {
        set_reason(reason, reason_size, "manifest entry_sha256 is invalid");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    int fd = (int)syscall(SYS_memfd_create, "edgeos-script", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        set_reason(reason, reason_size, "cannot create sealed script memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    uint8_t memfd_hash[32];
    if (write_all(fd, payload, payload_len) != 0 || lseek(fd, 0, SEEK_SET) != 0 ||
        hash_file(fd, memfd_hash) != 0) {
        close(fd);
        set_reason(reason, reason_size, "cannot verify sealed script memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    if (CRYPTO_memcmp(expected, memfd_hash, sizeof(expected)) != 0) {
        close(fd);
        set_reason(reason, reason_size, "script payload sha256 mismatch");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    if (lseek(fd, 0, SEEK_SET) != 0 ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        close(fd);
        set_reason(reason, reason_size, "cannot seal script memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int high = fcntl(fd, F_DUPFD_CLOEXEC, 256);
    close(fd);
    if (high < 0) {
        set_reason(reason, reason_size, "cannot hold sealed script memfd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int path_len = snprintf(out, out_size, "memfd:edgeos-script");
    if (path_len < 0 || (size_t)path_len >= out_size) {
        close(high);
        set_reason(reason, reason_size, "payload path too long");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    *out_fd = high;
    return EDGEC_LAUNCH_OK;
}

int launcher_build_script_grants(const eapp_manifest_info_t *info, char **out, char *reason,
                                 size_t reason_size) {
    if (!info || !out) {
        set_reason(reason, reason_size, "bad grants arguments");
        return -1;
    }
    *out = NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        set_reason(reason, reason_size, "out of memory");
        return -1;
    }
    cJSON *read_arr = cJSON_AddArrayToObject(root, "read");
    cJSON *publish = cJSON_AddArrayToObject(root, "publish");
    if (!read_arr || !publish) {
        cJSON_Delete(root);
        set_reason(reason, reason_size, "out of memory");
        return -1;
    }
    for (size_t i = 0; i < info->script_read_count; i++) {
        if (!cJSON_AddItemToArray(read_arr, cJSON_CreateString(info->script_read[i]))) {
            cJSON_Delete(root);
            set_reason(reason, reason_size, "out of memory");
            return -1;
        }
    }
    for (size_t i = 0; i < info->script_publish_count; i++) {
        if (!cJSON_AddItemToArray(publish, cJSON_CreateString(info->script_publish[i]))) {
            cJSON_Delete(root);
            set_reason(reason, reason_size, "out of memory");
            return -1;
        }
    }
    if (!cJSON_AddBoolToObject(root, "log", info->script_log_allowed != 0)) {
        cJSON_Delete(root);
        set_reason(reason, reason_size, "out of memory");
        return -1;
    }
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        set_reason(reason, reason_size, "out of memory");
        return -1;
    }
    if (strlen(printed) > 256u * 1024u) {
        free(printed);
        set_reason(reason, reason_size, "script grants are too large");
        return -1;
    }
    *out = printed;
    return 0;
}

int launcher_materialize_sidecar(const char *apps_root, const char *app_id,
                                 const uint8_t *payload, size_t payload_len, char *out,
                                 size_t out_size, int *out_fd, char *reason,
                                 size_t reason_size) {
    if (!apps_root || !app_id || !payload || payload_len == 0 || !out || !out_fd) {
        set_reason(reason, reason_size, "bad payload arguments");
        return EDGEC_LAUNCH_ERR_ARG;
    }
    if (!eapp_app_id_valid(app_id)) {
        set_reason(reason, reason_size, "invalid app_id");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    if (payload_len < 4 || memcmp(payload, "\x7f" "ELF", 4) != 0) {
        set_reason(reason, reason_size, "sidecar payload is not an ELF binary");
        return EDGEC_LAUNCH_ERR_PATH;
    }

    uint8_t payload_hash[32];
    unsigned int hash_len = 0;
    if (EVP_Digest(payload, payload_len, payload_hash, &hash_len, EVP_sha256(), NULL) != 1 ||
        hash_len != sizeof(payload_hash)) {
        set_reason(reason, reason_size, "cannot hash payload");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }

    char root_real[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    char dir[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    char expected[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    if (!realpath(apps_root, root_real)) {
        set_reason(reason, reason_size, "app directory escapes apps root");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    int n = snprintf(dir, sizeof(dir), "%s/%s", root_real, app_id);
    if (n < 0 || (size_t)n >= sizeof(dir) || !realpath(dir, expected) ||
        strcmp(dir, expected) != 0) {
        set_reason(reason, reason_size, "app directory escapes apps root");
        return EDGEC_LAUNCH_ERR_PATH;
    }

    char target[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    char tmp[PATH_MAX]; // stack-ok: launcher is single-threaded, one spawn at a time
    n = snprintf(target, sizeof(target), "%s/app.payload", expected);
    if (n < 0 || (size_t)n >= sizeof(target)) {
        set_reason(reason, reason_size, "payload path too long");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    /* Unique random suffix + O_EXCL|O_NOFOLLOW, without pre-unlink: a planted
     * symlink or a stale PID-named file cannot redirect/alias the temp write. */
    int fd = -1;
    for (unsigned attempt = 0; attempt < 16u; attempt++) {
        uint64_t nonce = eapp_random_nonce() ^ ((uint64_t)attempt << 56);
        n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%016llx", target, (long)getpid(),
                     (unsigned long long)nonce);
        if (n < 0 || (size_t)n >= sizeof(tmp)) {
            set_reason(reason, reason_size, "payload path too long");
            return EDGEC_LAUNCH_ERR_PATH;
        }
        fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0700);
        if (fd >= 0) break;
        if (errno != EEXIST) break;
    }
    bool tmp_created = fd >= 0;
    if (fd < 0 || write_all(fd, payload, payload_len) != 0 || fchmod(fd, 0755) != 0 ||
        fsync(fd) != 0) {
        int saved = errno;
        if (fd >= 0) close(fd);
        if (tmp_created) unlink(tmp);
        errno = saved;
        set_reason(reason, reason_size, "cannot write payload");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    uint8_t file_hash[32];
    if (lseek(fd, 0, SEEK_SET) != 0 || hash_file(fd, file_hash) != 0 ||
        CRYPTO_memcmp(payload_hash, file_hash, sizeof(file_hash)) != 0) {
        close(fd);
        unlink(tmp);
        set_reason(reason, reason_size, "payload hash mismatch");
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    struct stat written_st;
    if (fstat(fd, &written_st) != 0 || !S_ISREG(written_st.st_mode) ||
        written_st.st_uid != 0 || (written_st.st_mode & (S_ISUID | S_ISGID)) ||
        (written_st.st_mode & S_IXUSR) == 0) {
        close(fd);
        unlink(tmp);
        set_reason(reason, reason_size, "payload is not a root-owned executable");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    if (rename(tmp, target) != 0) {
        close(fd);
        unlink(tmp);
        set_reason(reason, reason_size, "cannot publish payload");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    char proc_path[48];
    snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
    int opened = open(proc_path, O_PATH | O_CLOEXEC);
    close(fd);
    struct stat st;
    if (opened < 0 || fstat(opened, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_dev != written_st.st_dev || st.st_ino != written_st.st_ino ||
        st.st_uid != 0 || (st.st_mode & (S_ISUID | S_ISGID)) || (st.st_mode & S_IXUSR) == 0) {
        if (opened >= 0) close(opened);
        set_reason(reason, reason_size, "payload is not a root-owned executable");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    int high = fcntl(opened, F_DUPFD_CLOEXEC, 256);
    close(opened);
    if (high < 0) {
        set_reason(reason, reason_size, "cannot hold payload fd");
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    int path_len = snprintf(out, out_size, "%s", target);
    if (path_len < 0 || (size_t)path_len >= out_size) {
        close(high);
        set_reason(reason, reason_size, "payload path too long");
        return EDGEC_LAUNCH_ERR_PATH;
    }
    *out_fd = high;
    return EDGEC_LAUNCH_OK;
}
