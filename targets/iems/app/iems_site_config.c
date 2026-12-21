/**
 * @file iems_site_config.c
 * @brief W2-03: strict loader for the site write gate, BESS count and SOC policy.
 */

#include "iems_site_config.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "iems_config_loader.h"
#include "iems_config_loader_priv.h"

static int _read_site_document(const char *config_dir, cJSON **out, char *err, size_t err_size) {
    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, config_dir);
    iems_config_source_t source = iems_config_file_source_port(&file_source);

    char *data = NULL;
    size_t len = 0;
    iems_config_source_rc_t rc =
        source.read_file(source.ctx, IEMS_SITE_CONFIG_FILE, &data, &len, err, err_size);
    if (rc == IEMS_CONFIG_SOURCE_ABSENT) {
        *out = NULL;
        return 1;
    }
    if (rc != IEMS_CONFIG_SOURCE_OK) return -1;
    if (!data) {
        return iems_config_fail(err, err_size, "INVALID_JSON", IEMS_SITE_CONFIG_FILE,
                                "source returned no buffer");
    }
    /* The source contract puts the terminator at data[len] and returns len bytes. */
    if (data[len] != '\0') {
        free(data);
        return iems_config_fail(err, err_size, "INVALID_JSON", IEMS_SITE_CONFIG_FILE,
                                "source did not NUL-terminate");
    }
    int parse_rc = iems_config_strict_parse(data, len, IEMS_SITE_CONFIG_FILE, out, err, err_size);
    free(data);
    return parse_rc == 0 ? 0 : -1;
}

static int _fail_pct(char *err, size_t err_size, const char *key, const char *detail) {
    char path[128];
    iems_config_path_key(path, sizeof(path), "system_cfg.json.soc_policy", key);
    return iems_config_fail(err, err_size, "INVALID_VALUE", path, detail);
}

static int _read_pct(cJSON *object, const char *key, double *out, char *err, size_t err_size) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!item) return _fail_pct(err, err_size, key, "required");
    if (!cJSON_IsNumber(item)) return _fail_pct(err, err_size, key, "expected number");
    if (!isfinite(item->valuedouble) || item->valuedouble < 0.0 || item->valuedouble > 100.0) {
        return _fail_pct(err, err_size, key, "must be a finite percent within 0..100");
    }
    *out = item->valuedouble;
    return 0;
}

static int _parse_soc_policy(cJSON *root, iems_soc_policy_t *out, char *err, size_t err_size) {
    static const char *const k_allowed[] = {"hard_min_pct", "hard_max_pct", "soft_min_pct",
                                            "soft_max_pct", "keep_target_pct"};
    static const char k_path[] = "system_cfg.json.soc_policy";

    cJSON *policy = cJSON_GetObjectItemCaseSensitive(root, "soc_policy");
    if (!policy) return 0;
    if (!cJSON_IsObject(policy)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", k_path, "expected object");
    }
    if (iems_config_check_keys(policy, k_path, k_allowed, sizeof(k_allowed) / sizeof(k_allowed[0]),
                               err, err_size) != 0) {
        return -1;
    }

    iems_soc_policy_t parsed = *out;
    if (_read_pct(policy, "hard_min_pct", &parsed.hard_min_pct, err, err_size) != 0) return -1;
    if (_read_pct(policy, "hard_max_pct", &parsed.hard_max_pct, err, err_size) != 0) return -1;
    if (_read_pct(policy, "soft_min_pct", &parsed.soft_min_pct, err, err_size) != 0) return -1;
    if (_read_pct(policy, "soft_max_pct", &parsed.soft_max_pct, err, err_size) != 0) return -1;
    if (_read_pct(policy, "keep_target_pct", &parsed.keep_target_pct, err, err_size) != 0) {
        return -1;
    }
    if (!iems_soc_policy_valid(&parsed)) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", k_path,
                                "must satisfy hard_min < soft_min <= keep_target <= soft_max < "
                                "hard_max within 0..100");
    }
    *out = parsed;
    return 0;
}

static int _parse_fire_tags(cJSON *root, iems_site_config_t *out, char *err, size_t err_size) {
    static const char k_path[] = "system_cfg.json.fire_input_tags";
    cJSON *tags = cJSON_GetObjectItemCaseSensitive(root, "fire_input_tags");
    if (!tags) {
        if (out->pcs_write_enable) {
            return iems_config_fail(err, err_size, "MISSING_KEY", k_path,
                                    "pcs_write_enable=true requires fire_input_tags");
        }
        return 0;
    }
    if (!cJSON_IsArray(tags)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", k_path, "expected array");
    }
    if (cJSON_GetArraySize(tags) != (int)IEMS_FIRE_INPUT_COUNT) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", k_path,
                                "must list exactly 20 tag ids");
    }
    uint32_t parsed[IEMS_FIRE_INPUT_COUNT] = {0};
    for (int i = 0; i < (int)IEMS_FIRE_INPUT_COUNT; i++) {
        char path[128];
        iems_config_path_index(path, sizeof(path), k_path, (size_t)i);
        cJSON *item = cJSON_GetArrayItem(tags, i);
        if (!cJSON_IsNumber(item)) {
            return iems_config_fail(err, err_size, "INVALID_TYPE", path, "expected tag id number");
        }
        double raw = item->valuedouble;
        if (!isfinite(raw) || raw < 1.0 || raw > 4294967295.0 || raw != (double)(uint32_t)raw) {
            return iems_config_fail(err, err_size, "INVALID_VALUE", path,
                                    "expected positive integer tag id");
        }
        uint32_t tag_id = (uint32_t)raw;
        for (int j = 0; j < i; j++) {
            if (parsed[j] == tag_id) {
                return iems_config_fail(err, err_size, "DUPLICATE_TAG", path,
                                        "fire input tag id listed twice");
            }
        }
        parsed[i] = tag_id;
    }
    memcpy(out->fire_input_tags, parsed, sizeof(parsed));
    return 0;
}

static int _parse_site(cJSON *root, iems_site_config_t *out, char *err, size_t err_size) {
    if (iems_config_check_root(root, IEMS_SITE_CONFIG_FILE, err, err_size) != 0) return -1;

    iems_site_config_t parsed;
    iems_site_config_default(&parsed);

    cJSON *write_enable = cJSON_GetObjectItemCaseSensitive(root, "pcs_write_enable");
    if (write_enable) {
        if (!cJSON_IsBool(write_enable)) {
            return iems_config_fail(err, err_size, "INVALID_TYPE",
                                    "system_cfg.json.pcs_write_enable", "expected boolean");
        }
        parsed.pcs_write_enable = cJSON_IsTrue(write_enable);
    }

    int cabinet_count = 0;
    if (iems_config_get_int_range(root, "bess_cabinet_count", 0, 1, IEMS_SITE_MAX_BESS_CABINETS,
                                  "system_cfg.json", err, err_size, &cabinet_count) != 0) {
        return -1;
    }
    if (cabinet_count > 0) parsed.bess_cabinet_count = (uint8_t)cabinet_count;

    if (_parse_fire_tags(root, &parsed, err, err_size) != 0) return -1;
    if (_parse_soc_policy(root, &parsed.soc_policy, err, err_size) != 0) return -1;
    *out = parsed;
    return 0;
}

void iems_site_config_default(iems_site_config_t *out) {
    if (!out) return;
    out->pcs_write_enable = false;
    out->bess_cabinet_count = 1;
    memset(out->fire_input_tags, 0, sizeof(out->fire_input_tags));
    iems_soc_policy_default(&out->soc_policy);
}

int iems_site_config_load_dir(const char *config_dir, iems_site_config_t *out, char *err,
                              size_t err_size) {
    if (err && err_size) err[0] = '\0';
    if (!config_dir || !out) {
        return iems_config_fail(err, err_size, "INVALID_ARGUMENT", "$",
                                "config_dir and output are required");
    }
    cJSON *root = NULL;
    int rc = _read_site_document(config_dir, &root, err, err_size);
    if (rc < 0) return -1;
    if (rc == 1) {
        iems_site_config_default(out);
        return 0;
    }
    iems_site_config_t parsed;
    int parse_rc = _parse_site(root, &parsed, err, err_size);
    cJSON_Delete(root);
    if (parse_rc != 0) return -1;
    *out = parsed;
    return 0;
}
