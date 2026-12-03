#ifndef EDGE_LOOP_DRAIN_H
#define EDGE_LOOP_DRAIN_H

#include <stdbool.h>

#include "edge_loop.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Drive a loop until no handle is closing.
 *
 * Owners that free storage containing uv handles call this after closing them:
 * uv_close is deferred, so the close callbacks must run before the block goes.
 * Returns false when max_rounds passed with handles still closing; the caller
 * must keep the storage alive in that case.
 */
bool edge_loop_drain_closing(edge_loop_t *loop, int max_rounds);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_LOOP_DRAIN_H */
