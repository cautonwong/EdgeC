#define _GNU_SOURCE

#include "wire.h"

#include <string.h>

int launcher_parse_wire(const uint8_t *buf, size_t len, launch_spec_t *spec, char **args,
                      char **env) {
    if (len < sizeof(*spec)) return EDGEC_LAUNCH_ERR_PROTOCOL;
    memcpy(spec, buf, sizeof(*spec));
    int rc = edge_launcher_validate_spec(spec);
    if (rc != EDGEC_LAUNCH_OK) return rc;

    size_t off = sizeof(*spec);
    for (uint32_t i = 0; i < spec->argv_count; i++) {
        if (off >= len) return EDGEC_LAUNCH_ERR_PROTOCOL;
        args[i] = (char *)(uintptr_t)(buf + off);
        size_t room = len - off;
        size_t slen = strnlen(args[i], room);
        if (slen == room || slen > EDGEC_LAUNCH_ARG_BYTES_MAX) return EDGEC_LAUNCH_ERR_PROTOCOL;
        off += slen + 1;
    }
    for (uint32_t i = 0; i < spec->env_count; i++) {
        if (off >= len) return EDGEC_LAUNCH_ERR_PROTOCOL;
        env[i] = (char *)(uintptr_t)(buf + off);
        size_t room = len - off;
        size_t slen = strnlen(env[i], room);
        if (slen == room || slen > EDGEC_LAUNCH_ARG_BYTES_MAX) return EDGEC_LAUNCH_ERR_PROTOCOL;
        if (edge_launcher_env_entry_valid(env[i]) != EDGEC_LAUNCH_OK) return EDGEC_LAUNCH_ERR_ARG;
        off += slen + 1;
    }
    return off == len ? EDGEC_LAUNCH_OK : EDGEC_LAUNCH_ERR_PROTOCOL;
}
