/**
 * @file edge_app_platform_common.c
 * @brief Shared app-platform control-plane helpers for IEMS and DCU.
 */
#include "edge_app_platform_common.h"

#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_tx_sqlite.h"
#include "edge_app_data.h"
#include "edge_log.h"
#include "edge_registry_snapshot.h"
#include "edgeos/app_settings.h"

const char *edge_app_platform_config_or(const edge_app_platform_config_t *config,
                                        const char *name, const char *fallback) {
    const char *value = (config && config->get) ? config->get(name) : NULL;
    return (value && value[0]) ? value : fallback;
}

const char *edge_app_platform_apps_root(const edge_app_platform_config_t *config) {
    const char *root = edge_app_platform_config_or(config, "EDGEC_APPS_ROOT", NULL);
    if (!root) root = edge_app_platform_config_or(config, "EDGE_APPS_DIR", NULL);
    return root ? root : "/var/edgeos/apps";
}

const char *edge_app_platform_data_root(const edge_app_platform_config_t *config) {
    return edge_app_platform_config_or(config, "EDGEC_APP_DATA_ROOT", "/var/edgeos/data/apps");
}

const char *edge_app_platform_registry_dir(const edge_app_platform_config_t *config) {
    return edge_app_platform_config_or(config, "EDGEC_REGISTRY_DIR", "/run/edgeos/registry");
}

app_execution_profile_t edge_app_platform_execution_profile(const app_manifest_t *manifest) {
    if (manifest && strcmp(manifest->execution_profile, "script") == 0) {
        return APP_EXECUTION_PROFILE_SCRIPT;
    }
    if (manifest && (strcmp(manifest->execution_profile, "sidecar") == 0 ||
                     strcmp(manifest->execution_profile, "native") == 0)) {
        return APP_EXECUTION_PROFILE_SIDECAR;
    }
    return APP_EXECUTION_PROFILE_WASM;
}

void edge_app_platform_scopes_to_json(const char scopes[][APP_SPEC_SCOPE_SIZE], size_t count,
                                      char *out, size_t capacity) {
    out[0] = '\0';
    cJSON *array = cJSON_CreateArray();
    if (!array) return;
    for (size_t i = 0; i < count; i++) {
        cJSON_AddItemToArray(array, cJSON_CreateString(scopes[i]));
    }
    char *printed = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (printed) {
        snprintf(out, capacity, "%s", printed);
        free(printed);
    }
}

int edge_app_platform_manifest_settings_json(const char *manifest_json, char **out, char *reason,
                                             size_t reason_size) {
    *out = NULL;
    cJSON *root = cJSON_Parse(manifest_json);
    if (!root) return -1;
    int result = 0;
    cJSON *settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    if (cJSON_IsObject(settings)) {
        char *printed = cJSON_PrintUnformatted(settings);
        if (!printed) {
            result = -1;
        } else {
            *out = edge_app_settings_normalize_json(printed, reason, reason_size);
            result = *out ? 1 : -1;
            free(printed);
        }
    }
    cJSON_Delete(root);
    return result;
}

int edge_app_platform_parse_hex_key(const char *hex, uint8_t out[32]) {
    if (!hex || strlen(hex) != 64) return -1;
    for (size_t i = 0; i < 32; i++) {
        char pair[3] = {hex[i * 2], hex[i * 2 + 1], '\0'};
        char *end = NULL;
        unsigned long value = strtoul(pair, &end, 16);
        if (end != pair + 2 || value > 0xff) return -1;
        out[i] = (uint8_t)value;
    }
    return 0;
}

static void keyring_add(edge_eapp_key_t *keys, size_t *count, const char *publisher,
                        const uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN], uint8_t trust,
                        bool verified) {
    if (*count >= EDGE_EAPP_KEYRING_MAX) return;
    edge_eapp_key_t *entry = &keys[(*count)++];
    snprintf(entry->publisher_id, sizeof(entry->publisher_id), "%s", publisher);
    memcpy(entry->public_key, key, EDGE_EAPP_PUBLIC_KEY_LEN);
    entry->trust_level = trust;
    entry->verified = verified;
}

void edge_app_platform_keyring_load(const edge_app_platform_config_t *config,
                                    const edge_app_platform_keyring_opts_t *opts,
                                    edge_eapp_key_t *keys, size_t *count) {
    if (!count) return;
    *count = 0;
    if (!config || !config->get || !opts || !keys) return;
    const char *ring = edge_app_platform_config_or(config, "EDGEC_PACKAGE_KEYRING_FILE", NULL);
    if (ring && ring[0]) {
        FILE *f = fopen(ring, "r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof(line), f) && *count < EDGE_EAPP_KEYRING_MAX) {
                char publisher[EDGE_EAPP_PUBLISHER_SIZE];
                char hex[80];
                char verified_token[16];
                unsigned trust = 0;
                unsigned verified = 0;
                char *p = line;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '#' || *p == '\n' || *p == '\0') continue;
                if (sscanf(p, "%63s %u %u %79s", publisher, &trust, &verified, hex) != 4) {
                    continue;
                }
                if (sscanf(p, "%*63s %*s %15s", verified_token) != 1 ||
                    verified_token[0] == '-') {
                    continue;
                }
                if (!opts->clamp_keyring_trust && trust > 3) continue;
                uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN];
                if (edge_app_platform_parse_hex_key(hex, key) != 0) continue;
                uint8_t trust_level = opts->clamp_keyring_trust
                                          ? (uint8_t)(trust > 3 ? 3 : trust)
                                          : (uint8_t)trust;
                keyring_add(keys, count, publisher, key, trust_level, verified != 0);
            }
            fclose(f);
        }
        if (!opts->fallback_when_ring_empty || *count > 0) return;
    }

    const char *hex = edge_app_platform_config_or(config, "EDGEC_PACKAGE_PUBKEY", NULL);
    if (hex && hex[0]) {
        uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN];
        if (edge_app_platform_parse_hex_key(hex, key) == 0) {
            keyring_add(keys, count, "local", key, opts->single_key_trust, true);
        }
        return;
    }
    if (!opts->allow_pubkey_file) return;
    const char *path = edge_app_platform_config_or(config, "EDGEC_PACKAGE_PUBKEY_FILE", NULL);
    if (!path || !path[0]) return;

    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t raw[65];
    size_t n = fread(raw, 1, sizeof(raw), f);
    fclose(f);
    uint8_t key[EDGE_EAPP_PUBLIC_KEY_LEN];
    if (n == 32) {
        memcpy(key, raw, 32);
        keyring_add(keys, count, "local", key, opts->single_key_trust, true);
    } else if (n == 64 || (n == 65 && raw[64] == '\n')) {
        char text[65];
        memcpy(text, raw, 64);
        text[64] = '\0';
        if (edge_app_platform_parse_hex_key(text, key) == 0) {
            keyring_add(keys, count, "local", key, opts->single_key_trust, true);
        }
    }
}

void edge_app_platform_configure_crash_hooks(const edge_app_platform_config_t *config,
                                             edge_app_mgr_t *mgr, sqlite_svc_t *db,
                                             bool registry_commit_hook) {
    if (!config || !config->get) return;
    if (mgr) {
        if (config->get("EDGEC_TEST_CRASH_AFTER_PACKAGE_WRITE")) {
            edge_app_mgr_set_crash_after_package_write(mgr, true);
        }
        if (config->get("EDGEC_TEST_CRASH_AFTER_UPGRADE_SWAP")) {
            edge_app_mgr_set_crash_after_upgrade_swap(mgr, true);
        }
        if (registry_commit_hook && config->get("EDGEC_TEST_CRASH_AFTER_REGISTRY_COMMIT")) {
            edge_app_mgr_set_crash_after_registry_commit(mgr, true);
        }
    }
    if (db) {
        const char *tx_crash = config->get("EDGEC_TEST_CRASH_BEFORE_TX_COMMIT");
        app_tx_set_crash_before_commit(db, tx_crash && tx_crash[0] && strcmp(tx_crash, "0") != 0);
    }
}

int edge_app_platform_prepare_data_dir(void *ctx, const char *root, const char *app_id,
                                       uint32_t uid, uint32_t gid) {
    (void)ctx;
    return edge_app_data_prepare(root, app_id, uid, gid);
}

int edge_app_platform_registry_generation(sqlite_svc_t *db, unsigned long long *out) {
    return edge_registry_generation(db, out);
}

int edge_app_platform_publish_snapshot(sqlite_svc_t *db, const char *dir,
                                       const char *success_log, const char *failure_log) {
    if (!db) return -1;
    char path[512];
    char reason[160];
    if (edge_registry_snapshot_publish(db, dir, path, sizeof(path), reason, sizeof(reason)) != 0) {
        if (failure_log) LOG_WARN(LOG_CAT_CORE, "%s: %s", failure_log, reason);
        return -1;
    }
    if (success_log) LOG_INFO(LOG_CAT_CORE, "%s %s", success_log, path);
    return 0;
}
