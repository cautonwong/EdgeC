#include "config_load.h"

#include <string.h>

#define LAUNCHER_ENV_MAX 512
#define LAUNCHER_ENV_KEY_MAX 64
#define LAUNCHER_ENV_VALUE_MAX 256

typedef struct {
    char key[LAUNCHER_ENV_KEY_MAX];
    char value[LAUNCHER_ENV_VALUE_MAX];
} launcher_env_entry_t;

static launcher_env_entry_t s_env[LAUNCHER_ENV_MAX];
static size_t s_env_count;

void launcher_config_load(void) {
    extern char **environ;
    s_env_count = 0;
    memset(s_env, 0, sizeof(s_env));
    for (char **entry = environ; entry && *entry && s_env_count < LAUNCHER_ENV_MAX; entry++) {
        const char *text = *entry;
        const char *eq = strchr(text, '=');
        if (!eq) {
            continue;
        }
        size_t key_len = (size_t)(eq - text);
        size_t value_len = strlen(eq + 1);
        if (key_len == 0 || key_len >= LAUNCHER_ENV_KEY_MAX ||
            value_len >= LAUNCHER_ENV_VALUE_MAX) {
            continue;
        }
        launcher_env_entry_t *slot = &s_env[s_env_count++];
        memcpy(slot->key, text, key_len);
        slot->key[key_len] = '\0';
        memcpy(slot->value, eq + 1, value_len + 1);
    }
}

const char *launcher_config_get(const char *name) {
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
