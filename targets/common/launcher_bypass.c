#include "edge_launcher_env.h"

#if defined(__GNUC__)
#define EDGE_WEAK __attribute__((weak))
#else
#define EDGE_WEAK
#endif

/* Weak on purpose: tests/support/launcher_bypass_test.c overrides it. The
 * opt-in option exists only for unprivileged acceptance builds. */
EDGE_WEAK bool edge_launcher_env_bypass_allowed(void) {
#if defined(EDGEC_ALLOW_UNPRIVILEGED_TEST_BYPASS)
    return true;
#else
    return false;
#endif
}
