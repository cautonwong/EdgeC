#ifndef REQ_RAW_IO_H
#define REQ_RAW_IO_H

#include <stdbool.h>

#include "edge_request.h"

// Define the specific callback signature for this raw I/O scenario
typedef void (*raw_io_on_complete_cb)(int status, net_buf_t *rx_buf);

/** Completion callback carrying the caller's owning context. */
typedef void (*raw_io_on_complete_ex_cb)(int status, net_buf_t *rx_buf, void *user_data);

/**
 * @brief Creates a request object for a raw data passthrough scenario.
 *
 * @param tx_buf The buffer containing the raw data to be sent.
 * @param user_cb The callback to invoke with the raw response buffer.
 * @return A fully constructed edge_req_t object.
 */
edge_req_t *req_raw_io_create(net_buf_t *tx_buf, raw_io_on_complete_cb user_cb);

/**
 * @brief Same as req_raw_io_create, but passes user_data back to the callback.
 *
 * The request owns one reference to user_data: the callback is always invoked
 * once, including on teardown before completion (status < 0, rx_buf NULL).
 */
edge_req_t *req_raw_io_create_ex(net_buf_t *tx_buf, raw_io_on_complete_ex_cb cb,
                                 void *user_data);

#endif
