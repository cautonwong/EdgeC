#include "edge_loop_drain.h"

#include <uv.h>

#if defined(__SANITIZE_ADDRESS__)
#define EDGE_DRAIN_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define EDGE_DRAIN_ASAN 1
#endif
#endif

static void _count_closing_handle(uv_handle_t *handle, void *arg) {
#ifdef EDGE_DRAIN_ASAN
    /* ASan builds touch the payload so a drain over freed storage trips the
     * sanitizer instead of walking a stale queue silently. */
    volatile int type = (int)handle->type;
    (void)type;
#endif
    if (uv_is_closing(handle)) (*(int *)arg)++;
}

bool edge_loop_drain_closing(edge_loop_t *loop, int max_rounds) {
    uv_loop_t *uv_loop = (uv_loop_t *)loop;
    if (!uv_loop) return true;
    for (int i = 0; i < max_rounds; i++) {
        int closing = 0;
        uv_walk(uv_loop, _count_closing_handle, &closing);
        if (closing == 0) return true;
        uv_run(uv_loop, UV_RUN_NOWAIT);
    }
    return false;
}
