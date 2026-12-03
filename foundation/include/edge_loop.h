/**
 * @file edge_loop.h
 * @brief Opaque event-loop handles shared by foundation ports.
 *
 * Public headers name the loop and async wakeup handles only through these
 * types. Implementation code in src/ or adapters/ casts them to the event-loop
 * library types it owns.
 */
#ifndef EDGE_LOOP_H
#define EDGE_LOOP_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct edge_loop_s edge_loop_t;
typedef struct edge_async_s edge_async_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_LOOP_H */
