#ifndef REF_APP_COMMON_H
#define REF_APP_COMMON_H

#include "edge_app_sdk_v2.h"

typedef int (*ref_app_ready_fn)(void *ctx, edge_app_sdk_t *sdk);
typedef int (*ref_app_event_fn)(void *ctx, edge_app_sdk_t *sdk, const char *kind,
                                const char *payload_json);

typedef struct {
    ref_app_ready_fn on_ready;
    ref_app_event_fn on_event;
    void *ctx;
} ref_app_handlers_t;

/** Connect to the inherited ABI fd, answer hello, run ready/event loop. */
int ref_app_run(int argc, char **argv, const ref_app_handlers_t *handlers);

/** Last cursor found in a stream_pull result JSON, 0 when none. */
uint64_t ref_app_last_cursor(const char *json);

#endif /* REF_APP_COMMON_H */
