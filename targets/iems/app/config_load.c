#include "config_load.h"

#include <stdio.h>
#include <string.h>

iems_config_t g_iems_config;

int iems_target_config_load(int argc, char **argv, char *reason, size_t reason_size) {
    return edge_product_target_config_load(&g_iems_config, argc, argv, reason, reason_size);
}

const char *iems_config_get(const char *name) {
    if (!name) {
        return NULL;
    }
    /* Read the live environment. The old fixed-size snapshot silently
     * truncated past 128 entries, which dropped OMNIS_BUS_* on CI runners. */
    extern char **environ;
    size_t name_len = strlen(name);
    for (char **entry = environ; entry && *entry; entry++) {
        const char *text = *entry;
        if (strncmp(text, name, name_len) == 0 && text[name_len] == '=') {
            return text + name_len + 1;
        }
    }
    return NULL;
}
