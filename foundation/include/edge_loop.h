/**
 * @file edge_loop.h
 * @brief Opaque event-loop handle shared by foundation ports.
 *
 * Public headers name the loop only through this handle. Implementation code
 * in src/ or adapters/ casts it to the event-loop library type it owns.
 */
#ifndef EDGE_LOOP_H
#define EDGE_LOOP_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct edge_loop_s edge_loop_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_LOOP_H */
