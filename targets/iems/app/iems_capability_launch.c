#include "iems_capability_launch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "iems_config_loader.h"
#include "iems_config_loader_priv.h"

static const char *const k_root_keys[] = {"schema", "generated_at", "mode", "services",
                                          "capabilities"};
static const char *const k_entry_keys[] = {"state", "authority", "old_write_enable",
                                           "new_write_enable", "new_read_only"};
static const char *const k_modes[] = {"old", "shadow", "new", "mixed"};

static int _read_document(const char *config_dir, cJSON **out, char *err, size_t err_size) {
    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, config_dir);
    iems_config_source_t source = iems_config_file_source_port(&file_source);

    char *data = NULL;
    size_t len = 0;
    iems_config_source_rc_t rc =
        source.read_file(source.ctx, IEMS_CAPABILITY_LAUNCH_FILE, &data, &len, err, err_size);
    if (rc == IEMS_CONFIG_SOURCE_ABSENT) {
        *out = NULL;
        return 1;
    }
    if (rc != IEMS_CONFIG_SOURCE_OK) return -1;
    if (!data) {
        return iems_config_fail(err, err_size, "INVALID_JSON", IEMS_CAPABILITY_LAUNCH_FILE,
                                "source returned no buffer");
    }
    if (data[len] != '\0') {
        free(data);
        return iems_config_fail(err, err_size, "INVALID_JSON", IEMS_CAPABILITY_LAUNCH_FILE,
                                "source did not NUL-terminate");
    }
    int parse_rc =
        iems_config_strict_parse(data, len, IEMS_CAPABILITY_LAUNCH_FILE, out, err, err_size);
    free(data);
    return parse_rc == 0 ? 0 : -1;
}

static int _entry_fail(char *err, size_t err_size, const char *path, const char *key,
                       const char *detail) {
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    return iems_config_fail(err, err_size, "INVALID_VALUE", field, detail);
}

/* The launch writer derives these four fields from state; a config where they
 * disagree would make "may control" ambiguous, so reject instead of guessing. */
static int _check_derived(cJSON *entry, iems_capability_state_t state, const char *path,
                          char *err, size_t err_size) {
    cJSON *authority = cJSON_GetObjectItemCaseSensitive(entry, "authority");
    if (authority) {
        const char *expected = state == IEMS_CAPABILITY_NEW ? "new" : "old";
        if (!cJSON_IsString(authority) || strcmp(authority->valuestring, expected) != 0) {
            return _entry_fail(err, err_size, path, "authority",
                               "must be \"new\" only for state new, else \"old\"");
        }
    }
    struct {
        const char *key;
        bool expected;
    } const flags[] = {
        {"old_write_enable", state == IEMS_CAPABILITY_OLD || state == IEMS_CAPABILITY_SHADOW},
        {"new_write_enable", state == IEMS_CAPABILITY_NEW},
        {"new_read_only", state == IEMS_CAPABILITY_SHADOW},
    };
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
        cJSON *item = cJSON_GetObjectItemCaseSensitive(entry, flags[i].key);
        if (!item) continue;
        if (!cJSON_IsBool(item) || cJSON_IsTrue(item) != flags[i].expected) {
            return _entry_fail(err, err_size, path, flags[i].key,
                               flags[i].expected ? "must be true for this state"
                                                 : "must be false for this state");
        }
    }
    return 0;
}

static int _parse_entry(cJSON *entry, const char *path, iems_capability_launch_entry_t *out,
                        char *err, size_t err_size) {
    if (!cJSON_IsObject(entry)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", path, "expected object");
    }
    if (iems_config_check_keys(entry, path, k_entry_keys,
                               sizeof(k_entry_keys) / sizeof(k_entry_keys[0]), err,
                               err_size) != 0) {
        return -1;
    }
    cJSON *state = cJSON_GetObjectItemCaseSensitive(entry, "state");
    if (!state) return iems_config_fail(err, err_size, "MISSING_REQUIRED", path, "state");
    if (!cJSON_IsString(state)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", path, "state must be a string");
    }
    iems_capability_state_t parsed;
    if (iems_capability_state_parse(state->valuestring, &parsed) != 0) {
        return _entry_fail(err, err_size, path, "state", "must be old, shadow or new");
    }
    if (_check_derived(entry, parsed, path, err, err_size) != 0) return -1;
    out->state = parsed;
    return 0;
}

static int _parse_capabilities(cJSON *root, iems_capability_launch_t *out, char *err,
                               size_t err_size) {
    cJSON *caps = cJSON_GetObjectItemCaseSensitive(root, "capabilities");
    if (!caps) {
        return iems_config_fail(err, err_size, "MISSING_REQUIRED",
                                IEMS_CAPABILITY_LAUNCH_FILE, "capabilities");
    }
    if (!cJSON_IsObject(caps)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE",
                                IEMS_CAPABILITY_LAUNCH_FILE ".capabilities",
                                "expected object");
    }
    cJSON *cap;
    cJSON_ArrayForEach(cap, caps) {
        if (!cap->string || cap->string[0] == '\0') {
            return iems_config_fail(err, err_size, "INVALID_VALUE",
                                    IEMS_CAPABILITY_LAUNCH_FILE ".capabilities",
                                    "capability id must not be empty");
        }
        if (strlen(cap->string) >= IEMS_CAPABILITY_ID_MAX || out->count >= IEMS_CAPABILITY_LAUNCH_MAX) {
            return iems_config_fail(err, err_size, "INVALID_VALUE",
                                    IEMS_CAPABILITY_LAUNCH_FILE ".capabilities",
                                    "too many capabilities or id too long");
        }
        char path[192];
        iems_config_path_key(path, sizeof(path), IEMS_CAPABILITY_LAUNCH_FILE ".capabilities",
                             cap->string);
        iems_capability_launch_entry_t *slot = &out->entries[out->count];
        if (_parse_entry(cap, path, slot, err, err_size) != 0) return -1;
        snprintf(slot->id, sizeof(slot->id), "%s", cap->string);
        out->count++;
    }
    return 0;
}

static int _parse_launch(cJSON *root, iems_capability_launch_t *out, char *err,
                         size_t err_size) {
    if (!cJSON_IsObject(root)) {
        return iems_config_fail(err, err_size, "INVALID_ROOT", IEMS_CAPABILITY_LAUNCH_FILE,
                                "expected object");
    }
    if (iems_config_check_keys(root, IEMS_CAPABILITY_LAUNCH_FILE, k_root_keys,
                               sizeof(k_root_keys) / sizeof(k_root_keys[0]), err,
                               err_size) != 0) {
        return -1;
    }
    cJSON *schema = cJSON_GetObjectItemCaseSensitive(root, "schema");
    if (!schema) {
        return iems_config_fail(err, err_size, "MISSING_REQUIRED", IEMS_CAPABILITY_LAUNCH_FILE,
                                "schema");
    }
    if (!cJSON_IsString(schema) ||
        strcmp(schema->valuestring, IEMS_CAPABILITY_LAUNCH_SCHEMA) != 0) {
        return iems_config_fail(err, err_size, "UNSUPPORTED_SCHEMA_VERSION",
                                IEMS_CAPABILITY_LAUNCH_FILE ".schema",
                                IEMS_CAPABILITY_LAUNCH_SCHEMA);
    }
    cJSON *generated_at = cJSON_GetObjectItemCaseSensitive(root, "generated_at");
    if (generated_at && !cJSON_IsString(generated_at)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE",
                                IEMS_CAPABILITY_LAUNCH_FILE ".generated_at", "expected string");
    }
    cJSON *mode = cJSON_GetObjectItemCaseSensitive(root, "mode");
    if (mode) {
        bool known = false;
        if (cJSON_IsString(mode)) {
            for (size_t i = 0; i < sizeof(k_modes) / sizeof(k_modes[0]); i++) {
                if (strcmp(mode->valuestring, k_modes[i]) == 0) known = true;
            }
        }
        if (!known) {
            return iems_config_fail(err, err_size, "INVALID_VALUE",
                                    IEMS_CAPABILITY_LAUNCH_FILE ".mode",
                                    "must be old, shadow, new or mixed");
        }
    }
    cJSON *services = cJSON_GetObjectItemCaseSensitive(root, "services");
    if (services && !cJSON_IsObject(services)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE",
                                IEMS_CAPABILITY_LAUNCH_FILE ".services", "expected object");
    }
    return _parse_capabilities(root, out, err, err_size);
}

void iems_capability_launch_default(iems_capability_launch_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
}

int iems_capability_launch_load_dir(const char *config_dir, iems_capability_launch_t *out,
                                    char *err, size_t err_size) {
    if (err && err_size) err[0] = '\0';
    if (!out) {
        return iems_config_fail(err, err_size, "INVALID_ARGUMENT", "$", "output is required");
    }
    iems_capability_launch_t parsed;
    iems_capability_launch_default(&parsed);
    if (!config_dir || !config_dir[0]) {
        *out = parsed;
        return 0;
    }
    cJSON *root = NULL;
    int rc = _read_document(config_dir, &root, err, err_size);
    if (rc < 0) return -1;
    if (rc == 1) {
        *out = parsed;
        return 0;
    }
    int parse_rc = _parse_launch(root, &parsed, err, err_size);
    cJSON_Delete(root);
    if (parse_rc != 0) return -1;
    *out = parsed;
    return 0;
}

iems_capability_state_t iems_capability_launch_state(const iems_capability_launch_t *launch,
                                                     const char *id) {
    if (!launch || !id) return IEMS_CAPABILITY_OLD;
    for (size_t i = 0; i < launch->count; i++) {
        if (strcmp(launch->entries[i].id, id) == 0) return launch->entries[i].state;
    }
    return IEMS_CAPABILITY_OLD;
}
