/**
 * @file edge_clock_port.h
 * @brief Universal clock port: monotonic nanoseconds and wall-clock milliseconds.
 */
#ifndef EDGE_CLOCK_PORT_H
#define EDGE_CLOCK_PORT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    uint64_t (*mono_ns)(void *ctx);
    uint64_t (*wall_ms)(void *ctx);
} edge_clock_port_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_CLOCK_PORT_H */
