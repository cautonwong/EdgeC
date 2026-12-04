/**
 * @file edge_allocator_port.h
 * @brief Universal allocator port: caller-injected allocation, no globals.
 */
#ifndef EDGE_ALLOCATOR_PORT_H
#define EDGE_ALLOCATOR_PORT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    void *(*alloc)(void *ctx, size_t size);
    void (*free)(void *ctx, void *ptr);
} edge_allocator_port_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_ALLOCATOR_PORT_H */
