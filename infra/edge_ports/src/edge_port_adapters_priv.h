#ifndef EDGE_PORT_ADAPTERS_PRIV_H
#define EDGE_PORT_ADAPTERS_PRIV_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#define MOCK_TAG_TABLE_SIZE 128

typedef struct {
    double tag_values[MOCK_TAG_TABLE_SIZE];
    bool tag_set[MOCK_TAG_TABLE_SIZE];
    uint64_t simulated_time_us;
    uint8_t prealloc_buffer[4096];
    bool buffer_in_use;
    pthread_mutex_t lock;
} mock_ports_state_t;

extern mock_ports_state_t s_mock_state;
extern bool s_mock_init;

#endif /* EDGE_PORT_ADAPTERS_PRIV_H */
