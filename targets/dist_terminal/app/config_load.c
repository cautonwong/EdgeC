#include "config_load.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The only file in this target allowed to parse the environment. */
int config_load(dist_target_config_t *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    const char *mode = getenv("EDGEC_DIST_SELFTEST");
    out->selftest = mode && mode[0] && strcmp(mode, "0") != 0;
    const char *role = getenv("EDGEC_DIST_ROLE");
    if (!role || !role[0]) role = EDGEC_DIST_ROLE_NAME;
    if (strlen(role) >= sizeof(out->role)) return -1;
    snprintf(out->role, sizeof(out->role), "%s", role);
    return 0;
}
