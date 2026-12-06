#ifndef EDGE_EVENT_FIFO_H
#define EDGE_EVENT_FIFO_H

/**
 * @file edge_event_fifo.h
 * @brief Consumer-owned port for the shmring event FIFO.
 *
 * edge_core owns the contract (it is the consumer); infra/platform implements
 * the POSIX FIFO creation/open so the component never calls open()/mkfifo().
 */

/**
 * Create (if needed) the per-ring event FIFO and open it O_RDWR|O_NONBLOCK.
 * Returns an fd, or -1 with errno set. The path is /tmp/edgeos_ev_<name>.
 */
int edge_event_fifo_open(const char *name);

#endif /* EDGE_EVENT_FIFO_H */
