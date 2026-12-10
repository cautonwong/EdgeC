#ifndef EDGE_LAUNCHER_ENV_H
#define EDGE_LAUNCHER_ENV_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Production binaries link the weak definition, which returns false: the
 * EDGEC_LAUNCHER / EDGEC_LAUNCHER_REQUIRE_ISOLATION bypass is ignored. Unit
 * tests link a strong override that returns true. */
bool edge_launcher_env_bypass_allowed(void);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_LAUNCHER_ENV_H */
