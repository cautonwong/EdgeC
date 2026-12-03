#ifndef NORTH_SOURCE_DATAHUB_ADAPTER_H
#define NORTH_SOURCE_DATAHUB_ADAPTER_H

#include "northbound_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

struct datahub_s;

/*
 * Caller-owned state for the (fn, user) pair that datahub_subscribe carries as
 * a single user_data. The composition root keeps one per northbound manager.
 */
typedef struct {
    struct datahub_s *hub;
    void (*on_data)(void *user);
    void *user;
} north_source_datahub_ctx_t;

nb_source_ops_t northbound_source_from_datahub(north_source_datahub_ctx_t *ctx,
                                               struct datahub_s *hub);

#ifdef __cplusplus
}
#endif

#endif /* NORTH_SOURCE_DATAHUB_ADAPTER_H */
