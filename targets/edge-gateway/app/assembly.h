#ifndef EDGE_GATEWAY_ASSEMBLY_H
#define EDGE_GATEWAY_ASSEMBLY_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Run the generic gateway composition root. Non-selftest mode is an idle shell. */
int gateway_assembly_run(bool selftest);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_GATEWAY_ASSEMBLY_H */
