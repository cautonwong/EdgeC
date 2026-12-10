#include <stdbool.h>

/* Strong override linked only into CTest unit test executables. Production
 * binaries link the weak false definition from targets/common/launcher_bypass.c. */
bool edge_launcher_env_bypass_allowed(void) {
    return true;
}
