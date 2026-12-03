/**
 * @file iems_strategy_exec_io.c
 * @brief P2-04a-s2: strategy-execution bridge ports over a real iems_node_t.
 */

#include "iems_strategy_exec_io.h"

#include "latest_value_bridge.h"
#include "pipe_msg.h"

static iems_strategy_exec_io_status_t read_app_point(void *ctx, iems_app_point_handle_t source,
                                                     double *value, uint64_t *sample_ts_ms) {
    iems_strategy_exec_io_state_t *state = ctx;
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(state->node);
    pipe_msg_t msg = {0};
    if (!port || !state->latest_value.read ||
        state->latest_value.read(state->latest_value.ctx, source.value, &msg) != 0) {
        return IEMS_STRATEGY_EXEC_IO_FAILED;
    }
    if (msg.type != PIPEMSG_TYPE_SCALAR || msg.tag_id != source.value || msg.quality != 0) {
        return IEMS_STRATEGY_EXEC_IO_FAILED;
    }
    *value = msg.payload.val.f;
    *sample_ts_ms = msg.ts / 1000000ULL; /* DataHub ns -> port ms, only conversion */
    return IEMS_STRATEGY_EXEC_IO_OK;
}

static iems_strategy_exec_io_status_t write_product(void *ctx,
                                                    const iems_strategy_exec_map_t *map,
                                                    double value) {
    iems_strategy_exec_io_state_t *state = ctx;
    int rc = iems_node_write_tag(state->node, map->bus_id, map->slave_id, map->device_id,
                                 map->dest.value, value, map->proto, NULL, NULL);
    if (rc == 0) return IEMS_STRATEGY_EXEC_IO_OK;
    if (rc == IEMS_WRITE_DENIED_SHADOW) return IEMS_STRATEGY_EXEC_IO_DENIED;
    return IEMS_STRATEGY_EXEC_IO_FAILED;
}

iems_strategy_exec_io_t iems_strategy_exec_io_create(iems_node_t *node,
                                                     iems_strategy_exec_io_state_t *storage) {
    iems_strategy_exec_io_t io = {0};
    if (!node || !storage) return io;
    storage->node = node;
    const edge_latest_value_port_t *port = iems_node_get_latest_value_port(node);
    if (port) storage->latest_value = *port;
    io.ctx = storage;
    io.read_app_point = read_app_point;
    io.write_product = write_product;
    return io;
}
