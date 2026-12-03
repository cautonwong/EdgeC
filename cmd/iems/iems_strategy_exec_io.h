/**
 * @file iems_strategy_exec_io.h
 * @brief P2-04a-s2: strategy-execution bridge ports over a real iems_node_t.
 *
 * read_app_point reads one app point's DataHub shadow sample. Only a SCALAR
 * message whose tag_id equals the handle and whose quality is 0 (good) is a
 * sample; a missing shadow, a wrong type/tag_id, or quality 1 (bad) / 2
 * (uncertain) is IO_FAILED and never becomes a synthetic 0. The DataHub
 * nanosecond timestamp is converted to milliseconds here, once.
 *
 * write_product issues exactly one iems_node_write_tag (no retry, split or
 * scaling): rc 0 -> IO_OK, IEMS_WRITE_DENIED_SHADOW (-100) -> IO_DENIED, any
 * other nonzero -> IO_FAILED. A dest of 8005 is rejected in auto by the single
 * PCS sink (c20), so maps must target other product points. Ranges are already
 * validated by the bridge's create; this adapter resolves no names and reads
 * no config.
 *
 * The caller keeps storage alive for the whole port lifetime and drives the
 * ports on the thread that calls iems_strategy_exec_tick. The node is
 * borrowed, not owned.
 */

#ifndef IEMS_STRATEGY_EXEC_IO_H
#define IEMS_STRATEGY_EXEC_IO_H

#include "edge_latest_value_port.h"
#include "iems_node.h"
#include "iems_strategy_exec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_node_t *node; /* borrowed; not owned */
    edge_latest_value_port_t latest_value;
} iems_strategy_exec_io_state_t;

/* Returns a port with NULL functions when node or storage is NULL. */
iems_strategy_exec_io_t iems_strategy_exec_io_create(iems_node_t *node,
                                                     iems_strategy_exec_io_state_t *storage);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_EXEC_IO_H */
