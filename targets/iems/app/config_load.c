#include "config_load.h"

#include <stdio.h>
#include <string.h>

#define IEMS_ENV_MAX 128
#define IEMS_ENV_KEY_MAX 64
#define IEMS_ENV_VALUE_MAX 256

typedef struct {
    char key[IEMS_ENV_KEY_MAX];
    char value[IEMS_ENV_VALUE_MAX];
} iems_env_entry_t;

static iems_env_entry_t s_env[IEMS_ENV_MAX];
static size_t s_env_count;

iems_config_t g_iems_config;

static void snapshot_env(void) {
    extern char **environ;
    s_env_count = 0;
    memset(s_env, 0, sizeof(s_env));
    for (char **entry = environ; entry && *entry && s_env_count < IEMS_ENV_MAX; entry++) {
        const char *text = *entry;
        const char *eq = strchr(text, '=');
        if (!eq) {
            continue;
        }
        size_t key_len = (size_t)(eq - text);
        size_t value_len = strlen(eq + 1);
        if (key_len == 0 || key_len >= IEMS_ENV_KEY_MAX || value_len >= IEMS_ENV_VALUE_MAX) {
            continue;
        }
        iems_env_entry_t *slot = &s_env[s_env_count++];
        memcpy(slot->key, text, key_len);
        slot->key[key_len] = '\0';
        memcpy(slot->value, eq + 1, value_len + 1);
    }
}

int iems_target_config_load(int argc, char **argv, char *reason, size_t reason_size) {
    memset(&g_iems_config, 0, sizeof(g_iems_config));
    snapshot_env();
    if (argc == 0) {
        return 0;
    }
    const char *config_path = NULL;
    if (edge_product_config_parse_cli(argc, argv, &config_path, reason, reason_size) != 0) {
        return -1;
    }
    if (config_path) {
        snprintf(g_iems_config.config_path, sizeof(g_iems_config.config_path), "%s",
                 config_path);
        if (edge_product_config_load(config_path, &g_iems_config.file, reason, reason_size) != 0) {
            return -1;
        }
    }
    return 0;
}

const char *iems_config_get(const char *name) {
    if (!name) {
        return NULL;
    }
    for (size_t i = 0; i < s_env_count; i++) {
        if (strcmp(s_env[i].key, name) == 0) {
            return s_env[i].value;
        }
    }
    return NULL;
}
