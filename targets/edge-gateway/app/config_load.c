#include "config_load.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The only file in this target allowed to parse the environment. */
int gateway_config_load(edge_gateway_config_t *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));

    const char *mode = getenv("EDGEC_GATEWAY_SELFTEST");
    if (!mode || !mode[0] || strcmp(mode, "0") == 0 || strcmp(mode, "false") == 0) {
        out->selftest = false;
        return 0;
    }
    if (strcmp(mode, "1") == 0 || strcmp(mode, "true") == 0) {
        out->selftest = true;
        return 0;
    }
    return -1;
}
