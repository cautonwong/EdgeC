#ifndef IO_EXECUTOR_LINUX_PRIV_H
#define IO_EXECUTOR_LINUX_PRIV_H

#include <curl/curl.h>
#include <uv.h>

typedef struct {
    CURLM *multi;
    uv_timer_t timer;
    uv_loop_t *loop;
} curl_multi_ctx_t;

extern curl_multi_ctx_t *g_curl_ctx;

#endif /* IO_EXECUTOR_LINUX_PRIV_H */
