#include <stdbool.h>

bool edge_launcher_env_bypass_allowed(void);

const char *launcher_mode(void) {
    if (!edge_launcher_env_bypass_allowed()) return 0;
    return "EDGEC_LAUNCHER";
}
