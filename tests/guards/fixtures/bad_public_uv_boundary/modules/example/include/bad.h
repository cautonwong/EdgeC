#ifndef BAD_UV_MODULE_H
#define BAD_UV_MODULE_H

#include <uv.h>

typedef struct uv_loop_s uv_loop_t;

int bad_module(uv_loop_t *loop, uv_thread_t *thread);

#endif
